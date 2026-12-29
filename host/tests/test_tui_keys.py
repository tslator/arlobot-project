"""test_tui_keys.py — markup/keymap helper tests (no app, no link).

Covers the two pure helpers the skeleton depends on: the ``kbd()``
Rich-markup escape (unescaped ``[esc]`` would be parsed as a style tag)
and the status-pane formatters (sparkline normalization, mode names).
Skips cleanly when textual is not installed (the tui extra is optional).
"""

from __future__ import annotations

import pytest

pytest.importorskip("textual")

from arlobot.tui.keys import kbd
from arlobot.tui.status import mode_name, sparkline
from rich.text import Text


def render_markup(markup: str) -> str:
    """Flatten Rich markup to plain text (raises on invalid markup)."""
    return Text.from_markup(markup).plain


def test_kbd_displays_as_bracketed_key():
    assert render_markup(kbd("esc")) == "[esc]"
    assert render_markup(kbd("a")) == "[a]"


def test_kbd_is_safe_inside_larger_markup():
    line = f"{kbd('esc')} leave input · {kbd('g')} arm"
    assert render_markup(line) == "[esc] leave input · [g] arm"


def test_kbd_escapes_bracketed_text_that_is_not_a_style():
    # A key hint that looks like an unknown style tag must not raise.
    assert render_markup(kbd("ctrl+notastyle")) == "[ctrl+notastyle]"


def test_mode_names_and_unknown():
    assert mode_name(0) == "IDLE"
    assert mode_name(1) == "PID"
    assert mode_name(2) == "RAW"
    assert mode_name(7) == "mode 7"


def test_sparkline_normalizes_to_window():
    line = sparkline([0.0, 1.0, 0.5])
    assert len(line) == 3
    assert line[0] == "▁"  # min → bottom block
    assert line[1] == "█"  # max → top block


def test_sparkline_flat_and_empty():
    assert sparkline([]) == ""
    assert sparkline([0.3, 0.3, 0.3]) == "▅▅▅"  # flat → mid glyph


def test_sparkline_truncates_to_width():
    assert len(sparkline(range(100), width=10)) == 10


def test_sparkline_full_scale_is_zero_centred():
    """Fixed ±S axis: zero is the baseline rule, sign moves off centre."""
    zero = "─"
    assert sparkline([0.0, 0.0], full_scale=1.0) == zero * 2
    line = sparkline([-1.0, -0.5, 0.0, 0.5, 1.0], full_scale=1.0)
    assert line[0] == "▁"  # -S → bottom
    assert line[-1] == "█"  # +S → top
    assert line[2] == zero  # 0 → baseline rule
    # A steady value is a steady off-centre bar, not a flat mid line.
    steady = sparkline([0.3] * 5, full_scale=1.0)
    assert steady == steady[0] * 5
    assert steady[0] not in "─▅"


def test_sparkline_full_scale_deadband():
    """Near-zero samples (parked noise floor) render as the baseline rule."""
    rule = "─"
    # Default deadband is 1% of full_scale.
    assert sparkline([0.005, -0.005], full_scale=1.0) == rule * 2
    assert sparkline([0.02], full_scale=1.0) != rule  # outside the band
    # Explicit deadband overrides the default.
    assert sparkline([0.2], full_scale=1.0, deadband=0.3) == rule
    assert sparkline([0.4], full_scale=1.0, deadband=0.3) != rule
    # deadband=0 keeps the mid block for exact zero.
    assert sparkline([0.0], full_scale=1.0, deadband=0.0) == "▅"


def test_sparkline_full_scale_clips_outliers():
    line = sparkline([-5.0, 5.0], full_scale=1.0)
    assert line == "▁█"
