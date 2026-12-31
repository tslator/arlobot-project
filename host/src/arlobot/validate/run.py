"""run.py — the ``arlo validate run`` driver (X2 design §(a)–(e)).

Single-threaded scheduler in the tune/cal house style: one pump loop
owns telemetry ingestion, the CMD_VEL refresh (well inside the frozen
``tmo.cmd_s`` ramp-to-zero, the sole host-death guard in PID mode), and
the abort-fast checks. Client, clock, and print hook are injected so the
procedure is testable without a board.

Safety rails (X2 design §(e)): the board must be IDLE with no latched
ESTOP/FW_FAULT/NVM_ERROR; PID mode is taken and restored around every
profile; commands are clamped to the board's own lim.v_max/lim.w_max;
``--speed-scale`` only scales down (the CLI refuses f > 1); ODOM_CLEAR
precedes every profile so position-relative metrics start from a known
pose; a latched fault mid-run aborts immediately.

Exit-code classes (CLI-wide per host-link design R4, extended by X2):
0 all profiles PASS, 3 link abort, 4 board NACK, 5 usage/precondition,
6 validation failure (at least one profile FAIL). This module returns
:class:`ValidateResult.exit_code` and never calls ``sys.exit``.
"""

from __future__ import annotations

import time
from collections.abc import Callable
from dataclasses import dataclass
from pathlib import Path

from arlobot.gen import codec
from arlobot.gen.codec import Frame

from . import artifacts
from . import metrics as M
from .baseline import Baseline
from .profiles import (
    PROFILE_NAMES,
    STALL_FLOOR_CPS,
    STALL_FRACTION,
    SWEEP_RAMP_EXCLUDE_S,
    ProfileParams,
    plan_profiles,
    steady_skip_s,
)

EXIT_OK = 0
EXIT_ABORT = 3
EXIT_REJECTED = 4
EXIT_PRECONDITION = 5
EXIT_VALIDATION_FAIL = 6

# Straight/rotate observation window (X2 design §(a)); sweeps use their
# own staircase timing from profiles.py.
PROFILE_DURATION_S = 6.0
# IDLE settle between profiles so the plant is quiet before the next
# ODOM_CLEAR + command.
SETTLE_S = 0.75
# Post-command ramp-down observation before SET_MODE(IDLE).
RAMPDOWN_S = 0.3

# A new session can connect while the board is still coasting from the
# previous session's last motion (e.g. right after `arlo cal capture`'s
# spin checks). Zeroing the pose mid-roll would fold that residual motion
# into the first profile's heading metric, so wait for a standstill.
QUIET_V_EPS_MPS = 0.02
QUIET_W_EPS_RPS = 0.05
QUIET_WAIT_S = 3.0
# Sweep lead-in: let the first step's target propagate into the SAMPLE
# stream before collection starts, so step windows self-synchronise on
# real tgt_cps transitions (see metrics.sweep_metrics).
SWEEP_LEAD_IN_S = 0.3
# Abort when no telemetry frame of any kind arrives for this long.
STREAM_SILENCE_ABORT_S = 0.5
# Nonzero drain timeout: TcpTransport.read(0.0) would put the socket in
# non-blocking mode and surface EAGAIN as a link error (cal lesson).
_DRAIN_S = 0.001
_REPLY_LOOKBACK_S = 0.5
_STATUS_WAIT_S = 2.0
_TELEM_PROBE_S = 0.6


class ValidateAbort(Exception):
    """Link loss / ESTOP / mid-run fault → exit 3."""


class ValidateNack(Exception):
    """Board NACKed a command → exit 4."""


class ValidatePrecondition(Exception):
    """Refused before energizing anything → exit 5."""


@dataclass
class ValidateConfig:
    """CLI-mapped validation options (X2 design §(c)).

    ``baseline=None`` selects metrics-only mode: every profile is
    measured and reported with verdict MEASURED and no thresholds (used
    by the baseline generator to break the circular dependency). This is
    distinct from INCOMPLETE, which means a baseline was supplied but
    lacked a threshold for at least one metric.
    """

    profiles: tuple[str, ...] = ("all",)
    speed_scale: float = 1.0
    duration_s: float = PROFILE_DURATION_S
    settle_s: float = SETTLE_S
    out_dir: Path | None = None
    baseline: Baseline | None = None


@dataclass
class ValidateResult:
    """Outcome of one validation run: exit class + message + artifacts."""

    exit_code: int
    message: str
    run_dir: Path | None = None
    summary: dict | None = None


class _Runner:
    """Stateful one-run driver. See module docstring."""

    def __init__(
        self,
        client,
        config: ValidateConfig,
        *,
        clock: Callable[[], float],
        print_fn: Callable[[str], None],
    ) -> None:
        self.client = client
        self.cfg = config
        self.clock = clock
        self.print = print_fn
        self.board_id = getattr(getattr(client, "hello_ack", None), "board_id", 0) or 0
        self.max_sample_hz = (
            getattr(getattr(client, "hello_ack", None), "max_sample_hz", 100) or 100
        )
        self.run_dir: Path | None = None
        self.art: artifacts.ArtifactWriter | None = None
        self.snapshot: dict[int, float] = {}
        self._cfg_saved: dict[int, float] = {}
        self._cfg_set_values: dict[int, float] = {}
        self._last_status: codec.StatusFields | None = None
        self._last_telem_s = clock()
        # Freshness of the last STATUS frame specifically: ODOM/SAMPLE keep
        # _last_telem_s fresh, but only STATUS proves the board is quiet.
        self._last_status_s = clock()
        # Decoded frames collected for the metrics of the profile in
        # flight; None between profiles.
        self._collect: dict[str, list] | None = None
        self._last_board_ms = 0
        self._n_sample = 0
        self._n_odom = 0
        self._in_pid = False
        # Human-readable names of safety-stop commands (final zero CMD_VEL,
        # SET_MODE(IDLE)) that were not acknowledged, per profile run. Any
        # entry means the board state is uncertain after that profile.
        self._stop_failures: list[str] = []
        self._precheck = False
        self._cmd_v = 0.0
        self._cmd_w = 0.0
        self._refresh_s = 0.5
        self._cal_table = None

    # -- link helpers (tune/run.py patterns) ----------------------------------

    def _command(self, msg_id: int, body: bytes = b"") -> None:
        try:
            result = self.client.command(msg_id, body)
        except Exception as exc:
            raise ValidateAbort(f"command 0x{msg_id:02x} failed: {exc}") from exc
        if not result.ok:
            raise ValidateNack(
                f"board NACKed msg 0x{msg_id:02x} (err {result.nack_code})"
            )

    def _cfg_get(self, key: int) -> float:
        self._command(
            codec.MsgId.CFG_GET, codec.cfg_get_encode(codec.CfgGetFields(key=key))
        )
        for f in self._drain():
            if f.msg_id == codec.MsgId.CFG_SNAPSHOT:
                snap = codec.cfg_snapshot_decode(f.body)
                if snap.key == key:
                    return snap.value
        raise ValidateAbort(f"CFG_GET {key:#06x} returned no snapshot")

    def _cfg_set(self, key: int, value: float) -> None:
        self._command(
            codec.MsgId.CFG_SET,
            codec.cfg_set_encode(codec.CfgSetFields(key=key, value=value)),
        )

    def _drain(self, lookback_s: float = _DRAIN_S) -> list[Frame]:
        frames = self.client.poll(lookback_s)
        self._ingest(frames)
        return frames

    # -- pump / ingest ----------------------------------------------------------

    def _ingest(self, frames: list[Frame]) -> None:
        for f in frames:
            if f.msg_id == int(codec.MsgId.STATUS):
                self._last_telem_s = self.clock()
                self._last_status_s = self.clock()
                st = codec.status_decode(f.body)
                self._last_board_ms = max(self._last_board_ms, st.uptime_ms)
                flags = codec.StatusFlag
                # Pre-flight: a latched fault is a refusal (exit 5);
                # mid-run it is an abort (exit 3). X2 design §(e).
                fault_cls = ValidatePrecondition if self._precheck else ValidateAbort
                if st.flags & int(flags.ESTOP_LATCHED):
                    raise fault_cls("ESTOP latched (STATUS flag)")
                if st.flags & int(flags.FW_FAULT):
                    raise fault_cls("FW_FAULT latched (STATUS flag)")
                self._last_status = st
                self._collect_frame("status", st)
                self._record(
                    "status",
                    t_ms=st.uptime_ms,
                    mode=st.mode,
                    flags=st.flags,
                    v_cmd=st.v_cmd,
                    w_cmd=st.w_cmd,
                    v_meas=st.v_meas,
                    w_meas=st.w_meas,
                )
            elif f.msg_id == int(codec.MsgId.ODOM):
                self._last_telem_s = self.clock()
                self._n_odom += 1
                o = codec.odom_decode(f.body)
                self._last_board_ms = max(self._last_board_ms, o.t_ms)
                self._collect_frame("odom", o)
                self._record(
                    "odom",
                    t_ms=o.t_ms,
                    x=o.x,
                    y=o.y,
                    theta=o.theta,
                    v=o.v,
                    w=o.w,
                )
            elif f.msg_id == int(codec.MsgId.SAMPLE):
                self._last_telem_s = self.clock()
                self._n_sample += 1
                s = codec.sample_decode(f.body)
                self._last_board_ms = max(self._last_board_ms, s.t_ms)
                self._collect_frame("sample", s)
                self._record(
                    "sample",
                    t_ms=s.t_ms,
                    pwm_l=s.pwm_l_us,
                    pwm_r=s.pwm_r_us,
                    cps_l=s.cps_l,
                    cps_r=s.cps_r,
                    tgt_l=s.tgt_cps_l,
                    tgt_r=s.tgt_cps_r,
                )

    def _collect_frame(self, kind: str, fields) -> None:
        if self._collect is not None:
            self._collect[kind].append(fields)

    def _record(self, kind: str, **fields) -> None:
        if self.art is not None:
            self.art.record(kind, **fields)

    def _pump(self, duration_s: float, *, refresh: bool = False) -> None:
        """Ingest for duration_s (collecting while armed), refreshing
        CMD_VEL when asked, enforcing the silence abort."""
        end = self.clock() + duration_s
        next_refresh = self.clock() + self._refresh_s
        while True:
            now = self.clock()
            timeout = max(_DRAIN_S, min(end - now, 0.05))
            if refresh and now >= next_refresh:
                self._cmd_vel(self._cmd_v, self._cmd_w)
                next_refresh = self.clock() + self._refresh_s
                timeout = max(_DRAIN_S, min(next_refresh - now, end - now, 0.05))
            try:
                frames = self.client.poll(timeout)
            except Exception as exc:
                raise ValidateAbort(f"link loss: {exc}") from exc
            self._ingest(frames)
            if (self.clock() - self._last_telem_s) > STREAM_SILENCE_ABORT_S:
                raise ValidateAbort(f"no telemetry for {STREAM_SILENCE_ABORT_S:.1f} s")
            if self.clock() >= end:
                break

    # -- preconditions / config ---------------------------------------------------

    def _precheck_status(self) -> None:
        """X2 §(e): IDLE, no ESTOP/FW_FAULT/NVM_ERROR before anything."""
        self._precheck = True
        try:
            deadline = self.clock() + _STATUS_WAIT_S
            flags = codec.StatusFlag
            while self._last_status is None and self.clock() < deadline:
                self._drain(min(0.1, max(_DRAIN_S, deadline - self.clock())))
            if self._last_status is None:
                raise ValidatePrecondition("no STATUS frame within 2 s")
            st = self._last_status
            if st.mode != int(codec.Mode.IDLE):
                raise ValidatePrecondition(
                    f"board in mode {st.mode}, validation needs IDLE"
                )
            for bit, name in (
                (flags.ESTOP_LATCHED, "ESTOP latched"),
                (flags.FW_FAULT, "FW_FAULT latched"),
                (flags.NVM_ERROR, "NVM_ERROR latched"),
            ):
                if st.flags & int(bit):
                    raise ValidatePrecondition(name)
        finally:
            self._precheck = False

    def _snapshot_config(self) -> None:
        """CFG_GET 0xFFFF → all live values (tune precedent: snapshot
        frames arrive ahead of the ACK, so collect over a lookback)."""
        self._command(
            codec.MsgId.CFG_GET,
            codec.cfg_get_encode(codec.CfgGetFields(key=codec.CFG_SNAPSHOT_KEY)),
        )
        deadline = self.clock() + _REPLY_LOOKBACK_S
        done = False
        while not done:
            for f in self.client.poll(max(_DRAIN_S, deadline - self.clock())):
                self._ingest([f])
                if f.msg_id == int(codec.MsgId.CFG_SNAPSHOT):
                    snap = codec.cfg_snapshot_decode(f.body)
                    if snap.key == codec.CFG_SNAPSHOT_KEY:
                        done = True
                        break
                    self.snapshot[snap.key] = snap.value
            if self.clock() >= deadline:
                break
        if len(self.snapshot) < codec.CFG_KEY_COUNT:
            raise ValidateAbort(
                f"config snapshot incomplete ({len(self.snapshot)} keys)"
            )

    def _fetch_cal_table(self):
        """CAL_GET_TABLE → decoded table or None (empty/absent)."""
        self._command(codec.MsgId.CAL_GET_TABLE, b"")
        deadline = self.clock() + _REPLY_LOOKBACK_S
        while True:
            for f in self.client.poll(max(_DRAIN_S, deadline - self.clock())):
                if f.msg_id == int(codec.MsgId.CAL_TABLE):
                    return codec.cal_table_decode(f.body)
            if self.clock() >= deadline:
                return None

    def _setup_telemetry(self) -> None:
        """Own telem.sample_hz at min(100, HELLO cap); require ODOM and
        SAMPLE streams (both metric families need them)."""
        key = int(codec.ConfigKeyId.TELEM_SAMPLE_HZ)
        rate = float(min(100, self.max_sample_hz))
        self._cfg_saved[key] = self._cfg_get(key)
        self._cfg_set(key, rate)
        self._cfg_set_values[key] = rate
        self._n_sample = 0
        self._n_odom = 0
        self._pump(_TELEM_PROBE_S)
        if self._n_odom == 0:
            raise ValidatePrecondition(
                "no ODOM stream (validation needs pose telemetry)"
            )
        if self._n_sample == 0:
            raise ValidatePrecondition(
                "no SAMPLE stream after enabling telem.sample_hz"
            )

    def _restore_config(self) -> None:
        """Restore only keys still holding the value we set (cal
        ownership rule); never CFG_SAVE."""
        for key, original in self._cfg_saved.items():
            try:
                live = self._cfg_get(key)
                if live == self._cfg_set_values.get(key, original) and live != original:
                    self._cfg_set(key, original)
            except Exception:  # noqa: BLE001 — best-effort restore
                self.print("warning: could not restore config key " + hex(key))

    # -- motion helpers -------------------------------------------------------------

    def _cmd_vel(self, v: float, w: float) -> None:
        self._command(
            codec.MsgId.CMD_VEL,
            codec.cmd_vel_encode(codec.CmdVelFields(v_m_s=v, w_rad_s=w)),
        )
        self._cmd_v, self._cmd_w = v, w

    def _enter_pid(self) -> None:
        self._command(
            codec.MsgId.SET_MODE,
            codec.set_mode_encode(codec.SetModeFields(mode=int(codec.Mode.PID))),
        )
        self._in_pid = True
        self._cmd_vel(0.0, 0.0)

    def _exit_to_idle(self) -> None:
        # Best-effort, but every unacknowledged stop command is recorded in
        # _stop_failures so a profile cannot claim PASS/MEASURED while the
        # board state is uncertain (arlobot-47w9.5). The operator-visible
        # warnings stay either way.
        self._in_pid = False
        try:
            self._cmd_vel(0.0, 0.0)
        except Exception:  # noqa: BLE001 — best-effort zeroing, recorded
            self._stop_failures.append("zero-velocity CMD_VEL")
            self.print("warning: zero-velocity CMD_VEL not acknowledged")
        try:
            self._pump(RAMPDOWN_S)
        except Exception:  # noqa: BLE001, S110 — best-effort ramp-down
            pass
        try:
            self._command(
                codec.MsgId.SET_MODE,
                codec.set_mode_encode(codec.SetModeFields(mode=int(codec.Mode.IDLE))),
            )
        except Exception:  # noqa: BLE001 — best-effort IDLE, recorded
            self._stop_failures.append("SET_MODE(IDLE)")
            self.print("warning: SET_MODE(IDLE) not acknowledged")

    # -- one profile ------------------------------------------------------------------

    def _wait_quiet(self) -> None:
        """Wait until the board stops coasting, then return.

        A previous session (cal-capture spins, a sweep exit ramp) can leave
        the robot rolling for about a second. Zeroing odometry mid-roll
        would charge that residual coast to this profile's heading drift.
        Poll STATUS until a STATUS frame observed *during this wait*
        (tracked by ``_last_status_s``, not the any-frame ``_last_telem_s``:
        fresh ODOM/SAMPLE do not prove the board stopped) reports measured
        motion below the idle noise floor. After QUIET_WAIT_S proceed
        anyway (a stuck wheel must not hang the run — the profile metrics
        will expose the fault) and print one bounded warning naming the
        cause: no STATUS arrived during the wait, versus a fresh STATUS
        that stayed non-quiet.
        """
        start = self.clock()
        while self.clock() - start < QUIET_WAIT_S:
            self._pump(0.05)
            st = self._last_status
            if (
                st is not None
                and self._last_status_s >= start
                and abs(st.v_meas) < QUIET_V_EPS_MPS
                and abs(st.w_meas) < QUIET_W_EPS_RPS
            ):
                return
        if self._last_status_s < start:
            self.print("warning: no fresh STATUS during quiet wait")
        else:
            self.print("warning: board not quiet before profile start")

    def _run_profile(self, plan: ProfileParams, index: int) -> dict:
        """Run one profile end-to-end; returns its summary entry."""
        stop_base = len(self._stop_failures)
        skip_s = self._steady_skip_for(plan)
        collected: dict[str, list] = {
            "status": [],
            "odom": [],
            "sample": [],
            "boundaries": [],
        }
        self.art = artifacts.ArtifactWriter(
            self.run_dir / artifacts.profile_filename(index, plan.name)
        )
        self.art.open()
        self.art.record(
            "header",
            schema=artifacts.RUN_SCHEMA,
            profile=plan.name,
            board_id=self.board_id,
            utc=artifacts.utc_stamp(),
            plan={
                "kind": plan.kind,
                "segments": [list(s) for s in plan.segments],
                "segment_s": plan.segment_s,
                "wheel": plan.wheel,
                "sweep_cps": list(plan.sweep_cps),
            },
            steady_skip_s=skip_s,
            config_snapshot={_key_name(k): v for k, v in sorted(self.snapshot.items())},
        )
        try:
            # Let any coast from the previous session/profile decay before
            # the pose is zeroed, so drift is measured from a standstill.
            self._wait_quiet()
            # §5.2: ODOM_CLEAR is control-class and NACKed(WRONG_MODE) in
            # IDLE, so enter PID first (harmless at zero command) and then
            # zero the pose so odometry starts at the origin.
            self._enter_pid()
            self._command(codec.MsgId.ODOM_CLEAR, b"")
            self._collect = collected  # arm after entry frames: t0 = motion start
            if plan.kind == "sweep":
                self._cmd_vel(*plan.segments[0])
                self._pump(SWEEP_LEAD_IN_S, refresh=True)
                collected["sample"].clear()  # drop pre-transition frames
                for v, w in plan.segments:
                    # Board-clock stamp of the step edge: frames from here
                    # on belong to this step (see metrics.sweep_metrics).
                    collected["boundaries"].append(self._last_board_ms)
                    self._cmd_vel(v, w)
                    self._pump(plan.segment_s, refresh=True)
            else:
                v, w = plan.segments[0]
                self._cmd_vel(v, w)
                self._pump(plan.duration_s, refresh=True)
            self._exit_to_idle()
        finally:
            self._collect = None
            self.art.close()
            self.art = None

        entry = self._evaluate(plan, collected, skip_s)
        failed_stops = self._stop_failures[stop_base:]
        if failed_stops:
            # An unacknowledged zero/IDLE stop means the board may still be
            # energised, so the profile may not claim PASS or MEASURED:
            # downgrade to INCOMPLETE (nonpassing, exit 6) and name the
            # failed stop in the notes (arlobot-47w9.5). FAIL dominates and
            # is never upgraded or downgraded here.
            names = " and ".join(failed_stops)
            entry["notes"].append(
                f"stop not acknowledged ({names}) — board state uncertain"
            )
            if entry["verdict"] in ("PASS", "MEASURED"):
                entry["verdict"] = "INCOMPLETE"
        entry["file"] = artifacts.profile_filename(index, plan.name)
        entry["n_status"] = len(collected["status"])
        entry["n_odom"] = len(collected["odom"])
        entry["n_sample"] = len(collected["sample"])
        return entry

    def _evaluate(self, plan: ProfileParams, collected: dict, skip_s: float) -> dict:
        """Compute metrics + verdicts for one profile's collected frames.

        Metrics are computed threshold-free; the verdicts come from the
        baseline here so the metric module stays pure measurement.

        Profile verdict: metrics-only (no baseline) is MEASURED; with a
        baseline every gated metric passing ⇒ PASS, any gated metric
        over its threshold ⇒ FAIL, and PASS is downgraded to INCOMPLETE
        when the baseline lacked a threshold for at least one metric (an
        incomplete baseline must never yield PASS). FAIL dominates
        INCOMPLETE.
        """
        if plan.kind == "straight":
            results = M.straight_metrics(
                collected["status"],
                collected["odom"],
                plan.segments[0][0],
                steady_skip_s=skip_s,
                hold_s=max(plan.duration_s - skip_s, 0.0),
                rms_thresh=None,
                heading_thresh_deg=None,
            )
        elif plan.kind == "rotate":
            results = M.rotate_metrics(
                collected["status"],
                collected["odom"],
                plan.segments[0][1],
                steady_skip_s=skip_s,
                hold_s=max(plan.duration_s - skip_s, 0.0),
                rms_thresh=None,
                radius_thresh_m=None,
            )
        else:
            results = M.sweep_metrics(
                collected["sample"],
                plan.wheel,
                collected["boundaries"],
                ramp_s=SWEEP_RAMP_EXCLUDE_S,
                rms_thresh=None,
                stall_floor_cps=STALL_FLOOR_CPS,
                stall_fraction=STALL_FRACTION,
                window_s=plan.segment_s,
            )

        notes: list[str] = []
        verdict = "MEASURED" if self.cfg.baseline is None else "PASS"
        baseline_gap = False  # a metric had no baseline threshold to gate on
        metrics_out: dict[str, dict] = {}
        for r in results:
            if r.name.endswith("_stall_frac"):
                threshold: float | None = STALL_FRACTION  # gate, not baseline
            elif self.cfg.baseline is not None:
                threshold = self.cfg.baseline.threshold_for(f"{plan.name}:{r.name}")
                if threshold is None:
                    notes.append(f"no baseline value for {plan.name}:{r.name}")
                    baseline_gap = True
            else:
                threshold = None
            if r.value is None:
                m_verdict = "FAIL"
                notes.append(f"{r.name}: {r.note}")
            elif threshold is None:
                m_verdict = "MEASURED"
            else:
                m_verdict = "PASS" if r.value <= threshold else "FAIL"
            if m_verdict == "FAIL":
                verdict = "FAIL"
            metrics_out[r.name] = {
                "measured": r.value,
                "threshold": threshold,
                "verdict": m_verdict,
            }
        if verdict == "PASS" and baseline_gap:
            # Every gated metric passed but at least one had no baseline
            # threshold, so PASS would overstate coverage: report
            # INCOMPLETE (the notes name the missing keys). A FAIL above
            # already dominates and is never downgraded.
            verdict = "INCOMPLETE"
        return {
            "name": plan.name,
            "kind": plan.kind,
            "verdict": verdict,
            "metrics": metrics_out,
            "notes": notes,
        }

    # -- top-level procedure -----------------------------------------------------------

    def run(self) -> ValidateResult:
        names = self.cfg.profiles
        if "all" in names:
            names = PROFILE_NAMES
        try:
            try:
                return self._run(names)
            except ValidatePrecondition as exc:
                return ValidateResult(EXIT_PRECONDITION, f"precondition: {exc}")
            except ValidateNack as exc:
                return ValidateResult(EXIT_REJECTED, f"board rejected: {exc}")
            except ValidateAbort as exc:
                return ValidateResult(EXIT_ABORT, f"aborted: {exc}")
        finally:
            # Motion cleanup on EVERY exit path, not just the typed board
            # faults above: an unexpected error (artifact write/flush, a
            # bug) or a KeyboardInterrupt during a moving profile must
            # still zero the wheels and drop to IDLE. _cleanup is guarded
            # by _in_pid so it is a no-op when PID was never taken, and
            # its zero/IDLE sequence is best-effort and idempotent. A
            # cleanup failure is reported but never allowed to replace the
            # in-flight exception — the original error and its chain are
            # the caller's exit signal.
            try:
                self._cleanup()
            except Exception as exc:  # noqa: BLE001 — report, never mask
                self.print(f"warning: motion cleanup failed: {exc}")
            if self.art is not None:
                self.art.close()
                self.art = None

    def _run(self, names: tuple[str, ...]) -> ValidateResult:
        for n in names:
            if n not in PROFILE_NAMES:
                raise ValidatePrecondition(f"unknown profile {n!r}")
        self._precheck_status()
        self._snapshot_config()
        tmo = self.snapshot.get(int(codec.ConfigKeyId.TMO_CMD_S), 2.0)
        self._refresh_s = max(0.1, tmo / 4.0)  # ≥ 2× the ramp-to-zero rate
        if any(n.startswith("wheel-sweep") for n in names):
            self._cal_table = self._fetch_cal_table()
        try:
            plans = plan_profiles(
                names,
                speed_scale=self.cfg.speed_scale,
                snapshot=self.snapshot,
                cal_table=self._cal_table,
                duration_s=self.cfg.duration_s,
            )
        except ValueError as exc:
            raise ValidatePrecondition(str(exc)) from exc
        self._setup_telemetry()

        self.run_dir = self.cfg.out_dir or artifacts.default_dir(self.board_id)
        self.run_dir.mkdir(parents=True, exist_ok=True)

        entries = []
        for i, plan in enumerate(plans, start=1):
            entry = self._run_profile(plan, i)
            entries.append(entry)
            self.print(f"{plan.name}: {entry['verdict']}")
            if i < len(plans):
                self._pump(self.cfg.settle_s)  # IDLE settle between profiles

        summary = {
            "schema": artifacts.SUMMARY_SCHEMA,
            "board_id": self.board_id,
            "generated_utc": artifacts.utc_stamp(),
            "speed_scale": self.cfg.speed_scale,
            "profiles_requested": list(names),
            "baseline": "none" if self.cfg.baseline is None else "sim-v0",
            "profiles": entries,
        }
        summary["overall"] = artifacts.summarize_verdict(summary)
        artifacts.write_json(self.run_dir / artifacts.SUMMARY_NAME, summary)
        self._restore_config()

        verdict = summary["overall"]
        # INCOMPLETE is a nonpassing gate outcome just like FAIL: an
        # incomplete baseline must not exit 0. The message reads
        # "validation incomplete (...)" vs "validation fail (...)".
        code = EXIT_VALIDATION_FAIL if verdict in ("FAIL", "INCOMPLETE") else EXIT_OK
        return ValidateResult(
            code,
            f"validation {verdict.lower()} (run dir: {self.run_dir})",
            self.run_dir,
            summary,
        )

    def _steady_skip_for(self, plan: ProfileParams) -> float:
        """Steady-window skip: ramp time to the largest command + margin."""
        lim = codec.ConfigKeyId
        accel = self.snapshot.get(int(lim.LIM_ACCEL), 1.0)
        accel_w = self.snapshot.get(int(lim.LIM_ACCEL_W), 3.0)
        worst = 0.0
        for v, w in plan.segments:
            worst = max(worst, steady_skip_s(v, w, accel, accel_w))
        return worst

    def _cleanup(self) -> None:
        # Zero/IDLE only while PID is still held (the profile path already
        # exits inline in _run_profile). A failure here propagates so run()'s
        # finally can report it without concealing the original error.
        if self._in_pid:
            self._exit_to_idle()
        try:
            self._restore_config()
        except Exception:  # noqa: BLE001
            self.print("warning: telemetry config restore incomplete")


def run_validation(
    client,
    config: ValidateConfig | None = None,
    *,
    clock: Callable[[], float] = time.monotonic,
    print_fn: Callable[[str], None] = print,
) -> ValidateResult:
    """Run the X2 validation procedure on an open, HELLO-gated client.
    Returns the exit class; never raises for board faults."""
    return _Runner(
        client, config or ValidateConfig(), clock=clock, print_fn=print_fn
    ).run()


def _key_name(key: int) -> str:
    for spec in codec.CONFIG_KEYS:
        if spec.key == key:
            return spec.name
    return f"0x{key:04x}"


__all__ = [
    "EXIT_ABORT",
    "EXIT_OK",
    "EXIT_PRECONDITION",
    "EXIT_REJECTED",
    "EXIT_VALIDATION_FAIL",
    "PROFILE_DURATION_S",
    "SETTLE_S",
    "ValidateAbort",
    "ValidateConfig",
    "ValidateNack",
    "ValidatePrecondition",
    "ValidateResult",
    "run_validation",
]
