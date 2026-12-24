"""arlobot.tui — the Textual operator console (a4u.5 skeleton).

Optional extra (``pip install arlobot[tui]``): importing this package
requires ``textual``; the core distribution stays pyserial-only.

The skeleton wires the committed framework-agnostic console core
(:mod:`arlobot.console`) into a Textual app:

* :class:`~arlobot.tui.app.ConsoleApp` — three-pane layout (header /
  console column / status-over-top-down stack / keymap footer) driving a
  :class:`~arlobot.console.ConsoleSession`; the blocking connect runs in
  a Textual thread worker and reader-thread events are forwarded with
  ``post_message``, so the UI thread never touches ``LinkClient``;
* :class:`~arlobot.tui.status.StatusPane` — reactive TelemetryStore view
  (mode, ESTOP/FW-fault latches, v/w sparklines, uptime, pkt/resync,
  link-health dot + last-frame age);
* :func:`~arlobot.tui.keys.kbd` — Rich-markup escape for bracketed key
  hints (the footer keymap).
"""

from .app import ConsoleApp, ConsoleEventMessage, LinkFailedMessage, build_parser, main
from .keys import kbd
from .status import StatusPane, mode_name, sparkline

__all__ = [
    "ConsoleApp",
    "ConsoleEventMessage",
    "LinkFailedMessage",
    "StatusPane",
    "build_parser",
    "kbd",
    "main",
    "mode_name",
    "sparkline",
]
