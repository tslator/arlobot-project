"""tune_fakes.py — virtual-clock PID-mode board for X1 tune tests.

``TuneFakeBoard`` implements the small client protocol the tune capture
driver uses (``command`` / ``poll`` / ``hello_ack``) against a virtual
clock, so a full capture runs in milliseconds of wall time. It mirrors
the sim's PID mode: CMD_VEL targets clamped to lim.*, the pid.c
wheel-setpoint split (v_l = v − w·track/2, v_r = v + w·track/2), the
pid.c PI law in m/s units with ±500 µs clamps, and the same first-order
plant as the sim (9 cps per µs of offset, 60 ms τ, 30-cps floor).
The D term is not modelled (the capture proposes kd = 0). Unlike the
sim, the live PID always tracks the config store — no compiled-defaults
quirk — so factory-default behaviour is reproducible by CFG_SET.
"""

from __future__ import annotations

import math
from types import SimpleNamespace

from arlobot.gen import codec
from arlobot.gen.codec import Frame
from arlobot.link import CommandResult

TICK_S = 0.02  # the sim superloop tick (repo-plan B10)
PWM_CLAMP_US = 500.0  # ARLO_PID_PWM_MAX_US


class VClock:
    """Virtual monotonic clock; advanced only by TuneFakeBoard.poll."""

    def __init__(self) -> None:
        self.t = 0.0

    def now(self) -> float:
        return self.t


class TuneFakeBoard:
    """Scripted PID-mode board: config store + PI law + first-order plant."""

    def __init__(
        self,
        clock: VClock,
        *,
        k_cps_us: float = 9.0,
        tau_s: float = 0.06,
        floor_cps: float = 30.0,
        wheel_radius_m: float = 0.0775,
        cpr: float = 2000.0,
    ) -> None:
        self.clock = clock
        self.k = k_cps_us
        self.alpha = TICK_S / (tau_s + TICK_S)
        self.floor = floor_cps
        self.mps_per_cps = 2.0 * math.pi * wheel_radius_m / cpr

        self.cfg = {c.key: c.default for c in codec.CONFIG_KEYS}
        self.mode = int(codec.Mode.IDLE)
        self.flags = int(codec.StatusFlag.CAL_VALID)
        self.hello_ack = SimpleNamespace(board_id=0x0A1B2C3D, max_sample_hz=100)

        # PID + plant state (two wheels: index 0 = left, 1 = right).
        self._target = (0.0, 0.0)  # applied (v, w) after lim.* clamp
        self._sp = [0.0, 0.0]  # wheel setpoints, m/s
        self._i = [0.0, 0.0]  # integral terms, µs
        self._pwm = [0, 0]  # applied outputs, µs
        self._cps = [0.0, 0.0]  # pre-floor plant state, cps
        self._meas = [0, 0]  # post-floor reported cps

        # Observability + fault hooks for tests.
        self.saves = 0
        self.cfg_sets: list[tuple[int, float]] = []
        # (virtual time, v, w) of every CMD_VEL received in PID mode, so
        # tests can audit the refresh cadence against tmo.cmd_s.
        self.cmd_vels: list[tuple[float, float, float]] = []
        self.estop_at: float | None = None
        self.link_dead_at: float | None = None
        # True models a peer that accepts telem.sample_hz but never
        # streams SAMPLE (the pre-X1 sim binary).
        self.suppress_sample = False

        self._queued: list[Frame] = []
        self._seq = 0
        self._acc_status = 0.0
        self._acc_sample = 0.0

    # -- client protocol -------------------------------------------------------

    def command(self, msg_id: int, body: bytes = b"") -> CommandResult:
        msg_id = int(msg_id)
        if self.link_dead_at is not None and self.clock.t >= self.link_dead_at:
            raise ConnectionError("link lost")
        if msg_id == int(codec.MsgId.SET_MODE):
            self.mode = codec.set_mode_decode(body).mode
            if self.mode != int(codec.Mode.PID):
                self._target = (0.0, 0.0)
                self._sp = [0.0, 0.0]
                self._i = [0.0, 0.0]
                self._pwm = [0, 0]
            return CommandResult(msg_id, self._next_seq())
        if msg_id == int(codec.MsgId.CMD_VEL):
            if self.mode != int(codec.Mode.PID):
                return CommandResult(
                    msg_id, self._next_seq(), nack_code=int(codec.NackCode.WRONG_MODE)
                )
            f = codec.cmd_vel_decode(body)
            self.cmd_vels.append((self.clock.t, f.v_m_s, f.w_rad_s))
            v_max = self.cfg[int(codec.ConfigKeyId.LIM_V_MAX)]
            w_max = self.cfg[int(codec.ConfigKeyId.LIM_W_MAX)]
            self._target = (
                max(-v_max, min(v_max, f.v_m_s)),
                max(-w_max, min(w_max, f.w_rad_s)),
            )
            return CommandResult(msg_id, self._next_seq())
        if msg_id == int(codec.MsgId.CFG_GET):
            key = codec.cfg_get_decode(body).key
            if key == codec.CFG_SNAPSHOT_KEY:
                for spec in codec.CONFIG_KEYS:
                    self._queue_snapshot(spec.key)
                self._queue_snapshot(codec.CFG_SNAPSHOT_KEY)
                return CommandResult(msg_id, self._next_seq())
            if key not in self.cfg:
                return CommandResult(
                    msg_id, self._next_seq(), nack_code=int(codec.NackCode.BAD_PAYLOAD)
                )
            self._queue_snapshot(key)
            return CommandResult(msg_id, self._next_seq())
        if msg_id == int(codec.MsgId.CFG_SET):
            f = codec.cfg_set_decode(body)
            spec = codec.CONFIG_BY_KEY.get(f.key)
            if spec is None or not spec.min_value <= f.value <= spec.max_value:
                # Mirrors the sim: out-of-bounds config writes are BAD_PAYLOAD.
                return CommandResult(
                    msg_id, self._next_seq(), nack_code=int(codec.NackCode.BAD_PAYLOAD)
                )
            self.cfg[f.key] = f.value
            self.cfg_sets.append((f.key, f.value))
            return CommandResult(msg_id, self._next_seq())
        if msg_id == int(codec.MsgId.CFG_SAVE):
            if codec.cfg_save_decode(body).magic != codec.CFG_SAVE_MAGIC:
                return CommandResult(
                    msg_id, self._next_seq(), nack_code=int(codec.NackCode.BAD_PAYLOAD)
                )
            self.saves += 1
            return CommandResult(msg_id, self._next_seq())
        return CommandResult(
            msg_id, self._next_seq(), nack_code=int(codec.NackCode.UNKNOWN_MSG)
        )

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

    # -- scripted behavior -------------------------------------------------------

    def latch_estop(self) -> None:
        """Operator pressed ESTOP: latch flag, cut motors, leave PID."""
        self.flags |= int(codec.StatusFlag.ESTOP_LATCHED)
        self.mode = int(codec.Mode.IDLE)
        self._target = (0.0, 0.0)
        self._sp = [0.0, 0.0]
        self._i = [0.0, 0.0]
        self._pwm = [0, 0]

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

        in_pid = self.mode == int(codec.Mode.PID)
        track = self.cfg[int(codec.ConfigKeyId.KIN_TRACK_WIDTH)]
        v, w = self._target if in_pid else (0.0, 0.0)
        # pid.c wheel-setpoint split (CCW-positive w domain).
        self._sp = [v - w * track / 2.0, v + w * track / 2.0]
        kp = (
            self.cfg[int(codec.ConfigKeyId.PID_KP_L)],
            self.cfg[int(codec.ConfigKeyId.PID_KP_R)],
        )
        ki = (
            self.cfg[int(codec.ConfigKeyId.PID_KI_L)],
            self.cfg[int(codec.ConfigKeyId.PID_KI_R)],
        )
        for i in (0, 1):
            if in_pid:
                err = self._sp[i] - self._meas[i] * self.mps_per_cps
                self._i[i] = max(
                    -PWM_CLAMP_US, min(PWM_CLAMP_US, self._i[i] + ki[i] * err * TICK_S)
                )
                out = kp[i] * err + self._i[i]
                self._pwm[i] = round(max(-PWM_CLAMP_US, min(PWM_CLAMP_US, out)))
            else:
                self._i[i] = 0.0
                self._pwm[i] = 0
            # Plant: first-order lag toward k*offset, floor, quantize.
            self._cps[i] += (self.k * self._pwm[i] - self._cps[i]) * self.alpha
            cps = self._cps[i]
            self._meas[i] = 0 if abs(cps) < self.floor else round(cps)

        # Telemetry: STATUS 5 Hz, SAMPLE at telem.sample_hz (tick-capped).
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
                        v_cmd=v,
                        w_cmd=w,
                        v_meas=(self._meas[0] + self._meas[1]) / 2.0 * self.mps_per_cps,
                        w_meas=0.0,
                        uptime_ms=int(t * 1000),
                        packet_number=self._seq & 0xFFFF,
                        resync_count=0,
                    )
                ),
            )
        hz = self.cfg[int(codec.ConfigKeyId.TELEM_SAMPLE_HZ)]
        if self.suppress_sample:
            hz = 0.0
        if hz > 0:
            self._acc_sample += hz * TICK_S
            if self._acc_sample >= 1.0:
                self._acc_sample = 0.0  # one frame per tick maximum (sim cap)
                self._emit_sample(int(t * 1000))

    def _emit_sample(self, t_ms: int) -> None:
        in_pid = self.mode == int(codec.Mode.PID)
        self._queue(
            codec.MsgId.SAMPLE,
            codec.sample_encode(
                codec.SampleFields(
                    t_ms=t_ms,
                    pwm_l_us=self._pwm[0],
                    pwm_r_us=self._pwm[1],
                    cps_l=self._meas[0],
                    cps_r=self._meas[1],
                    tgt_cps_l=(round(self._sp[0] / self.mps_per_cps) if in_pid else 0),
                    tgt_cps_r=(round(self._sp[1] / self.mps_per_cps) if in_pid else 0),
                )
            ),
        )

    def _queue_snapshot(self, key: int) -> None:
        self._queue(
            codec.MsgId.CFG_SNAPSHOT,
            codec.cfg_snapshot_encode(
                codec.CfgSnapshotFields(key=key, value=self.cfg.get(key, 0.0))
            ),
        )

    def _queue(self, msg_id: int, body: bytes) -> None:
        self._queued.append(Frame(msg_id=int(msg_id), seq=self._next_seq(), body=body))

    def _next_seq(self) -> int:
        seq = self._seq
        self._seq = (self._seq + 1) & 0xFF
        return seq
