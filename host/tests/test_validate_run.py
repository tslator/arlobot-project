"""Driver tests for ``arlo validate run`` (X2 design §(a)–(e)).

Every exit class is exercised against the deterministic virtual-clock
FakePidBoard: success (0), abort (3), NACK (4), precondition (5), and
validation failure (6). Artifact layout and the offline report rendering
are checked against the run dir the driver writes.
"""

from __future__ import annotations

import json

import pytest
from arlobot.cal.artifacts import ArtifactWriter
from arlobot.cli import validate as cli_validate
from arlobot.gen import codec
from arlobot.link import CommandResult
from arlobot.validate import artifacts
from arlobot.validate import run as validate_run
from arlobot.validate.baseline import Baseline
from arlobot.validate.run import ValidateConfig, run_validation
from cal_fakes import VClock
from validate_fakes import FakePidBoard, default_cal_body


def _empty_cal_body() -> bytes:
    return codec.cal_table_encode(
        codec.CalTableFields(
            n_left=0,
            n_right=0,
            reserved=(0, 0),
            pwm_l_us=(0,) * 16,
            cps_l=(0,) * 16,
            pwm_r_us=(0,) * 16,
            cps_r=(0,) * 16,
            table_crc=0,
        )
    )


def run(board, tmp_path, **cfg_kwargs) -> tuple[int, object]:
    cfg = ValidateConfig(out_dir=tmp_path / "run", **cfg_kwargs)
    result = run_validation(board, cfg, clock=board.clock.now, print_fn=lambda s: None)
    return result.exit_code, result


def test_full_run_measured_mode(tmp_path):
    board = FakePidBoard(VClock())
    code, result = run(board, tmp_path)
    assert code == 0, result.message
    assert result.summary is not None
    assert [p["name"] for p in result.summary["profiles"]] == [
        "straight-fwd",
        "straight-bwd",
        "rotate-cw",
        "rotate-ccw",
        "wheel-sweep-left",
        "wheel-sweep-right",
    ]
    assert all(p["verdict"] == "MEASURED" for p in result.summary["profiles"])
    # Metrics-only mode is MEASURED overall (exit 0), distinct from the
    # INCOMPLETE verdict an incomplete baseline produces.
    assert result.summary["overall"] == "MEASURED"
    # Artifacts: six numbered jsonl files + summary.json, header first.
    files = sorted(p.name for p in (tmp_path / "run").iterdir())
    assert files == [
        "01-straight-fwd.jsonl",
        "02-straight-bwd.jsonl",
        "03-rotate-cw.jsonl",
        "04-rotate-ccw.jsonl",
        "05-wheel-sweep-left.jsonl",
        "06-wheel-sweep-right.jsonl",
        "summary.json",
    ]
    first = (tmp_path / "run" / "01-straight-fwd.jsonl").read_text().splitlines()[0]
    header = json.loads(first)
    assert header["schema"] == artifacts.RUN_SCHEMA
    assert header["profile"] == "straight-fwd"
    kinds = {
        json.loads(line)["kind"]
        for line in (tmp_path / "run" / "01-straight-fwd.jsonl")
        .read_text()
        .splitlines()
    }
    assert {"status", "odom"} <= kinds
    # Sweep files carry SAMPLE records too.
    kinds = {
        json.loads(line)["kind"]
        for line in (tmp_path / "run" / "05-wheel-sweep-left.jsonl")
        .read_text()
        .splitlines()
    }
    assert "sample" in kinds
    # The board's telem.sample_hz was owned and restored.
    assert board.cfg[int(codec.ConfigKeyId.TELEM_SAMPLE_HZ)] == 0.0


def test_sweep_metrics_are_small_on_healthy_board(tmp_path):
    board = FakePidBoard(VClock())
    code, result = run(board, tmp_path)
    assert code == 0
    sweep = next(
        p for p in result.summary["profiles"] if p["name"] == "wheel-sweep-left"
    )
    rms = [
        m["measured"]
        for name, m in sweep["metrics"].items()
        if name.endswith("_rms_cps")
    ]
    assert rms and all(v is not None and v < 50.0 for v in rms)
    stalls = [
        m["measured"]
        for name, m in sweep["metrics"].items()
        if name.endswith("_stall_frac")
    ]
    assert stalls and all(v == 0.0 for v in stalls)


def test_run_with_baseline_passes(tmp_path):
    # Values are the fake board's natural steady-window magnitudes with
    # margin: the plant lag leaves a ~0.03 m/s RMS tail whose exact value
    # depends on window phase, so the gate must sit above it (a real
    # baseline is generated the same way — see baseline/README.md).
    baseline = Baseline(
        values={
            "straight-fwd:v_rms_mps": 0.02,
            "straight-fwd:heading_drift_deg": 5.0,
            "straight-bwd:v_rms_mps": 0.02,
            "straight-bwd:heading_drift_deg": 5.0,
            "rotate-cw:w_rms_rps": 0.05,
            "rotate-cw:hold_radius_m": 0.05,
            "rotate-ccw:w_rms_rps": 0.05,
            "rotate-ccw:hold_radius_m": 0.05,
        }
    )
    board = FakePidBoard(VClock())
    code, result = run(
        board, tmp_path, baseline=baseline, profiles=("straight-fwd", "rotate-cw")
    )
    assert code == 0, result.message
    assert all(p["verdict"] == "PASS" for p in result.summary["profiles"])
    assert result.summary["overall"] == "PASS"


def test_run_fails_over_baseline_exit_six(tmp_path):
    # The noise floor keeps a zero baseline from being the failure signal:
    # the board must actually mis-track, here by a 15 % authority shortfall
    # that leaves v_meas well above the floor all window.
    baseline = Baseline(values={"straight-fwd:v_rms_mps": 1e-9})
    board = FakePidBoard(VClock(), speed_gain=0.85)
    code, result = run(board, tmp_path, baseline=baseline, profiles=("straight-fwd",))
    assert code == 6
    assert result.summary["profiles"][0]["verdict"] == "FAIL"


def test_stall_fails_even_without_baseline(tmp_path):
    # The stall gate is fixed, not baseline-derived: a stuck wheel fails
    # even in metrics-only (MEASURED) mode.
    board = FakePidBoard(VClock(), stall_wheel="left")
    code, result = run(board, tmp_path, profiles=("wheel-sweep-left",))
    assert code == 6
    prof = result.summary["profiles"][0]
    assert prof["verdict"] == "FAIL"
    assert any(
        m["verdict"] == "FAIL" and name.endswith("_stall_frac")
        for name, m in prof["metrics"].items()
    )


def test_report_renders_from_run_dir(tmp_path):
    board = FakePidBoard(VClock())
    code, result = run(board, tmp_path, profiles=("straight-fwd",))
    assert code == 0
    summary = artifacts.load_summary(result.run_dir)
    lines = artifacts.render_summary(summary)
    assert lines[0].startswith("validate: board 0x5eed0001")
    assert any("straight-fwd: MEASURED" in line for line in lines)
    assert lines[-1] == "overall: MEASURED"


# -- incomplete baseline ⇒ INCOMPLETE (arlobot-47w9.9) --------------------------


def test_partial_baseline_yields_incomplete(tmp_path):
    # The complete-baseline fixture from test_run_with_baseline_passes with
    # one key dropped: the ungated metric stays MEASURED, but neither the
    # profile nor the overall verdict may claim PASS, and the run must not
    # exit 0 (the notes name the missing key).
    baseline = Baseline(
        values={
            "straight-fwd:v_rms_mps": 0.02,
            "straight-fwd:heading_drift_deg": 5.0,
            "straight-bwd:v_rms_mps": 0.02,
            "straight-bwd:heading_drift_deg": 5.0,
            "rotate-cw:w_rms_rps": 0.05,
            "rotate-ccw:w_rms_rps": 0.05,
            "rotate-ccw:hold_radius_m": 0.05,
        }
    )
    board = FakePidBoard(VClock())
    code, result = run(
        board, tmp_path, baseline=baseline, profiles=("straight-fwd", "rotate-cw")
    )
    assert code == 6, result.message
    verdicts = {p["name"]: p["verdict"] for p in result.summary["profiles"]}
    assert verdicts == {"straight-fwd": "PASS", "rotate-cw": "INCOMPLETE"}
    assert result.summary["overall"] == "INCOMPLETE"
    assert result.message.startswith("validation incomplete")
    prof = result.summary["profiles"][1]
    assert prof["metrics"]["hold_radius_m"]["verdict"] == "MEASURED"
    assert prof["metrics"]["hold_radius_m"]["threshold"] is None
    assert "no baseline value for rotate-cw:hold_radius_m" in prof["notes"]


def test_fail_dominates_incomplete_overall(tmp_path):
    # straight-fwd mis-tracks (15 % authority shortfall against a floored
    # near-zero threshold → FAIL) while rotate-cw has no baseline keys at
    # all (INCOMPLETE): FAIL must dominate both the profile and the
    # overall verdict.
    baseline = Baseline(values={"straight-fwd:v_rms_mps": 1e-9})
    board = FakePidBoard(VClock(), speed_gain=0.85)
    code, result = run(
        board, tmp_path, baseline=baseline, profiles=("straight-fwd", "rotate-cw")
    )
    verdicts = {p["name"]: p["verdict"] for p in result.summary["profiles"]}
    assert verdicts == {"straight-fwd": "FAIL", "rotate-cw": "INCOMPLETE"}
    assert result.summary["overall"] == "FAIL"
    assert code == 6


def _summary_with_verdicts(run_dir, *verdicts):
    """Write a minimal summary.json whose profiles carry ``verdicts``."""
    run_dir.mkdir(parents=True, exist_ok=True)
    artifacts.write_json(
        run_dir / artifacts.SUMMARY_NAME,
        {
            "schema": artifacts.SUMMARY_SCHEMA,
            "board_id": 1,
            "generated_utc": "2026-01-01T00:00:00Z",
            "speed_scale": 1.0,
            "baseline": "sim-v0",
            "profiles": [
                {
                    "name": f"p{i}",
                    "kind": "straight",
                    "verdict": v,
                    "metrics": {},
                    "notes": [],
                }
                for i, v in enumerate(verdicts)
            ],
        },
    )
    return run_dir


def test_summarize_verdict_precedence():
    def overall(*verdicts):
        return artifacts.summarize_verdict(
            {"profiles": [{"verdict": v} for v in verdicts]}
        )

    assert overall("PASS") == "PASS"
    assert artifacts.summarize_verdict({"profiles": []}) == "PASS"
    assert overall("PASS", "MEASURED") == "MEASURED"
    assert overall("PASS", "INCOMPLETE") == "INCOMPLETE"
    assert overall("MEASURED", "INCOMPLETE") == "INCOMPLETE"
    assert overall("INCOMPLETE", "FAIL") == "FAIL"
    assert overall("MEASURED", "FAIL") == "FAIL"


@pytest.mark.parametrize(
    ("verdict", "expected"),
    [("PASS", 0), ("MEASURED", 0), ("INCOMPLETE", 6), ("FAIL", 6)],
)
def test_report_exit_class(tmp_path, capsys, verdict, expected):
    run_dir = _summary_with_verdicts(tmp_path / verdict.lower(), verdict)
    assert cli_validate.report(str(run_dir)) == expected


# -- exit class 3 / 4 / 5 -------------------------------------------------------


def test_estop_mid_run_aborts(tmp_path):
    board = FakePidBoard(VClock(), estop_at=3.0)
    code, result = run(board, tmp_path, profiles=("straight-fwd",))
    assert code == 3
    assert "ESTOP" in result.message


def test_link_loss_aborts(tmp_path):
    board = FakePidBoard(VClock(), link_dead_at=3.0)
    code, _result = run(board, tmp_path, profiles=("straight-fwd",))
    assert code == 3


def test_nack_maps_to_rejected(tmp_path):
    board = FakePidBoard(VClock(), nack_ids=(int(codec.MsgId.SET_MODE),))
    code, _result = run(board, tmp_path, profiles=("straight-fwd",))
    assert code == 4


@pytest.mark.parametrize(
    "kwargs",
    [
        {"start_mode": int(codec.Mode.PID)},  # not IDLE
        {"initial_flags": int(codec.StatusFlag.ESTOP_LATCHED)},
        {"initial_flags": int(codec.StatusFlag.FW_FAULT)},
        {"initial_flags": int(codec.StatusFlag.NVM_ERROR)},
    ],
)
def test_precondition_refusals(tmp_path, kwargs):
    board = FakePidBoard(VClock(), **kwargs)
    code, _result = run(board, tmp_path, profiles=("straight-fwd",))
    assert code == 5


def test_sweep_without_cal_table_refused(tmp_path):
    board = FakePidBoard(VClock(), cal_body=_empty_cal_body())
    code, result = run(board, tmp_path, profiles=("wheel-sweep-left",))
    assert code == 5
    assert "calibration" in result.message or "cal" in result.message


def test_unknown_profile_and_speed_scale_refused(tmp_path):
    board = FakePidBoard(VClock())
    code, _ = run(board, tmp_path, profiles=("nope",))
    assert code == 5
    board = FakePidBoard(VClock())
    code, _ = run(board, tmp_path, profiles=("straight-fwd",), speed_scale=1.5)
    assert code == 5


def test_speed_scale_scales_down_only(tmp_path):
    board = FakePidBoard(VClock())
    code, result = run(board, tmp_path, profiles=("straight-fwd",), speed_scale=0.5)
    assert code == 0
    entry = result.summary["profiles"][0]
    # v = 0.1 m/s instead of 0.2: still tracked, and the plan is recorded.
    assert entry["verdict"] == "MEASURED"
    header = json.loads(
        (result.run_dir / "01-straight-fwd.jsonl").read_text().splitlines()[0]
    )
    assert header["plan"]["segments"] == [[0.1, 0.0]]


def test_default_cal_body_round_trips():
    table = codec.cal_table_decode(default_cal_body(n=6, cps_max=3000))
    assert table.n_left == 6 and table.cps_l[5] == 3000


# -- motion cleanup on unexpected failure (arlobot-47w9.2) ---------------------


class _MotionState:
    """Shared flags between the faulting client and the faulting writer."""

    def __init__(self) -> None:
        self.motion_started = False
        self.zero_vel_sent = False


class _FaultInjectingClient:
    """Wraps a FakePidBoard to observe/inject faults during a moving profile.

    Records when a nonzero CMD_VEL (motion) is commanded, and can raise a
    ``KeyboardInterrupt`` the instant motion starts. ``fail_cleanup`` makes
    the zero/IDLE commands the driver sends during cleanup fail, so a
    cleanup failure can be observed.
    """

    def __init__(
        self,
        board: FakePidBoard,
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
                    return CommandResult(msg_id, 0, nack_code=2)
                self.state.zero_vel_sent = True
        elif (
            msg_id == int(codec.MsgId.SET_MODE)
            and codec.set_mode_decode(body).mode == int(codec.Mode.IDLE)
            and self.fail_cleanup
        ):
            return CommandResult(msg_id, 0, nack_code=2)
        return self.board.command(msg_id, body)

    def poll(self, timeout: float = 0.0):
        return self.board.poll(timeout)

    def close(self) -> None:
        self.board.close()


def _fail_writer_on_motion(monkeypatch, state: _MotionState, exc_cls: type) -> None:
    """Make the profile artifact writer raise ``exc_cls`` on the first record
    after motion starts — a one-shot artifact write/flush error mid-profile.
    This is a genuine unexpected error: it surfaces from ``_ingest`` (not the
    command path), so the driver does not wrap it into a typed board fault."""
    fired = {"done": False}

    class _FaultyWriter(ArtifactWriter):
        def record(self, kind, **fields):
            if state.motion_started and not fired["done"]:
                fired["done"] = True
                raise exc_cls("artifact flush failed")
            return super().record(kind, **fields)

    monkeypatch.setattr(validate_run.artifacts, "ArtifactWriter", _FaultyWriter)


def run_client(client, tmp_path, *, print_fn=None, **cfg_kwargs):
    cfg = ValidateConfig(out_dir=tmp_path / "run", **cfg_kwargs)
    return run_validation(
        client, cfg, clock=client.board.clock.now, print_fn=print_fn or (lambda s: None)
    )


@pytest.mark.parametrize("exc_cls", [RuntimeError])
def test_unexpected_error_during_motion_cleans_up(tmp_path, monkeypatch, exc_cls):
    board = FakePidBoard(VClock())
    state = _MotionState()
    client = _FaultInjectingClient(board, state)
    _fail_writer_on_motion(monkeypatch, state, exc_cls)
    with pytest.raises(exc_cls):
        run_client(client, tmp_path, profiles=("straight-fwd",))
    # cleanup ran despite the crash: zero velocity sent, IDLE reached
    assert state.zero_vel_sent
    assert board.mode == int(codec.Mode.IDLE)
    # config ownership restore still ran on the unexpected path
    assert board.cfg[int(codec.ConfigKeyId.TELEM_SAMPLE_HZ)] == 0.0


def test_keyboard_interrupt_during_motion_cleans_up(tmp_path):
    board = FakePidBoard(VClock())
    state = _MotionState()
    client = _FaultInjectingClient(board, state, interrupt_on_motion=True)
    with pytest.raises(KeyboardInterrupt):
        run_client(client, tmp_path, profiles=("straight-fwd",))
    assert state.zero_vel_sent
    assert board.mode == int(codec.Mode.IDLE)


def test_cleanup_failure_reported_without_concealing(tmp_path, monkeypatch):
    board = FakePidBoard(VClock())
    state = _MotionState()
    client = _FaultInjectingClient(board, state, fail_cleanup=True)
    _fail_writer_on_motion(monkeypatch, state, RuntimeError)
    logged: list[str] = []
    # the original error still propagates (not concealed by cleanup)
    with pytest.raises(RuntimeError):
        run_client(client, tmp_path, profiles=("straight-fwd",), print_fn=logged.append)
    # the failed IDLE cleanup is explicitly reported
    assert any("IDLE" in line or "cleanup" in line for line in logged)


# -- unacknowledged safety stop downgrades the verdict (arlobot-47w9.5) ---------


class _StopFaultClient:
    """Wraps a board and fails the final safety stop exactly once.

    ``fault`` selects the injection: ``zero-nack`` NACKs the cleanup zero
    CMD_VEL, ``idle-nack`` NACKs SET_MODE(IDLE), ``idle-drop`` never
    replies to SET_MODE(IDLE) (raises TimeoutError, modelling a dropped
    command). ``None`` passes everything through, so the same wrapper
    proves a fully acknowledged cleanup still yields exit 0.
    """

    def __init__(self, board: FakePidBoard, fault: str | None) -> None:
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
                return CommandResult(msg_id, 0, nack_code=2)
        elif (
            msg_id == int(codec.MsgId.SET_MODE)
            and codec.set_mode_decode(body).mode == int(codec.Mode.IDLE)
            and self.fault in ("idle-nack", "idle-drop")
            and not self.fired
        ):
            self.fired = True
            if self.fault == "idle-drop":
                raise TimeoutError("no reply to SET_MODE(IDLE)")
            return CommandResult(msg_id, 0, nack_code=2)
        return self.board.command(msg_id, body)

    def poll(self, timeout: float = 0.0):
        return self.board.poll(timeout)

    def close(self) -> None:
        self.board.close()


@pytest.mark.parametrize(
    "fault,expected_name",
    [("zero-nack", "zero-velocity"), ("idle-nack", "IDLE"), ("idle-drop", "IDLE")],
)
def test_unacked_stop_downgrades_measured_to_incomplete(tmp_path, fault, expected_name):
    # Metrics-only mode (MEASURED, exit 0) is an unqualified success too:
    # an unacknowledged zero/IDLE stop must downgrade it to INCOMPLETE
    # (exit 6) with a note naming the failed stop and the uncertainty.
    board = FakePidBoard(VClock())
    client = _StopFaultClient(board, fault)
    logged: list[str] = []
    res = run_client(
        client, tmp_path, profiles=("straight-fwd",), print_fn=logged.append
    )
    assert res.exit_code == 6, res.message
    prof = res.summary["profiles"][0]
    assert prof["verdict"] == "INCOMPLETE"
    assert res.summary["overall"] == "INCOMPLETE"
    assert res.message.startswith("validation incomplete")
    assert any(
        "stop not acknowledged" in note and expected_name in note
        for note in prof["notes"]
    )
    assert any("board state uncertain" in note for note in prof["notes"])
    # operator-visible cleanup-failure line
    assert any("not acknowledged" in line for line in logged)


def test_unacked_stop_downgrades_pass_to_incomplete(tmp_path):
    # The fully-passing baseline fixture from test_run_with_baseline_passes:
    # with the IDLE stop unacknowledged the profile may not claim PASS.
    baseline = Baseline(
        values={
            "straight-fwd:v_rms_mps": 0.02,
            "straight-fwd:heading_drift_deg": 5.0,
        }
    )
    board = FakePidBoard(VClock())
    client = _StopFaultClient(board, "idle-nack")
    logged: list[str] = []
    res = run_client(
        client,
        tmp_path,
        baseline=baseline,
        profiles=("straight-fwd",),
        print_fn=logged.append,
    )
    assert res.exit_code == 6, res.message
    prof = res.summary["profiles"][0]
    assert prof["verdict"] == "INCOMPLETE"
    assert any("stop not acknowledged (SET_MODE(IDLE))" in n for n in prof["notes"])
    assert any("not acknowledged" in line for line in logged)


def test_fully_acknowledged_stop_still_succeeds(tmp_path):
    board = FakePidBoard(VClock())
    client = _StopFaultClient(board, None)
    logged: list[str] = []
    res = run_client(
        client, tmp_path, profiles=("straight-fwd",), print_fn=logged.append
    )
    assert res.exit_code == 0, res.message
    assert res.summary["profiles"][0]["verdict"] == "MEASURED"
    assert not any("not acknowledged" in line for line in logged)


# -- owned telemetry restore on every exit path (arlobot-47w9.11) ---------------

TELEM_KEY = int(codec.ConfigKeyId.TELEM_SAMPLE_HZ)


def test_missing_odom_refused_and_owned_rate_restored(tmp_path):
    # A peer that accepts telem.sample_hz but never streams ODOM: the probe
    # refusal must still give back the owned key (finally-guarded cleanup).
    board = FakePidBoard(VClock(), suppress_odom=True)
    code, result = run(board, tmp_path, profiles=("straight-fwd",))
    assert code == 5
    assert "ODOM" in result.message
    assert board.cfg[TELEM_KEY] == 0.0


def test_missing_sample_refused_and_owned_rate_restored(tmp_path):
    board = FakePidBoard(VClock(), suppress_sample=True)
    code, result = run(board, tmp_path, profiles=("straight-fwd",))
    assert code == 5
    assert "SAMPLE" in result.message
    assert board.cfg[TELEM_KEY] == 0.0


class _ThirdPartyClient:
    """Wraps a board; a second host rewrites telem.sample_hz once, right as
    the runner enters PID (i.e. after the runner has owned the key). The
    guarded restore must then leave the third-party value alone."""

    def __init__(self, board: FakePidBoard, value: float) -> None:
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

    def __init__(self, board: FakePidBoard) -> None:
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
                    return CommandResult(msg_id, 0, nack_code=2)
                self.owned = True
        return self.board.command(msg_id, body)

    def poll(self, timeout: float = 0.0):
        return self.board.poll(timeout)

    def close(self) -> None:
        self.board.close()


def test_third_party_change_not_overwritten(tmp_path):
    board = FakePidBoard(VClock())
    client = _ThirdPartyClient(board, 80.0)
    res = run_client(client, tmp_path, profiles=("straight-fwd",))
    assert res.exit_code == 0, res.message
    assert client.fired  # the third-party write really landed mid-run
    # ownership rule: the key no longer holds our value → leave it alone
    assert board.cfg[TELEM_KEY] == 80.0


def test_restore_failure_reported_exit_class_kept(tmp_path):
    board = FakePidBoard(VClock())
    client = _RestoreFailingClient(board)
    logged: list[str] = []
    res = run_client(
        client, tmp_path, profiles=("straight-fwd",), print_fn=logged.append
    )
    assert res.exit_code == 0, res.message
    assert client.restore_attempts >= 1  # restore was attempted
    assert any("restore" in line for line in logged)
    # the NACKed restore left the owned rate live (no silent success)
    assert board.cfg[TELEM_KEY] == 100.0


# -- STATUS freshness for the quiet standstill check (arlobot-47w9.14) ---------


class _QuietWindowProbe:
    """Wraps a board to time the first quiet wait and optionally cut its
    STATUS stream while ODOM/SAMPLE keep flowing.

    The runner's last command before the first quiet wait is the
    telem.sample_hz ownership write (the probe pump follows), and the first
    command after the wait is SET_MODE(PID). With ``suppress_status`` the
    STATUS stream stops at the ownership write and resumes at PID entry, so
    the wait sees only a stale (pre-wait) quiet STATUS plus fresh non-STATUS
    telemetry. ``quiet_window_s`` spans the 0.6 s probe pump plus the wait:
    >= QUIET_WAIT_S means the wait was never accepted early.
    """

    def __init__(self, board: FakePidBoard, *, suppress_status: bool) -> None:
        self.board = board
        self.suppress_status = suppress_status
        self.t_telem_set: float | None = None
        self.t_first_pid: float | None = None

    @property
    def quiet_window_s(self) -> float:
        assert self.t_telem_set is not None and self.t_first_pid is not None
        return self.t_first_pid - self.t_telem_set

    @property
    def hello_ack(self):
        return self.board.hello_ack

    def command(self, msg_id: int, body: bytes = b"") -> CommandResult:
        msg_id = int(msg_id)
        if (
            self.t_telem_set is None
            and msg_id == int(codec.MsgId.CFG_SET)
            and codec.cfg_set_decode(body).key == TELEM_KEY
        ):
            self.t_telem_set = self.board.clock.t
            self.board.suppress_status = self.suppress_status
        elif (
            self.t_first_pid is None
            and msg_id == int(codec.MsgId.SET_MODE)
            and codec.set_mode_decode(body).mode == int(codec.Mode.PID)
        ):
            self.t_first_pid = self.board.clock.t
            self.board.suppress_status = False
        return self.board.command(msg_id, body)

    def poll(self, timeout: float = 0.0):
        return self.board.poll(timeout)

    def close(self) -> None:
        self.board.close()


def test_quiet_wait_rejects_stale_status_with_fresh_telemetry(tmp_path):
    # A quiet STATUS from before the wait is not a current standstill just
    # because ODOM/SAMPLE keep arriving: with the STATUS stream cut for the
    # whole wait, the check must burn the full QUIET_WAIT_S and name the
    # missing-STATUS cause (with the old any-frame freshness condition this
    # fails: fresh ODOM/SAMPLE masked the stale STATUS and it accepted early).
    board = FakePidBoard(VClock())
    probe = _QuietWindowProbe(board, suppress_status=True)
    logged: list[str] = []
    res = run_client(
        probe, tmp_path, profiles=("straight-fwd",), print_fn=logged.append
    )
    assert res.exit_code == 0, res.message
    assert probe.quiet_window_s >= validate_run.QUIET_WAIT_S
    assert any("no fresh STATUS" in line for line in logged)
    assert not any("board not quiet" in line for line in logged)


def test_quiet_wait_accepts_fresh_quiet_status(tmp_path):
    # Control: STATUS keeps streaming, so the idle board is accepted as
    # quiet well before the wait bound and nothing is warned about.
    board = FakePidBoard(VClock())
    probe = _QuietWindowProbe(board, suppress_status=False)
    logged: list[str] = []
    res = run_client(
        probe, tmp_path, profiles=("straight-fwd",), print_fn=logged.append
    )
    assert res.exit_code == 0, res.message
    # probe pump (0.6 s) + one 0.05 s pump, not the 3 s bound
    assert probe.quiet_window_s < 1.0
    assert not any("quiet" in line or "STATUS" in line for line in logged)
