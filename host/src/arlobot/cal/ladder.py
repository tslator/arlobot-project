"""ladder.py — setpoint ladder + step timing (cal-capture-v0 §3–§4).

The frozen 14-point ladder and the frozen timing table live here so the
driver, the dry-run preview, and the tests all read one source of truth.
``Timing.scaled`` implements ``--dwell-ms``: the sample window becomes the
requested dwell and the transient discard stays proportional (700/800 of
the window), everything else fixed (§8).
"""

from __future__ import annotations

from dataclasses import dataclass

# §3: fixed 14-point ladder per motor, µs PWM (1500 = stop anchor point).
LADDER_US: tuple[int, ...] = (
    1500,
    1520,
    1540,
    1560,
    1580,
    1600,
    1650,
    1700,
    1750,
    1800,
    1850,
    1900,
    1950,
    2000,
)

# §4 frozen timing table (milliseconds unless noted).
DISCARD_MS = 700
WINDOW_MS = 800
SETTLE_TAIL_SAMPLES = 30
# A dwell shorter than 30 samples (``--dwell-ms`` below ~600 ms at 50 Hz)
# settles on its whole window, but never on fewer than this many samples.
SETTLE_MIN_SAMPLES = 10
SETTLE_ABS_FLOOR_CPS = 30
SETTLE_REL_FRACTION = 0.02
SETTLE_EXTENSION_MS = 2500
POINT_RETRIES = 1
# §3/§5.2: the shared zero band — |median| <= 30 cps is "measured zero".
ZERO_BAND_CPS = 30
# §3: the 1500-point stop-anchor gate (same 30-cps floor).
STOP_GATE_CPS = 30
# §5.4: full-scale plausibility gate at the 2000 µs point.
FULL_SCALE_MIN_CPS = 3000
# §4 watchdog discipline: RAW_MOTOR heartbeat at a fixed 20 Hz.
HEARTBEAT_HZ = 20
HEARTBEAT_MS = 1000 // HEARTBEAT_HZ
# §6: link-loss abort threshold (no telemetry for > 500 ms).
LINK_SILENCE_ABORT_MS = 500
# §7.4: validation-spin setpoints and tolerance.
SPIN_POINTS_US: tuple[int, ...] = (1600, 1750, 1950)
SPIN_DWELL_MS = 2000
SPIN_TOL_REL = 0.05
SPIN_TOL_ABS_CPS = 75


@dataclass(frozen=True)
class Timing:
    """Per-point timing (ms). Defaults are the frozen §4 values."""

    discard_ms: int = DISCARD_MS
    window_ms: int = WINDOW_MS
    extension_ms: int = SETTLE_EXTENSION_MS
    retries: int = POINT_RETRIES

    @property
    def nominal_ms(self) -> int:
        """Discard + window: the time one settled point costs."""
        return self.discard_ms + self.window_ms

    def scaled(self, dwell_ms: int) -> Timing:
        """``--dwell-ms`` scaling: window := dwell, discard stays
        proportional (700/800 of the window); extension/retries fixed."""
        discard = round(dwell_ms * self.discard_ms / self.window_ms)
        return Timing(discard_ms=max(1, discard), window_ms=dwell_ms)


def median(values: list[float]) -> float:
    """Median of a non-empty sample list (§4 aggregation)."""
    if not values:
        raise ValueError("median of empty sample list")
    s = sorted(values)
    n = len(s)
    if n % 2:
        return float(s[n // 2])
    return (s[n // 2 - 1] + s[n // 2]) / 2.0


def stddev(values: list[float]) -> float:
    """Population stddev of a non-empty sample list (§4 settling gate)."""
    if not values:
        raise ValueError("stddev of empty sample list")
    mean = sum(values) / len(values)
    return (sum((x - mean) ** 2 for x in values) / len(values)) ** 0.5


def settle_threshold(median_cps: float) -> float:
    """§4 settling gate threshold: max(2 % of |median|, 30 cps)."""
    return max(SETTLE_REL_FRACTION * abs(median_cps), SETTLE_ABS_FLOOR_CPS)


def is_settled(tail: list[float], median_cps: float) -> bool:
    """stddev over the last SETTLE_TAIL_SAMPLES < threshold (§4). A tail
    shorter than 30 samples (short ``--dwell-ms``) uses its whole length,
    down to SETTLE_MIN_SAMPLES."""
    tail = tail[-SETTLE_TAIL_SAMPLES:]
    if len(tail) < SETTLE_MIN_SAMPLES:
        return False
    return stddev(tail) < settle_threshold(median_cps)


def is_measured_zero(median_cps: float) -> bool:
    """§5.2 zero band: |median| <= 30 cps."""
    return abs(median_cps) <= ZERO_BAND_CPS
