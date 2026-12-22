"""sink.py — the ROS-facing output interface of the bridge core (design §3).

The core is ROS-free (plan D5/D11): it never imports ``rclpy``. Instead it
reports everything the ROS node must publish through a :class:`BridgeSink`,
which the B2 node implements with real publishers per the frozen contract
(plan §7.1: ``odom``/``status`` keep-last(1), ``status.stale``, zero-once
``cmd_vel``). Tests record sink calls instead of running ROS.

One stale state, not two (design §3): link loss, a loop-deadline violation,
or any future fail-safe all land on ``set_stale(True)`` + ``zero_cmd_vel()``
so every subscriber observes identical representation [E136], [E137].
"""

from __future__ import annotations

from typing import Protocol, runtime_checkable

from arlobot.gen.codec import OdomFields, StatusFields


@runtime_checkable
class BridgeSink(Protocol):
    """Output surface the bridge core drives; implemented by the ROS node."""

    def publish_status(self, status: StatusFields | None, *, stale: bool) -> None:
        """Publish ``status`` (plan §7.1). ``status`` is None until the
        first STATUS frame of the session arrives; ``stale`` is the bridge
        liveness flag, never a filtered view of the MCU's fault bits."""

    def publish_odom(self, odom: OdomFields) -> None:
        """Publish one decoded ODOM frame. The core stops calling this
        while stale (plan §7.1: link loss stops ``odom``)."""

    def zero_cmd_vel(self) -> None:
        """Publish a zero ``cmd_vel`` exactly once per fail-safe episode
        (protocol §3.2 link-loss zeroing). The core guarantees the
        once-per-episode rule; the sink owns the wire format."""

    def set_stale(self, stale: bool) -> None:
        """Edge notification of the stale-state transition (True on entry
        into STALE, False when a fresh session restores LINK_UP)."""


class NullSink:
    """Inert sink for callers that only care about the link side (tests,
    headless relay use)."""

    def publish_status(self, status: StatusFields | None, *, stale: bool) -> None:
        pass

    def publish_odom(self, odom: OdomFields) -> None:
        pass

    def zero_cmd_vel(self) -> None:
        pass

    def set_stale(self, stale: bool) -> None:
        pass


class RecordingSink:
    """Sink that records every call — the bridge tests' observable."""

    def __init__(self) -> None:
        self.statuses: list[tuple[StatusFields | None, bool]] = []
        self.odoms: list[OdomFields] = []
        self.zero_cmd_vel_calls = 0
        self.stale_edges: list[bool] = []

    def publish_status(self, status: StatusFields | None, *, stale: bool) -> None:
        self.statuses.append((status, stale))

    def publish_odom(self, odom: OdomFields) -> None:
        self.odoms.append(odom)

    def zero_cmd_vel(self) -> None:
        self.zero_cmd_vel_calls += 1

    def set_stale(self, stale: bool) -> None:
        self.stale_edges.append(stale)
