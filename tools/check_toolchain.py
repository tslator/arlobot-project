#!/usr/bin/env python3
"""tools/check_toolchain.py — enforce the tools container as version source of truth.

Per ADR-0028 the tools container image (tools/Dockerfile) plus the uv.lock
resolved under its Python define the canonical toolchain versions for every
flow (host terminal, opencode-container, tools container). This script
compares the active environment against tools/toolchain.json — a manifest
generated from the image by tools/gen_toolchain_manifest.py — and exits 1 on
any drift. To change a version, change the container (or pyproject/uv.lock),
rebuild the image, and regenerate the manifest; never patch versions in a
single environment.

Rules enforced (only for entries present in the manifest):
  * The interpreter running this check (the .venv python selected by
    tools/bootstrap.sh / tools/ci.sh) must match the manifest Python line.
    major.minor must match exactly; a patch-level difference warns only,
    because uv may provide a newer patch of the same line.
  * uv must be on PATH at exactly the pinned version (it is pinned in the
    image and gates what `uv sync --locked` resolves).
  * Every system tool in the manifest "tools" map that is also on PATH must
    report the manifest version. A divergent host copy is an error: remove
    it from PATH (or run the gate in the tools container), or update the
    container and regenerate the manifest. Tools absent from PATH are fine —
    the tools container provides them.

Usage: python3 tools/check_toolchain.py
"""

import json
import re
import shutil
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
MANIFEST = REPO / "tools" / "toolchain.json"
VERSION_RE = re.compile(r"\d+\.\d+(?:\.\d+)?")


def first_version(text):
    """First x.y[.z] token in a tool's --version banner, or None."""
    m = VERSION_RE.search(text)
    return m.group(0) if m else None


def tool_version(name):
    """(path, version) for `name --version`; (None, None) if not on PATH."""
    exe = shutil.which(name)
    if exe is None:
        return None, None
    try:
        out = subprocess.run(
            [exe, "--version"], capture_output=True, text=True, timeout=10
        )
    except OSError:
        return exe, None
    lines = (out.stdout or out.stderr).splitlines()
    return exe, first_version(lines[0] if lines else "")


def main():
    if not MANIFEST.exists():
        print(
            f"ERROR: {MANIFEST} missing — regenerate it:\n"
            "  ./tools/run.sh python3 tools/gen_toolchain_manifest.py",
            file=sys.stderr,
        )
        return 1
    manifest = json.loads(MANIFEST.read_text())
    errors = []
    warnings = []

    want = manifest.get("python")
    have = ".".join(map(str, sys.version_info[:3]))
    if want:
        want_mm = tuple(int(x) for x in want.split(".")[:2])
        if sys.version_info[:2] != want_mm:
            errors.append(
                f"python {have} != tools-container line {want} — recreate the "
                "venv with the pinned interpreter: sh tools/bootstrap.sh"
            )
        elif have != want:
            warnings.append(f"python patch drift: {have} vs container {want} (allowed)")

    want = manifest.get("uv")
    if want:
        exe, have_uv = tool_version("uv")
        if have_uv is None:
            errors.append("uv not found on PATH (required by tools/bootstrap.sh)")
        elif have_uv != want:
            errors.append(
                f"uv {have_uv} != tools-container uv {want} — install uv {want} "
                "or update the container and regenerate tools/toolchain.json"
            )

    for name, want in sorted(manifest.get("tools", {}).items()):
        exe, have_v = tool_version(name)
        if exe is None:
            continue  # absent here: the tools container provides it
        if have_v is None:
            warnings.append(f"{name} ({exe}): could not parse --version output")
        elif have_v != want:
            errors.append(
                f"{name} {have_v} on PATH ({exe}) != tools-container {name} {want} "
                "— remove the host copy from PATH (or run the gate in the tools "
                "container), or update the container and regenerate "
                "tools/toolchain.json"
            )

    for w in warnings:
        print(f"WARN  {w}")
    if errors:
        for e in errors:
            print(f"ERROR {e}", file=sys.stderr)
        print(
            "FAILED: toolchain drift from the tools container (ADR-0028)",
            file=sys.stderr,
        )
        return 1
    print(
        f"toolchain check OK: python {'.'.join(map(str, sys.version_info[:3]))}, "
        f"manifest {MANIFEST.name} (image {manifest.get('image', '?')})"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
