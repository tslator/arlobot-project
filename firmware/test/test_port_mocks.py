"""test_port_mocks.py — port-header CMock-parseability gate (bead arlobot-m09).

Runs tools/check_port_mocks.py, which proves every firmware/ports/*.h stays
inside the CMock-parsable declaration subset (repo-plan §3.1: CMock generates
the core's mock test seams from ports/*.h). On a machine with Ruby the check
executes the vendored CMock generator for real; without Ruby it falls back to
the structural declaration-subset check and says so on stdout — set
$ARLO_RUBY (or put ruby on PATH) to get the generator-backed proof.

Run from the repo root: pytest firmware/test/test_port_mocks.py
"""

import pathlib
import subprocess
import sys

REPO = pathlib.Path(__file__).resolve().parents[2]


def test_port_headers_parse():
    proc = subprocess.run(
        [sys.executable, str(REPO / "tools/check_port_mocks.py")],
        capture_output=True,
        text=True,
        cwd=REPO,
        timeout=120,
        check=False,
    )
    assert (
        proc.returncode == 0
    ), f"check_port_mocks.py failed ({proc.returncode}):\n{proc.stdout}\n{proc.stderr}"
    assert "check_port_mocks: OK" in proc.stdout
    # The mode line must be honest about what was actually proven.
    assert "mode:" in proc.stdout
