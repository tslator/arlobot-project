"""run.py — the ``arlo tune capture`` driver (X1 design (a)/(b)/(e)).

Single-threaded scheduler in the cal/run.py house style: one pump loop
owns telemetry ingestion, the CMD_VEL refresh (derived from the
configured ``tmo.cmd_s`` ramp-to-zero, which is the sole host-death guard
in PID mode), and the abort-fast checks. Client, clock, and print hook are
injected so the procedure is testable without a board.

Exit-code classes (design (e), CLI-wide per host-link design R4): 0 ok,
3 link abort, 4 board NACK, 5 usage/precondition. This module returns
:class:`CaptureResult.exit_code` and never calls ``sys.exit``.
"""

from __future__ import annotations

import math
import statistics
import time
from collections.abc import Callable
from dataclasses import dataclass
from pathlib import Path

from arlobot.gen import codec
from arlobot.gen.codec import Frame

from . import artifacts
from .fit import FitError, fit_fopdt, iae, zn_pi_synthesis

EXIT_OK = 0
EXIT_ABORT = 3
EXIT_REJECTED = 4
EXIT_PRECONDITION = 5

# Fallback tmo.cmd_s used only if the config snapshot lacks the key
# (protocol §4 default). The live refresh cadence is derived per run from
# the snapshotted timeout — see _refresh_s.
_TMO_CMD_S_DEFAULT = 2.0
# Refresh at >= 4x inside the configured tmo.cmd_s so one lost refresh
# never trips the ramp-to-zero. Supported tmo.cmd_s range is [0.2, 10] s
# (safety-v0 §7 bounds), so the cadence stays within [0.1, 2.5] s.
_TMO_REFRESH_DIVISOR = 4.0
_MIN_REFRESH_S = 0.1
# Telemetry probe window after CFG_SET telem.sample_hz (cal precedent).
SAMPLE_PROBE_S = 0.5
# Abort when no telemetry frame of any kind arrives for this long while
# streams are enabled (the sim streams STATUS at 5 Hz minimum).
STREAM_SILENCE_ABORT_S = 0.5
# Post-record ramp-down observation before SET_MODE(IDLE).
RAMPDOWN_S = 0.3
# Nonzero drain timeout: TcpTransport.read(0.0) would put the socket in
# non-blocking mode and surface EAGAIN as a link error (cal lesson).
_DRAIN_S = 0.001
_REPLY_LOOKBACK_S = 0.5
_STATUS_WAIT_S = 2.0

CHECKLIST = """\
tune capture pre-flight (X1 design (e)):
  [ ] robot on the ground or stand, clear straight path for the step
  [ ] battery known healthy (protocol v0 has no battery telemetry)
  [ ] wheels calibrated (CAL_VALID) — the PID runs on encoder feedback
"""


class TuneAbort(Exception):
    """Link loss / ESTOP / mid-run fault → exit 3."""


class TuneNack(Exception):
    """Board NACKed a command → exit 4."""


class TunePrecondition(Exception):
    """Refused before energizing anything → exit 5."""


@dataclass
class CaptureConfig:
    """CLI-mapped capture options (design (c))."""

    step_mps: float = 0.2
    settle_s: float = 0.5
    record_s: float = 3.0
    wheel: str = "both"
    out_dir: Path | None = None
    assume_yes: bool = False


@dataclass
class CaptureResult:
    """Outcome of one capture run: exit class + message + run dir."""

    exit_code: int
    message: str
    run_dir: Path | None = None


def _median(values: list[float]) -> float:
    return statistics.median(values) if values else 0.0


class _Runner:
    """Stateful one-run driver. See module docstring."""

    def __init__(
        self,
        client,
        config: CaptureConfig,
        *,
        clock: Callable[[], float],
        print_fn: Callable[[str], None],
        input_fn: Callable[[str], str],
    ) -> None:
        self.client = client
        self.cfg = config
        self.clock = clock
        self.print = print_fn
        self.input = input_fn
        self.board_id = getattr(getattr(client, "hello_ack", None), "board_id", 0) or 0
        self.max_sample_hz = (
            getattr(getattr(client, "hello_ack", None), "max_sample_hz", 100) or 100
        )
        self.run_dir: Path | None = None
        self.art: artifacts.ArtifactWriter | None = None
        self.snapshot: dict[int, float] = {}
        # CMD_VEL refresh cadence, derived from the config snapshot in
        # _run (validate/run.py precedent); set before any pump window.
        self._refresh_s = _MIN_REFRESH_S
        self._cfg_saved: dict[int, float] = {}
        self._cfg_set_values: dict[int, float] = {}
        self._last_status: codec.StatusFields | None = None
        self._last_telem_s = clock()
        self._collect: list | None = None
        self._n_sample = 0
        self._in_pid = False
        # Human-readable names of safety-stop commands (final zero CMD_VEL,
        # SET_MODE(IDLE)) that were not acknowledged. Nonempty on a run whose
        # fit completed but whose board may still be energised.
        self._stop_failures: list[str] = []
        self._precheck = False
        self._step_v = 0.0
        self._step_w = 0.0
        self._baseline_n = 0

    # -- link helpers (cal/run.py patterns) ----------------------------------

    def _command(self, msg_id: int, body: bytes = b"") -> None:
        try:
            result = self.client.command(msg_id, body)
        except Exception as exc:
            raise TuneAbort(f"command 0x{msg_id:02x} failed: {exc}") from exc
        if not result.ok:
            raise TuneNack(f"board NACKed msg 0x{msg_id:02x} (err {result.nack_code})")

    def _cfg_get(self, key: int) -> float:
        self._command(
            codec.MsgId.CFG_GET, codec.cfg_get_encode(codec.CfgGetFields(key=key))
        )
        for f in self._drain():
            if f.msg_id == codec.MsgId.CFG_SNAPSHOT:
                snap = codec.cfg_snapshot_decode(f.body)
                if snap.key == key:
                    return snap.value
        raise TuneAbort(f"CFG_GET {key:#06x} returned no snapshot")

    def _cfg_set(self, key: int, value: float) -> None:
        self._command(
            codec.MsgId.CFG_SET,
            codec.cfg_set_encode(codec.CfgSetFields(key=key, value=value)),
        )

    def _drain(self, lookback_s: float = _DRAIN_S) -> list[Frame]:
        frames = self.client.poll(lookback_s)
        self._ingest(frames)
        return frames

    # -- pump / ingest ---------------------------------------------------------

    def _ingest(self, frames: list[Frame]) -> None:
        for f in frames:
            if f.msg_id == int(codec.MsgId.STATUS):
                self._last_telem_s = self.clock()
                st = codec.status_decode(f.body)
                flags = codec.StatusFlag
                # During the pre-flight check a latched fault is a refusal
                # (exit 5); mid-run it is an abort (exit 3). Design (e).
                fault_cls = TunePrecondition if self._precheck else TuneAbort
                if st.flags & int(flags.ESTOP_LATCHED):
                    raise fault_cls("ESTOP latched (STATUS flag)")
                if st.flags & int(flags.FW_FAULT):
                    raise fault_cls("FW_FAULT latched (STATUS flag)")
            elif f.msg_id == int(codec.MsgId.SAMPLE):
                self._last_telem_s = self.clock()
                self._n_sample += 1
                s = codec.sample_decode(f.body)
                rec = {
                    "kind": "sample",
                    "t_ms": s.t_ms,
                    "pl": s.pwm_l_us,
                    "pr": s.pwm_r_us,
                    "cl": s.cps_l,
                    "cr": s.cps_r,
                    "tl": s.tgt_cps_l,
                    "tr": s.tgt_cps_r,
                }
                if self._collect is not None:
                    self._collect.append(rec)
                if self.art is not None:
                    self.art.record(**rec)

    def _pump(self, duration_s: float, *, collect: list | None = None) -> None:
        """Ingest for duration_s, enforcing the stream-silence abort."""
        self._collect = collect
        try:
            end = self.clock() + duration_s
            while True:
                now = self.clock()
                timeout = max(_DRAIN_S, min(end - now, 0.05))
                try:
                    frames = self.client.poll(timeout)
                except Exception as exc:
                    raise TuneAbort(f"link loss: {exc}") from exc
                self._ingest(frames)
                if (self.clock() - self._last_telem_s) > STREAM_SILENCE_ABORT_S:
                    raise TuneAbort(
                        "no telemetry for " f"{STREAM_SILENCE_ABORT_S:.1f} s"
                    )
                if self.clock() >= end:
                    break
        finally:
            self._collect = None

    # -- preconditions / config -----------------------------------------------

    def _precheck_status(self) -> None:
        """Design (e): IDLE, no ESTOP/FW_FAULT/NVM_ERROR before anything."""
        self._precheck = True
        try:
            self._precheck_status_inner()
        finally:
            self._precheck = False

    def _precheck_status_inner(self) -> None:
        deadline = self.clock() + _STATUS_WAIT_S
        flags = codec.StatusFlag
        while self._last_status is None and self.clock() < deadline:
            for f in self._drain(min(0.1, max(_DRAIN_S, deadline - self.clock()))):
                if f.msg_id == int(codec.MsgId.STATUS):
                    st = codec.status_decode(f.body)
                    self._last_status = st
                    if st.mode != int(codec.Mode.IDLE):
                        raise TunePrecondition(
                            f"board in mode {st.mode}, capture needs IDLE"
                        )
                    for bit, name in (
                        (flags.ESTOP_LATCHED, "ESTOP latched"),
                        (flags.FW_FAULT, "FW_FAULT latched"),
                        (flags.NVM_ERROR, "NVM_ERROR latched"),
                    ):
                        if st.flags & int(bit):
                            raise TunePrecondition(name)
                    return
        if self._last_status is None:
            raise TunePrecondition("no STATUS frame within 2 s")

    def _snapshot_config(self) -> None:
        """CFG_GET 0xFFFF → all 19 live values (design (d): the rollback
        source). Snapshot frames arrive ahead of the ACK, so collect over
        a lookback window until the terminator key."""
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
            raise TuneAbort(f"config snapshot incomplete ({len(self.snapshot)} keys)")

    def _setup_telemetry(self) -> int:
        """Own telem.sample_hz at min(100, HELLO cap); require SAMPLE."""
        key = int(codec.ConfigKeyId.TELEM_SAMPLE_HZ)
        rate = float(min(100, self.max_sample_hz))
        self._cfg_saved[key] = self._cfg_get(key)
        self._cfg_set(key, rate)
        self._cfg_set_values[key] = rate
        self._n_sample = 0
        self._pump(SAMPLE_PROBE_S)
        if self._n_sample == 0:
            raise TunePrecondition(
                "peer declares no SAMPLE stream (tuning capture needs SAMPLE)"
            )
        return rate

    def _restore_config(self) -> None:
        """Restore only keys still holding the value we set (cal ownership
        rule); never CFG_SAVE."""
        for key, original in self._cfg_saved.items():
            try:
                live = self._cfg_get(key)
                if live == self._cfg_set_values.get(key, original) and live != original:
                    self._cfg_set(key, original)
            except Exception:  # noqa: BLE001 — best-effort restore
                self.print("warning: could not restore config key " + hex(key))

    # -- motion helpers ---------------------------------------------------------

    def _cmd_vel(self, v: float, w: float) -> None:
        self._command(
            codec.MsgId.CMD_VEL,
            codec.cmd_vel_encode(codec.CmdVelFields(v_m_s=v, w_rad_s=w)),
        )

    def _enter_pid(self) -> None:
        self._command(
            codec.MsgId.SET_MODE,
            codec.set_mode_encode(codec.SetModeFields(mode=int(codec.Mode.PID))),
        )
        self._in_pid = True
        self._cmd_vel(0.0, 0.0)

    def _exit_to_idle(self) -> None:
        # Best-effort, but every unacknowledged stop command is recorded in
        # _stop_failures so a completed fit cannot be reported as an
        # unqualified success while the board state is uncertain (arlobot-
        # 47w9.5). The operator-visible warnings stay either way.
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

    def _pump_with_refresh(self, duration_s: float, collect: list) -> None:
        """Record window: pump + CMD_VEL refresh inside tmo.cmd_s.

        The cadence (``self._refresh_s``) is derived from the snapshotted
        tmo.cmd_s before the first capture (see ``_run``); a NACKed or
        lost refresh is not retried here — the next scheduled refresh
        lands >= 4x inside the timeout, so the ramp-to-zero guard is
        never reached from a single miss.
        """
        self._collect = collect
        try:
            end = self.clock() + duration_s
            next_refresh = self.clock() + self._refresh_s
            while True:
                now = self.clock()
                if now >= next_refresh:
                    self._cmd_vel(self._step_v, self._step_w)
                    next_refresh = self.clock() + self._refresh_s
                timeout = max(_DRAIN_S, min(next_refresh - now, end - now, 0.05))
                try:
                    frames = self.client.poll(timeout)
                except Exception as exc:
                    raise TuneAbort(f"link loss: {exc}") from exc
                self._ingest(frames)
                if (self.clock() - self._last_telem_s) > STREAM_SILENCE_ABORT_S:
                    raise TuneAbort("no telemetry during capture window")
                if self.clock() >= end:
                    break
        finally:
            self._collect = None

    # -- step planning (design (b)/(e)) ----------------------------------------

    def _plan_step(self) -> tuple[float, float]:
        lim = codec.ConfigKeyId
        v_max = self.snapshot.get(int(lim.LIM_V_MAX), 1.0)
        w_max = self.snapshot.get(int(lim.LIM_W_MAX), 3.0)
        track = self.snapshot.get(int(lim.KIN_TRACK_WIDTH), 0.3968)
        step = self.cfg.step_mps
        if step <= 0.0:
            raise TunePrecondition(f"--step must be positive, got {step}")
        if step > v_max:
            raise TunePrecondition(
                f"--step {step} m/s exceeds lim.v_max {v_max} m/s (refused, not clamped)"
            )
        if self.cfg.wheel == "both":
            v, w = step, 0.0
        elif self.cfg.wheel == "left":
            # pid.c: left = v − w·track/2, right = v + w·track/2, so a
            # left-only speed s is (s/2, −s/track). (Design (b) cited the
            # mirror pair; the frozen sign convention in pid.c governs.)
            v, w = step / 2.0, -step / track
        else:
            v, w = step / 2.0, step / track
        if abs(w) > w_max:
            raise TunePrecondition(
                f"isolated-wheel step needs |w| {abs(w):.2f} rad/s > lim.w_max {w_max}"
            )
        return v, w

    # -- fit + proposal ----------------------------------------------------------

    def _fit_wheels(self, samples: list[dict], step_start_idx: int) -> dict:
        kin = codec.ConfigKeyId
        radius = self.snapshot.get(int(kin.KIN_WHEEL_RADIUS), 0.0775)
        cpr = self.snapshot.get(int(kin.KIN_CPR), 2000.0)
        mps_per_cps = 2.0 * math.pi * radius / cpr
        wheels = ["left", "right"] if self.cfg.wheel == "both" else [self.cfg.wheel]
        out: dict = {}
        pre = samples[:step_start_idx]
        post = samples[step_start_idx:]
        if len(post) < 20:
            raise TunePrecondition("too few SAMPLE frames in the record window")
        for wheel in wheels:
            key_c, key_u, key_t = (
                ("cl", "pl", "tl") if wheel == "left" else ("cr", "pr", "tr")
            )
            base_cps = _median([float(s[key_c]) for s in pre])
            t = [s["t_ms"] / 1000.0 for s in samples]
            u = [float(s[key_u]) for s in samples]
            y = [(float(s[key_c]) - base_cps) * mps_per_cps for s in samples]
            fit = fit_fopdt(t, u, y)
            prop = zn_pi_synthesis(fit)
            tgt = [float(s[key_t]) * mps_per_cps for s in post]
            meas = [float(s[key_c]) * mps_per_cps for s in post]
            out[wheel] = {
                "fit": {
                    "K_mps_per_us": fit.gain_mps_per_us,
                    "tau_s": fit.tau_s,
                    "theta_s": fit.theta_s,
                    "rms_error_mps": fit.rms_error_mps,
                    "n_samples": fit.n_samples,
                    "sample_dt_s": fit.sample_dt_s,
                },
                "proposal": {
                    "kp": prop.kp,
                    "ki": prop.ki,
                    "kd": prop.kd,
                    "ti_s": prop.ti_s,
                    "theta_used_s": prop.theta_used_s,
                    "theta_clamped": prop.theta_clamped,
                    "in_bounds": prop.in_bounds,
                },
                "current_gains": self._current_gains(wheel),
                "iae_mps_s": iae([s["t_ms"] / 1000.0 for s in post], tgt, meas),
            }
        return out

    def _current_gains(self, wheel: str) -> dict[str, float]:
        names = (
            ("pid.kp_l", "pid.ki_l", "pid.kd_l")
            if wheel == "left"
            else ("pid.kp_r", "pid.ki_r", "pid.kd_r")
        )
        by_name = {_key_name(k): v for k, v in self.snapshot.items()}
        return dict(zip(("kp", "ki", "kd"), (by_name[n] for n in names)))

    # -- top-level procedure ------------------------------------------------------

    def run(self) -> CaptureResult:
        if not self.cfg.assume_yes:
            self.print(CHECKLIST)
            if self.input("Proceed with tune capture? [y/N] ").strip().lower() not in (
                "y",
                "yes",
            ):
                return CaptureResult(EXIT_PRECONDITION, "capture declined by operator")
        try:
            try:
                return self._run()
            except TunePrecondition as exc:
                return CaptureResult(EXIT_PRECONDITION, f"precondition: {exc}")
            except TuneNack as exc:
                return CaptureResult(EXIT_REJECTED, f"board rejected: {exc}")
            except TuneAbort as exc:
                return CaptureResult(EXIT_ABORT, f"aborted: {exc}")
            except FitError as exc:
                return CaptureResult(EXIT_PRECONDITION, f"fit failed: {exc}")
        finally:
            # Motion cleanup on EVERY exit path, not just the typed board
            # faults above: an unexpected error (artifact write/flush, a
            # bug) or a KeyboardInterrupt during a moving capture must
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

    def _run(self) -> CaptureResult:
        self._precheck_status()
        self._snapshot_config()
        # Refresh cadence derived from the validated board timeout (same
        # formula as validate/run.py): >= 4x inside tmo.cmd_s so one lost
        # refresh never trips the ramp-to-zero. tmo.cmd_s is bounded to
        # [0.2, 10] s by the ROM config table (safety-v0 §7), so the
        # cadence stays within [0.1, 2.5] s across the whole supported
        # range — a hardcoded 0.5 s would exceed short valid timeouts and
        # repeatedly ramp the board down mid-capture.
        tmo = self.snapshot.get(int(codec.ConfigKeyId.TMO_CMD_S), _TMO_CMD_S_DEFAULT)
        self._refresh_s = max(_MIN_REFRESH_S, tmo / _TMO_REFRESH_DIVISOR)
        self._step_v, self._step_w = self._plan_step()
        rate = self._setup_telemetry()

        self.run_dir = self.cfg.out_dir or artifacts.default_dir(self.board_id)
        self.run_dir.mkdir(parents=True, exist_ok=True)
        self.art = artifacts.ArtifactWriter(self.run_dir / artifacts.CAPTURE_NAME)
        self.art.open()
        self.art.record(
            kind="header",
            schema=artifacts.CAPTURE_SCHEMA,
            board_id=self.board_id,
            utc=artifacts.utc_stamp(),
            wheel=self.cfg.wheel,
            step={
                "v_m_s": self._step_v,
                "w_rad_s": self._step_w,
                "step_mps": self.cfg.step_mps,
            },
            sample_hz_target=rate,
            settle_s=self.cfg.settle_s,
            record_s=self.cfg.record_s,
            config_snapshot={_key_name(k): v for k, v in sorted(self.snapshot.items())},
        )

        self._enter_pid()
        baseline: list[dict] = []
        self._pump(self.cfg.settle_s, collect=baseline)
        self._baseline_n = len(baseline)
        self._cmd_vel(self._step_v, self._step_w)
        step_samples: list[dict] = []
        self._pump_with_refresh(self.cfg.record_s, step_samples)
        self._exit_to_idle()
        self._restore_config()

        samples = baseline + step_samples
        fits = self._fit_wheels(samples, self._baseline_n)
        proposal = {
            "schema": artifacts.PROPOSAL_SCHEMA,
            "board_id": self.board_id,
            "generated_utc": artifacts.utc_stamp(),
            "source": artifacts.CAPTURE_NAME,
            "wheel": self.cfg.wheel,
            "step": {"v_m_s": self._step_v, "w_rad_s": self._step_w},
            "wheels": fits,
        }
        artifacts.write_json(self.run_dir / artifacts.PROPOSAL_NAME, proposal)

        for wheel, data in fits.items():
            f, p = data["fit"], data["proposal"]
            self.print(
                f"{wheel}: K={f['K_mps_per_us']:.5f} m/s/us tau={f['tau_s'] * 1000:.0f} ms "
                f"theta={f['theta_s'] * 1000:.0f} ms rms={f['rms_error_mps']:.4f} m/s"
            )
            self.print(
                f"{wheel}: proposed kp={p['kp']:.2f} ki={p['ki']:.2f} kd={p['kd']:.2f}"
                + ("" if p["in_bounds"] else "  [OUT OF BOUNDS — apply will refuse]")
            )
        if self._stop_failures:
            # The fit is valid but the safety stop was not acknowledged, so
            # the board may still be energised: never report an unqualified
            # success (arlobot-47w9.5). The error paths above already exit
            # non-zero, so only the success path needs this downgrade.
            names = " and ".join(self._stop_failures)
            return CaptureResult(
                EXIT_ABORT,
                f"capture fit completed but {names} not acknowledged — "
                f"board state uncertain (run dir: {self.run_dir})",
                self.run_dir,
            )
        msg = f"capture complete (run dir: {self.run_dir})"
        return CaptureResult(EXIT_OK, msg, self.run_dir)

    def _cleanup(self) -> None:
        # Zero/IDLE only while PID is still held (the happy path already
        # exited inline in _run). A failure here propagates so run()'s
        # finally can report it without concealing the original error.
        if self._in_pid:
            self._exit_to_idle()
        try:
            self._restore_config()
        except Exception:  # noqa: BLE001
            self.print("warning: telemetry config restore incomplete")


def _key_name(key: int) -> str:
    for spec in codec.CONFIG_KEYS:
        if spec.key == key:
            return spec.name
    return f"0x{key:04x}"


def run_capture(
    client,
    config: CaptureConfig | None = None,
    *,
    clock: Callable[[], float] = time.monotonic,
    print_fn: Callable[[str], None] = print,
    input_fn: Callable[[str], str] = input,
) -> CaptureResult:
    """Run the X1 capture procedure on an open, HELLO-gated client.
    Returns the exit class; never raises for board faults."""
    return _Runner(
        client,
        config or CaptureConfig(),
        clock=clock,
        print_fn=print_fn,
        input_fn=input_fn,
    ).run()
