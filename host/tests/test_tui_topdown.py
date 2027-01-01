"""test_tui_topdown.py — snapshot + behavior tests for the DR top-down pane.

Same scripted-fake pattern as ``test_tui_app.py`` (frozen ``FakeClock`` +
``QuietTransport`` behind a real ``ConsoleSession``): the estimator is
driven purely by scripted STATUS frames and explicit clock advances, so
the trail — and therefore every screenshot — is deterministic. The first
frame only baselines the estimator's clock (zero motion), so the scripted
trail starts moving on the second frame.

The pane renders via the Textual line API (``render_line``), so behavior
tests assert against ``TopDownPane.rendered_text()`` (plain text of all
strips) instead of screenshots.

Skips cleanly when textual or the snapshot plugin is not installed.
"""

from __future__ import annotations

import asyncio
import math

import pytest

pytest.importorskip("textual")
pytest.importorskip("pytest_textual_snapshot")

from arlobot.console.telemetry import LINK_LOSS_S
from arlobot.gen import codec
from arlobot.tui.topdown import _ROBOT_SPRITES, TopDownPane, _base_robot_dots
from load_timeouts import timeout_scale
from test_tui_app import Setup, connected, status_frame
from test_tui_app import wait_for as _base_wait_for
from textual.widgets import Input

# One load measurement shared by the module (same pattern as
# test_tui_repl.py, arlobot-87a): every ``wait_for`` window below is
# widened with measured scheduler jitter, so a loaded runner gets the
# same trail/key transitions as a quiet one. Widening only ever adds
# patience — every assertion still gates the same semantics.
_SCALE = timeout_scale()


async def wait_for(predicate, what: str, timeout: float = 3.0) -> None:
    """``test_tui_app.wait_for`` with a load-scaled default window."""
    await _base_wait_for(predicate, what, timeout * _SCALE)


# Wide enough that the pane renders the canvas, not the narrow strip.
WIDE = (160, 50)
# Below the ~100-column fallback threshold.
NARROW = (90, 24)

#: Scripted (v_meas, w_meas) pairs; the clock advances 1.0 s between
#: frames, so each frame after the first integrates exactly dt=1.0 s.
#: The yaw sweeps several octants (straight, left turn, straight, hard
#: right, stop, forward-left) to exercise the sprite rotations and the
#: fade.
TRAIL_SCRIPT = [
    (0.40, 0.0),
    (0.40, 0.6),
    (0.40, 0.0),
    (0.30, -1.2),
    (0.00, 0.0),
    (0.50, 0.3),
]


async def drive_trail(setup: Setup, pilot, script=TRAIL_SCRIPT) -> TopDownPane:
    """Feed one scripted STATUS per (v, w) entry, 1.0 s apart."""
    pane = setup.app.query_one("#topdown", TopDownPane)
    for i, (v, w) in enumerate(script):
        setup.push_status(status_frame(v_meas=v, w_meas=w, packet_number=i + 1))
        await wait_for(lambda want=i + 1: len(pane.trail) == want, f"trail {i + 1}")
        setup.clock.advance(1.0)
    await pilot.pause()
    return pane


# -- snapshot tests -------------------------------------------------------------


def test_snapshot_topdown_canvas(snap_compare):
    """Populated Braille canvas: fading trail over several yaws + sprite."""
    setup = Setup(auto_reconnect=False)

    async def run_before(pilot) -> None:
        await connected(setup, pilot)
        await drive_trail(setup, pilot)

    assert snap_compare(setup.app, terminal_size=WIDE, run_before=run_before)


def test_snapshot_topdown_narrow_fallback(snap_compare):
    """Below ~100 columns the pane is the one-line pose strip."""
    setup = Setup(auto_reconnect=False)

    async def run_before(pilot) -> None:
        await connected(setup, pilot)
        await drive_trail(setup, pilot)

    assert snap_compare(setup.app, terminal_size=NARROW, run_before=run_before)


# -- behavior tests (run_test pilot, no screenshots) ----------------------------


async def _estimator_advances_on_status_stream():
    """Each forwarded STATUS integrates exactly dt=1.0 s of motion."""
    setup = Setup()
    async with setup.app.run_test(size=WIDE) as pilot:
        await connected(setup, pilot)
        pane = setup.app.query_one("#topdown", TopDownPane)
        assert pane.pose.x == 0.0 and pane.pose.y == 0.0

        # First frame: baselines the clock only — zero motion (§4.1 rule).
        setup.push_status(status_frame(v_meas=0.4, packet_number=1))
        await wait_for(lambda: len(pane.trail) == 1, "baseline pose")
        assert pane.pose.x == 0.0

        setup.clock.advance(1.0)
        setup.push_status(status_frame(v_meas=0.4, packet_number=2))
        await wait_for(lambda: len(pane.trail) == 2, "second pose")
        assert pane.pose.x == pytest.approx(0.4)  # midpoint rule, w=0
        assert pane.pose.estimated

        # A turning sample integrates the frozen midpoint rule exactly:
        # dd=0.4, dtheta=0.6 -> heading theta + dtheta/2 = 0.3 rad.
        setup.clock.advance(1.0)
        setup.push_status(status_frame(v_meas=0.4, w_meas=0.6, packet_number=3))
        await wait_for(lambda: len(pane.trail) == 3, "third pose")
        assert pane.pose.x == pytest.approx(0.4 + 0.4 * math.cos(0.3))
        assert pane.pose.y == pytest.approx(0.4 * math.sin(0.3))
        assert pane.pose.yaw == pytest.approx(0.6)
        await pilot.pause()


def test_estimator_advances_on_status_stream():
    asyncio.run(_estimator_advances_on_status_stream())


async def _r_resets_pose_and_trail():
    """r follows the Esc focus model (like a/d/g): Input swallows it first."""
    setup = Setup()
    async with setup.app.run_test(size=WIDE) as pilot:
        await connected(setup, pilot)
        pane = await drive_trail(setup, pilot)
        assert len(pane.trail) == len(TRAIL_SCRIPT)
        assert pane.pose.x != 0.0 or pane.pose.y != 0.0

        cmdline = setup.app.query_one("#cmdline", Input)
        cmdline.focus()
        await pilot.press("r")
        assert cmdline.value == "r"  # swallowed by the Input (spike finding)
        assert len(pane.trail) == len(TRAIL_SCRIPT)

        await pilot.press("escape")
        await pilot.press("r")
        assert pane.pose.x == 0.0 and pane.pose.y == 0.0 and pane.pose.yaw == 0.0
        assert pane.trail == ()


def test_r_resets_pose_and_trail():
    asyncio.run(_r_resets_pose_and_trail())


async def _t_toggles_scale_mode():
    setup = Setup()
    async with setup.app.run_test(size=WIDE) as pilot:
        await connected(setup, pilot)
        pane = await drive_trail(setup, pilot)
        assert pane.auto_fit
        assert "auto" in pane.rendered_text()

        await pilot.press("escape")
        await pilot.press("t")
        # Poll the flag instead of asserting right after the press: under
        # full-suite load the key can still be in the message pump when
        # press returns, and wait_for is the deterministic sync point.
        await wait_for(lambda: not pane.auto_fit, "fixed scale")
        text = pane.rendered_text()
        assert "fixed" in text and "0.25 m/cell" in text

        await pilot.press("t")
        await wait_for(lambda: pane.auto_fit, "auto scale")


def test_t_toggles_scale_mode():
    asyncio.run(_t_toggles_scale_mode())


async def _narrow_strip_carries_pose_fields():
    setup = Setup()
    async with setup.app.run_test(size=NARROW) as pilot:
        await connected(setup, pilot)
        pane = await drive_trail(setup, pilot)
        text = pane.rendered_text()
        assert "ESTIMATED (DR)" in text
        assert "x " in text and "y " in text and "yaw" in text and "v " in text
        # Canvas glyphs are gone in the fallback: only the one-line strip.
        assert "top-down" not in text


def test_narrow_strip_carries_pose_fields():
    asyncio.run(_narrow_strip_carries_pose_fields())


# -- robot sprite geometry ---------------------------------------------------------


def test_sprite_yaw0_is_circle_with_wheels():
    """Base sprite: filled round body with a wheel nub on each flank."""
    base = _base_robot_dots()
    assert (0, 0) in base  # filled body center
    assert (4, 0) in base and (-4, 0) in base  # wheels on both sides
    assert (5, 0) not in base and (-5, 0) not in base  # no further flare
    # left/right symmetric (differential drive seen from above)
    assert base == {(-x, y) for x, y in base}


def test_sprite_octants_are_rotations():
    """Each octant is the base dots rotated by octant * 45° CCW."""
    assert len(_ROBOT_SPRITES) == 8
    # 180° of the left/right-symmetric shape is the shape itself.
    assert _ROBOT_SPRITES[4] == _ROBOT_SPRITES[0]
    # 90° CCW: (x, y) -> (-y, x); wheels move from the flanks to top/bottom.
    assert _ROBOT_SPRITES[2] == {(-y, x) for x, y in _ROBOT_SPRITES[0]}
    assert (0, 4) in _ROBOT_SPRITES[2] and (0, -4) in _ROBOT_SPRITES[2]


async def _sprite_replaces_cells_it_covers():
    """The robot sprite claims its cells: no lone grid/trail dot shows through.

    With a single parked pose the only multi-dot Braille cells on the canvas
    are the sprite's (grid dots and the one trail dot are single-bit), so a
    dense cell proves the sprite rendered, and the old arrow is gone.
    """
    setup = Setup()
    async with setup.app.run_test(size=WIDE) as pilot:
        await connected(setup, pilot)
        setup.push_status(status_frame(packet_number=1))
        await wait_for(
            lambda: len(setup.app.query_one("#topdown", TopDownPane).trail) == 1, "pose"
        )
        text = setup.app.query_one("#topdown", TopDownPane).rendered_text()
        assert "↑" not in text
        assert any(
            ord(ch) - 0x2800 > 0 and (ord(ch) - 0x2800).bit_count() >= 4 for ch in text
        )


def test_sprite_replaces_cells_it_covers():
    asyncio.run(_sprite_replaces_cells_it_covers())


# -- the ESTIMATED (DR) label is unsuppressable ----------------------------------


@pytest.mark.parametrize(
    "state",
    ["disconnected", "connected", "link-lost", "estop-latched", "narrow-strip"],
)
def test_estimated_label_in_every_view_state(state: str):
    """No view state — or missing data — can hide the mandatory marker."""
    asyncio.run(_estimated_label_in_every_view_state(state))


async def _estimated_label_in_every_view_state(state: str):
    setup = Setup(
        auto_connect=state != "disconnected", auto_reconnect=state != "link-lost"
    )
    size = NARROW if state == "narrow-strip" else WIDE
    async with setup.app.run_test(size=size) as pilot:
        if state != "disconnected":
            await connected(setup, pilot)
        if state in ("link-lost", "estop-latched", "narrow-strip"):
            setup.push_status(status_frame(packet_number=1))
            await wait_for(
                lambda: setup.session.store.latest_status is not None, "status"
            )
        if state == "estop-latched":
            latched = int(codec.StatusFlag.ESTOP_LATCHED)
            setup.push_status(status_frame(flags=latched, packet_number=2))
            banner = setup.app.query_one("#estop-banner")
            await wait_for(lambda: "latched" in banner.classes, "banner latch")
        if state == "link-lost":
            setup.clock.advance(LINK_LOSS_S + 0.4)
            await wait_for(
                lambda: setup.session.store.snapshot().link_lost, "link loss"
            )
        await pilot.pause()
        await pilot.pause()
        text = setup.app.query_one("#topdown", TopDownPane).rendered_text()
        assert "ESTIMATED (DR)" in text
