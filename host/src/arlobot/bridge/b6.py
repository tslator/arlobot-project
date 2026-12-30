"""b6.py — the B6 telemetry floor: apply, re-raise, and guarded restore.

Protocol §3.2 (B6 + v0.6 teardown edge cases): every ``telem.*`` key may
legitimately be 0, which would silence the 500 ms link-loss detector, so
the bridge forces ``telem.status_hz >= 4`` for the whole session:

* at HELLO time read the live value (``CFG_GET``) and, if it is below the
  floor, raise it to 4 Hz with a live-only ``CFG_SET`` — the bridge never
  sends ``CFG_SAVE`` (nvram §10);
* if STATUS goes silent while the bridge's own commands are still ACKed,
  the heartbeat is muted by another client, not a dead link: re-raise
  ``telem.status_hz`` **before** declaring link loss;
* on normal teardown restore the saved previous value **only if** the
  live value still equals what the bridge set (concurrent-modification
  guard, v0.6); a third-party value is left untouched and logged.
  Abnormal teardown (crash) leaves the raised value — accepted (v0.6).
"""

from __future__ import annotations

from collections.abc import Callable
from dataclasses import dataclass

from arlobot.gen import codec
from arlobot.link import LinkClient, LinkError

# B6 floor: STATUS at >= 4 Hz is the guaranteed minimum link heartbeat.
# The floor must feed the 500 ms loss detector (supervisor.LINK_LOSS_S)
# with margin: 4 Hz means a <= 250 ms STATUS gap, a 2x margin against
# the detector. A 1 Hz floor left a 1000 ms gap that the 500 ms detector
# could never tolerate, so a healthy STATUS-only session oscillated
# stale between consecutive messages.
TELEM_FLOOR_HZ = 4.0

_KEY = int(codec.ConfigKeyId.TELEM_STATUS_HZ)


class B6Error(LinkError):
    """The telemetry-floor exchange failed (NACK or missing snapshot)."""


@dataclass(frozen=True)
class B6Session:
    """What the bridge owns for the duration of one session."""

    raised: bool
    """True when the bridge raised ``telem.status_hz`` from below the floor."""
    previous: float | None
    """The live value saved before the raise (restore target)."""


def read_status_hz(client: LinkClient) -> float:
    """Read the live ``telem.status_hz`` via CFG_GET (§4).

    The MCU answers with a CFG_SNAPSHOT frame (queued by the session
    client during the exchange) followed by the ACK.
    """
    result = client.command(
        codec.MsgId.CFG_GET,
        codec.cfg_get_encode(codec.CfgGetFields(key=_KEY)),
    )
    if not result.ok:
        raise B6Error(f"CFG_GET telem.status_hz NACKed (err {result.nack_code})")
    # Tiny positive timeout: a zero-timeout read on a TCP transport is
    # a non-blocking recv (BlockingIOError → LinkLost), not a poll.
    for frame in client.poll(0.001):
        if frame.msg_id == int(codec.MsgId.CFG_SNAPSHOT):
            snap = codec.cfg_snapshot_decode(frame.body)
            if snap.key == _KEY:
                return float(snap.value)
    raise B6Error("CFG_GET accepted but no CFG_SNAPSHOT frame arrived")


def _set_status_hz(client: LinkClient, value: float) -> None:
    result = client.command(
        codec.MsgId.CFG_SET,
        codec.cfg_set_encode(codec.CfgSetFields(key=_KEY, value=value)),
    )
    if not result.ok:
        raise B6Error(f"CFG_SET telem.status_hz NACKed (err {result.nack_code})")


def apply_b6(client: LinkClient) -> B6Session:
    """HELLO-time floor: raise ``telem.status_hz`` to the 4 Hz floor if it
    is below it. The floor keeps the 500 ms loss detector fed with margin
    (4 Hz => 250 ms STATUS gap, 2x margin); a lower rate leaves gaps the
    detector cannot tolerate."""
    value = read_status_hz(client)
    if value >= TELEM_FLOOR_HZ:
        return B6Session(raised=False, previous=None)
    _set_status_hz(client, TELEM_FLOOR_HZ)
    return B6Session(raised=True, previous=value)


def reraise_b6(client: LinkClient) -> None:
    """Muted-heartbeat recovery (§3.2 B6): re-raise the floor while the
    bridge's own commands are still ACKed, before declaring link loss."""
    _set_status_hz(client, TELEM_FLOOR_HZ)


def restore_b6(
    client: LinkClient,
    session: B6Session,
    log: Callable[[str], None] = lambda message: None,
) -> None:
    """Normal-teardown restore with the v0.6 concurrent-modification guard."""
    if not session.raised or session.previous is None:
        return
    live = read_status_hz(client)
    if live == TELEM_FLOOR_HZ:
        _set_status_hz(client, session.previous)
    else:
        log(
            f"b6: telem.status_hz is {live}, not the {TELEM_FLOOR_HZ} the bridge "
            f"set — leaving the third-party value untouched"
        )
