#!/usr/bin/env python3
"""check_port_mocks.py — port-header CMock-parseability checker (bead arlobot-m09).

Repo-plan-v0 §3.1: CMock generates the core's mock test seams from
`firmware/ports/*.h`, so every port header must stay inside the declaration
subset CMock's parser accepts (includes, simple #defines, typedef enum/struct,
function prototypes — no implementation code). This checker gates that.

Two modes, always reported on stdout:

  1. ruby mode (preferred): runs the vendored generator
     (firmware/vendor/cmock/lib/cmock.rb) on every port header in a throwaway
     temp dir and asserts each expected API appears as a generated
     `<api>_CMockExpect*` entry point in the emitted Mock<header>.h. This is
     the real proof CMock parses the header. Ruby is found via $ARLO_RUBY,
     else `ruby` on PATH. CMock's generator hard-requires
     vendor/unity/auto/type_sanitizer.rb (cmock_generator.rb), so that file's
     presence is checked up front.

  2. structural mode (fallback when no Ruby is available, e.g. the pilot
     sandbox): parses each header with a lightweight declaration-subset
     recognizer — comments stripped, no braces outside typedef enum bodies
     (i.e. zero implementation code), and the extracted prototype set must
     equal the expected API map below. This proves the headers are in the
     construct set CMock v2.7.0 parses; it does NOT execute CMock, so the
     mode line says so explicitly. Pass --require-ruby to make ruby mode
     mandatory (CI on a real machine).

Exit 0 = all headers pass in the mode actually run. Nonzero = parse failure,
missing/extra API, or implementation code found.

Usage (from anywhere):
    .venv/bin/python tools/check_port_mocks.py [--repo-root PATH] [--require-ruby]
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

DEFAULT_REPO_ROOT = Path(__file__).resolve().parents[1]

# Expected public API per port header (repo-plan §3.1 roles; each entry is
# documented with its contract in the header itself). A header gaining or
# losing an API must update this map in the same change — that is the point.
EXPECTED_APIS: dict[str, set[str]] = {
    "link.h": {"link_read", "link_write_all", "link_flush"},
    "motor.h": {"motor_set_pwm", "motor_set_relay"},
    "encoder.h": {"encoder_get_counts", "encoder_clear"},
    "time.h": {"time_ms"},
    "fault.h": {
        "fault_wdt_feed",
        "fault_reset_cause",
        "fault_marker_set",
        "fault_marker_take",
        "fault_lvd_event",
    },
    "nvm.h": {
        "nvm_read",
        "nvm_write_rows",
        "nvm_erase_rows",
        "nvm_wdt_feed",
    },
}

# CMock's generator requires this Unity helper (pruned from the vendored
# tree by V0d, restored by arlobot-m09; see vendor/VENDORS.md).
TYPE_SANITIZER = Path("firmware/vendor/unity/auto/type_sanitizer.rb")


def strip_comments(text: str) -> str:
    """Remove /* */ and // comments without tripping on their absence."""
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.DOTALL)
    return re.sub(r"//[^\n]*", " ", text)


def extract_prototypes(code: str) -> set[str]:
    """Function-declaration names in a comment-stripped header body."""
    return {
        m.group(2)
        for m in re.finditer(
            r"\b([A-Za-z_][A-Za-z0-9_]*)\s*\*?\s*([a-z_][a-z0-9_]*)\s*\([^;{}]*\)\s*;",
            code,
        )
    }


def check_structural(ports_dir: Path) -> list[str]:
    """Declaration-subset checks; returns problem strings (empty = pass)."""
    problems: list[str] = []
    for name, expected in EXPECTED_APIS.items():
        path = ports_dir / name
        if not path.is_file():
            problems.append(f"{name}: missing")
            continue
        raw = path.read_text(encoding="utf-8")
        code = strip_comments(raw)
        # Preprocessor directives (#include, #if defined(...), guards) carry
        # no C declarations CMock parses; drop them before recognizing code.
        code = re.sub(r"(?m)^\s*#.*$", " ", code)
        # Enum bodies are the only braces a CMock-parseable header may hold.
        without_enums = re.sub(
            r"typedef\s+enum\s*\{[^{}]*\}\s*[A-Za-z_][A-Za-z0-9_]*\s*;",
            " ",
            code,
        )
        if "{" in without_enums or "}" in without_enums:
            problems.append(
                f"{name}: braces outside typedef enum (implementation code?)"
            )
        found = extract_prototypes(without_enums)
        for missing in sorted(expected - found):
            problems.append(f"{name}: missing API {missing}")
        for extra in sorted(found - expected):
            problems.append(f"{name}: unexpected API {extra} (update EXPECTED_APIS?)")
    return problems


def find_ruby() -> str | None:
    env = os.environ.get("ARLO_RUBY")
    if env:
        return env
    return shutil.which("ruby")


def check_with_ruby(repo_root: Path, ruby: str, ports_dir: Path) -> list[str]:
    """Run the vendored CMock generator for real; returns problems."""
    problems: list[str] = []
    if not (repo_root / TYPE_SANITIZER).is_file():
        problems.append(
            f"{TYPE_SANITIZER}: missing — CMock's generator hard-requires it "
            "(cmock_generator.rb); restore from the pinned Unity commit"
        )
        return problems
    cmock_rb = repo_root / "firmware/vendor/cmock/lib/cmock.rb"
    headers = [ports_dir / n for n in EXPECTED_APIS]
    missing = [str(h) for h in headers if not h.is_file()]
    if missing:
        return [f"{m}: missing" for m in missing]
    with tempfile.TemporaryDirectory(prefix="port_mocks_") as tmp:
        cmd = [ruby, str(cmock_rb), *[str(h) for h in headers]]
        proc = subprocess.run(cmd, cwd=tmp, capture_output=True, text=True, check=False)
        if proc.returncode != 0:
            problems.append(
                f"cmock.rb exited {proc.returncode}:\n{proc.stdout}\n{proc.stderr}"
            )
            return problems
        mocks = Path(tmp) / "mocks"
        for header, expected in EXPECTED_APIS.items():
            mock_h = mocks / f"Mock{header[:-2]}.h"
            if not mock_h.is_file() or mock_h.stat().st_size == 0:
                problems.append(f"{header}: no nonempty Mock{header[:-2]}.h generated")
                continue
            text = mock_h.read_text(encoding="utf-8")
            for api in sorted(expected):
                if f"{api}_CMockExpect" not in text:
                    problems.append(
                        f"{header}: generated mock lacks {api}_CMockExpect*"
                    )
    return problems


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--repo-root", type=Path, default=DEFAULT_REPO_ROOT)
    parser.add_argument(
        "--require-ruby",
        action="store_true",
        help="fail instead of falling back to the structural check",
    )
    args = parser.parse_args(argv)
    repo_root = args.repo_root.resolve()
    ports_dir = repo_root / "firmware/ports"

    ruby = find_ruby()
    if ruby:
        mode = "ruby (vendored CMock generator executed)"
        problems = check_with_ruby(repo_root, ruby, ports_dir)
    elif args.require_ruby:
        print("check_port_mocks: FAIL — no Ruby found ($ARLO_RUBY or PATH)")
        return 1
    else:
        mode = "structural (Ruby unavailable — declaration-subset check only)"
        problems = check_structural(ports_dir)

    print(f"check_port_mocks: mode: {mode}")
    for header in EXPECTED_APIS:
        status = (
            "ok" if not any(p.startswith(f"{header}:") for p in problems) else "FAIL"
        )
        print(f"  {header}: {status}")
    if problems:
        for p in problems:
            print(f"  problem: {p}", file=sys.stderr)
        print(f"check_port_mocks: FAIL ({len(problems)} problem(s))")
        return 1
    print(f"check_port_mocks: OK — {len(EXPECTED_APIS)} port headers parse")
    return 0


if __name__ == "__main__":
    sys.exit(main())
