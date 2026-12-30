#!/usr/bin/env python3
"""check_codegen.py — codegen regen-diff checker (beads workspace-vbx.3.3,
workspace-vbx.4.1).

Repo-plan-v0 §3.3 step 1 / §7 P2 / D10: every committed codegen output —
protocol/DESIGN.md, firmware/gen/arlobot_codec.{h,c},
host/src/arlobot/gen/codec.py, and the protocol/vectors/*.json golden
vectors (P3a) — must always match what `python -m arlobot_codegen` produces
from protocol/spec.yaml.

Checks, in order:

  1. Regenerate ALL declared outputs twice into throwaway temp dirs
     (reuses the arlobot_codegen package API; the committed tree is never
     touched, so this works on uncommitted working-tree files — no git).
  2. Double-run determinism: the two temp renders must contain the same
     file set and be byte-identical file by file.
  3. Regen-diff: each generated file must be byte-identical to its committed
     path; a missing, stale, or hand-edited output fails with a per-file
     unified diff. The comparison walks the whole generated tree, so every
     single-file and multi-file output (protocol/vectors/) is gated.
  4. Obsolete-file detection: every committed file inside a declared
     multi-file output set (protocol/vectors/) must be produced by the
     current generator; an extra file (e.g. a vector for a removed opcode)
     is reported as obsolete. Files outside declared output sets, and
     hidden files inside them (e.g. .gitkeep), are intentionally
     unmanaged and never flagged.

Exit 0 = everything in sync. Nonzero = determinism break, drift, or an
obsolete file inside a declared multi-file output set.

Dependencies: stdlib + PyYAML only (D3, via the codegen package).

Usage (from anywhere):
    .venv/bin/python tools/check_codegen.py [--repo-root PATH]
"""

from __future__ import annotations

import argparse
import contextlib
import difflib
import io
import shutil
import sys
import tempfile
from pathlib import Path

# Reuse the generator as a library (same tables the CLI drives).
from arlobot_codegen.__main__ import MULTI_OUTPUTS, OUTPUTS
from arlobot_codegen.__main__ import main as codegen_main

DEFAULT_REPO_ROOT = Path(__file__).resolve().parents[1]


def render_into(repo_root: Path, out_dir: Path) -> int:
    """Run the codegen CLI against a temp repo root holding a spec copy.

    __main__.main() writes its declared outputs repo-root-relative, so a
    temp dir containing protocol/spec.yaml collects all renders without
    touching the working tree. Returns the codegen exit status.
    """
    spec = repo_root / "protocol" / "spec.yaml"
    dst = out_dir / "protocol" / "spec.yaml"
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(spec, dst)
    # The CLI prints one line per output; capture it so checker output stays clean.
    with contextlib.redirect_stdout(io.StringIO()):
        return codegen_main([str(out_dir)])


def generated_files(run_dir: Path) -> dict[str, Path]:
    """Every file a render produced, repo-root-relative (spec copy excluded)."""
    return {
        str(path.relative_to(run_dir)): path
        for path in sorted(run_dir.rglob("*"))
        if path.is_file() and str(path.relative_to(run_dir)) != "protocol/spec.yaml"
    }


def read_text(path: Path) -> str:
    return path.read_text(encoding="utf-8", errors="replace")


def diff_lines(expected: str, actual: str, label: str) -> list[str]:
    return list(
        difflib.unified_diff(
            expected.splitlines(keepends=True),
            actual.splitlines(keepends=True),
            fromfile=f"expected ({label})",
            tofile="actual",
        )
    )


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        prog="check_codegen.py",
        description=(
            "Regenerate all codegen outputs into a temp dir and diff them "
            "against the committed files; also asserts double-run "
            "determinism. Exit 0 means everything is in sync."
        ),
    )
    parser.add_argument(
        "--repo-root",
        type=Path,
        default=DEFAULT_REPO_ROOT,
        help="repository root containing protocol/spec.yaml (default: repo root)",
    )
    args = parser.parse_args(argv)
    repo_root: Path = args.repo_root.resolve()

    spec = repo_root / "protocol" / "spec.yaml"
    if not spec.is_file():
        print(f"check_codegen: spec not found: {spec}", file=sys.stderr)
        return 1

    failures: list[str] = []
    with tempfile.TemporaryDirectory(prefix="check_codegen_") as tmp:
        tmp_path = Path(tmp)
        run_a = tmp_path / "run-a"
        run_b = tmp_path / "run-b"
        for run_dir in (run_a, run_b):
            status = render_into(repo_root, run_dir)
            if status != 0:
                print(
                    f"check_codegen: codegen failed (exit {status}) for {run_dir}",
                    file=sys.stderr,
                )
                return 1

        files_a = generated_files(run_a)
        files_b = generated_files(run_b)

        # Sanity: every declared single-file output was actually produced.
        for rel_path, _render in OUTPUTS:
            if rel_path not in files_a:
                failures.append(f"{rel_path}: codegen did not produce this output")

        # Check 1: double-run determinism (P2 acceptance), whole tree.
        for rel_path in sorted(set(files_a) | set(files_b)):
            gen_a, gen_b = files_a.get(rel_path), files_b.get(rel_path)
            if gen_a is None or gen_b is None:
                failures.append(f"{rel_path}: produced by only one of the two runs")
                continue
            if gen_a.read_bytes() != gen_b.read_bytes():
                failures.append(f"{rel_path}: double-run NOT byte-identical")
                failures.extend(
                    "  " + line
                    for line in diff_lines(
                        read_text(gen_a), read_text(gen_b), "run-a vs run-b"
                    )
                )

        # Check 2: regen-diff against the committed working-tree files (D10).
        for rel_path, gen in sorted(files_a.items()):
            committed = repo_root / rel_path
            if not committed.is_file():
                failures.append(
                    f"{rel_path}: committed file missing (run the generator)"
                )
                continue
            if gen.read_bytes() != committed.read_bytes():
                failures.append(f"{rel_path}: OUT OF SYNC with spec.yaml")
                failures.extend(
                    "  " + line
                    for line in diff_lines(
                        read_text(gen), read_text(committed), rel_path
                    )
                )

    # Check 3: obsolete files inside declared multi-file output sets. Check 2
    # only walks generator-produced files, so a committed file under a
    # multi-file output directory that the generator no longer emits (e.g. a
    # golden vector for a removed opcode) would otherwise survive the gate.
    # Hidden files (e.g. .gitkeep) are conventional VCS/metadata placeholders,
    # not generated content, so they stay unmanaged like files outside the
    # declared sets.
    for label, _render in MULTI_OUTPUTS:
        output_dir = repo_root / label
        if not output_dir.is_dir():
            continue
        for path in sorted(output_dir.rglob("*")):
            if not path.is_file() or path.name.startswith("."):
                continue
            rel_path = str(path.relative_to(repo_root))
            if rel_path not in files_a:
                failures.append(
                    f"{rel_path}: OBSOLETE file in generated output set "
                    "(not produced by the current generator — delete it)"
                )

    if failures:
        print("check_codegen: FAIL", file=sys.stderr)
        for line in failures:
            print(line, file=sys.stderr)
        print(
            "\nFix: regenerate with `python -m arlobot_codegen` from the repo "
            "root and commit the outputs (never hand-edit generated files).",
            file=sys.stderr,
        )
        return 1

    print(
        f"check_codegen: OK — {len(files_a)} generated files "
        f"({len(OUTPUTS)} single-file outputs + "
        f"{len(MULTI_OUTPUTS)} multi-file output set(s), including "
        "protocol/vectors/) regenerate byte-identically and match the "
        "committed files (double-run deterministic)."
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
