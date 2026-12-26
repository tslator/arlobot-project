"""load_timeouts.py — shared load-scaled wall-clock helper for host tests.

Same pattern proven in ``test_bridge_sim.py`` (arlobot-rvs): tests that
race a real subprocess, a live socket, or a reader thread against fixed
wall-clock windows flake under full-suite / parallel-build load while
passing standalone. Every flaky window should be multiplied by
:func:`timeout_scale`, which only ever *widens* waits (clamped to
[1, 8]) — no assertion or protocol behavior is loosened, only the
patience before it expires.

Kept as a sibling module (like ``bridge_fakes``) so the load-sensitive
files share one measurement without importing a test module;
``test_bridge_sim.py`` keeps its own copy untouched (arlobot-87a).
"""

from __future__ import annotations

import os
import time

# Explicit override for the load-scaled timeouts (CI can pin it); see
# :func:`timeout_scale`.
_SCALE_ENV = "ARLOBOT_TEST_TIMEOUT_SCALE"

# Hard clamp: a broken measurement or a fat-fingered env var must never
# turn a flaky wait into an unbounded one.
_SCALE_MIN = 1.0
_SCALE_MAX = 8.0


def timeout_scale() -> float:
    """Wall-clock multiplier for every load-sensitive wait in a module.

    Two sources, in priority order:

    * ``ARLOBOT_TEST_TIMEOUT_SCALE`` — explicit override (clamped);
    * measured scheduler jitter — how far a 10 ms sleep actually
      overshoots (worst of 3 samples). Under heavy CI load the sleep
      alone overshoots, which is exactly the condition that starves
      fixed windows, so the windows widen with it.

    Clamped to [1, 8]: the multiplier may widen waits under load, never
    shrink them below nominal and never without bound.
    """
    raw = os.environ.get(_SCALE_ENV)
    if raw is not None and raw != "":
        try:
            value = float(raw)
        except ValueError as exc:
            raise ValueError(f"{_SCALE_ENV} must be a number, got {raw!r}") from exc
        return min(_SCALE_MAX, max(_SCALE_MIN, value))
    worst = _SCALE_MIN
    for _ in range(3):
        t0 = time.monotonic()
        time.sleep(0.01)
        worst = max(worst, (time.monotonic() - t0) / 0.01)
    return min(_SCALE_MAX, worst)
