"""test_tune_capture_fake.py — X1 capture/apply/rollback against a scripted board.

The board-side evidence for bead arlobot-5b5.1.2 that does not need a
compiled sim: a full ``run_capture`` (precheck → snapshot → PID step →
fit → proposal), the two-gated apply with the out-of-bounds refusal,
snapshot rollback, the exit-class preconditions, and the acceptance
comparison "captured-and-applied gains track better than factory
defaults" — all against ``tune_fakes.TuneFakeBoard`` on a virtual
clock, so the whole file runs in well under a second. The sim-plant
truth here is K = 9 cps/µs × 2πr/cpr ≈ 0.00219 (m/s)/µs, τ = 60 ms.
"""

from __future__ import annotations

import itertools
import math

import pytest
from arlobot.cal.artifacts import ArtifactWriter
from arlobot.gen import codec
from arlobot.link import CommandResult
from arlobot.tune import artifacts
from arlobot.tune import run as tune_run
from arlobot.tune.apply import apply_proposal, rollback_from_snapshot
from arlobot.tune.fit import iae
from arlobot.tune.run import CaptureConfig, run_capture
from tune_fakes import TICK_S, TuneFakeBoard, VClock

MPS_PER_CPS = 2.0 * math.pi * 0.0775 / 2000.0
TRUE_K_MPS_PER_US = 9.0 * MPS_PER_CPS
TRUE_TAU_S = 0.06
PID_KEYS = (
    codec.ConfigKeyId.PID_KP_L,
    codec.ConfigKeyId.PID_KI_L,
    codec.ConfigKeyId.PID_KP_R,
    codec.ConfigKeyId.PID_KI_R,
)


def set_gains(board: TuneFakeBoard, kp: float, ki: float) -> None:
    """CFG_SET both wheels' kp/ki over the fake's command path."""
    for key in PID_KEYS:
        value = kp if "KP" in key.name else ki
        result = board.command(
            int(codec.MsgId.CFG_SET),
            codec.cfg_set_encode(codec.CfgSetFields(key=int(key), value=value)),
        )
        assert result.ok


def capture(board: TuneFakeBoard, clock: VClock, out, **kw):
    cfg = CaptureConfig(out_dir=out, assume_yes=True, **kw)
    return run_capture(board, cfg, clock=clock.now, print_fn=lambda s: None)


def set_cfg(board: TuneFakeBoard, key: codec.ConfigKeyId, value: float) -> None:
    result = board.command(
        int(codec.MsgId.CFG_SET),
        codec.cfg_set_encode(codec.CfgSetFields(key=int(key), value=value)),
    )
    assert result.ok


def iae_left_from_record(run_dir) -> float:
    """IAE (left wheel, target vs measured) straight from capture.jsonl."""
    samples = [
        s for s in artifacts.load_capture_samples(run_dir) if s["kind"] == "sample"
    ]
    t = [s["t_ms"] / 1000.0 for s in samples]
    tgt = [s["tl"] * MPS_PER_CPS for s in samples]
    meas = [s["cl"] * MPS_PER_CPS for s in samples]
    return iae(t, tgt, meas)


class TestCapture:
    def test_recovers_plant_and_flags_out_of_bounds(self, tmp_path):
        clock = VClock()
        board = TuneFakeBoard(clock)
        set_gains(board, 100.0, 100.0)
        res = capture(board, clock, tmp_path / "run")
        assert res.exit_code == 0, res.message
        prop = artifacts.read_json(res.run_dir / artifacts.PROPOSAL_NAME)
        assert prop["schema"] == artifacts.PROPOSAL_SCHEMA
        assert prop["board_id"] == 0x0A1B2C3D
        for wheel in ("left", "right"):
            data = prop["wheels"][wheel]
            fit = data["fit"]
            assert fit["K_mps_per_us"] == pytest.approx(TRUE_K_MPS_PER_US, rel=0.20)
            assert fit["tau_s"] == pytest.approx(TRUE_TAU_S, rel=0.35)
            assert fit["n_samples"] > 100
            # ZN on this plant lands far above the frozen [0,100] bounds —
            # the documented sim bounds tension (bead notes).
            assert not data["proposal"]["in_bounds"]
            assert data["proposal"]["kd"] == 0.0
            # current_gains = the pre-capture snapshot (100/100 set above,
            # kd untouched at ROM defaults).
            assert data["current_gains"] == {
                "kp": pytest.approx(100.0),
                "ki": pytest.approx(100.0),
                "kd": pytest.approx(0.525 if wheel == "left" else 0.53),
            }
        # capture.jsonl holds the header (full config snapshot) + samples.
        header = artifacts.load_capture_header(res.run_dir)
        assert header["config_snapshot"]["pid.kp_l"] == 100.0
        assert header["config_snapshot"]["lim.v_max"] == 1.0
        samples = artifacts.load_capture_samples(res.run_dir)
        assert sum(1 for s in samples if s["kind"] == "sample") > 150
        # telem.sample_hz was owned and restored (cal ownership rule).
        assert board.cfg[int(codec.ConfigKeyId.TELEM_SAMPLE_HZ)] == 0.0
        assert board.mode == int(codec.Mode.IDLE)

    def test_improvement_vs_factory_defaults(self, tmp_path):
        """Acceptance: captured-and-applied (in-range) gains beat factory."""
        clock = VClock()
        board = TuneFakeBoard(clock)
        base = capture(board, clock, tmp_path / "factory", record_s=6.0)
        # Factory gains barely move the plant past the cps floor; the fit
        # may or may not converge, but the record is always complete.
        assert base.exit_code in (0, 5)
        iae_factory = iae_left_from_record(base.run_dir)
        assert iae_factory > 0.9 * 0.2 * 6.0  # ≈ no tracking at all

        set_gains(board, 100.0, 100.0)
        good = capture(board, clock, tmp_path / "good", record_s=6.0)
        assert good.exit_code == 0
        iae_good = artifacts.read_json(good.run_dir / artifacts.PROPOSAL_NAME)[
            "wheels"
        ]["left"]["iae_mps_s"]
        assert iae_good < 0.75 * iae_factory


class _NackNthCfgSetClient:
    """Wraps a board; NACKs the Nth CFG_SET it sees, so a mid-sequence
    apply failure can be observed while earlier writes stay live."""

    def __init__(self, board: TuneFakeBoard, n: int) -> None:
        self.board = board
        self.n = n
        self.cfg_set_count = 0

    @property
    def hello_ack(self):
        return self.board.hello_ack

    def command(self, msg_id: int, body: bytes = b"") -> CommandResult:
        msg_id = int(msg_id)
        if msg_id == int(codec.MsgId.CFG_SET):
            self.cfg_set_count += 1
            if self.cfg_set_count == self.n:
                return CommandResult(
                    msg_id, 0, nack_code=int(codec.NackCode.BAD_PAYLOAD)
                )
        return self.board.command(msg_id, body)

    def poll(self, timeout: float = 0.0):
        return self.board.poll(timeout)

    def close(self) -> None:
        self.board.close()


class TestApplyGates:
    LEFT_KEYS = (
        codec.ConfigKeyId.PID_KP_L,
        codec.ConfigKeyId.PID_KI_L,
        codec.ConfigKeyId.PID_KD_L,
    )
    RIGHT_KEYS = (
        codec.ConfigKeyId.PID_KP_R,
        codec.ConfigKeyId.PID_KI_R,
        codec.ConfigKeyId.PID_KD_R,
    )

    def _captured(self, tmp_path):
        clock = VClock()
        board = TuneFakeBoard(clock)
        set_gains(board, 100.0, 100.0)
        res = capture(board, clock, tmp_path / "run")
        assert res.exit_code == 0
        return board, res.run_dir

    def _rewrite_proposal(self, run, wheels, values):
        """Rewrite proposal.json keeping only ``wheels``, each carrying the
        operator-clamped in-bounds (kp, ki, kd) from ``values``."""
        prop = artifacts.read_json(run / artifacts.PROPOSAL_NAME)
        prop["wheels"] = {w: prop["wheels"][w] for w in wheels}
        for wheel, (kp, ki, kd) in values.items():
            prop["wheels"][wheel]["proposal"].update(
                kp=kp, ki=ki, kd=kd, in_bounds=True
            )
        artifacts.write_json(run / artifacts.PROPOSAL_NAME, prop)

    def test_needs_confirm(self, tmp_path):
        board, run = self._captured(tmp_path)
        res = apply_proposal(board, run, save=False, confirm=False)
        assert res.exit_code == 5
        assert board.saves == 0

    def test_out_of_bounds_refused_before_link(self, tmp_path):
        board, run = self._captured(tmp_path)
        before = dict(board.cfg)
        res = apply_proposal(board, run, save=True, confirm=True)
        assert res.exit_code == 4  # ZN proposal exceeds [0,100]
        assert board.cfg == before  # nothing touched
        assert not (run / artifacts.APPLY_NAME).exists()

    def test_in_range_apply_then_rollback(self, tmp_path):
        board, run = self._captured(tmp_path)  # snapshot gains = 100/100
        # Operator-clamped proposal: same file, gains pulled into bounds
        # (80/80 differs from both the snapshot and the later live value).
        prop = artifacts.read_json(run / artifacts.PROPOSAL_NAME)
        for data in prop["wheels"].values():
            data["proposal"].update(kp=80.0, ki=80.0, kd=0.0, in_bounds=True)
        artifacts.write_json(run / artifacts.PROPOSAL_NAME, prop)

        res = apply_proposal(board, run, save=True, confirm=True)
        assert res.exit_code == 0, res.message
        for key in PID_KEYS:
            assert board.cfg[int(key)] == 80.0
        assert board.saves == 1
        audit = artifacts.read_json(run / artifacts.APPLY_NAME)
        assert audit["mode"] == "proposal" and audit["saved"] is True

        # Someone moves the gains again; rollback must restore the
        # capture's pre-capture snapshot (100/100), not the applied 80.
        set_gains(board, 50.0, 50.0)
        res = rollback_from_snapshot(board, run, confirm=True)
        assert res.exit_code == 0, res.message
        for key in PID_KEYS:
            assert board.cfg[int(key)] == 100.0
        assert board.cfg[int(codec.ConfigKeyId.PID_KD_L)] == pytest.approx(0.525)
        assert board.cfg[int(codec.ConfigKeyId.PID_KD_R)] == pytest.approx(0.53)
        audit = artifacts.read_json(run / artifacts.APPLY_NAME)
        assert audit["mode"] == "rollback" and audit["saved"] is False

    def test_left_only_proposal_writes_only_left_wheel(self, tmp_path):
        # arlobot-47w9.8: a single-wheel proposal applies exactly that
        # wheel — three CFG_SETs, right wheel untouched, audit lists 3.
        board, run = self._captured(tmp_path)
        self._rewrite_proposal(run, ["left"], {"left": (80.0, 70.0, 60.0)})
        before = dict(board.cfg)
        board.cfg_sets.clear()
        res = apply_proposal(board, run, save=False, confirm=True)
        assert res.exit_code == 0, res.message
        assert board.cfg_sets == [
            (int(codec.ConfigKeyId.PID_KP_L), 80.0),
            (int(codec.ConfigKeyId.PID_KI_L), 70.0),
            (int(codec.ConfigKeyId.PID_KD_L), 60.0),
        ]
        for key in self.RIGHT_KEYS:
            assert board.cfg[int(key)] == before[int(key)]
        audit = artifacts.read_json(run / artifacts.APPLY_NAME)
        assert audit["applied"] == {
            "pid.kp_l": 80.0,
            "pid.ki_l": 70.0,
            "pid.kd_l": 60.0,
        }

    def test_right_only_proposal_writes_only_right_wheel(self, tmp_path):
        board, run = self._captured(tmp_path)
        self._rewrite_proposal(run, ["right"], {"right": (55.0, 45.0, 35.0)})
        before = dict(board.cfg)
        board.cfg_sets.clear()
        res = apply_proposal(board, run, save=False, confirm=True)
        assert res.exit_code == 0, res.message
        assert board.cfg_sets == [
            (int(codec.ConfigKeyId.PID_KP_R), 55.0),
            (int(codec.ConfigKeyId.PID_KI_R), 45.0),
            (int(codec.ConfigKeyId.PID_KD_R), 35.0),
        ]
        for key in self.LEFT_KEYS:
            assert board.cfg[int(key)] == before[int(key)]
        audit = artifacts.read_json(run / artifacts.APPLY_NAME)
        assert audit["applied"] == {
            "pid.kp_r": 55.0,
            "pid.ki_r": 45.0,
            "pid.kd_r": 35.0,
        }

    @pytest.mark.parametrize(
        "defect",
        [
            lambda p: p["left"]["proposal"].pop("kd"),
            lambda p: p["left"]["proposal"].update(kp="abc"),
        ],
        ids=["missing-kd", "non-numeric-kp"],
    )
    def test_malformed_proposal_refused_without_link_traffic(self, tmp_path, defect):
        board, run = self._captured(tmp_path)
        self._rewrite_proposal(
            run,
            ["left", "right"],
            {"left": (80.0, 70.0, 60.0), "right": (50.0, 40.0, 30.0)},
        )
        prop = artifacts.read_json(run / artifacts.PROPOSAL_NAME)
        defect(prop["wheels"])
        artifacts.write_json(run / artifacts.PROPOSAL_NAME, prop)
        board.cfg_sets.clear()
        res = apply_proposal(board, run, save=True, confirm=True)
        assert res.exit_code == 4
        assert "malformed proposal" in res.message
        assert board.cfg_sets == []  # refused before any CFG_SET
        assert not (run / artifacts.APPLY_NAME).exists()

    def test_partial_write_failure_reports_live_gains(self, tmp_path):
        # The 5th CFG_SET (pid.ki_r) NACKs: the four earlier gains are
        # live and the refusal must name them (no silent partial apply).
        board, run = self._captured(tmp_path)
        self._rewrite_proposal(
            run,
            ["left", "right"],
            {"left": (80.0, 70.0, 60.0), "right": (50.0, 40.0, 30.0)},
        )
        board.cfg_sets.clear()
        client = _NackNthCfgSetClient(board, 5)
        res = apply_proposal(client, run, save=True, confirm=True)
        assert res.exit_code == 4
        assert "partial apply" in res.message
        for named in (
            "pid.kp_l=80.0",
            "pid.ki_l=70.0",
            "pid.kd_l=60.0",
            "pid.kp_r=50.0",
        ):
            assert named in res.message
        assert "pid.ki_r" not in res.message
        # the four earlier writes really landed; the NACKed one did not
        assert board.cfg[int(codec.ConfigKeyId.PID_KP_L)] == 80.0
        assert board.cfg[int(codec.ConfigKeyId.PID_KD_L)] == 60.0
        assert board.cfg[int(codec.ConfigKeyId.PID_KP_R)] == 50.0
        assert board.cfg[int(codec.ConfigKeyId.PID_KI_R)] == 100.0
        assert not (run / artifacts.APPLY_NAME).exists()
        assert board.saves == 0

    @pytest.mark.parametrize(
        "failure", ["get_nack", "missing_snapshot", "mismatch", "save_nack"]
    )
    def test_apply_readback_and_save_failures(self, tmp_path, failure):
        board, run = self._captured(tmp_path)
        self._rewrite_proposal(run, ["left"], {"left": (80.0, 70.0, 60.0)})

        class FailingClient:
            def command(self, msg_id, body=b""):
                if (failure == "get_nack" and msg_id == int(codec.MsgId.CFG_GET)) or (
                    failure == "save_nack" and msg_id == int(codec.MsgId.CFG_SAVE)
                ):
                    return CommandResult(
                        msg_id, 0, nack_code=int(codec.NackCode.BAD_PAYLOAD)
                    )
                return board.command(msg_id, body)

            def poll(self, timeout=0.0):
                frames = board.poll(timeout)
                if failure == "missing_snapshot":
                    return []
                if failure == "mismatch":
                    return [
                        (
                            codec.Frame(
                                frame.msg_id,
                                frame.seq,
                                codec.cfg_snapshot_encode(
                                    codec.CfgSnapshotFields(
                                        key=codec.cfg_snapshot_decode(frame.body).key,
                                        value=0.0,
                                    )
                                ),
                            )
                            if frame.msg_id == int(codec.MsgId.CFG_SNAPSHOT)
                            else frame
                        )
                        for frame in frames
                    ]
                return frames

        res = apply_proposal(FailingClient(), run, save=True, confirm=True)

        assert res.exit_code == 4
        assert not (run / artifacts.APPLY_NAME).exists()
        assert board.saves == 0
        assert board.cfg[int(codec.ConfigKeyId.PID_KP_L)] == pytest.approx(80.0)
        if failure != "save_nack":
            assert "partial apply" in res.message
            assert "pid.kp_l=80.0" in res.message
        if failure == "get_nack":
            assert "CFG_GET" in res.message and "NACKed" in res.message
        elif failure == "missing_snapshot":
            assert "no snapshot" in res.message
        elif failure == "mismatch":
            assert "readback mismatch" in res.message
        else:
            assert "CFG_SAVE NACKed" in res.message

    def test_out_of_bounds_single_wheel_refused_before_link(self, tmp_path):
        board, run = self._captured(tmp_path)
        self._rewrite_proposal(run, ["left"], {"left": (500.0, 70.0, 60.0)})
        board.cfg_sets.clear()
        res = apply_proposal(board, run, save=True, confirm=True)
        assert res.exit_code == 4
        assert "out-of-bounds" in res.message
        assert board.cfg_sets == []
        assert not (run / artifacts.APPLY_NAME).exists()

    def test_rollback_needs_confirm(self, tmp_path):
        board, run = self._captured(tmp_path)
        assert rollback_from_snapshot(board, run, confirm=False).exit_code == 5


class TestExitClasses:
    def test_step_above_v_max_refused(self, tmp_path):
        clock = VClock()
        board = TuneFakeBoard(clock)
        res = capture(board, clock, tmp_path / "r", step_mps=5.0)
        assert res.exit_code == 5
        assert "lim.v_max" in res.message

    def test_isolated_wheel_step_above_w_max_refused(self, tmp_path):
        clock = VClock()
        board = TuneFakeBoard(clock)
        set_gains(board, 100.0, 100.0)
        # A left-only step of s is (s/2, −s/track): with lim.w_max lowered
        # to 2.0 rad/s, the default 0.2 m/s step needs 0.504 — fine — but
        # a 1.0 m/s step needs 2.52 → refused (step ≤ v_max passes first).
        set_cfg(board, codec.ConfigKeyId.LIM_W_MAX, 2.0)
        res = capture(board, clock, tmp_path / "ok", step_mps=0.2, wheel="left")
        assert res.exit_code == 0, res.message
        res = capture(board, clock, tmp_path / "r", step_mps=1.0, wheel="left")
        assert res.exit_code == 5
        assert "lim.w_max" in res.message

    def test_non_idle_mode_refused(self, tmp_path):
        clock = VClock()
        board = TuneFakeBoard(clock)
        board.mode = int(codec.Mode.PID)
        res = capture(board, clock, tmp_path / "r")
        assert res.exit_code == 5

    def test_latched_estop_refused(self, tmp_path):
        clock = VClock()
        board = TuneFakeBoard(clock)
        board.latch_estop()
        res = capture(board, clock, tmp_path / "r")
        assert res.exit_code == 5

    def test_midrun_estop_aborts_and_cleans_up(self, tmp_path):
        clock = VClock()
        board = TuneFakeBoard(clock)
        set_gains(board, 100.0, 100.0)
        board.estop_at = 2.0  # virtual: during the record window
        res = capture(board, clock, tmp_path / "r")
        assert res.exit_code == 3
        assert board.mode == int(codec.Mode.IDLE)
        # config ownership restore still ran on the abort path
        assert board.cfg[int(codec.ConfigKeyId.TELEM_SAMPLE_HZ)] == 0.0

    def test_no_sample_stream_is_precondition(self, tmp_path):
        clock = VClock()
        board = TuneFakeBoard(clock)
        board.suppress_sample = True  # e.g. a pre-X1 sim binary
        res = capture(board, clock, tmp_path / "r")
        assert res.exit_code == 5
        assert "SAMPLE" in res.message
        # arlobot-47w9.11: the refusal lands right after telem.sample_hz was
        # owned; the finally-guarded cleanup must still restore it.
        assert board.cfg[int(codec.ConfigKeyId.TELEM_SAMPLE_HZ)] == 0.0


class TestReportCli:
    def test_offline_report(self, tmp_path, capsys):
        from arlobot.cli.main import main

        clock = VClock()
        board = TuneFakeBoard(clock)
        set_gains(board, 100.0, 100.0)
        res = capture(board, clock, tmp_path / "run")
        assert res.exit_code == 0
        capsys.readouterr()
        rc = main(["tune", "report", str(res.run_dir)])
        out = capsys.readouterr().out
        assert rc == 0
        assert "proposed: kp=" in out
        assert "OUT OF BOUNDS" in out
        assert "not applied yet" in out

    def test_report_missing_dir(self, tmp_path, capsys):
        from arlobot.cli.main import main

        assert main(["tune", "report", str(tmp_path / "nope")]) == 5


# -- motion cleanup on unexpected failure (arlobot-47w9.2) ---------------------


class _MotionState:
    """Shared flags between the faulting client and the faulting writer."""

    def __init__(self) -> None:
        self.motion_started = False
        self.zero_vel_sent = False


class _FaultInjectingClient:
    """Wraps a TuneFakeBoard to observe/inject faults during a moving capture.

    Records when a nonzero CMD_VEL (motion) is commanded, and can raise a
    ``KeyboardInterrupt`` the instant motion starts (an operator interrupt
    landing mid-motion). ``fail_cleanup`` makes the zero/IDLE commands the
    driver sends during cleanup fail, so a cleanup failure can be observed.
    """

    def __init__(
        self,
        board: TuneFakeBoard,
        state: _MotionState,
        *,
        interrupt_on_motion: bool = False,
        fail_cleanup: bool = False,
    ) -> None:
        self.board = board
        self.state = state
        self.interrupt_on_motion = interrupt_on_motion
        self.fail_cleanup = fail_cleanup

    @property
    def hello_ack(self):
        return self.board.hello_ack

    def command(self, msg_id: int, body: bytes = b"") -> CommandResult:
        msg_id = int(msg_id)
        if msg_id == int(codec.MsgId.CMD_VEL):
            f = codec.cmd_vel_decode(body)
            if f.v_m_s or f.w_rad_s:
                self.state.motion_started = True
                if self.interrupt_on_motion:
                    raise KeyboardInterrupt()
            elif self.state.motion_started:
                # A zero command after motion == the cleanup zeroing.
                if self.fail_cleanup:
                    return CommandResult(
                        msg_id, 0, nack_code=int(codec.NackCode.BAD_PAYLOAD)
                    )
                self.state.zero_vel_sent = True
        elif (
            msg_id == int(codec.MsgId.SET_MODE)
            and codec.set_mode_decode(body).mode == int(codec.Mode.IDLE)
            and self.fail_cleanup
        ):
            return CommandResult(msg_id, 0, nack_code=int(codec.NackCode.BAD_PAYLOAD))
        return self.board.command(msg_id, body)

    def poll(self, timeout: float = 0.0):
        return self.board.poll(timeout)

    def close(self) -> None:
        self.board.close()


def _fail_writer_on_motion(monkeypatch, state: _MotionState, exc_cls: type) -> None:
    """Make the capture artifact writer raise ``exc_cls`` on the first record
    after motion starts — a one-shot artifact write/flush error mid-capture.
    This is a genuine unexpected error: it surfaces from ``_ingest`` (not the
    command path), so the driver does not wrap it into a typed board fault."""
    fired = {"done": False}

    class _FaultyWriter(ArtifactWriter):
        def record(self, kind, **fields):
            if state.motion_started and not fired["done"]:
                fired["done"] = True
                raise exc_cls("artifact flush failed")
            return super().record(kind, **fields)

    monkeypatch.setattr(tune_run.artifacts, "ArtifactWriter", _FaultyWriter)


def capture_client(client, clock, out, *, print_fn=None, **kw):
    cfg = CaptureConfig(out_dir=out, assume_yes=True, **kw)
    return run_capture(
        client, cfg, clock=clock.now, print_fn=print_fn or (lambda s: None)
    )


class TestMotionCleanupOnUnexpectedFailure:
    """Unexpected failures / interruption during a moving capture must still
    zero the wheels and drop to IDLE (finally-guarded cleanup), report a
    cleanup failure, and never conceal the original error."""

    def test_unexpected_error_during_motion_cleans_up(self, tmp_path, monkeypatch):
        clock = VClock()
        board = TuneFakeBoard(clock)
        set_gains(board, 100.0, 100.0)
        state = _MotionState()
        client = _FaultInjectingClient(board, state)
        _fail_writer_on_motion(monkeypatch, state, RuntimeError)
        with pytest.raises(RuntimeError):
            capture_client(client, clock, tmp_path / "r")
        # cleanup ran despite the crash: zero velocity sent, IDLE reached
        assert state.zero_vel_sent
        assert board.mode == int(codec.Mode.IDLE)
        # config ownership restore still ran on the unexpected path
        assert board.cfg[int(codec.ConfigKeyId.TELEM_SAMPLE_HZ)] == 0.0

    def test_keyboard_interrupt_during_motion_cleans_up(self, tmp_path):
        clock = VClock()
        board = TuneFakeBoard(clock)
        set_gains(board, 100.0, 100.0)
        state = _MotionState()
        client = _FaultInjectingClient(board, state, interrupt_on_motion=True)
        with pytest.raises(KeyboardInterrupt):
            capture_client(client, clock, tmp_path / "r")
        assert state.zero_vel_sent
        assert board.mode == int(codec.Mode.IDLE)

    def test_cleanup_failure_reported_without_concealing(self, tmp_path, monkeypatch):
        clock = VClock()
        board = TuneFakeBoard(clock)
        set_gains(board, 100.0, 100.0)
        state = _MotionState()
        client = _FaultInjectingClient(board, state, fail_cleanup=True)
        _fail_writer_on_motion(monkeypatch, state, RuntimeError)
        logged: list[str] = []
        # the original error still propagates (not concealed by cleanup)
        with pytest.raises(RuntimeError):
            capture_client(client, clock, tmp_path / "r", print_fn=logged.append)
        # the failed IDLE cleanup is explicitly reported
        assert any("IDLE" in line or "cleanup" in line for line in logged)


# -- unacknowledged safety stop downgrades success (arlobot-47w9.5) -------------


class _StopFaultClient:
    """Wraps a board and fails the final safety stop exactly once.

    ``fault`` selects the injection: ``zero-nack`` NACKs the cleanup zero
    CMD_VEL, ``idle-nack`` NACKs SET_MODE(IDLE), ``idle-drop`` never
    replies to SET_MODE(IDLE) (raises TimeoutError, modelling a dropped
    command). ``None`` passes everything through, so the same wrapper
    proves a fully acknowledged cleanup still yields EXIT_OK.
    """

    def __init__(self, board: TuneFakeBoard, fault: str | None) -> None:
        self.board = board
        self.fault = fault
        self.motion_started = False
        self.fired = False

    @property
    def hello_ack(self):
        return self.board.hello_ack

    def command(self, msg_id: int, body: bytes = b"") -> CommandResult:
        msg_id = int(msg_id)
        if msg_id == int(codec.MsgId.CMD_VEL):
            f = codec.cmd_vel_decode(body)
            if f.v_m_s or f.w_rad_s:
                self.motion_started = True
            elif self.motion_started and self.fault == "zero-nack" and not self.fired:
                self.fired = True
                return CommandResult(
                    msg_id, 0, nack_code=int(codec.NackCode.BAD_PAYLOAD)
                )
        elif (
            msg_id == int(codec.MsgId.SET_MODE)
            and codec.set_mode_decode(body).mode == int(codec.Mode.IDLE)
            and self.fault in ("idle-nack", "idle-drop")
            and not self.fired
        ):
            self.fired = True
            if self.fault == "idle-drop":
                raise TimeoutError("no reply to SET_MODE(IDLE)")
            return CommandResult(msg_id, 0, nack_code=int(codec.NackCode.BAD_PAYLOAD))
        return self.board.command(msg_id, body)

    def poll(self, timeout: float = 0.0):
        return self.board.poll(timeout)

    def close(self) -> None:
        self.board.close()


class TestUnacknowledgedSafetyStop:
    """arlobot-47w9.5: a failed final zero or SET_MODE(IDLE) must never
    leave an unqualified EXIT_OK capture — the result names the failed
    stop and the board-state uncertainty, and the operator sees a warning."""

    @pytest.mark.parametrize(
        "fault,expected_name",
        [("zero-nack", "zero-velocity"), ("idle-nack", "IDLE"), ("idle-drop", "IDLE")],
    )
    def test_stop_failure_downgrades_success(self, tmp_path, fault, expected_name):
        clock = VClock()
        board = TuneFakeBoard(clock)
        set_gains(board, 100.0, 100.0)
        client = _StopFaultClient(board, fault)
        logged: list[str] = []
        res = capture_client(client, clock, tmp_path / "r", print_fn=logged.append)
        assert res.exit_code == tune_run.EXIT_ABORT, res.message
        assert "not acknowledged" in res.message
        assert expected_name in res.message
        assert "board state uncertain" in res.message
        # operator-visible cleanup-failure line
        assert any("not acknowledged" in line for line in logged)
        # the fit itself still completed: the proposal is written
        assert res.run_dir is not None
        assert (res.run_dir / artifacts.PROPOSAL_NAME).exists()

    def test_fully_acknowledged_stop_still_succeeds(self, tmp_path):
        clock = VClock()
        board = TuneFakeBoard(clock)
        set_gains(board, 100.0, 100.0)
        client = _StopFaultClient(board, None)
        logged: list[str] = []
        res = capture_client(client, clock, tmp_path / "r", print_fn=logged.append)
        assert res.exit_code == tune_run.EXIT_OK, res.message
        assert not any("not acknowledged" in line for line in logged)


# -- owned telemetry restore on every exit path (arlobot-47w9.11) ---------------

TELEM_KEY = int(codec.ConfigKeyId.TELEM_SAMPLE_HZ)


class _ThirdPartyClient:
    """Wraps a board; a second host rewrites telem.sample_hz once, right as
    the runner enters PID (i.e. after the runner has owned the key). The
    guarded restore must then leave the third-party value alone."""

    def __init__(self, board: TuneFakeBoard, value: float) -> None:
        self.board = board
        self.value = value
        self.fired = False

    @property
    def hello_ack(self):
        return self.board.hello_ack

    def command(self, msg_id: int, body: bytes = b"") -> CommandResult:
        msg_id = int(msg_id)
        if (
            not self.fired
            and msg_id == int(codec.MsgId.SET_MODE)
            and codec.set_mode_decode(body).mode == int(codec.Mode.PID)
        ):
            self.fired = True
            self.board.command(
                int(codec.MsgId.CFG_SET),
                codec.cfg_set_encode(
                    codec.CfgSetFields(key=TELEM_KEY, value=self.value)
                ),
            )
        return self.board.command(msg_id, body)

    def poll(self, timeout: float = 0.0):
        return self.board.poll(timeout)

    def close(self) -> None:
        self.board.close()


class _RestoreFailingClient:
    """Wraps a board; NACKs every CFG_SET of telem.sample_hz after the
    runner's ownership write, so the guarded restore attempt fails and the
    runner must report it while keeping its original exit class."""

    def __init__(self, board: TuneFakeBoard) -> None:
        self.board = board
        self.owned = False
        self.restore_attempts = 0

    @property
    def hello_ack(self):
        return self.board.hello_ack

    def command(self, msg_id: int, body: bytes = b"") -> CommandResult:
        msg_id = int(msg_id)
        if msg_id == int(codec.MsgId.CFG_SET):
            f = codec.cfg_set_decode(body)
            if f.key == TELEM_KEY:
                if self.owned:
                    self.restore_attempts += 1
                    return CommandResult(
                        msg_id, 0, nack_code=int(codec.NackCode.BAD_PAYLOAD)
                    )
                self.owned = True
        return self.board.command(msg_id, body)

    def poll(self, timeout: float = 0.0):
        return self.board.poll(timeout)

    def close(self) -> None:
        self.board.close()


class TestOwnedTelemetryRestore:
    """arlobot-47w9.11: after the runner owns telem.sample_hz, a concurrent
    third-party change must not be overwritten (cal ownership rule), and a
    failed restore must be reported without changing the exit class."""

    def test_third_party_change_not_overwritten(self, tmp_path):
        clock = VClock()
        board = TuneFakeBoard(clock)
        set_gains(board, 100.0, 100.0)
        client = _ThirdPartyClient(board, 80.0)
        res = capture_client(client, clock, tmp_path / "r")
        assert res.exit_code == 0, res.message
        assert client.fired  # the third-party write really landed mid-run
        # ownership rule: the key no longer holds our value → leave it alone
        assert board.cfg[TELEM_KEY] == 80.0

    def test_restore_failure_reported_exit_class_kept(self, tmp_path):
        clock = VClock()
        board = TuneFakeBoard(clock)
        set_gains(board, 100.0, 100.0)
        client = _RestoreFailingClient(board)
        logged: list[str] = []
        res = capture_client(client, clock, tmp_path / "r", print_fn=logged.append)
        assert res.exit_code == 0, res.message
        assert client.restore_attempts >= 1  # restore was attempted
        assert any("restore" in line for line in logged)
        # the NACKed restore left the owned rate live (no silent success)
        assert board.cfg[TELEM_KEY] == 100.0


# -- refresh cadence derived from tmo.cmd_s (arlobot-47w9.12) ----------------


class TestRefreshCadenceFromTimeout:
    """arlobot-47w9.12: the CMD_VEL refresh cadence is derived from the
    snapshotted ``tmo.cmd_s`` (``max(0.1, tmo/4)``, the validate/run.py
    formula), not a hardcoded 0.5 s. A short valid timeout must not
    starve the refresh during the step window (each missed refresh lets
    the ramp-to-zero distort the capture)."""

    @pytest.mark.parametrize(
        # min and default of the frozen [0.2, 10] s tmo.cmd_s range
        # (safety-v0 §7); derived cadence = max(0.1, tmo/4).
        "tmo_cmd_s,refresh_s",
        [(0.2, 0.1), (2.0, 0.5)],
    )
    def test_refresh_gap_stays_inside_timeout(self, tmp_path, tmo_cmd_s, refresh_s):
        clock = VClock()
        board = TuneFakeBoard(clock)
        set_gains(board, 100.0, 100.0)
        set_cfg(board, codec.ConfigKeyId.TMO_CMD_S, tmo_cmd_s)
        res = capture(board, clock, tmp_path / "run", record_s=3.0)
        assert res.exit_code == 0, res.message

        # Step window = first nonzero CMD_VEL (the step) through the end
        # of the record window (the exit zero lands right after).
        step_times = [t for t, v, w in board.cmd_vels if v or w]
        assert step_times, "no step CMD_VEL recorded"
        window = [t for t, _, _ in board.cmd_vels if t >= step_times[0]]
        gaps = [b - a for a, b in itertools.pairwise(window)]
        assert gaps, "no command refresh observed during the record window"
        # No gap exceeds the configured timeout → the ramp-to-zero guard
        # is never reached mid-capture.
        assert max(gaps) <= tmo_cmd_s
        # The cadence is the derived period, within one board tick.
        assert max(gaps) <= refresh_s + TICK_S
        # Refreshes cover the whole record window at the derived cadence.
        assert len(window) >= int(3.0 / refresh_s)
