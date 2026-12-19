#!/usr/bin/env python3
"""Render every .puml file in this folder to .svg using a Kroki server.

No local Java/PlantUML install is required; rendering is delegated to a
Kroki endpoint (default: https://kroki.io). Override with KROKI_URL env var
(e.g. a self-hosted Kroki per arch-kroki-renderer) for offline/confidential use.

Usage:  python3 render_diagrams.py [file.puml ...]
Exit code is non-zero if any diagram fails to render.
"""
import os
import sys
import urllib.request

KROKI = os.environ.get("KROKI_URL", "https://kroki.io") + "/plantuml/svg"


def render(path: str) -> bool:
    with open(path, "rb") as fh:
        src = fh.read()
    req = urllib.request.Request(
        KROKI,
        data=src,
        headers={
            "Content-Type": "text/plain",
            # kroki.io sits behind Cloudflare which rejects the default
            # python-urllib user agent (error 1010).
            "User-Agent": "arch-docs-render/1.0 (plantuml svg build)",
        },
    )
    out = os.path.splitext(path)[0] + ".svg"
    try:
        with urllib.request.urlopen(req, timeout=60) as resp:
            body = resp.read()
        if not body.startswith(b"<svg"):
            print(f"FAIL {path}: server returned non-SVG: {body[:200]!r}")
            return False
        with open(out, "wb") as fh:
            fh.write(body)
        print(f"OK   {path} -> {out} ({len(body)} bytes)")
        return True
    except Exception as exc:  # noqa: BLE001
        body = getattr(exc, "read", lambda: b"")()
        print(f"FAIL {path}: {exc} {body[:400]!r}")
        return False


def main() -> int:
    here = os.path.dirname(os.path.abspath(__file__))
    files = sys.argv[1:] or sorted(
        os.path.join(here, f)
        for f in os.listdir(here)
        if f.endswith(".puml")
    )
    ok = all([render(f) for f in files])
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
