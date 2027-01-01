#!/usr/bin/env python3
"""tools/gen_toolchain_manifest.py — regenerate tools/toolchain.json (ADR-0028).

The manifest records the canonical toolchain versions as they exist *inside
the tools container image*. Run it there via tools/run.sh so the recorded
versions come from the image itself, never from a host guess:

    ./tools/run.sh python3 tools/gen_toolchain_manifest.py
    # or from a host with the daemon, without run.sh:
    docker run --rm arlobot-tools:dev python3 - < tools/gen_toolchain_manifest.py

Only tools that exist in the image are recorded; tools/check_toolchain.py
enforces exactly these entries. Python and uv are always recorded (the
interpreter running this script is the image's python3).
"""

import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
OUT = REPO / "tools" / "toolchain.json"
VERSION_RE = re.compile(r"\d+\.\d+(?:\.\d+)?")

# System tools the gate may use directly (ci.sh prefer_system); extend as the
# gate grows (e.g. gdb, valgrind, gcovr once their steps land).
PROBES = ["gcc", "clang", "cmake", "ctest", "ninja", "doxygen"]


def first_version(text):
    m = VERSION_RE.search(text)
    return m.group(0) if m else None


def probe(name):
    exe = shutil.which(name)
    if exe is None:
        return None
    try:
        out = subprocess.run(
            [exe, "--version"], capture_output=True, text=True, timeout=10
        )
    except OSError:
        return None
    lines = (out.stdout or out.stderr).splitlines()
    return first_version(lines[0] if lines else "")


def main():
    tools = {}
    for name in PROBES:
        v = probe(name)
        if v:
            tools[name] = v
    manifest = {
        "image": os.environ.get("ARLOBOT_TOOLS_IMAGE", "arlobot-tools:dev"),
        "python": ".".join(map(str, sys.version_info[:3])),
        "tools": tools,
        "uv": probe("uv"),
    }
    OUT.write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n")
    print(f"wrote {OUT} (python {manifest['python']}, tools: {', '.join(sorted(tools))})")


if __name__ == "__main__":
    main()
