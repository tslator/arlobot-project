"""arlobot.bridge — ROS-free bridge core (bead B1; design ros-bridge-deployment).

The bridge owns the MCU link on behalf of the ROS graph: ``flock`` port
ownership, ``HELLO`` + B6 session hygiene, a session-blind raw-COBS relay
for console clients, the 500 ms link-loss fail-safe (zero ``cmd_vel``
once + stale status), and the v0.6 reconnect policy (backoff 0.5→1→2 s
cap 5 s, re-flock + re-HELLO + B6 re-apply, no replay).

``rclpy`` is never imported here (plan D5/D11): the B2 node wraps this
core and implements :class:`~arlobot.bridge.sink.BridgeSink` with real
publishers. Entry point: ``python -m arlobot.bridge`` (``arlo-bridge``).
"""

from .b6 import B6Error, B6Session, apply_b6, read_status_hz, restore_b6
from .relay import RelayServer
from .sink import BridgeSink, NullSink, RecordingSink
from .supervisor import LINK_LOSS_S, STALE_STATUS_PERIOD_S, BridgeSupervisor, LinkState

__all__ = [
    "LINK_LOSS_S",
    "STALE_STATUS_PERIOD_S",
    "B6Error",
    "B6Session",
    "BridgeSink",
    "BridgeSupervisor",
    "LinkState",
    "NullSink",
    "RecordingSink",
    "RelayServer",
    "apply_b6",
    "read_status_hz",
    "restore_b6",
]
