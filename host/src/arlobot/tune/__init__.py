"""arlobot.tune — the ``arlo tune`` PID tuning workflow (X1 design).

``fit`` holds the FOPDT input-error fit and Ziegler–Nichols PI synthesis,
``artifacts`` the run-dir artifact family (capture.jsonl / proposal.json /
apply.json), ``run`` the capture driver on the SAMPLE stream, and
``apply`` the two-gated proposal apply with snapshot rollback.
"""

from .apply import ApplyResult, apply_proposal, rollback_from_snapshot
from .artifacts import (
    APPLY_NAME,
    CAPTURE_NAME,
    PROPOSAL_NAME,
    default_dir,
    load_capture_header,
    load_capture_samples,
    read_json,
    write_json,
)
from .fit import FopdtFit, PiProposal, fit_fopdt, iae, zn_pi_synthesis
from .run import CaptureConfig, CaptureResult, run_capture

__all__ = [
    "APPLY_NAME",
    "CAPTURE_NAME",
    "PROPOSAL_NAME",
    "ApplyResult",
    "CaptureConfig",
    "CaptureResult",
    "FopdtFit",
    "PiProposal",
    "apply_proposal",
    "default_dir",
    "fit_fopdt",
    "iae",
    "load_capture_header",
    "load_capture_samples",
    "read_json",
    "rollback_from_snapshot",
    "run_capture",
    "write_json",
    "zn_pi_synthesis",
]
