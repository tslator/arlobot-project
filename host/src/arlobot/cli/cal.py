"""``arlo cal capture`` — CLI glue over :mod:`arlobot.cal.run` (design §4).

Parses nothing itself: ``cli.main`` owns the parser and connection; this
verb maps flags to a :class:`CaptureConfig`, runs the procedure on the
already-HELLO-gated client, and returns the cal §9 exit class.
"""

from __future__ import annotations

from pathlib import Path

from arlobot.cal import CaptureConfig, Timing, run_capture
from arlobot.link import LinkClient


def capture(
    client: LinkClient,
    wheels: str,
    out: str | None,
    dry_run: bool,
    assume_yes: bool,
    dwell_ms: int | None,
    pack_state: str | None = None,
) -> int:
    """Run one capture session; returns the frozen §9 exit code (0–5)."""
    timing = Timing()
    if dwell_ms is not None:
        timing = timing.scaled(dwell_ms)
    config = CaptureConfig(
        wheels=wheels,
        timing=timing,
        out_path=Path(out) if out else None,
        dry_run=dry_run,
        assume_yes=assume_yes,
        pack_state=pack_state,
    )
    result = run_capture(client, config)
    return result.exit_code
