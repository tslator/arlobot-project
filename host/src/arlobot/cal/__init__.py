"""arlobot.cal — the ``arlo cal capture`` procedure (cal-capture-v0 §3–§9).

``ladder`` holds the frozen setpoint ladder and timing table,
``assembly`` the table-assembly rules (deadband collapse, PAVA, gates,
merge), ``artifacts`` the JSONL run record, and ``run`` the single-
threaded capture driver with the 20 Hz watchdog heartbeat.
"""

from .artifacts import ArtifactWriter, default_path
from .assembly import MeasuredPoint, SideAssembly, assemble_side, build_write_fields
from .ladder import LADDER_US, Timing
from .run import CaptureConfig, CaptureResult, run_capture

__all__ = [
    "LADDER_US",
    "ArtifactWriter",
    "CaptureConfig",
    "CaptureResult",
    "MeasuredPoint",
    "SideAssembly",
    "Timing",
    "assemble_side",
    "build_write_fields",
    "default_path",
    "run_capture",
]
