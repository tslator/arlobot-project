"""Unit tests for the ladder + timing module (cal-capture-v0 §3–§4)."""

from __future__ import annotations

import pytest
from arlobot.cal.ladder import (
    LADDER_US,
    SETTLE_ABS_FLOOR_CPS,
    Timing,
    is_measured_zero,
    is_settled,
    median,
    settle_threshold,
    stddev,
)


def test_ladder_is_frozen_14_points():
    assert LADDER_US[0] == 1500
    assert LADDER_US[-1] == 2000
    assert len(LADDER_US) == 14
    assert list(LADDER_US) == sorted(set(LADDER_US))
    # dense across the deadband: 20 µs steps up to 1600, then 50 µs steps
    assert LADDER_US[:6] == (1500, 1520, 1540, 1560, 1580, 1600)
    assert LADDER_US[6:] == (1650, 1700, 1750, 1800, 1850, 1900, 1950, 2000)


def test_timing_defaults_are_frozen_table():
    t = Timing()
    assert (t.discard_ms, t.window_ms, t.extension_ms, t.retries) == (700, 800, 2500, 1)
    assert t.nominal_ms == 1500


def test_timing_scaled_keeps_discard_proportional():
    t = Timing().scaled(400)
    assert t.window_ms == 400
    assert t.discard_ms == 350  # 700/800 of 400
    # extension and retries are fixed (§8)
    assert t.extension_ms == 2500
    assert t.retries == 1


def test_timing_scaled_floor():
    assert Timing().scaled(1).discard_ms >= 1


def test_median_odd_even():
    assert median([3, 1, 2]) == 2
    assert median([4, 1, 3, 2]) == 2.5
    with pytest.raises(ValueError, match="^median of empty sample list$"):
        median([])


def test_stddev_population():
    assert stddev([2, 2, 2]) == 0
    assert stddev([1, 3]) == pytest.approx(1.0)
    with pytest.raises(ValueError, match="^stddev of empty sample list$"):
        stddev([])


def test_settle_threshold_floor_and_relative():
    # below 1500 cps the 30-cps floor dominates
    assert settle_threshold(1000) == SETTLE_ABS_FLOOR_CPS
    # above it, 2 % of |median| dominates
    assert settle_threshold(2000) == pytest.approx(40)
    assert settle_threshold(-2000) == pytest.approx(40)


def test_is_settled_needs_samples():
    vals = [100.0 + (i % 2) for i in range(9)]
    assert not is_settled(vals, 100.0)  # 9 samples: below the minimum
    vals.append(101.0)
    assert is_settled(vals, 100.0)  # 10 samples, stddev ~0.5 < 30


def test_is_settled_short_tail_adaptation():
    # a short --dwell-ms window settles on its whole (>= 10) tail
    vals = [500.0 + (i % 2) for i in range(15)]
    assert is_settled(vals, 500.0)
    assert not is_settled(vals[:9], 500.0)


def test_is_settled_rejects_noisy_tail():
    vals = [100.0 + (50 if i % 2 else -50) for i in range(30)]
    assert not is_settled(vals, 100.0)


def test_zero_band_boundary():
    assert is_measured_zero(30.0)
    assert is_measured_zero(-30.0)
    assert not is_measured_zero(30.1)
    assert not is_measured_zero(-30.1)
