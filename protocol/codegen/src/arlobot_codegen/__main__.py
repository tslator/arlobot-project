"""CLI entry point: python -m arlobot_codegen [repo-root] (repo-plan-v0 §4).

Loads and validates protocol/spec.yaml, then writes ONLY the declared
outputs below via the deterministic writer. The regen-diff checker lands in
workspace-vbx.3.3 (P2c). P2b (bead workspace-vbx.3.2) added the C and Python
codec emitters.

Dependencies: stdlib + PyYAML only (repo-plan-v0 D3).
"""

from __future__ import annotations

import argparse
import sys
from collections.abc import Callable
from pathlib import Path

from .render_codec_c import render_codec_c, render_codec_h
from .render_codec_py import render_codec_py
from .render_design import render_design_md
from .spec import Spec, SpecError, load_spec
from .writer import write_deterministic

# Declared outputs: repo-root-relative path -> renderer. P2c may append the
# vectors here; nothing else may be written.
OUTPUTS: list[tuple[str, Callable[[Spec], str]]] = [
    ("protocol/DESIGN.md", render_design_md),
    ("firmware/gen/arlobot_codec.h", render_codec_h),
    ("firmware/gen/arlobot_codec.c", render_codec_c),
    ("host/src/arlobot/gen/codec.py", render_codec_py),
]


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        prog="arlobot_codegen",
        description="Regenerate the committed codegen outputs from spec.yaml.",
    )
    parser.add_argument(
        "repo_root",
        nargs="?",
        default=".",
        type=Path,
        help="repository root containing protocol/spec.yaml (default: cwd)",
    )
    args = parser.parse_args(argv)
    repo_root: Path = args.repo_root.resolve()
    try:
        spec = load_spec(repo_root / "protocol" / "spec.yaml")
    except SpecError as exc:
        print(f"arlobot_codegen: {exc}", file=sys.stderr)
        return 1
    for rel_path, render in OUTPUTS:
        changed = write_deterministic(repo_root / rel_path, render(spec))
        print(f"{'wrote' if changed else 'unchanged'}: {rel_path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
