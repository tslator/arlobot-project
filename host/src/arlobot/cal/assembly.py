"""assembly.py — table assembly rules (cal-capture-v0 §5, §7.1–§7.2).

Pure functions over measured ladder points: deadband collapse (§5.2),
PAVA smoothing + plateau collapse (§5.3), the plausibility gates (§3 stop
anchor, §5.4 full scale, §5.5 per-point range/stall), the §6 table CRC,
single-wheel merge, and forward prediction for the validation spin.

No I/O and no link access here — the driver in ``run.py`` sequences these
against the board and records verdicts in the artifact.
"""

from __future__ import annotations

import struct
from dataclasses import dataclass, field
from itertools import pairwise

from arlobot.gen import codec

from .ladder import (
    FULL_SCALE_MIN_CPS,
    LADDER_US,
    STOP_GATE_CPS,
    is_measured_zero,
)

MAX_POINTS = 16
CPS_MIN, CPS_MAX = 0, 8000
PWM_MIN, PWM_MAX = 1500, 2000


@dataclass
class MeasuredPoint:
    """One settled ladder point: pwm setpoint and aggregated median."""

    pwm_us: int
    median_cps: float


@dataclass
class SideAssembly:
    """Assembled one side of the table plus every gate verdict (§5)."""

    points: list[tuple[int, int]]  # stored (pwm_us, cps), strictly monotonic
    anchor_pwm: int  # deadband anchor pwm_z stored with cps 0
    pava_merges: list[tuple[int, ...]] = field(default_factory=list)
    failed_points: list[tuple[int, str]] = field(default_factory=list)
    full_scale_ok: bool = True


def point_failure_reason(
    pwm_us: int, median_cps: float, deadband_run: bool
) -> str | None:
    """§5.5 per-point implausibility: None if the point is usable.

    Range: cps in [0, 8000], except that the §5.2 zero band (|median| <=
    30) is always usable (it collapses to the anchor). A point clearly
    above the deadband (the run already ended) measuring ~0 is a stall.
    """
    if median_cps > CPS_MAX:
        return f"cps {median_cps} above 8000"
    if median_cps < 0 and not is_measured_zero(median_cps):
        return f"cps {median_cps} below 0"
    if not deadband_run and is_measured_zero(median_cps):
        return f"stall: {median_cps} cps above the deadband"
    return None


def stop_gate_ok(median_cps_at_1500: float) -> bool:
    """§3: the run fails immediately if |median| > 30 cps at 1500."""
    return abs(median_cps_at_1500) <= STOP_GATE_CPS


def full_scale_gate_ok(median_cps_at_2000: float) -> bool:
    """§5.4: the 2000 µs point must measure >= 3000 cps."""
    return median_cps_at_2000 >= FULL_SCALE_MIN_CPS


def _pava(values: list[float]) -> list[tuple[float, int]]:
    """Pool-adjacent-violators with strict merging.

    Returns blocks ``(pooled_mean, count)``; merging on ``>=`` makes
    adjacent block means strictly increasing, so plateau collapse keeps
    the table strictly monotonic after rounding.
    """
    blocks: list[list[float]] = []
    for v in values:
        blocks.append([v])
        while len(blocks) > 1:
            a, b = blocks[-2], blocks[-1]
            if sum(a) / len(a) >= sum(b) / len(b):
                blocks[-2] = a + b
                blocks.pop()
            else:
                break
    return [(sum(b) / len(b), len(b)) for b in blocks]


def assemble_side(points: list[MeasuredPoint]) -> SideAssembly:
    """Apply §5.2–§5.5 to one wheel's settled ladder points.

    ``points`` must cover the ladder in ascending pwm order (the driver
    guarantees this; the 1500 stop gate has already passed).
    """
    ordered = sorted(points, key=lambda p: p.pwm_us)
    failed: list[tuple[int, str]] = []

    # §5.2 deadband run: contiguous measured-zero points from the foot.
    run_end = 0
    for i, p in enumerate(ordered):
        if is_measured_zero(p.median_cps):
            run_end = i + 1
        else:
            break
    anchor_pwm = ordered[run_end - 1].pwm_us if run_end else ordered[0].pwm_us

    # §5.5 stall/range checks on everything after the deadband run.
    tail: list[MeasuredPoint] = []
    for p in ordered[run_end:]:
        reason = point_failure_reason(p.pwm_us, p.median_cps, deadband_run=False)
        if reason is not None:
            failed.append((p.pwm_us, reason))
        else:
            tail.append(p)

    # §5.3 PAVA on the post-anchor cps series (the anchor 0 < first tail
    # value by construction, so it never pools across the anchor).
    pooled = _pava([p.median_cps for p in tail])
    merges: list[tuple[int, ...]] = []
    stored: list[tuple[int, int]] = [(anchor_pwm, 0)] if run_end else []
    idx = 0
    for mean, count in pooled:
        group = tail[idx : idx + count]
        idx += count
        if count > 1:
            merges.append(tuple(p.pwm_us for p in group))
        # Plateau collapse: keep the highest pwm of the plateau (§5.2
        # precedent), with the pooled mean rounded into the int domain.
        stored.append((group[-1].pwm_us, round(mean)))

    # Rounding can tie adjacent values; re-pool those (keeps strictness,
    # again keeping the higher pwm).
    changed = True
    while changed:
        changed = False
        for i in range(len(stored) - 1):
            if stored[i + 1][1] <= stored[i][1]:
                pwm = stored[i + 1][0]
                val = max(stored[i][1], stored[i + 1][1])
                merges.append((stored[i][0], pwm))
                stored[i] = (pwm, val)
                stored.pop(i + 1)
                changed = True
                break

    full_ok = True
    if ordered and ordered[-1].pwm_us == LADDER_US[-1]:
        full_ok = full_scale_gate_ok(ordered[-1].median_cps)
    return SideAssembly(
        points=stored,
        anchor_pwm=anchor_pwm,
        pava_merges=merges,
        failed_points=failed,
        full_scale_ok=full_ok,
    )


def arrays_from_points(points: list[tuple[int, int]]) -> tuple[list[int], list[int]]:
    """Pad an assembled point list to the fixed 16-entry wire arrays."""
    if len(points) > MAX_POINTS:
        raise ValueError(f"{len(points)} points exceed the 16-point table")
    pwm = [p for p, _ in points] + [0] * (MAX_POINTS - len(points))
    cps = [c for _, c in points] + [0] * (MAX_POINTS - len(points))
    return pwm, cps


def table_crc(
    pwm_l: list[int], cps_l: list[int], pwm_r: list[int], cps_r: list[int]
) -> int:
    """§6: CRC-16/CCITT-FALSE over the four 16-entry i16 LE arrays."""
    buf = b"".join(struct.pack("<16h", *a) for a in (pwm_l, cps_l, pwm_r, cps_r))
    return codec.crc16_ccitt_false(buf)


def build_write_fields(
    existing: codec.CalTableFields | None,
    side: str,
    points: list[tuple[int, int]],
) -> codec.CalWriteTableFields:
    """§7.1 merge: replace one side of ``existing`` (or an empty table)
    with the captured points; the other side is preserved byte-for-byte.
    The embedded CRC is recomputed over the combined arrays.
    """
    base = existing
    if base is None:
        base = codec.CalTableFields(
            n_left=0,
            n_right=0,
            reserved=(0, 0),
            pwm_l_us=(0,) * MAX_POINTS,
            cps_l=(0,) * MAX_POINTS,
            pwm_r_us=(0,) * MAX_POINTS,
            cps_r=(0,) * MAX_POINTS,
            table_crc=0,
        )
    pwm, cps = arrays_from_points(points)
    n = len(points)
    if side == "left":
        n_l, pwm_l, cps_l = n, pwm, cps
        n_r, pwm_r, cps_r = base.n_right, list(base.pwm_r_us), list(base.cps_r)
    elif side == "right":
        n_l, pwm_l, cps_l = base.n_left, list(base.pwm_l_us), list(base.cps_l)
        n_r, pwm_r, cps_r = n, pwm, cps
    else:
        raise ValueError(f"side must be 'left' or 'right', got {side!r}")
    return codec.CalWriteTableFields(
        n_left=n_l,
        n_right=n_r,
        reserved=tuple(base.reserved),
        pwm_l_us=tuple(pwm_l),
        cps_l=tuple(cps_l),
        pwm_r_us=tuple(pwm_r),
        cps_r=tuple(cps_r),
        table_crc=table_crc(pwm_l, cps_l, pwm_r, cps_r),
    )


def predict_cps(points: list[tuple[int, int]], pwm_us: int) -> float:
    """Forward linear interpolation of a stored (pwm → cps) curve.

    Used by the §7.4 validation spin. Clamped outside the point range.
    """
    if not points:
        raise ValueError("cannot predict from an empty table")
    if pwm_us <= points[0][0]:
        return float(points[0][1])
    if pwm_us >= points[-1][0]:
        return float(points[-1][1])
    for (p0, c0), (p1, c1) in pairwise(points):
        if p0 <= pwm_us <= p1:
            if p1 == p0:
                return float(c1)
            frac = (pwm_us - p0) / (p1 - p0)
            return c0 + frac * (c1 - c0)
    raise AssertionError("unreachable: pwm inside bracketed range")


def validate_table_fields(fields: codec.CalTableFields) -> None:
    """Local mirror of the MCU §6 validator (pre-write self-check).

    Raises ValueError on anything the MCU would NACK: range, strict
    monotonicity of both arrays per side, and the embedded CRC.
    """
    for name, n, pwm, cps in (
        ("left", fields.n_left, fields.pwm_l_us, fields.cps_l),
        ("right", fields.n_right, fields.pwm_r_us, fields.cps_r),
    ):
        if not 0 <= n <= MAX_POINTS:
            raise ValueError(f"{name}: n={n} out of range")
        for i in range(n):
            if not PWM_MIN <= pwm[i] <= PWM_MAX:
                raise ValueError(f"{name}: pwm[{i}]={pwm[i]} outside [1500, 2000]")
            if not CPS_MIN <= cps[i] <= CPS_MAX:
                raise ValueError(f"{name}: cps[{i}]={cps[i]} outside [0, 8000]")
            if i and (pwm[i] <= pwm[i - 1] or cps[i] <= cps[i - 1]):
                raise ValueError(f"{name}: arrays not strictly monotonic at {i}")
    expected = table_crc(
        list(fields.pwm_l_us),
        list(fields.cps_l),
        list(fields.pwm_r_us),
        list(fields.cps_r),
    )
    if expected != fields.table_crc:
        raise ValueError(
            f"table_crc {fields.table_crc:#06x} != computed {expected:#06x}"
        )
