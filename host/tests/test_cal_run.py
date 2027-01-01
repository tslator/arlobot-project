"""Driver tests for the cal-capture procedure (cal-capture-v0 §3–§9).

Every §9 exit class is exercised against the deterministic virtual-clock
FakeBoard: success (0), spin warning (1), point/gate failure (2), abort
(3), write failure (4), and precondition (5).
"""

from __future__ import annotations

import json
from pathlib import Path

from arlobot.cal.assembly import build_write_fields
from arlobot.cal.ladder import LADDER_US, Timing
from arlobot.cal.run import CaptureConfig, CaptureResult, run_capture
from arlobot.gen import codec
from cal_fakes import FakeBoard, VClock


def run(
    board: FakeBoard,
    tmp_path: Path,
    *,
    wheels="both",
    dwell_ms=None,
    answer="y",
    pack_state=None,
):
    cfg = CaptureConfig(
        wheels=wheels,
        timing=Timing() if dwell_ms is None else Timing().scaled(dwell_ms),
        out_path=tmp_path / "artifact.jsonl",
        assume_yes=False,
        pack_state=pack_state,
    )
    return run_capture(
        board,
        cfg,
        clock=board.clock.now,
        print_fn=lambda _s: None,
        input_fn=lambda _p: answer,
    )


def artifact_kinds(path: Path) -> list[str]:
    with path.open() as fh:
        return [json.loads(line)["kind"] for line in fh if line.strip()]


def written_table(board: FakeBoard):
    return codec.cal_write_table_decode(board.writes[-1])


# -- exit 0: happy paths -------------------------------------------------------


def test_happy_both_wheels(tmp_path):
    board = FakeBoard(VClock())
    res = run(board, tmp_path)
    assert res.exit_code == 0
    assert board.writes and board.mode == int(codec.Mode.IDLE)
    tbl = written_table(board)
    # deadband is only the 1500 anchor at k=9: full 14-point ladder stored
    assert tbl.n_left == tbl.n_right == len(LADDER_US)
    assert tbl.pwm_l_us[0] == 1500 and tbl.cps_l[0] == 0
    assert tbl.cps_l[tbl.n_left - 1] == 9 * 500  # plant gain at 2000 us
    # config ownership: both telem keys restored to their original 0
    assert board.cfg[int(codec.ConfigKeyId.TELEM_SAMPLE_HZ)] == 0.0
    assert board.cfg[int(codec.ConfigKeyId.TELEM_ENC_HZ)] == 0.0
    # never CFG_SAVE: the fake would have NACKed it anyway
    kinds = artifact_kinds(res.artifact)
    for kind in (
        "run_start",
        "sample",
        "point",
        "assembly",
        "final_table",
        "readback",
        "spin",
        "run_end",
    ):
        assert kind in kinds, kind


def test_heartbeat_rate(tmp_path):
    board = FakeBoard(VClock())
    assert run(board, tmp_path).exit_code == 0
    # 20 Hz discipline with a virtual-clock tolerance: gaps stay well
    # under the 200 ms RAW watchdog (never starved).
    gaps = [b[0] - a[0] for a, b in zip(board.raw_log, board.raw_log[1:])]
    assert board.raw_log
    assert max(gaps) < 0.1


def test_sample_stream_path(tmp_path):
    board = FakeBoard(VClock(), emit_sample=True)
    res = run(board, tmp_path)
    assert res.exit_code == 0
    with res.artifact.open() as fh:
        msgs = {json.loads(l)["msg"] for l in fh if json.loads(l)["kind"] == "sample"}
    assert msgs == {hex(int(codec.MsgId.SAMPLE))}


def test_short_dwell(tmp_path):
    board = FakeBoard(VClock())
    assert run(board, tmp_path, dwell_ms=300).exit_code == 0


def test_mid_curve_plateau_collapsed_by_pava(tmp_path):
    """cal-capture §5.3/§10: a mid-curve cps plateau must be merged by
    PAVA so the stored table is strictly monotonic in both arrays.

    The plateau seed ties the raw medians at the 1650/1700 ladder points
    on the left wheel, so the raw series violates the MCU's strict-
    monotonicity requirement mid-curve and §5.3 plateau collapse is the
    only thing that can save the write. The fake board runs the MCU
    validator (validate_table_fields) on CAL_WRITE_TABLE, so a plateau
    surviving to the wire would NACK and exit 4; exit 0 plus the written
    content below proves the merge happened. This fake-board case stands
    in for the §10 sim parity case: the sim-fi plant has no seed that
    violates monotonicity mid-curve (only time-windowed stall/encoder
    spikes), and adding one would mean changing firmware C.
    """
    board = FakeBoard(VClock())
    board.plateau = ("left", 1650, 1700)
    res = run(board, tmp_path)
    assert res.exit_code == 0

    with res.artifact.open() as fh:
        records = [json.loads(line) for line in fh if line.strip()]

    # The seed really violated strict monotonicity in the raw medians.
    left_points = {
        r["pwm_us"]: r["median"]
        for r in records
        if r["kind"] == "point" and r["wheel"] == "left"
    }
    assert left_points[1650] == left_points[1700] > 0

    # The artifact records the PAVA merge for exactly the plateaued pair,
    # and only on the seeded wheel.
    merges = {r["wheel"]: r["pava_merges"] for r in records if r["kind"] == "assembly"}
    assert [1650, 1700] in merges["left"]
    assert merges["right"] == []

    # Stored table: the plateau is one point at the higher pwm, and both
    # arrays are strictly monotonic on both sides (mirror of the MCU check
    # that already gated the write).
    tbl = written_table(board)
    assert tbl.n_left == len(LADDER_US) - 1  # one point merged away
    for n, pwm, cps in (
        (tbl.n_left, tbl.pwm_l_us, tbl.cps_l),
        (tbl.n_right, tbl.pwm_r_us, tbl.cps_r),
    ):
        assert all(pwm[i] > pwm[i - 1] and cps[i] > cps[i - 1] for i in range(1, n))
    left = [(tbl.pwm_l_us[i], tbl.cps_l[i]) for i in range(tbl.n_left)]
    assert (1700, 1350) in left  # pooled value kept at the higher pwm
    assert 1650 not in [p for p, _ in left]


# -- §6/§9 pack-state run-header record (ADR-0049) ---------------------------


def run_header(path: Path) -> dict:
    with path.open() as fh:
        for line in fh:
            rec = json.loads(line)
            if rec["kind"] == "run_start":
                return rec
    raise AssertionError("no run_start record in artifact")


def test_pack_state_recorded_in_run_header(tmp_path):
    board = FakeBoard(VClock())
    res = run(board, tmp_path, pack_state="freshly charged")
    assert res.exit_code == 0
    assert run_header(res.artifact)["pack_state"] == "freshly charged"


def test_pack_state_absent_records_not_stated(tmp_path):
    board = FakeBoard(VClock())
    res = run(board, tmp_path)
    assert res.exit_code == 0
    assert run_header(res.artifact)["pack_state"] == "not stated"


def test_cli_pack_state_flag_parses_and_threads(monkeypatch):
    """--pack-state parses on `cal capture` and threads through the CLI
    glue into CaptureConfig; absent flag → None (→ "not stated" in the
    run-header record, covered by the driver tests above)."""
    from arlobot.cli import cal as cli_cal
    from arlobot.cli.main import build_parser

    args = build_parser().parse_args(
        ["cal", "capture", "--port", "1", "--pack-state", "partial"]
    )
    assert args.pack_state == "partial"
    assert (
        build_parser().parse_args(["cal", "capture", "--port", "1"]).pack_state is None
    )

    seen: dict = {}

    def fake_run_capture(client, config, **_kw):
        seen["config"] = config
        return CaptureResult(0, "ok")

    monkeypatch.setattr(cli_cal, "run_capture", fake_run_capture)
    code = cli_cal.capture(None, "both", None, False, True, None, "freshly charged")
    assert code == 0
    assert seen["config"].pack_state == "freshly charged"


# -- exit 5: preconditions ------------------------------------------------------


def test_declined_confirmation(tmp_path):
    board = FakeBoard(VClock())
    res = run(board, tmp_path, answer="n")
    assert res.exit_code == 5
    assert not board.raw_log and not board.writes


def test_dry_run_energizes_nothing(tmp_path):
    board = FakeBoard(VClock())
    cfg = CaptureConfig(dry_run=True)
    res = run_capture(
        board,
        cfg,
        clock=board.clock.now,
        print_fn=lambda _s: None,
        input_fn=lambda _p: "",
    )
    assert res.exit_code == 0
    assert not board.raw_log and not board.writes
    assert board.mode == int(codec.Mode.IDLE)


# -- exit 2: point and gate failures ----------------------------------------------


def test_stall_fails_point(tmp_path):
    board = FakeBoard(VClock())
    board.stall = ("left", 1700)
    assert run(board, tmp_path).exit_code == 2
    assert not board.writes


def test_stop_anchor_gate(tmp_path):
    board = FakeBoard(VClock())
    board.bias_cps = 60.0  # 1500 point measures 60 cps > 30
    assert run(board, tmp_path).exit_code == 2


def test_full_scale_gate(tmp_path):
    board = FakeBoard(VClock(), k_cps_us=1.0)  # 500 cps at 2000 us
    res = run(board, tmp_path)
    assert res.exit_code == 2
    assert "implausible top speed" in res.message


# -- exit 3: abort-fast conditions --------------------------------------------------


def test_estop_latch(tmp_path):
    board = FakeBoard(VClock())
    board.estop_at = 3.0
    assert run(board, tmp_path).exit_code == 3
    assert board.flags & int(codec.StatusFlag.ESTOP_LATCHED)
    assert not board.writes


def test_raw_watchdog_expiry(tmp_path):
    board = FakeBoard(VClock())
    board.force_idle_at = 3.0  # board silently falls out of RAW
    assert run(board, tmp_path).exit_code == 3


def test_link_loss(tmp_path):
    board = FakeBoard(VClock())
    board.link_dead_at = 3.0
    res = run(board, tmp_path)
    assert res.exit_code == 3
    # artifact still complete: aborted runs keep their record
    assert artifact_kinds(res.artifact)[-1] == "run_end"


# -- exit 4: write failures -----------------------------------------------------------


def test_write_nack(tmp_path):
    board = FakeBoard(VClock())
    board.nack_write = True
    res = run(board, tmp_path)
    assert res.exit_code == 4
    assert not board.writes


def test_readback_mismatch(tmp_path):
    board = FakeBoard(VClock())
    board.corrupt_readback = True
    res = run(board, tmp_path)
    assert res.exit_code == 4


# -- exit 1: validation-spin warning ------------------------------------------------------


def test_spin_warning_keeps_table(tmp_path):
    board = FakeBoard(VClock())
    board.spin_bias_cps = 500.0  # bias appears only after the write
    res = run(board, tmp_path)
    assert res.exit_code == 1
    assert len(board.writes) == 1  # table stays written
    assert "validation spin warning" in res.message


# -- §7.1 single-wheel merge ---------------------------------------------------------------


def test_single_wheel_merge_preserves_other_side(tmp_path):
    right_pts = [(1500, 0), (1700, 1500), (2000, 4200)]
    board = FakeBoard(VClock())
    seeded = build_write_fields(None, "right", right_pts)
    board.cal_body = codec.cal_write_table_encode(seeded)
    res = run(board, tmp_path, wheels="left")
    assert res.exit_code == 0
    tbl = written_table(board)
    assert tbl.n_right == seeded.n_right
    assert tbl.pwm_r_us == seeded.pwm_r_us
    assert tbl.cps_r == seeded.cps_r
    assert tbl.n_left == len(LADDER_US)
