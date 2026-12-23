"""Unit tests for the table-assembly rules (cal-capture-v0 §5–§7)."""

from __future__ import annotations

import struct

import pytest
from arlobot.cal.assembly import (
    MeasuredPoint,
    assemble_side,
    build_write_fields,
    predict_cps,
    stop_gate_ok,
    table_crc,
    validate_table_fields,
)
from arlobot.gen import codec


def pts(*pairs: tuple[int, int | float]) -> list[MeasuredPoint]:
    return [MeasuredPoint(pwm_us=p, median_cps=float(c)) for p, c in pairs]


# -- §3 / §5.4 gates ---------------------------------------------------------


def test_stop_gate():
    assert stop_gate_ok(29.0)
    assert stop_gate_ok(-30.0)
    assert not stop_gate_ok(31.0)


def test_full_scale_gate():
    from arlobot.cal.assembly import full_scale_gate_ok

    assert full_scale_gate_ok(3000)
    assert not full_scale_gate_ok(2999)


# -- §5.2 deadband collapse ---------------------------------------------------


def test_deadband_collapse_spec_example():
    """Spec example: 1520→0 and 1540→18 collapse to anchor (1540, 0)."""
    res = assemble_side(pts((1500, 0), (1520, 0), (1540, 18), (1560, 210), (1600, 460)))
    assert res.points[0] == (1540, 0)
    assert res.points[1] == (1560, 210)
    assert res.anchor_pwm == 1540
    assert not res.failed_points


def test_deadband_all_zero_keeps_anchor_only():
    res = assemble_side(pts((1500, 0), (1520, 12), (1540, -8)))
    assert res.points == [(1540, 0)]


def test_no_deadband_when_1500_moves():
    # 1500 measured zero is required upstream; if the foot is already
    # above the band there is no anchor collapse.
    res = assemble_side(pts((1500, 40), (1520, 90)))
    assert res.points == [(1500, 40), (1520, 90)]


# -- §5.3 PAVA + plateau collapse ----------------------------------------------


def test_pava_merges_non_monotonic():
    # 300 then 250 violates monotonicity: pooled into one point at the
    # higher pwm with the mean value.
    res = assemble_side(pts((1500, 0), (1560, 300), (1600, 250), (1650, 700)))
    assert res.points == [(1500, 0), (1600, 275), (1650, 700)]
    assert res.pava_merges == [(1560, 1600)]


def test_pava_is_strict():
    # equal neighbours merge too (strictly increasing requirement)
    res = assemble_side(pts((1500, 0), (1560, 300), (1600, 300)))
    assert res.points == [(1500, 0), (1600, 300)]


def test_pava_cascade_pools_to_one_block():
    res = assemble_side(pts((1500, 0), (1560, 500), (1600, 400), (1650, 300)))
    assert res.points == [(1500, 0), (1650, 400)]


def test_rounding_tie_repools():
    # 100.4 and 100.49 both round to 100: the tie must be pooled away,
    # keeping the higher pwm.
    res = assemble_side(pts((1500, 0), (1560, 100.4), (1600, 100.49)))
    assert res.points == [(1500, 0), (1600, 100)]


# -- §5.5 failed points ---------------------------------------------------------


def test_stall_and_range_failures_recorded():
    res = assemble_side(pts((1500, 0), (1560, 500), (1600, 5), (1650, 9000)))
    reasons = dict(res.failed_points)
    assert 1600 in reasons and "stall" in reasons[1600]
    assert 1650 in reasons and "8000" in reasons[1650]
    assert (1650, 9000) not in [p for p in res.points]


# -- §6 CRC + §7.1 merge ---------------------------------------------------------


def _empty() -> codec.CalTableFields:
    return build_write_fields(None, "left", [(1500, 0)])  # any valid table


def test_table_crc_matches_manual_pack():
    pwm_l = [1500, 1600] + [0] * 14
    cps_l = [0, 500] + [0] * 14
    zeros = [0] * 16
    expected = codec.crc16_ccitt_false(
        struct.pack("<16h", *pwm_l)
        + struct.pack("<16h", *cps_l)
        + struct.pack("<16h", *zeros)
        + struct.pack("<16h", *zeros)
    )
    assert table_crc(pwm_l, cps_l, zeros, zeros) == expected


def test_merge_preserves_other_side_byte_for_byte():
    right_pts = [(1500, 0), (1700, 1500), (2000, 4200)]
    base = build_write_fields(None, "right", right_pts)
    left_pts = [(1540, 0), (2000, 4100)]
    merged = build_write_fields(base, "left", left_pts)
    assert merged.n_right == base.n_right
    assert merged.pwm_r_us == base.pwm_r_us
    assert merged.cps_r == base.cps_r
    assert merged.n_left == 2
    assert merged.pwm_l_us[:2] == (1540, 2000)
    validate_table_fields(merged)  # merge must keep the CRC valid


def test_build_write_fields_rejects_bad_side():
    with pytest.raises(ValueError):
        build_write_fields(None, "middle", [(1500, 0)])


def test_arrays_from_points_overflow():
    from arlobot.cal.assembly import arrays_from_points

    with pytest.raises(ValueError):
        arrays_from_points([(1500 + i, i) for i in range(17)])


# -- forward prediction (§7.4) ----------------------------------------------------


def test_predict_cps_interpolates_and_clamps():
    table = [(1500, 0), (1600, 500), (2000, 4000)]
    assert predict_cps(table, 1550) == 250
    assert predict_cps(table, 1600) == 500
    assert predict_cps(table, 1400) == 0  # clamped low
    assert predict_cps(table, 2100) == 4000  # clamped high
    with pytest.raises(ValueError):
        predict_cps([], 1500)


# -- local mirror of the MCU validator (§6) ------------------------------------------

GOOD = build_write_fields(None, "left", [(1500, 0), (2000, 4000)])


def _replace(**kw):
    return codec.CalWriteTableFields(**{**GOOD.__dict__, **kw})


def test_validate_accepts_good_table():
    validate_table_fields(GOOD)


def test_validate_rejects_pwm_below_1500():
    pwm = list(GOOD.pwm_l_us)
    pwm[1] = 1499
    with pytest.raises(ValueError):
        validate_table_fields(_replace(pwm_l_us=tuple(pwm)))


def test_validate_rejects_non_monotonic_cps():
    cps = list(GOOD.cps_l)
    cps[1] = -5
    with pytest.raises(ValueError):
        validate_table_fields(_replace(cps_l=tuple(cps)))


def test_validate_rejects_bad_crc():
    with pytest.raises(ValueError):
        validate_table_fields(_replace(table_crc=GOOD.table_crc ^ 0xFFFF))
