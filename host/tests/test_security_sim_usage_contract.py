"""test_security_sim_usage_contract.py — the sim's --tcp usage contract is
loopback-named (security review arlobot-4jd6.30, docs/security/
control-interface-boundaries.md §4/§6.2).

The sim link has **no authentication**; the documented convention is to
bind loopback (``--tcp 127.0.0.1:PORT``), but the parser accepts any
dotted-quad — so what can be machine-checked from the host side is the
contract itself: the usage text names the loopback form, the parser
rejects everything that is not ``IPv4:port``, and a contract-conforming
launch really listens on loopback. The convention's *enforcement* (a
non-loopback bind needs no special flag) is documented as residual risk
in the security review, not claimed here.
"""

from __future__ import annotations

import pathlib
import select
import socket
import subprocess
import time

import pytest

SIM = pathlib.Path(__file__).resolve().parents[2] / "build" / "arlobot_sim"

pytestmark = pytest.mark.skipif(not SIM.exists(), reason="arlobot_sim not built")

USAGE_LINE = "usage: arlobot_sim --tcp 127.0.0.1:PORT --nvm-file PATH"


def run_sim(*args: str, timeout: float = 5.0) -> subprocess.CompletedProcess[str]:
    # check=False on purpose: these tests assert on the refusal exit
    # codes (2 = CLI validation failure), so a non-zero exit is the
    # expected outcome, not an error to raise on.
    return subprocess.run(
        [str(SIM), *args],
        check=False,
        capture_output=True,
        text=True,
        timeout=timeout,
    )


def free_port() -> int:
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = int(s.getsockname()[1])
    s.close()
    return port


class TestUsageContractText:
    """The usage contract itself names the loopback bind."""

    def test_help_prints_loopback_usage(self) -> None:
        proc = run_sim("--help")
        assert proc.returncode == 0
        assert USAGE_LINE in proc.stdout

    def test_missing_tcp_refused_with_loopback_usage(self) -> None:
        # No --tcp at all: refused (exit 2 = CLI validation failure) and
        # the error names the required loopback form verbatim.
        proc = run_sim("--nvm-file", "/tmp/unused-nvm.bin")
        assert proc.returncode == 2
        assert "missing required --tcp 127.0.0.1:PORT" in proc.stderr
        assert USAGE_LINE in proc.stderr


class TestTcpArgContract:
    """--tcp accepts only the strict IPv4:port contract form."""

    def test_hostname_host_rejected(self, tmp_path: pathlib.Path) -> None:
        # "localhost" would resolve to loopback, yet the contract demands
        # the dotted-quad literal — the usage text is the exact accepted
        # form, nothing looser.
        proc = run_sim(
            "--tcp", "localhost:5005", "--nvm-file", str(tmp_path / "nvm.bin")
        )
        assert proc.returncode == 2
        assert "dotted-quad" in proc.stderr

    def test_value_without_port_rejected(self, tmp_path: pathlib.Path) -> None:
        proc = run_sim("--tcp", "0.0.0.0", "--nvm-file", str(tmp_path / "nvm.bin"))
        assert proc.returncode == 2


class TestLoopbackLaunch:
    """A contract-conforming launch listens on loopback."""

    def test_sim_reports_loopback_listen(self, tmp_path: pathlib.Path) -> None:
        port = free_port()
        proc = subprocess.Popen(
            [
                str(SIM),
                "--tcp",
                f"127.0.0.1:{port}",
                "--nvm-file",
                str(tmp_path / "nvm.bin"),
            ],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.PIPE,
            text=True,
        )
        try:
            # The startup line echoes the bound address:
            # "arlobot_sim: listening on 127.0.0.1:PORT (nvm-file ...)".
            deadline = time.monotonic() + 5.0
            assert proc.stderr is not None
            seen = ""
            while time.monotonic() < deadline and "listening on" not in seen:
                ready, _, _ = select.select([proc.stderr], [], [], 0.1)
                if ready:
                    line = proc.stderr.readline()
                    if not line:  # EOF: the sim exited early
                        break
                    seen += line
            assert (
                f"listening on 127.0.0.1:{port}" in seen
            ), f"sim never reported a loopback listen address; stderr:\n{seen}"
            # And loopback really accepts connections at that port.
            probe = socket.create_connection(("127.0.0.1", port), timeout=2.0)
            probe.close()
        finally:
            proc.terminate()
            proc.wait(timeout=5)
