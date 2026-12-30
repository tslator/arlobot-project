"""``arlo validate`` — CLI glue over :mod:`arlobot.validate` (X2 design §(c)).

``run`` executes on the already-HELLO-gated client like the cal/tune
verbs; ``report`` is offline (reads a run dir, opens no link), so
``cli.main`` dispatches it before connecting.
"""

from __future__ import annotations

import json
import sys
from pathlib import Path

from arlobot.link import LinkClient
from arlobot.validate import artifacts
from arlobot.validate import baseline as baseline_mod
from arlobot.validate.profiles import PROFILE_NAMES
from arlobot.validate.run import (
    EXIT_OK,
    EXIT_PRECONDITION,
    EXIT_VALIDATION_FAIL,
    ValidateConfig,
    run_validation,
)


def run(
    client: LinkClient,
    profile: str,
    out: str | None,
    speed_scale: float,
) -> int:
    """Run validation profiles; returns the exit class (0/3/4/5/6).

    Thresholds always come from the committed sim baseline: a missing or
    broken baseline is a precondition failure, never a silent
    thresholds-off run (the baseline generator drives
    :func:`run_validation` directly for that).
    """
    if not 0.0 < speed_scale <= 1.0:
        print(
            f"arlo: error: --speed-scale must be in (0, 1] (it only scales"
            f" commands down), got {speed_scale}"
        )
        return EXIT_PRECONDITION
    try:
        baseline = baseline_mod.load_baseline()
    except baseline_mod.BaselineError as exc:
        print(f"arlo: error: {exc}", file=sys.stderr)
        return EXIT_PRECONDITION
    config = ValidateConfig(
        profiles=("all",) if profile == "all" else (profile,),
        speed_scale=speed_scale,
        out_dir=Path(out) if out else None,
        baseline=baseline,
    )
    result = run_validation(client, config)
    print(result.message)
    if result.summary is not None:
        for line in artifacts.render_summary(result.summary):
            print(line)
    return result.exit_code


def report(run_dir: str) -> int:
    """Re-render a run dir's summary table (offline).

    Exit class mirrors ``run``: 0 when nothing FAILED (PASS or MEASURED
    rows), 6 when any profile FAILED or the run was INCOMPLETE (a metric
    lacked a baseline threshold), 5 for a missing/broken run dir.
    """
    try:
        summary = artifacts.load_summary(Path(run_dir))
    except (FileNotFoundError, json.JSONDecodeError, OSError) as exc:
        print(f"arlo: error: cannot read {run_dir}: {exc}", file=sys.stderr)
        return EXIT_PRECONDITION
    for line in artifacts.render_summary(summary):
        print(line)
    verdict = artifacts.summarize_verdict(summary)
    return EXIT_VALIDATION_FAIL if verdict in ("FAIL", "INCOMPLETE") else EXIT_OK


__all__ = ["PROFILE_NAMES", "report", "run"]
