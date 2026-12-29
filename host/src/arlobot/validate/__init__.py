"""validate — host-driven motion-validation profiles (X2, arlobot-5b5.2.2).

Six frozen motion profiles (straight/rotate/wheel-sweep in both
directions) are commanded over the frozen v0 protocol while ODOM,
STATUS, and SAMPLE telemetry is recorded per profile. Metrics compare
the board's own reported feedback against its commands; pass/fail
thresholds come from a committed sim-derived baseline
(:mod:`arlobot.validate.baseline`).

Public surface: :func:`run_validation` (drives an open LinkClient),
:func:`plan_profiles` (offline planning), the baseline loaders, and the
artifact helpers used by ``arlo validate run`` / ``arlo validate report``.
"""

from .artifacts import (
    RUN_SCHEMA,
    SUMMARY_NAME,
    SUMMARY_SCHEMA,
    load_summary,
    render_summary,
    summarize_verdict,
)
from .baseline import (
    Baseline,
    BaselineError,
    default_baseline_path,
    load_baseline,
    write_baseline,
)
from .profiles import PROFILE_NAMES, ProfileParams, plan_profiles
from .run import (
    EXIT_ABORT,
    EXIT_OK,
    EXIT_PRECONDITION,
    EXIT_REJECTED,
    EXIT_VALIDATION_FAIL,
    ValidateConfig,
    ValidateResult,
    run_validation,
)

__all__ = [
    "EXIT_ABORT",
    "EXIT_OK",
    "EXIT_PRECONDITION",
    "EXIT_REJECTED",
    "EXIT_VALIDATION_FAIL",
    "PROFILE_NAMES",
    "RUN_SCHEMA",
    "SUMMARY_NAME",
    "SUMMARY_SCHEMA",
    "Baseline",
    "BaselineError",
    "ProfileParams",
    "ValidateConfig",
    "ValidateResult",
    "default_baseline_path",
    "load_baseline",
    "load_summary",
    "plan_profiles",
    "render_summary",
    "run_validation",
    "summarize_verdict",
    "write_baseline",
]
