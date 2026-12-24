"""events.py — the console event callback registry (framework-agnostic).

A :class:`ConsoleEvent` is one observation on the link: connection
lifecycle, the link-loss flag, a decoded STATUS, or a command result.
Subscribers are plain callables invoked **on the reader thread**, so
they must be thread-safe and must not block (UI toolkits should marshal
onto their own loop). A callback that raises is swallowed and reported
through ``on_error`` so one bad subscriber cannot kill the reader.
"""

from __future__ import annotations

import threading
from collections.abc import Callable
from dataclasses import dataclass
from enum import Enum, auto


class ConsoleEventKind(Enum):
    """The five observation classes the console surface reports."""

    CONNECTED = auto()
    DISCONNECTED = auto()
    LINK_LOST = auto()
    STATUS_UPDATED = auto()
    COMMAND_RESULT = auto()


@dataclass(frozen=True)
class ConsoleEvent:
    """One event on the console stream.

    ``payload`` is kind-dependent: HELLO_ACK for CONNECTED, a reason
    string for DISCONNECTED, ``None`` for LINK_LOST, ``StatusFields``
    for STATUS_UPDATED, and a :class:`~arlobot.link.CommandResult` for
    COMMAND_RESULT.
    """

    kind: ConsoleEventKind
    payload: object = None


class EventRegistry:
    """Thread-safe subscriber list used by :class:`ConsoleSession`."""

    def __init__(
        self,
        *,
        on_error: Callable[[BaseException], None] = lambda exc: None,
    ) -> None:
        self._lock = threading.Lock()
        self._callbacks: list[Callable[[ConsoleEvent], None]] = []
        self._on_error = on_error

    def subscribe(
        self, callback: Callable[[ConsoleEvent], None]
    ) -> Callable[[ConsoleEvent], None]:
        """Register ``callback``; returns it so it can be used as a
        decorator and passed back to :meth:`unsubscribe`."""
        with self._lock:
            self._callbacks.append(callback)
        return callback

    def unsubscribe(self, callback: Callable[[ConsoleEvent], None]) -> None:
        with self._lock:
            try:
                self._callbacks.remove(callback)
            except ValueError:
                pass

    def publish(self, event: ConsoleEvent) -> None:
        """Invoke every subscriber outside the lock; a raising callback
        is routed to ``on_error`` and skipped."""
        with self._lock:
            callbacks = list(self._callbacks)
        for callback in callbacks:
            try:
                callback(event)
            except Exception as exc:  # noqa: BLE001 — one bad subscriber
                self._on_error(exc)  # must never kill the reader thread
