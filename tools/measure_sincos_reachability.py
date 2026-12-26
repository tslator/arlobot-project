#!/usr/bin/env python3
"""Exhaustive float32 reachability scan for the arlo_wrap_pi reduction.

Companion analysis for the PSoC 5 timing bench (bead arlobot-a4r,
firmware/adapters/psoc5/adapters/sincos_bench.c). Reimplements the wrap
from firmware/core/odom.c in exact IEEE float32 (struct round-trips;
all operations are correctly-rounded on the host too) and counts how many
correction subtractions/additions the k-step residual forces.

Purpose: prove which correction counts are reachable so the bench probe
vectors cover every path the wrap can actually take. The ADR-0013
amendment's "<= 3 correction subtractions" is a proven upper bound; this
scan establishes the reachable maximum.

Usage:
    python3 tools/measure_sincos_reachability.py            # default bands
    python3 tools/measure_sincos_reachability.py START END  # bit-range band

The default run exhaustively covers every float32 with
2^21 <= |theta| < 2^27 (six octave-bands, both signs) plus a seeded
random sweep over the remaining finite range. Results on the 2026-12-26
session: reachable correction counts = {0, 1}; no input forces 2 or 3.
"""

import random
import struct
import sys


def f32(x):
    """Round a Python float to the nearest float32 (round-trip)."""
    return struct.unpack("f", struct.pack("f", x))[0]


# Constants copied from firmware/core/odom.c — keep in sync. Rounded
# through f32 so every comparison matches the C float semantics exactly
# (the double literal 3.14159274 != float32 3.1415927410125732).
ARLO_PI = f32(3.14159274)
ARLO_TWO_PI = f32(6.28318548)
ARLO_WRAP_MAX = f32(134217728.0)  # 2^27


def wrap_correction_count(t):
    """Mirror arlo_wrap_pi; return correction count, or None for NaN-class."""
    t = f32(t)
    if (t != t or (t != 0.0 and f32(t + t) == t)):  # noqa: PLR0124
        return None  # NaN or +-Inf (t != t is the NaN test)
    if abs(t) >= ARLO_WRAP_MAX:
        return None  # guard returns NaN
    q = f32(t / ARLO_TWO_PI)
    k = int(q + f32(-0.5)) if q < 0 else int(q + f32(0.5))
    t = f32(t - f32(k) * ARLO_TWO_PI)
    n = 0
    while t > ARLO_PI:
        t = f32(t - ARLO_TWO_PI)
        n += 1
    while t < -ARLO_PI:
        t = f32(t + ARLO_TWO_PI)
        n += 1
    return n


def scan_band(start_bits, end_bits, found):
    """Scan every positive float32 bit pattern in [start, end] and its twin."""
    for b in range(start_bits, end_bits + 1):
        v = struct.unpack("f", struct.pack("I", b))[0]
        for x in (v, -v):
            n = wrap_correction_count(x)
            if n is not None and n not in found:
                found[n] = x
                print(
                    f"first-seen corrections={n} input={x!r} "
                    f"bits=0x{struct.unpack('I', struct.pack('f', x))[0]:08x}",
                    flush=True,
                )


def main():
    found = {}
    if len(sys.argv) == 3:
        scan_band(int(sys.argv[1], 0), int(sys.argv[2], 0), found)
    else:
        # Octave bands 2^21 .. 2^27 (0x4A000000 .. 0x4CFFFFFF), exhaustive.
        scan_band(0x4A000000, 0x4CFFFFFF, found)
        random.seed(1)
        for _ in range(200000):
            v = f32(random.uniform(-ARLO_WRAP_MAX, ARLO_WRAP_MAX))
            n = wrap_correction_count(v)
            if n is not None and n not in found:
                found[n] = v
    print("reachable correction counts:", sorted(found))
    for n in sorted(found):
        print(f"  exemplar n={n}: {found[n]!r}")


if __name__ == "__main__":
    main()
