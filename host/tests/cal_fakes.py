"""cal_fakes.py — deterministic virtual-clock board for cal-capture tests.

``FakeBoard`` implements the small client protocol the capture driver
uses (``command`` / ``send_unacked`` / ``poll`` / ``hello_ack``) against
a virtual clock, so a full capture runs in milliseconds of wall time.
The plant mirrors the sim (first-order lag, 9 cps per µs of offset,
30-cps floor); telemetry streams (STATUS 5 Hz, SAMPLE/ENCODERS at the
configured Hz) are generated per 20 ms tick exactly like the sim's
superloop. Fault hooks cover every §9 exit class.
"""

from __future__ import annotations

import math
from types import SimpleNamespace

from arlobot.cal.assembly import validate_table_fields
from arlobot.gen import codec
from arlobot.gen.codec import Frame
from arlobot.link import CommandResult

TICK_S = 0.02


class VClock:
    """Virtual monotonic clock; advanced only by FakeBoard.poll."""

    def __init__(self) -> None:
        self.t = 0.0

    def now(self) -> float:
        return self.t


class FakeBoard:
    """Scripted board: RAW-mode plant + config store + CAL_* dispatcher."""

    def __init__(
        self,
        clock: VClock,
        *,
        emit_sample: bool = False,
        k_cps_us: float = 9.0,
        tau_ms: float = 60.0,
        floor_cps: float = 30.0,
        jitter_cps: float = 0.0,
    ) -> None:
        self.clock = clock
        self.hello_ack = SimpleNamespace(board_ID=0, board_id=0x5EED_0001)
        self.emit_sample = emit_sample
        self.k = k_cps_us
        self.alpha = TICK_S * 1000.0 / (TICK_S * 1000.0 + tau_ms)
        self.floor = floor_cps
        self.jitter = jitter_cps
        self._lcg = 12345

        self.mode = int(codec.Mode.IDLE)
        self.flags = 0
        self.cfg = {
            int(codec.ConfigKeyId.TELEM_SAMPLE_HZ): 0.0,
            int(codec.ConfigKeyId.TELEM_ENC_HZ): 0.0,
        }
        self.cal_body = bytes(134)  # identity fallback (n = 0, crc 0)
        self.writes: list[bytes] = []
        self.raw_log: list[tuple[float, int, int]] = []

        # RAW sub-state (mirrors modectl): settle hold, watchdog, arm.
        self.settle_hold_until = 0.0
        self.watchdog_s = 0.2
        self._raw_last_t = 0.0
        self._energized = False
        self._applied = [0, 0]
        self._req = [0, 0]
        self._cps = [0.0, 0.0]

        # Fault injections (cal §6/§9 coverage).
        self.nack_write = False
        self.corrupt_readback = False
        self.stall: tuple[str, int] | None = None  # (wheel, pwm_us)
        # (wheel, low_pwm, high_pwm): the high point reports the low
        # point's cps, so raw medians plateau mid-curve (§5.3 PAVA case).
        self.plateau: tuple[str, int, int] | None = None
        self.bias_cps = 0.0  # always-on measurement bias
        self.spin_bias_cps = 0.0  # bias armed by the first write (spin warn)
        self.link_dead_at: float | None = None
        self.force_idle_at: float | None = None
        self.estop_at: float | None = None

        self._queued: list[Frame] = []
        self._acc_status = 0.0
        self._acc_stream = 0.0
        self._seq = 0
        self._meas_cached = [0, 0]

    # -- client protocol -----------------------------------------------------

    def command(self, msg_id: int, body: bytes = b"") -> CommandResult:
        msg_id = int(msg_id)
        if self.link_dead_at is not None and self.clock.t >= self.link_dead_at:
            raise ConnectionError("link lost")
        if msg_id == int(codec.MsgId.SET_MODE):
            mode = codec.set_mode_decode(body).mode
            if mode == int(codec.Mode.RAW):
                self.mode = mode
                self._energized = False
                self._applied = [0, 0]
                self._req = [0, 0]
                self.settle_hold_until = self.clock.t + 0.5
                self._raw_last_t = self.clock.t
            else:
                self.mode = mode
                self._energized = False
                self._applied = [0, 0]
            return CommandResult(msg_id=msg_id, seq=self._next_seq())
        if msg_id == int(codec.MsgId.CFG_GET):
            key = codec.cfg_get_decode(body).key
            if key not in self.cfg:
                return CommandResult(msg_id, self._next_seq(), nack_code=2)
            self._queue(
                codec.MsgId.CFG_SNAPSHOT,
                codec.cfg_snapshot_encode(
                    codec.CfgSnapshotFields(key=key, value=self.cfg[key])
                ),
            )
            return CommandResult(msg_id, self._next_seq())
        if msg_id == int(codec.MsgId.CFG_SET):
            f = codec.cfg_set_decode(body)
            if f.key not in self.cfg:
                return CommandResult(msg_id, self._next_seq(), nack_code=2)
            self.cfg[f.key] = f.value
            return CommandResult(msg_id, self._next_seq())
        if msg_id == int(codec.MsgId.CAL_GET_TABLE):
            body_out = self.cal_body
            if self.corrupt_readback:
                body_out = bytes(b ^ 0xFF for b in self.cal_body)
            self._queue(codec.MsgId.CAL_TABLE, body_out)
            return CommandResult(msg_id, self._next_seq())
        if msg_id == int(codec.MsgId.CAL_WRITE_TABLE):
            if self.nack_write:
                return CommandResult(msg_id, self._next_seq(), nack_code=2)
            fields = codec.cal_write_table_decode(body)
            try:
                validate_table_fields(fields)
            except ValueError:
                return CommandResult(msg_id, self._next_seq(), nack_code=2)
            self.cal_body = bytes(body)
            self.writes.append(bytes(body))
            return CommandResult(msg_id, self._next_seq())
        return CommandResult(msg_id, self._next_seq(), nack_code=1)

    def send_unacked(self, msg_id: int, body: bytes = b"") -> int:
        seq = self._next_seq()
        if int(msg_id) == int(codec.MsgId.RAW_MOTOR):
            f = codec.raw_motor_decode(body)
            self.raw_log.append((self.clock.t, f.pwm_l_us, f.pwm_r_us))
            if self.mode == int(codec.Mode.RAW):
                self._raw_last_t = self.clock.t
                if self.clock.t < self.settle_hold_until:
                    self._req = [f.pwm_l_us, f.pwm_r_us]  # remembered, last-wins
                else:
                    self._apply(f.pwm_l_us, f.pwm_r_us)
        return seq

    def poll(self, timeout: float = 0.0) -> list[Frame]:
        if (
            self.link_dead_at is not None
            and self.clock.t + timeout >= self.link_dead_at
        ):
            raise ConnectionError("link lost")
        self._advance(timeout)
        frames, self._queued = self._queued, []
        return frames

    def close(self) -> None:  # pragma: no cover - interface parity
        pass

    # -- scripted behavior ----------------------------------------------------

    def latch_estop(self) -> None:
        """Operator pressed ESTOP: latch flag, cut motors, leave RAW."""
        self.flags |= int(codec.StatusFlag.ESTOP_LATCHED)
        self.mode = int(codec.Mode.IDLE)
        self._energized = False
        self._applied = [0, 0]

    def _apply(self, l_off: int, r_off: int) -> None:
        self._applied = [l_off, r_off]
        self._req = [l_off, r_off]  # remembered request is now live
        if l_off or r_off:
            self._energized = True

    def _noise(self) -> float:
        if not self.jitter:
            return 0.0
        self._lcg = (self._lcg * 1103515245 + 12345) & 0x7FFFFFFF
        return ((self._lcg >> 16) % (2 * int(self.jitter) + 1)) - self.jitter

    def _advance(self, dt: float) -> None:
        # Any positive timeout advances at least one tick (ceil), so the
        # driver can never spin on a sub-tick remainder of its deadline.
        if dt <= 0.0:
            return
        steps = max(1, math.ceil(dt / TICK_S - 1e-9))
        for _ in range(steps):
            self.clock.t += TICK_S
            self._tick()

    def _tick(self) -> None:
        t = self.clock.t
        if self.estop_at is not None and t >= self.estop_at:
            self.latch_estop()
            self.estop_at = None
        if self.force_idle_at is not None and t >= self.force_idle_at:
            self.mode = int(codec.Mode.IDLE)
            self.force_idle_at = None
        # RAW watchdog (protocol §5.2): expiry drops to IDLE at center.
        if self.mode == int(codec.Mode.RAW) and t - self._raw_last_t > self.watchdog_s:
            self.mode = int(codec.Mode.IDLE)
            self._energized = False
            self._applied = [0, 0]
        # Settle hold expiry applies the remembered request (sim S13).
        if (
            self.mode == int(codec.Mode.RAW)
            and self._req != self._applied
            and t >= self.settle_hold_until
        ):
            self._apply(*self._req)
        # Plant: first-order lag toward k*offset, floor, quantize.
        bias = self.bias_cps + (self.spin_bias_cps if self.writes else 0.0)
        for i in (0, 1):
            off = (
                self._applied[i]
                if (self.mode == int(codec.Mode.RAW) and self._energized)
                else 0
            )
            stalled = self.stall is not None and (
                (self.stall[0] == "left") == (i == 0)
                and self.mode == int(codec.Mode.RAW)
                and off == self.stall[1] - 1500
            )
            # Plateau seed: the high point of the pair settles at the low
            # point's steady speed, so the two raw medians tie mid-curve.
            plateaued = self.plateau is not None and (
                (self.plateau[0] == "left") == (i == 0)
                and self.mode == int(codec.Mode.RAW)
                and off == self.plateau[2] - 1500
            )
            if stalled:
                target = 0.0
            elif plateaued:
                target = self.k * (self.plateau[1] - 1500)
            else:
                target = self.k * off
            self._cps[i] += (target - self._cps[i]) * self.alpha
            self._meas_cached[i] = int(self._meas(i) + bias)
        # Telemetry: STATUS 5 Hz, SAMPLE or ENCODERS at the configured rate.
        self._acc_status += TICK_S
        if self._acc_status >= 0.2:
            self._acc_status -= 0.2
            self._queue(
                codec.MsgId.STATUS,
                codec.status_encode(
                    codec.StatusFields(
                        mode=self.mode,
                        flags=self.flags,
                        cmd_age_ms=0,
                        v_cmd=0.0,
                        w_cmd=0.0,
                        v_meas=0.0,
                        w_meas=0.0,
                        uptime_ms=int(t * 1000),
                        packet_number=self._seq & 0xFFFF,
                        resync_count=0,
                    )
                ),
            )
        hz = (
            self.cfg[int(codec.ConfigKeyId.TELEM_SAMPLE_HZ)]
            if self.emit_sample
            else self.cfg[int(codec.ConfigKeyId.TELEM_ENC_HZ)]
        )
        if hz > 0:
            self._acc_stream += hz * TICK_S
            while self._acc_stream >= 1.0:
                self._acc_stream -= 1.0
                self._emit_stream(int(t * 1000))

    def _meas(self, i: int) -> float:
        cps = self._cps[i]
        if abs(cps) < self.floor:
            return 0.0
        return round(cps) + self._noise()

    def _emit_stream(self, t_ms: int) -> None:
        l, r = self._meas_cached
        if self.emit_sample:
            self._queue(
                codec.MsgId.SAMPLE,
                codec.sample_encode(
                    codec.SampleFields(
                        t_ms=t_ms,
                        pwm_l_us=self._applied[0],
                        pwm_r_us=self._applied[1],
                        cps_l=l,
                        cps_r=r,
                        tgt_cps_l=l,
                        tgt_cps_r=r,
                    )
                ),
            )
        else:
            self._queue(
                codec.MsgId.ENCODERS,
                codec.encoders_encode(
                    codec.EncodersFields(enc_l=0, enc_r=0, cps_l=l, cps_r=r, t_ms=t_ms)
                ),
            )

    def _queue(self, msg_id: int, body: bytes) -> None:
        self._queued.append(Frame(msg_id=int(msg_id), seq=self._next_seq(), body=body))

    def _next_seq(self) -> int:
        seq = self._seq
        self._seq = (self._seq + 1) & 0xFF
        return seq
