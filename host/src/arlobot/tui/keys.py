"""keys.py — Rich-markup helpers for the console TUI.

The footer keymap prints bracketed key hints like ``[esc]``. Rich markup
treats ``[esc]`` as a style tag, so every hint must go through
:func:`kbd` before it reaches a widget; unescaped hints either vanish or
raise a markup parse error.

The Esc focus model (tmux-style) lives here as documentation: Textual's
``Input`` widget consumes every printable key while focused, so hotkeys
like ``a``/``d`` only reach the app bindings after ``Esc`` blurs the
input line (the a4u.5 spike confirmed the swallow). The app binds
``escape`` to an action that clears focus; see :mod:`arlobot.tui.app`.
"""

from __future__ import annotations

from rich.markup import escape


def kbd(key: str) -> str:
    """Render a bracketed key hint as literal Rich markup.

    ``kbd("esc")`` produces markup that displays as ``[esc]``; the
    brackets are escaped so Rich never parses them as a style tag.
    """
    return escape(f"[{key}]")
