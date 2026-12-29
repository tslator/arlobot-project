"""teleop.py — the held-key teleop model (framework-agnostic, no Textual).

Terminals deliver key auto-repeat as repeated ``Key`` events and NEVER
report key release (spike arlobot-a4u.4: OBSERVED over a real PTY +
Textual 8.2.8, DOCUMENTED for xterm/gnome-terminal/kitty/alacritty/tmux).
A key is therefore *held* until ``HELD_DEADLINE_S`` elapses without a
(repeat) event for it; a diagonal is two distinct arrow keys in the held
set, each with its own last-seen stamp (the spike verified interleaved
arrows keep per-key timing reliable).

``HELD_DEADLINE_S = 0.4`` derivation (spike arlobot-a4u.4): worst
documented default repeat interval is 40 ms (X11 typematic 25/s, which
xterm relays), GNOME default 30 ms, measured PTY+Textual jitter <1 ms;
0.4 s is ≥10x the worst documented default and ≥4x even for slow user
settings (~100 ms), while the release-detection lag (the deadline
itself) stays far below the MCU 2 s CMD_VEL timeout (protocol §5.2, S1).

Two-stage deadline (live-teleop feedback): the deadline above covers the
repeat *interval*, but desktops also impose an initial *delay* before
auto-repeat starts (defaults ~0.5 s GNOME/Windows, 0.66 s X11). A single
flat deadline below that delay makes every held arrow stutter: press →
drive → false release at the deadline → brief zero → resume at the first
repeat. So a freshly pressed key gets ``FIRST_REPEAT_GRACE_S`` (0.75 s,
above the worst default delay) before it may expire; the first repeat
event confirms the hold and tightens that key back to the 0.4 s
deadline. Net effect: holds run smoothly, and a released *held* key
still stops within 0.4 s of its last repeat. A bare tap (no repeat)
keeps driving for the grace window — unavoidable, since a tap and the
start of a hold are indistinguishable until the first repeat arrives.

The model is pure: callers inject the clock, press keys, expire the
deadline, and read the resulting ``(v, w)``; the app owns when to send
it through the session's latest-value slot.
"""

from __future__ import annotations

import time
from collections.abc import Callable
from dataclasses import dataclass

#: Held-key deadline (see module docstring; spike arlobot-a4u.4).
HELD_DEADLINE_S = 0.4

#: First-repeat grace for a freshly pressed key (see module docstring):
#: covers the desktop auto-repeat *delay* (defaults ~0.5–0.66 s) so a
#: held arrow does not stutter off before its first repeat event lands.
FIRST_REPEAT_GRACE_S = 0.75

#: Teleop ticker cadence: CMD_VEL is state, refreshed at 10 Hz while held.
TICK_INTERVAL_S = 0.1

#: Arrow keys the held set tracks.
ARROW_KEYS = ("up", "down", "left", "right")


@dataclass(frozen=True)
class Preset:
    """A teleop speed preset: (v m/s, w rad/s) magnitudes."""

    v_m_s: float
    w_rad_s: float


#: Preset keys 1/2/3 → (v m/s, w rad/s) magnitudes (bead arlobot-a4u.7).
PRESETS: dict[str, Preset] = {
    "1": Preset(0.05, 0.3),
    "2": Preset(0.10, 0.6),
    "3": Preset(0.20, 1.0),
}

DEFAULT_PRESET = "1"


@dataclass(frozen=True)
class Velocity:
    """A teleop command: forward speed (m/s) and yaw rate (rad/s)."""

    v_m_s: float
    w_rad_s: float

    @property
    def is_zero(self) -> bool:
        return self.v_m_s == 0.0 and self.w_rad_s == 0.0


#: The explicit stop command (held-set empty / DRIVE exit / abort).
ZERO = Velocity(0.0, 0.0)


@dataclass(frozen=True)
class TeleopReadout:
    """One status-pane teleop row: cmd-to-meas, send Hz, drop count."""

    v_cmd: float
    w_cmd: float
    v_meas: float | None
    w_meas: float | None
    send_hz: float
    drops: int
    held: tuple[str, ...] = ()


class TeleopModel:
    """Held-key set with per-key deadline expiry → ``(v, w)`` commands.

    ``press`` records a (possibly auto-repeated) arrow Key event;
    ``expire`` drops keys whose deadline passed; ``command`` maps the
    held set onto the current preset: up/down set v, left/right set w
    (left positive), so all eight directions fall out of the combos.

    Each key carries a two-stage deadline (see the module docstring):
    a fresh press gets ``first_repeat_grace_s`` to survive the desktop
    auto-repeat *delay*; the first repeat event tightens it to
    ``deadline_s``, which only has to cover the repeat *interval*.
    """

    def __init__(
        self,
        clock: Callable[[], float] = time.monotonic,
        *,
        deadline_s: float = HELD_DEADLINE_S,
        first_repeat_grace_s: float = FIRST_REPEAT_GRACE_S,
        preset: str = DEFAULT_PRESET,
    ) -> None:
        self._clock = clock
        self._deadline_s = deadline_s
        self._grace_s = first_repeat_grace_s
        # key → (last-seen stamp, auto-repeat confirmed?)
        self._held: dict[str, tuple[float, bool]] = {}
        self.preset = preset

    @property
    def held(self) -> tuple[str, ...]:
        """The arrow keys currently considered held."""
        return tuple(self._held)

    def press(self, key: str, now: float | None = None) -> bool:
        """Record one arrow Key event; True if the key is tracked.

        A repeat of an already-held key confirms the hold: its deadline
        tightens from the first-repeat grace to the repeat deadline.
        """
        if key not in ARROW_KEYS:
            return False
        stamp = self._clock() if now is None else now
        repeating = key in self._held
        self._held[key] = (stamp, repeating)
        return True

    def expire(self, now: float | None = None) -> list[str]:
        """Drop keys whose deadline elapsed; return the dropped keys.

        A key that has confirmed auto-repeat uses the short deadline; a
        fresh press still inside its first-repeat grace window is kept.
        """
        t = self._clock() if now is None else now
        expired = [
            k
            for k, (seen, repeating) in self._held.items()
            if t - seen > (self._deadline_s if repeating else self._grace_s)
        ]
        for key in expired:
            del self._held[key]
        return expired

    def command(self) -> Velocity:
        """(v, w) from the held set at the current preset magnitudes."""
        preset = PRESETS[self.preset]
        v = preset.v_m_s * (("up" in self._held) - ("down" in self._held))
        w = preset.w_rad_s * (("left" in self._held) - ("right" in self._held))
        return Velocity(v, w)

    def clear(self) -> None:
        """Empty the held set (DRIVE exit / abort)."""
        self._held.clear()
