"""validate_fakes.py — deterministic virtual-clock PID board for validate tests.

``FakePidBoard`` implements the small client protocol the validation driver
uses (``command`` / ``poll`` / ``hello_ack``) against a virtual clock, so a
full six-profile run completes in milliseconds of wall time. The plant
mirrors the sim firmware in *board* units (r = 0.035 m, L = 0.16 m,
cpr = 1000 — the sim's PID uses compiled constants, not the kin.* config;
known gap DEP-005): CMD_VEL is clamped to lim.v_max/lim.w_max and ramped
at lim.accel/lim.accel_w, split into wheel setpoints by the pid.c
convention (left = v − w·L/2, right = v + w·L/2), and each wheel follows
its cps setpoint with a first-order lag plus a static floor. Telemetry
mirrors the sim superloop: STATUS at telem.status_hz, ODOM at
telem.odom_hz (integrated pose), SAMPLE at telem.sample_hz. Fault hooks
cover every X2 §(e) exit class.
"""

from __future__ import annotations

import math
from types import SimpleNamespace

from arlobot.gen import codec
from arlobot.gen.codec import Frame
from arlobot.link import CommandResult

TICK_S = 0.02

# Board-side geometry (mirrors the sim firmware, see module docstring).
BOARD_R_M = 0.035
BOARD_L_M = 0.16
BOARD_CPR = 1000.0
MPS_PER_CPS = 2.0 * math.pi * BOARD_R_M / BOARD_CPR
CPS_PER_MPS = 1.0 / MPS_PER_CPS


def default_cal_body(n: int = 8, cps_max: int = 3500) -> bytes:
    """A plausible forward-only CAL_TABLE (cps 0..cps_max, both sides)."""
    step = cps_max // (n - 1)
    cps = [i * step for i in range(n)] + [0] * (16 - n)
    pwm = [1500 + 120 * i for i in range(n)] + [0] * (16 - n)
    return codec.cal_table_encode(
        codec.CalTableFields(
            n_left=n,
            n_right=n,
            reserved=(0, 0),
            pwm_l_us=tuple(pwm),
            cps_l=tuple(cps),
            pwm_r_us=tuple(pwm),
            cps_r=tuple(cps),
            table_crc=0,
        )
    )


class FakePidBoard:
    """Scripted PID-mode board: plant + config store + validate dispatcher."""

    def __init__(
        self,
        clock,
        *,
        cal_body: bytes | None = None,
        initial_flags: int = 0,
        start_mode: int | None = None,
        estop_at: float | None = None,
        link_dead_at: float | None = None,
        stall_wheel: str | None = None,
        tau_s: float = 0.05,
        floor_cps: float = 30.0,
        nack_ids: tuple[int, ...] = (),
        speed_gain: float = 1.0,
        suppress_odom: bool = False,
        suppress_sample: bool = False,
        suppress_status: bool = False,
    ) -> None:
        self.clock = clock
        self.hello_ack = SimpleNamespace(board_id=0x5EED_0001, max_sample_hz=200)
        self.mode = int(codec.Mode.IDLE) if start_mode is None else start_mode
        self.flags = initial_flags
        self.cfg = {spec.key: spec.default for spec in codec.CONFIG_KEYS}
        self.cal_body = default_cal_body() if cal_body is None else cal_body
        self.stall_wheel = stall_wheel
        self.alpha = TICK_S / (TICK_S + tau_s)
        self.floor = floor_cps
        self.estop_at = estop_at
        self.link_dead_at = link_dead_at
        self.nack_ids = {int(m) for m in nack_ids}
        # Plant authority shortfall: the wheels reach only this fraction of
        # the commanded cps, so measured speed sits below the command by a
        # constant offset (models a weak motor / high rolling resistance).
        self.speed_gain = speed_gain
        # True models a peer that accepts the telem rate write but never
        # streams that frame kind (tune_fakes.suppress_sample model): the
        # config store still records the CFG_SET, only the stream is absent.
        self.suppress_odom = suppress_odom
        self.suppress_sample = suppress_sample
        # Same model for STATUS: the quiet-check tests need a board whose
        # STATUS stream stops while ODOM/SAMPLE keep flowing (mutable, so a
        # test can open and close the gap mid-run).
        self.suppress_status = suppress_status

        # Plant state (board units).
        self._v_cmd = 0.0
        self._w_cmd = 0.0
        self._v_ramp = 0.0
        self._w_ramp = 0.0
        self._tgt_cps = [0.0, 0.0]  # PID setpoints the board reports
        self._cps = [0.0, 0.0]  # measured wheel cps
        self._pose = [0.0, 0.0, 0.0]  # x, y, theta
        self._enc = [0, 0]
        self._last_cmd_t = 0.0

        self._queued: list[Frame] = []
        self._acc_status = 0.0
        self._acc_odom = 0.0
        self._acc_sample = 0.0
        self._seq = 0

    # -- client protocol -----------------------------------------------------

    def command(self, msg_id: int, body: bytes = b"") -> CommandResult:
        msg_id = int(msg_id)
        if self.link_dead_at is not None and self.clock.t >= self.link_dead_at:
            raise ConnectionError("link lost")
        if msg_id in self.nack_ids:
            return CommandResult(msg_id, self._next_seq(), nack_code=2)
        if msg_id == int(codec.MsgId.SET_MODE):
            self.mode = codec.set_mode_decode(body).mode
            if self.mode != int(codec.Mode.PID):
                self._v_cmd = self._w_cmd = 0.0
            return CommandResult(msg_id, self._next_seq())
        if msg_id == int(codec.MsgId.CMD_VEL):
            if self.mode == int(codec.Mode.IDLE):
                # §5.2: Control-class commands are NACKed(WRONG_MODE) in IDLE.
                return CommandResult(msg_id, self._next_seq(), nack_code=3)
            f = codec.cmd_vel_decode(body)
            v_max = self.cfg[int(codec.ConfigKeyId.LIM_V_MAX)]
            w_max = self.cfg[int(codec.ConfigKeyId.LIM_W_MAX)]
            self._v_cmd = max(-v_max, min(v_max, f.v_m_s))
            self._w_cmd = max(-w_max, min(w_max, f.w_rad_s))
            self._last_cmd_t = self.clock.t
            return CommandResult(msg_id, self._next_seq())
        if msg_id == int(codec.MsgId.CFG_GET):
            key = codec.cfg_get_decode(body).key
            if key == codec.CFG_SNAPSHOT_KEY:
                # Snapshot frames arrive ahead of the ACK terminator.
                for spec in codec.CONFIG_KEYS:
                    self._queue(
                        codec.MsgId.CFG_SNAPSHOT,
                        codec.cfg_snapshot_encode(
                            codec.CfgSnapshotFields(
                                key=spec.key, value=self.cfg[spec.key]
                            )
                        ),
                    )
                self._queue(
                    codec.MsgId.CFG_SNAPSHOT,
                    codec.cfg_snapshot_encode(
                        codec.CfgSnapshotFields(
                            key=codec.CFG_SNAPSHOT_KEY, value=float(self.mode)
                        )
                    ),
                )
                return CommandResult(msg_id, self._next_seq())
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
            self._queue(codec.MsgId.CAL_TABLE, self.cal_body)
            return CommandResult(msg_id, self._next_seq())
        if msg_id == int(codec.MsgId.ODOM_CLEAR):
            if self.mode == int(codec.Mode.IDLE):
                # §5.2: control-class, WRONG_MODE in IDLE (real modectl).
                return CommandResult(msg_id, self._next_seq(), nack_code=3)
            self._pose = [0.0, 0.0, 0.0]
            self._enc = [0, 0]
            return CommandResult(msg_id, self._next_seq())
        return CommandResult(msg_id, self._next_seq(), nack_code=1)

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
        self.flags |= int(codec.StatusFlag.ESTOP_LATCHED)
        self.mode = int(codec.Mode.IDLE)
        self._v_cmd = self._w_cmd = 0.0

    def _queue(self, msg_id: int, body: bytes) -> None:
        self._queued.append(Frame(msg_id=int(msg_id), seq=self._next_seq(), body=body))

    def _next_seq(self) -> int:
        seq = self._seq
        self._seq = (self._seq + 1) & 0xFF
        return seq

    def _advance(self, dt: float) -> None:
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

        pid = self.mode == int(codec.Mode.PID)
        # CMD_VEL watchdog (protocol §5.2): ramp-to-zero on host silence.
        tmo = self.cfg[int(codec.ConfigKeyId.TMO_CMD_S)]
        if not pid or (pid and t - self._last_cmd_t > tmo):
            self._v_cmd = self._w_cmd = 0.0
        # Accel limiter toward the command, then §3 split into wheel cps.
        dt = TICK_S
        self._v_ramp = _ramp(
            self._v_ramp, self._v_cmd, self.cfg[int(codec.ConfigKeyId.LIM_ACCEL)] * dt
        )
        self._w_ramp = _ramp(
            self._w_ramp, self._w_cmd, self.cfg[int(codec.ConfigKeyId.LIM_ACCEL_W)] * dt
        )
        left_mps = self._v_ramp - self._w_ramp * BOARD_L_M / 2.0
        right_mps = self._v_ramp + self._w_ramp * BOARD_L_M / 2.0
        self._tgt_cps = [left_mps * CPS_PER_MPS, right_mps * CPS_PER_MPS]

        # Plant: first-order lag toward the setpoint (scaled by authority
        # shortfall), static floor.
        for i in (0, 1):
            tgt = self._tgt_cps[i]
            if self.stall_wheel == ("left" if i == 0 else "right") and tgt > self.floor:
                tgt = 0.0  # wheel cannot break away: stuck at the floor
            self._cps[i] += (tgt * self.speed_gain - self._cps[i]) * self.alpha
            if abs(self._cps[i]) < self.floor:
                # Static friction band: inside the floor the wheel either
                # sticks (commanded → reports the floor) or stops.
                self._cps[i] = math.copysign(self.floor, tgt) if tgt else 0.0
            if abs(self._cps[i]) < 1.0:
                self._cps[i] = 0.0

        # Pose integration from the measured wheels (board odometry).
        l_mps = self._cps[0] * MPS_PER_CPS
        r_mps = self._cps[1] * MPS_PER_CPS
        v_meas = (l_mps + r_mps) / 2.0
        w_meas = (r_mps - l_mps) / BOARD_L_M
        x, y, th = self._pose
        self._pose = [
            x + v_meas * math.cos(th) * dt,
            y + v_meas * math.sin(th) * dt,
            th + w_meas * dt,
        ]
        self._enc = [int(self._enc[i] + self._cps[i] * dt) for i in (0, 1)]

        # Telemetry streams (sim superloop mirror).
        st_hz = self.cfg[int(codec.ConfigKeyId.TELEM_STATUS_HZ)]
        if self.suppress_status:
            st_hz = 0.0
        self._acc_status += TICK_S
        if st_hz > 0 and self._acc_status >= 1.0 / st_hz:
            self._acc_status = 0.0
            self._queue(
                codec.MsgId.STATUS,
                codec.status_encode(
                    codec.StatusFields(
                        mode=self.mode,
                        flags=self.flags,
                        cmd_age_ms=int((t - self._last_cmd_t) * 1000),
                        v_cmd=self._v_cmd,
                        w_cmd=self._w_cmd,
                        v_meas=v_meas,
                        w_meas=w_meas,
                        uptime_ms=int(t * 1000),
                        packet_number=self._seq & 0xFFFF,
                        resync_count=0,
                    )
                ),
            )
        od_hz = self.cfg[int(codec.ConfigKeyId.TELEM_ODOM_HZ)]
        if self.suppress_odom:
            od_hz = 0.0
        self._acc_odom += TICK_S
        if od_hz > 0 and self._acc_odom >= 1.0 / od_hz:
            self._acc_odom = 0.0
            self._queue(
                codec.MsgId.ODOM,
                codec.odom_encode(
                    codec.OdomFields(
                        x=self._pose[0],
                        y=self._pose[1],
                        theta=self._pose[2],
                        v=v_meas,
                        w=w_meas,
                        enc_l=self._enc[0],
                        enc_r=self._enc[1],
                        t_ms=int(t * 1000),
                    )
                ),
            )
        hz = self.cfg[int(codec.ConfigKeyId.TELEM_SAMPLE_HZ)]
        if self.suppress_sample:
            hz = 0.0
        if hz > 0:
            self._acc_sample += hz * TICK_S
            while self._acc_sample >= 1.0:
                self._acc_sample -= 1.0
                self._queue(
                    codec.MsgId.SAMPLE,
                    codec.sample_encode(
                        codec.SampleFields(
                            t_ms=int(t * 1000),
                            pwm_l_us=1500 + int(self._tgt_cps[0] // 3),
                            pwm_r_us=1500 + int(self._tgt_cps[1] // 3),
                            cps_l=int(self._cps[0]),
                            cps_r=int(self._cps[1]),
                            tgt_cps_l=int(self._tgt_cps[0]),
                            tgt_cps_r=int(self._tgt_cps[1]),
                        )
                    ),
                ),


def _ramp(cur: float, target: float, max_step: float) -> float:
    if target > cur + max_step:
        return cur + max_step
    if target < cur - max_step:
        return cur - max_step
    return target
