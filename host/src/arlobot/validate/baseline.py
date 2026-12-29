"""baseline.py — sim-derived threshold baseline (X2 design §(c)).

Thresholds are not invented: they are the measured values of a full
profile run against the reference sim plant (see ``baseline/README.md``
for the exact generating command and provenance), multiplied by a
documented per-metric margin that absorbs host wall-clock windowing
jitter and modest board-to-board variation.

Baseline file schema (``baseline/baseline.json``)::

    {"schema": "arlo-validate-baseline-v0",
     "generated_utc": "...", "generator": "tools/gen_validate_baseline.py",
     "source_commit": "<git rev-parse HEAD>",
     "margin": {"<metric key>": 3.0, ...},
     "values": {"straight-fwd:v_rms_mps": 0.0123, ...}}

Metric keys are ``<profile>:<metric>``, e.g. ``straight-fwd:v_rms_mps``
or ``wheel-sweep-left:step3_rms_cps`` (sweep steps are numbered by
staircase position, not cps value, so keys stay stable across boards).
The stall rows are gated by the fixed STALL_FRACTION constant, not by a
baseline: a stall is always a failure.
"""

from __future__ import annotations

import json
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

BASELINE_SCHEMA = "arlo-validate-baseline-v0"

BASELINE_DIR = Path(__file__).parent / "baseline"
BASELINE_NAME = "baseline.json"
BASELINE_README = "README.md"

# Uniform 3x margin per metric: the sim plant is deterministic, so the
# margin only has to absorb host-side windowing (the steady window is
# cut on host wall-clock arrival, not board time) and small PID
# overshoot differences. Documented per metric in baseline/README.md.
DEFAULT_MARGIN = 3.0

# Absolute noise floors per metric (same units as the metric). The sim
# plant quantizes encoder ticks, so a straight drive wobbles θ by up to
# one tick step (±0.08°) depending on tick phase, and a zero baseline
# value must not become a zero threshold that any wobble trips. The floors
# sit above the quantization bound but far below any real tracking fault;
# ``threshold = max(value × margin, floor)``.
NOISE_FLOOR_BY_METRIC = {
    "v_rms_mps": 0.005,  # m/s — STATUS rate quantization at telem.status_hz
    "w_rms_rps": 0.02,  # rad/s
    "heading_drift_deg": 0.5,  # deg — encoder tick wobble ≤ 0.16° observed
    "hold_radius_m": 0.005,  # m — same tick wobble seen as pose jitter
}
NOISE_FLOOR_SWEEP_RMS_CPS = 5.0  # counts/s — SAMPLE quantization of one tick


def noise_floor_for(metric: str) -> float:
    """Absolute threshold floor for one metric name (no profile prefix)."""
    if metric in NOISE_FLOOR_BY_METRIC:
        return NOISE_FLOOR_BY_METRIC[metric]
    if metric.endswith("_rms_cps"):
        return NOISE_FLOOR_SWEEP_RMS_CPS
    return 0.0


class BaselineError(Exception):
    """Missing or malformed baseline file."""


@dataclass(frozen=True)
class Baseline:
    """Loaded baseline: raw measured values plus per-metric margins.

    ``values`` maps ``<profile>:<metric>`` keys to the sim-measured
    value; thresholds are ``value × margin`` at comparison time.
    """

    values: dict[str, float]
    margins: dict[str, float] = field(default_factory=dict)

    def threshold_for(self, key: str) -> float | None:
        """Baseline × margin (floored by NOISE_FLOOR_BY_METRIC) for one key.

        Returns None when the key is absent from the baseline.
        """
        if key not in self.values:
            return None
        threshold = float(self.values[key]) * float(
            self.margins.get(key, DEFAULT_MARGIN)
        )
        return max(threshold, noise_floor_for(key.split(":", 1)[1]))


def default_baseline_path() -> Path:
    return BASELINE_DIR / BASELINE_NAME


def load_baseline(path: Path | None = None) -> Baseline:
    """Load a baseline file; raises BaselineError when unusable."""
    p = path or default_baseline_path()
    try:
        doc = json.loads(p.read_text(encoding="utf-8"))
    except FileNotFoundError as exc:
        raise BaselineError(f"no baseline file at {p}") from exc
    except json.JSONDecodeError as exc:
        raise BaselineError(f"baseline {p} is not valid JSON: {exc}") from exc
    if doc.get("schema") != BASELINE_SCHEMA:
        raise BaselineError(f"{p}: unexpected schema {doc.get('schema')!r}")
    values = doc.get("values")
    if not isinstance(values, dict) or not values:
        raise BaselineError(f"{p}: no 'values' map")
    for key in values:
        if ":" not in key:
            raise BaselineError(f"{p}: bad metric key {key!r}")
    margins = doc.get("margin", {})
    return Baseline(
        values={k: float(v) for k, v in values.items()},
        margins={k: float(v) for k, v in margins.items()},
    )


def write_baseline(path: Path, values: dict[str, Any], *, source_commit: str) -> None:
    """Write a baseline document (used by tools/gen_validate_baseline.py)."""
    doc = {
        "schema": BASELINE_SCHEMA,
        "generated_utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
        "generator": "tools/gen_validate_baseline.py",
        "source_commit": source_commit,
        "margin": {k: DEFAULT_MARGIN for k in values},
        "values": values,
    }
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(doc, indent=2, sort_keys=True) + "\n", encoding="utf-8")


__all__ = [
    "BASELINE_NAME",
    "BASELINE_README",
    "BASELINE_SCHEMA",
    "DEFAULT_MARGIN",
    "NOISE_FLOOR_BY_METRIC",
    "Baseline",
    "BaselineError",
    "default_baseline_path",
    "load_baseline",
    "noise_floor_for",
    "write_baseline",
]
