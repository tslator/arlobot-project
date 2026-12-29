"""arlobot.link — link client library (repo-plan-v0 §7 H0).

Framing, session, and retry over the TCP and pyserial transports, with
``flock`` port ownership per protocol §2 and ADR-0026:

* :mod:`~arlobot.link.framing` — streaming COBS framer with §1.3 desync
  recovery;
* :mod:`~arlobot.link.transports` — byte-stream bindings: TCP (sim),
  bridge relay, CDC serial (pyserial + ``flock``; contention raises
  :class:`PortBusyError` — "port busy — use --via-bridge", exit class 5);
* :mod:`~arlobot.link.session` — the window-1 ``LinkClient`` (HELLO gate,
  seq counter, ACK/NACK retries) and the ADR-0020 reconnect backoff.
"""

from .framing import BYTE_GAP_FLUSH_S, FrameFramer, encode_frame
from .session import (
    PROTOCOL_MAJOR,
    PROTOCOL_MINOR,
    AckTimeoutError,
    CommandResult,
    LinkClient,
    LinkError,
    LinkFaultError,
    VersionMismatchError,
    backoff_delays,
    connect_with_backoff,
)
from .transports import (
    LinkLost,
    PortBusyError,
    ReadTimeout,
    SerialTransport,
    TcpTransport,
    Transport,
    TransportError,
    connect_relay,
    resolve_by_id_path,
)

__all__ = [
    "BYTE_GAP_FLUSH_S",
    "PROTOCOL_MAJOR",
    "PROTOCOL_MINOR",
    "AckTimeoutError",
    "CommandResult",
    "FrameFramer",
    "LinkClient",
    "LinkError",
    "LinkFaultError",
    "LinkLost",
    "PortBusyError",
    "ReadTimeout",
    "SerialTransport",
    "TcpTransport",
    "Transport",
    "TransportError",
    "VersionMismatchError",
    "backoff_delays",
    "connect_relay",
    "connect_with_backoff",
    "encode_frame",
    "resolve_by_id_path",
]
