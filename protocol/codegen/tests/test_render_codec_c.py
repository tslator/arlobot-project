"""test_render_codec_c.py — generated C carries no one-line function defs.

The repo .clang-format sets AllowShortFunctionsOnASingleLine: Empty, so a
one-line function definition in the renderer output fails the tools/ci.sh
format gate. The regen-diff gate (tools/check_codegen.py) pins the
generator's exact bytes, so the renderer must emit the expanded multi-line
form itself rather than be post-processed. This test guards that contract
without invoking clang-format (the ci.sh format step stays authoritative).

Run from the repo root: pytest protocol/codegen/tests/
Deps: stdlib + PyYAML (via arlobot_codegen).
"""

from __future__ import annotations

import re
from pathlib import Path

from arlobot_codegen.render_codec_c import render_codec_c, render_codec_h
from arlobot_codegen.spec import Spec, load_spec

REPO_ROOT = Path(__file__).resolve().parents[3]

# A function definition collapsed onto one line: starts at column 0 with an
# identifier (return type), has a parenthesised parameter list, and opens and
# closes its body on the same line. Indented struct/array initialiser rows
# ("{0x..., ...},") and column-0 "= {" table openers never match (no closing
# brace or no parentheses); declarations end in ';' and '#define' lines start
# with '#'.
_ONE_LINE_DEF = re.compile(r"^[A-Za-z_].*\(.*\)\s*\{.*\}$")


def _spec() -> Spec:
    return load_spec(REPO_ROOT / "protocol" / "spec.yaml")


def _offenders(text: str) -> list[str]:
    return [line for line in text.splitlines() if _ONE_LINE_DEF.match(line)]


def test_rendered_c_has_no_one_line_function_definitions() -> None:
    assert _offenders(render_codec_c(_spec())) == []


def test_rendered_h_has_no_one_line_function_definitions() -> None:
    assert _offenders(render_codec_h(_spec())) == []
