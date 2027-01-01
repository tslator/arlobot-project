"""run.py — the ``arlo cal capture`` driver (cal-capture-v0 §3–§9).

Single-threaded scheduler per the component design: one pump loop owns
the 20 Hz fire-and-forget ``RAW_MOTOR`` heartbeat (§4 watchdog
discipline), telemetry ingestion, and the abort-fast checks (§6). The
client, clock, and input hooks are injected so the whole procedure is
deterministically testable without a board.

Exit-code classes (§9) are returned as :class:`CaptureResult.exit_code`;
this module never calls ``sys.exit``.
"""

from __future__ import annotations

import time
from collections.abc import Callable
from dataclasses import dataclass, field
from pathlib import Path

from arlobot.gen import codec
from arlobot.gen.codec import Frame

from . import assembly
from .artifacts import ArtifactWriter, default_path
from .assembly import MeasuredPoint
from .ladder import (
    HEARTBEAT_MS,
    LADDER_US,
    LINK_SILENCE_ABORT_MS,
    SPIN_POINTS_US,
    SPIN_TOL_ABS_CPS,
    SPIN_TOL_REL,
    Timing,
    is_measured_zero,
    is_settled,
    median,
    stddev,
)

# Exit-code classes (cal §9).
EXIT_OK = 0
EXIT_SPIN_WARN = 1
EXIT_POINT_FAIL = 2
EXIT_ABORT = 3
EXIT_WRITE_FAIL = 4
EXIT_PRECONDITION = 5

# Sim settle hold after SET_MODE(RAW) is 500 ms (safety-v0 §3); pump a
# little past it at center before the first dwell so no sample window
# straddles the hold.
SETTLE_HOLD_PUMP_MS = 550
# §6 abort sequence: hold center for a few heartbeat beats before IDLE.
ABORT_HOLD_MS = 200
# Telemetry-source probe window after CFG_SET telem.sample_hz.
SAMPLE_PROBE_MS = 500
# Generous per-command reply lookback for CFG_SNAPSHOT / CAL_TABLE.
_REPLY_LOOKBACK_S = 0.5
# Nonzero drain timeout: TcpTransport.read(0.0) would put the socket in
# non-blocking mode and surface EAGAIN as a link error.
_DRAIN_S = 0.001

CHECKLIST = """\
cal capture pre-flight checklist (cal-capture-v0 §6):
  [ ] wheels secured off the ground / stand engaged, clear of obstructions
  [ ] battery known healthy — state the pack condition via --pack-state
      (e.g. freshly charged / partial / unknown; absent -> "not stated")
  [ ] clear floor area for the post-write validation spin
"""


class CalAbort(Exception):
    """§6 abort-fast condition (ESTOP / watchdog / link loss / NACK) → exit 3."""


class CalPointFailure(Exception):
    """§5 point or gate failure after retries → exit 2."""


class CalWriteFailure(Exception):
    """§7 write NACK or readback mismatch → exit 4."""


@dataclass
class CaptureConfig:
    """CLI-mapped capture options (§8)."""

    wheels: str = "both"
    timing: Timing = field(default_factory=Timing)
    out_path: Path | None = None
    dry_run: bool = False
    assume_yes: bool = False
    # §6 operator-stated pack condition (§9 run header); None → "not stated".
    pack_state: str | None = None


@dataclass
class CaptureResult:
    """Outcome of one capture run: exit class + human message + artifact."""

    exit_code: int
    message: str
    artifact: Path | None = None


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
        self.timing = config.timing.scaled(config.timing.window_ms)
        self.art: ArtifactWriter | None = None
        self.wheels = ["left", "right"] if config.wheels == "both" else [config.wheels]
        # heartbeat setpoints as RAW_MOTOR offsets (µs from 1500 center)
        self._hb_l = 0
        self._hb_r = 0
        self._last_telem_s = self.clock()
        self._sample_source: int | None = None  # MsgId.SAMPLE or MsgId.ENCODERS
        self._cfg_saved: dict[int, float] = {}
        self._in_raw = False
        self._captured: dict[str, list[MeasuredPoint]] = {}
        self._existing: codec.CalTableFields | None = None
        self._collect: list | None = None
        self._n_sample = 0
        self._n_stream = 0
        self._status_mode: int | None = None

    # -- link helpers ------------------------------------------------------

    def _command(self, msg_id: int, body: bytes = b"") -> codec.Frame | None:
        """Windowed command; any NACK is an abort (§6)."""
        try:
            result = self.client.command(msg_id, body)
        except CalAbort:
            raise
        except Exception as exc:  # link fault after retries → abort
            raise CalAbort(f"command 0x{msg_id:02x} failed: {exc}") from exc
        if not result.ok:
            raise CalAbort(f"board NACKed msg 0x{msg_id:02x} (err {result.nack_code})")
        return None

    def _await_reply_frame(self, msg_id: int) -> Frame:
        """Find a reply frame the command already queued (the sim answers
        CAL_TABLE before the ACK), extending the wait once if needed."""
        for source in (_DRAIN_S, _REPLY_LOOKBACK_S):
            frames = self.client.poll(source)
            self._ingest(frames)
            for f in frames:
                if f.msg_id == msg_id:
                    return f
        raise CalAbort(f"expected msg 0x{msg_id:02x} reply missing")

    def _cfg_get(self, key: int) -> float:
        self._command(
            codec.MsgId.CFG_GET, codec.cfg_get_encode(codec.CfgGetFields(key=key))
        )
        for f in self._drain():
            if f.msg_id == codec.MsgId.CFG_SNAPSHOT:
                snap = codec.cfg_snapshot_decode(f.body)
                if snap.key == key:
                    return snap.value
        raise CalAbort(f"CFG_GET {key:#06x} returned no snapshot")

    def _cfg_set(self, key: int, value: float) -> None:
        self._command(
            codec.MsgId.CFG_SET,
            codec.cfg_set_encode(codec.CfgSetFields(key=key, value=value)),
        )

    def _drain(self) -> list[Frame]:
        frames = self.client.poll(_DRAIN_S)
        self._ingest(frames)
        return frames

    # -- heartbeat / pump ----------------------------------------------------

    def _heartbeat(self) -> None:
        self.client.send_unacked(
            int(codec.MsgId.RAW_MOTOR),
            codec.raw_motor_encode(
                codec.RawMotorFields(pwm_l_us=self._hb_l, pwm_r_us=self._hb_r)
            ),
        )

    def _ingest(self, frames: list[Frame]) -> None:
        for f in frames:
            if f.msg_id == int(codec.MsgId.STATUS):
                self._last_telem_s = self.clock()
                st = codec.status_decode(f.body)
                if st.flags & int(codec.StatusFlag.ESTOP_LATCHED):
                    raise CalAbort("ESTOP latched (STATUS flag)")
                self._status_mode = st.mode
                if self._in_raw and st.mode != int(codec.Mode.RAW):
                    raise CalAbort("RAW watchdog expiry: board fell out of RAW mode")
            elif f.msg_id == int(codec.MsgId.SAMPLE):
                self._last_telem_s = self.clock()
                self._n_sample += 1
                self._n_stream += 1
                s = codec.sample_decode(f.body)
                cps = (s.cps_l, s.cps_r)
                if self._collect is not None:
                    self._collect.append(cps)
                if self.art is not None:
                    self.art.sample(f.msg_id, {"l": cps[0], "r": cps[1]})
            elif f.msg_id == int(codec.MsgId.ENCODERS):
                self._last_telem_s = self.clock()
                self._n_stream += 1
                e = codec.encoders_decode(f.body)
                cps = (e.cps_l, e.cps_r)
                if self._collect is not None:
                    self._collect.append(cps)
                if self.art is not None:
                    self.art.sample(f.msg_id, {"l": cps[0], "r": cps[1]})

    def _pump(
        self,
        duration_ms: int,
        *,
        collect: list | None = None,
        check_abort: bool = True,
    ) -> None:
        """Run the scheduler for duration_ms: heartbeat at 20 Hz, poll,
        ingest, and enforce the §6 abort-fast link-silence rule."""
        self._collect = collect
        end = self.clock() + duration_ms / 1000.0
        next_hb = self.clock()
        try:
            while True:
                now = self.clock()
                if now >= next_hb:
                    self._heartbeat()
                    next_hb = now + HEARTBEAT_MS / 1000.0
                timeout = max(_DRAIN_S, min(next_hb - now, end - now))
                try:
                    frames = self.client.poll(timeout)
                except Exception as exc:
                    raise CalAbort(f"link loss: {exc}") from exc
                self._ingest(frames)
                if check_abort:
                    silence_ms = (self.clock() - self._last_telem_s) * 1000.0
                    if silence_ms > LINK_SILENCE_ABORT_MS:
                        raise CalAbort(
                            f"link loss: no telemetry for {silence_ms:.0f} ms"
                        )
                if self.clock() >= end:
                    break
        finally:
            self._collect = None

    def _check_raw_alive(self) -> None:
        """Point-boundary re-check of the §6 watchdog rule (the primary
        check runs in _ingest as soon as a STATUS frame arrives)."""
        self._drain()

    # -- telemetry source ownership (cal §4 session handling) --------------

    def _setup_telemetry(self) -> None:
        """Own telem.sample_hz (spec) with an ENCODERS fallback for peers
        that do not stream SAMPLE (the sim). Restored in _restore_config."""
        key = int(codec.ConfigKeyId.TELEM_SAMPLE_HZ)
        self._cfg_saved[key] = self._cfg_get(key)
        self._cfg_set(key, 100.0)
        self._n_sample = self._n_stream = 0
        self._pump(SAMPLE_PROBE_MS, check_abort=False)
        if self._n_sample > 0:
            self._sample_source = int(codec.MsgId.SAMPLE)
            return
        # No SAMPLE frames: fall back to the ENCODERS stream (same cps fields).
        ekey = int(codec.ConfigKeyId.TELEM_ENC_HZ)
        self._cfg_saved[ekey] = self._cfg_get(ekey)
        self._cfg_set(ekey, 100.0)
        self._n_stream = 0
        self._pump(SAMPLE_PROBE_MS, check_abort=False)
        if self._n_stream == 0:
            raise CalAbort("no telemetry after enabling SAMPLE and ENCODERS streams")
        self._sample_source = int(codec.MsgId.ENCODERS)

    def _restore_config(self) -> None:
        """Restore only keys still holding the value we set (ownership
        rule); never CFG_SAVE."""
        for key, original in self._cfg_saved.items():
            try:
                live = self._cfg_get(key)
                if abs(live - 100.0) < 1e-6:
                    self._cfg_set(key, original)
            except Exception:  # noqa: BLE001 — best-effort restore; report and continue
                self.print("warning: could not restore config key " + hex(key))

    # -- dwell / point capture ----------------------------------------------

    def _enter_raw(self) -> None:
        self._command(
            codec.MsgId.SET_MODE,
            codec.set_mode_encode(codec.SetModeFields(mode=int(codec.Mode.RAW))),
        )
        self._in_raw = True
        self._status_mode = None  # ignore pre-RAW STATUS echoes
        self._hb_l = self._hb_r = 0
        self._pump(SETTLE_HOLD_PUMP_MS)  # clear the 500 ms settle hold

    def _exit_raw(self) -> None:
        self._in_raw = False
        try:
            self._command(
                codec.MsgId.SET_MODE,
                codec.set_mode_encode(codec.SetModeFields(mode=int(codec.Mode.IDLE))),
            )
        except Exception:  # noqa: BLE001 — best-effort IDLE; board watchdogs RAW anyway
            self.print("warning: SET_MODE(IDLE) not acknowledged")

    def _dwell(self, wheel: str, pwm_us: int, window_ms: int, collect: list) -> None:
        off = pwm_us - 1500
        if wheel == "left":
            self._hb_l, self._hb_r = off, 0
        else:
            self._hb_l, self._hb_r = 0, off
        self._pump(window_ms, collect=collect)

    def _capture_point(self, wheel: str, pwm_us: int) -> tuple[float, dict]:
        """One ladder point with §4 timing and 1 retry; raises
        CalPointFailure when the point cannot be settled/validated."""
        attempts = self.timing.retries + 1
        last_reason = "unknown"
        for attempt in range(attempts):
            samples: list = []
            self._dwell(wheel, pwm_us, self.timing.discard_ms, [])
            self._dwell(wheel, pwm_us, self.timing.window_ms, samples)
            vals = [c[0] if wheel == "left" else c[1] for c in samples]
            if not vals:
                last_reason = "no samples received"
                continue
            med = median(vals)
            settled = is_settled(vals, med)
            if not settled:
                self._dwell(wheel, pwm_us, self.timing.extension_ms, samples)
                vals = [c[0] if wheel == "left" else c[1] for c in samples]
                med = median(vals)
                settled = is_settled(vals, med)
            record = {
                "wheel": wheel,
                "pwm_us": pwm_us,
                "median": round(med, 3),
                "stddev": round(stddev(vals[-30:]), 3),
                "n": len(vals),
                "settled": settled,
                "retry": attempt,
            }
            if self.art:
                self.art.record("point", **record)
            if not settled:
                last_reason = f"unsettled after extension ({med:.1f} cps)"
                continue
            reason = self._point_reject(wheel, pwm_us, med)
            if reason is not None:
                last_reason = reason
                self.print(f"  point {pwm_us} us rejected: {reason}")
                continue
            return med, record
        raise CalPointFailure(f"{wheel} point {pwm_us} us: {last_reason}")

    def _point_reject(self, wheel: str, pwm_us: int, med: float) -> str | None:
        """§3 stop-anchor gate + §5.5 range/stall checks in ladder order."""
        pts = self._captured.setdefault(wheel, [])
        if pwm_us == 1500 and not is_measured_zero(med):
            raise CalPointFailure(
                f"{wheel}: |{med:.1f}| cps > 30 at 1500 us (stop anchor gate)"
            )
        deadband_open = all(is_measured_zero(p.median_cps) for p in pts)
        return assembly.point_failure_reason(pwm_us, med, deadband_run=deadband_open)

    def _capture_wheel(self, wheel: str) -> None:
        self.print(f"capturing {wheel} wheel: {len(LADDER_US)} points")
        self._captured[wheel] = []
        for pwm_us in LADDER_US:
            med, _ = self._capture_point(wheel, pwm_us)
            self._captured[wheel].append(MeasuredPoint(pwm_us=pwm_us, median_cps=med))
            self._check_raw_alive()
            if pwm_us == LADDER_US[-1] and not assembly.full_scale_gate_ok(med):
                raise CalPointFailure(
                    f"{wheel}: implausible top speed — check battery / drivetrain "
                    f"({med:.0f} cps at 2000 us)"
                )
            self.print(f"  {pwm_us} us -> {med:.1f} cps")

    # -- assembly, write, readback (§5–§7) ----------------------------------

    def _assemble(self) -> dict[str, list[tuple[int, int]]]:
        sides: dict[str, list[tuple[int, int]]] = {}
        for wheel in self.wheels:
            res = assembly.assemble_side(self._captured[wheel])
            if self.art:
                self.art.record(
                    "assembly",
                    wheel=wheel,
                    anchor_pwm=res.anchor_pwm,
                    pava_merges=[list(m) for m in res.pava_merges],
                    failed_points=[[p, r] for p, r in res.failed_points],
                    full_scale_ok=res.full_scale_ok,
                    stored=[[p, c] for p, c in res.points],
                )
            if res.pava_merges:
                self.print(f"  {wheel}: PAVA merged {len(res.pava_merges)} plateau(s)")
            sides[wheel] = res.points
        return sides

    def _read_existing(self) -> codec.CalTableFields:
        self._command(codec.MsgId.CAL_GET_TABLE, b"")
        frame = self._await_reply_frame(int(codec.MsgId.CAL_TABLE))
        return codec.cal_table_decode(frame.body)

    def _write_and_readback(self, fields: codec.CalWriteTableFields) -> None:
        body = codec.cal_write_table_encode(fields)
        try:
            result = self.client.command(int(codec.MsgId.CAL_WRITE_TABLE), body)
        except Exception as exc:
            raise CalWriteFailure(f"CAL_WRITE_TABLE failed: {exc}") from exc
        if not result.ok:
            raise CalWriteFailure(
                f"board NACKed CAL_WRITE_TABLE (err {result.nack_code}) — "
                "old table remains active"
            )
        self._command(codec.MsgId.CAL_GET_TABLE, b"")
        back = self._await_reply_frame(int(codec.MsgId.CAL_TABLE))
        if bytes(back.body) != bytes(body):
            raise CalWriteFailure("readback mismatch: CAL_TABLE != CAL_WRITE_TABLE")
        if self.art:
            self.art.record("readback", ok=True, bytes=len(body))

    # -- validation spin (§7.4, warn-only) ----------------------------------

    def _validation_spin(self, tables: dict[str, list[tuple[int, int]]]) -> list[str]:
        problems: list[str] = []
        self._enter_raw()
        for wheel, points in tables.items():
            for pwm_us in SPIN_POINTS_US:
                samples: list = []
                self._dwell(wheel, pwm_us, self.timing.discard_ms, [])
                self._dwell(wheel, pwm_us, self.timing.window_ms, samples)
                vals = [c[0] if wheel == "left" else c[1] for c in samples]
                if not vals:
                    problems.append(f"{wheel} spin {pwm_us}: no samples")
                    continue
                med = median(vals)
                pred = assembly.predict_cps(points, pwm_us)
                tol = max(SPIN_TOL_REL * abs(pred), SPIN_TOL_ABS_CPS)
                ok = abs(med - pred) <= tol
                if self.art:
                    self.art.record(
                        "spin",
                        wheel=wheel,
                        pwm_us=pwm_us,
                        median=round(med, 3),
                        predicted=round(pred, 3),
                        tolerance=round(tol, 3),
                        ok=ok,
                    )
                self.print(
                    f"  spin {wheel} {pwm_us} us: {med:.1f} cps "
                    f"(pred {pred:.1f} ±{tol:.0f}) {'ok' if ok else 'WARN'}"
                )
                if not ok:
                    problems.append(
                        f"{wheel} at {pwm_us} us: {med:.0f} cps vs predicted "
                        f"{pred:.0f} (tol ±{tol:.0f})"
                    )
        return problems

    # -- top-level procedure -------------------------------------------------

    def _dry_run(self) -> CaptureResult:
        t = self.timing
        per_point = t.nominal_ms
        wheels_n = len(self.wheels)
        est_s = (
            wheels_n * (len(LADDER_US) * per_point + SETTLE_HOLD_PUMP_MS)
            + wheels_n * len(SPIN_POINTS_US) * per_point
            + 5000
        ) / 1000.0
        self.print("dry run — energizing nothing")
        self.print(f"ladder (per wheel): {', '.join(str(p) for p in LADDER_US)} us")
        self.print(
            f"timing: discard {t.discard_ms} ms + window {t.window_ms} ms per point, "
            f"extension {t.extension_ms} ms, {t.retries} retry"
        )
        self.print(f"wheels: {', '.join(self.wheels)}")
        self.print(
            "predicted table shape: <=14 points/side, deadband anchor (pwm_z, 0) "
            "at the foot, strictly monotonic after PAVA/plateau collapse"
        )
        self.print(f"estimated duration: ~{est_s:.0f} s")
        return CaptureResult(EXIT_OK, "dry run complete")

    def run(self) -> CaptureResult:
        if self.cfg.dry_run:
            return self._dry_run()
        if not self.cfg.assume_yes:
            self.print(CHECKLIST)
            answer = self.input("Proceed with capture? [y/N] ")
            if answer.strip().lower() not in ("y", "yes"):
                return CaptureResult(EXIT_PRECONDITION, "capture declined by operator")
        board_id = getattr(getattr(self.client, "hello_ack", None), "board_id", 0)
        path = self.cfg.out_path or default_path(board_id)
        self.art = ArtifactWriter(path)
        self.art.open()
        self.art.record(
            "run_start",
            board_id=board_id,
            wheels=self.wheels,
            ladder=list(LADDER_US),
            timing={
                "discard_ms": self.timing.discard_ms,
                "window_ms": self.timing.window_ms,
                "extension_ms": self.timing.extension_ms,
                "retries": self.timing.retries,
            },
            pack_state=self.cfg.pack_state or "not stated",
        )
        exit_code, message = EXIT_OK, "capture complete"
        spin_warn = False
        try:
            self._setup_telemetry()
            self._enter_raw()
            for wheel in self.wheels:
                self._capture_wheel(wheel)
            self._exit_raw()
            tables = self._assemble()
            existing = self._read_existing() if len(self.wheels) == 1 else None
            self._existing = existing
            fields = None
            for wheel in self.wheels:
                fields = assembly.build_write_fields(
                    self._existing if wheel == self.wheels[0] else fields,
                    wheel,
                    tables[wheel],
                )
            try:
                assembly.validate_table_fields(fields)
            except ValueError as exc:
                raise CalPointFailure(f"assembled table invalid: {exc}") from exc
            if self.art:
                self.art.record(
                    "final_table",
                    n_left=fields.n_left,
                    n_right=fields.n_right,
                    pwm_l=list(fields.pwm_l_us),
                    cps_l=list(fields.cps_l),
                    pwm_r=list(fields.pwm_r_us),
                    cps_r=list(fields.cps_r),
                    table_crc=fields.table_crc,
                )
            self._write_and_readback(fields)
            problems = self._validation_spin(tables)
            self._exit_raw()
            if problems:
                spin_warn = True
                exit_code, message = EXIT_SPIN_WARN, (
                    "table written; validation spin warning: " + "; ".join(problems)
                )
        except CalPointFailure as exc:
            exit_code, message = EXIT_POINT_FAIL, f"point failure: {exc}"
        except CalAbort as exc:
            exit_code, message = EXIT_ABORT, f"aborted: {exc}"
            self._abort_hold()
        except CalWriteFailure as exc:
            exit_code, message = EXIT_WRITE_FAIL, f"write failure: {exc}"
        finally:
            self._cleanup()
        if self.art:
            self.art.record("run_end", exit_code=exit_code, message=message)
            self.art.close()
            self.art = None
        if not spin_warn:
            self.print(message + f" (artifact: {path})")
        else:
            self.print(message + f" — table stays written (artifact: {path})")
        return CaptureResult(exit_code, message, path)

    def _abort_hold(self) -> None:
        """§6 abort sequence: hold center for a few beats, then IDLE."""
        self._hb_l = self._hb_r = 0
        try:
            self._pump(ABORT_HOLD_MS, check_abort=False)
        except Exception:  # noqa: BLE001, S110 — abort hold is best-effort by design
            pass

    def _cleanup(self) -> None:
        try:
            if self._in_raw:
                self._exit_raw()
        except Exception:  # noqa: BLE001, S110 — cleanup must never mask the real exit
            pass
        try:
            self._restore_config()
        except Exception:  # noqa: BLE001 — best-effort restore; warn only
            self.print("warning: telemetry config restore incomplete")


def run_capture(
    client,
    config: CaptureConfig | None = None,
    *,
    clock: Callable[[], float] = time.monotonic,
    print_fn: Callable[[str], None] = print,
    input_fn: Callable[[str], str] = input,
) -> CaptureResult:
    """Run the full cal-capture §3–§9 procedure on an open, HELLO-gated
    client. Returns the §9 exit class; never raises for board faults."""
    return _Runner(
        client,
        config or CaptureConfig(),
        clock=clock,
        print_fn=print_fn,
        input_fn=input_fn,
    ).run()
