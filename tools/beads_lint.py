#!/usr/bin/env python3
"""Bead description gate: section lint + readability check (bead arlobot-aw3).

Fails (exit 1) when any OPEN bead:
  1. misses a type-required section (delegates to `bd lint --json`, which is
     advisory on its own), or
  2. has a flattened "run-on" description: longer than 400 characters with
     no blank line and no list/heading marker on any line.

Closed beads are historical records and are not gated.

Usage: tools/beads_lint.py   (from anywhere; runs bd in the repo root)
"""
import json
import re
import subprocess
import sys

REPO = __file__.rsplit("/tools/", 1)[0]
MAX_FLAT = 400
LIST_RE = re.compile(r"^\s*(?:[-*\u2022]|\d+[.)]|#{1,3}\s)")


def main():
    fail = 0

    r = subprocess.run(["bd", "lint", "--json"], capture_output=True,
                       text=True, cwd=REPO)
    if r.returncode != 0:
        print("bd lint failed to run:\n" + r.stderr, file=sys.stderr)
        return 2
    for res in json.loads(r.stdout).get("results") or []:
        if res.get("warnings"):
            fail = 1
            print("SECTIONS  %s [%s]: missing %s"
                  % (res["id"], res["type"], ", ".join(res["missing"])))

    r = subprocess.run(["bd", "list", "--status", "open", "--json"],
                       capture_output=True, text=True, cwd=REPO)
    issues = json.loads(r.stdout)
    for it in issues:
        desc = it.get("description") or ""
        if len(desc) > MAX_FLAT and "\n\n" not in desc \
                and not any(LIST_RE.match(l) for l in desc.splitlines()):
            fail = 1
            print("READABILITY  %s: %d-char description with no blank line "
                  "or list marker (reformat with paragraphs/bullets)"
                  % (it["id"], len(desc)))

    if fail:
        print("\nbead gate FAILED — fix sections with `bd lint` output and "
              "reformat flattened descriptions (bd update <id> --body-file).",
              file=sys.stderr)
    else:
        print("bead gate OK: %d open issues, no section or readability "
              "warnings." % len(issues))
    return fail


if __name__ == "__main__":
    sys.exit(main())
