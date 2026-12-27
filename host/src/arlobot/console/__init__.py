"""arlobot.console — framework-agnostic console core (no Textual imports).

The console front end (a future Textual/CLI UI) never touches the link
directly; it drives :class:`~arlobot.console.session.ConsoleSession` and
reads :class:`~arlobot.console.telemetry.TelemetryStore`:

* :class:`~arlobot.console.session.ConsoleSession` — owns transport +
  ``LinkClient``: ``connect()`` runs the HELLO gate, one reader thread
  pumps ``client.poll()`` into the store, commands serialize through a
  FIFO (window-1), ``ESTOP`` preempts via a priority slot, and
  ``CMD_VEL`` uses a latest-value drop-intermediate slot (teleop is
  state, not events);
* :class:`~arlobot.console.telemetry.TelemetryStore` — lock-guarded
  latest STATUS, STATUS-cadence frame rate, last-frame stamp with the
  frozen 500 ms link-loss flag (same constant as the bridge
  supervisor), and the last PONG RTT;
* :class:`~arlobot.console.events.ConsoleEvent` — the callback stream:
  connected / disconnected / link-lost / status-updated /
  command-result.

``clock`` is injected per the existing link convention (design §3).
"""

from .events import ConsoleEvent, ConsoleEventKind, EventRegistry
from .pose import Pose, PoseEstimator
from .session import DEFAULT_POLL_TIMEOUT_S, ConsoleNotConnectedError, ConsoleSession
from .telemetry import LINK_LOSS_S, TelemetrySnapshot, TelemetryStore
from .verbs import (
    CmdResult,
    EstopResult,
    MissingReply,
    ModeResult,
    NackRejected,
    PingResult,
    StatusResult,
    assert_estop,
    clear_estop,
    hello_info,
    run_cmd,
    run_ping,
    set_mode,
    stream_status,
)

__all__ = [
    "DEFAULT_POLL_TIMEOUT_S",
    "LINK_LOSS_S",
    "CmdResult",
    "ConsoleEvent",
    "ConsoleEventKind",
    "ConsoleNotConnectedError",
    "ConsoleSession",
    "EstopResult",
    "EventRegistry",
    "MissingReply",
    "ModeResult",
    "NackRejected",
    "PingResult",
    "Pose",
    "PoseEstimator",
    "StatusResult",
    "TelemetrySnapshot",
    "TelemetryStore",
    "assert_estop",
    "clear_estop",
    "hello_info",
    "run_cmd",
    "run_ping",
    "set_mode",
    "stream_status",
]
