"""conftest.py — layer taxonomy for the host test suite (beads arlobot-xif,
arlobot-rz4.2).

Every test file is tagged with exactly one layer marker so targeted subsets
can run without the full gate:

* ``unit``        — in-process only: no sockets, PTYs, subprocesses, or
                    wall-clock waits (fakes and virtual clocks are fine).
                    This is the fast inner loop (``make test-unit``).
* ``integration`` — real OS resources inside one process: loopback sockets,
                    pty pairs, or the Textual pilot (``make test-integration``).
* ``system``      — launches a built binary as a subprocess: ``arlobot_sim``,
                    the ``arlo``/``arlo-tui`` CLIs, repo tooling, or Docker
                    (``make test-system``).

The map below is the single source of truth: a new test file that is not
listed fails collection, so the taxonomy cannot silently drift. Selection
entry points live in tools/make.sh; the full gate (ci.sh step_test) runs
unfiltered, so markers never change what ``make ci`` executes.

The terminal-summary hook also reports infrastructure skips (missing sim
binary, missing Docker) as a distinct outcome, so a dependency gap cannot
hide behind "N skipped, all green" (arlobot-xif AC3).
"""

from __future__ import annotations

import pytest

# File stem (no .py) -> layer. Keep one line per file; sorted for diffability.
LAYER_BY_FILE: dict[str, str] = {
    "test_bridge_failsafe": "unit",
    "test_bridge_flock": "system",
    "test_bridge_reconnect": "unit",
    "test_bridge_relay": "integration",
    "test_bridge_ros_contract": "unit",
    "test_bridge_ros_docker": "system",
    "test_bridge_sim": "system",
    "test_cal_assembly": "unit",
    "test_cal_e2e_sim": "system",
    "test_cal_ladder": "unit",
    "test_cal_run": "unit",
    "test_cli": "unit",
    "test_cli_e2e": "system",
    "test_console_pose": "unit",
    "test_console_session": "unit",
    "test_console_verbs": "unit",
    "test_link_framing": "unit",
    "test_link_serial": "integration",
    "test_link_session": "unit",
    "test_link_tcp": "integration",
    "test_link_vectors": "integration",
    "test_make_sh_stale_cache": "system",
    "test_packaging_tui_extra": "system",
    "test_psoc_source_roots": "unit",
    "test_session_conformance_sim": "system",
    "test_smoke": "unit",
    "test_tui_app": "integration",
    "test_tui_keys": "integration",
    "test_tui_repl": "integration",
    "test_tui_teleop": "integration",
    "test_tui_topdown": "integration",
    "test_tune_capture_fake": "unit",
    "test_tune_e2e_sim": "system",
    "test_tune_fit": "unit",
    "test_vectors": "unit",
}

# Substrings that mark a skip as an infrastructure gap rather than a
# deliberate conditional skip (skipif reasons in the sim/ROS modules).
_INFRA_SKIP_MARKERS = ("not built", "docker", "ros")


def pytest_collection_modifyitems(
    config: pytest.Config, items: list[pytest.Item]
) -> None:
    """Tag every collected item with its file's layer marker; fail loudly on
    test files missing from LAYER_BY_FILE so new files get classified."""
    untagged: set[str] = set()
    for item in items:
        stem = item.path.stem
        layer = LAYER_BY_FILE.get(stem)
        if layer is None:
            untagged.add(stem)
            continue
        item.add_marker(getattr(pytest.mark, layer))
    if untagged:
        pytest.exit(
            "conftest.py LAYER_BY_FILE is missing entries for: "
            + ", ".join(sorted(untagged))
            + " — add each file with its layer (unit|integration|system)",
            returncode=1,
        )


def pytest_terminal_summary(terminalreporter) -> None:
    """Surface infrastructure skips (missing sim/Docker/ROS) as a distinct
    outcome instead of a silent green (arlobot-xif AC3)."""
    skips = terminalreporter.stats.get("skipped", [])
    infra = []
    for s in skips:
        reason = str(getattr(s, "longrepr", "") or "").lower()
        if any(m in reason for m in _INFRA_SKIP_MARKERS):
            infra.append(s)
    if infra:
        terminalreporter.write_line("")
        terminalreporter.write_line(
            f"INFRASTRUCTURE SKIPS: {len(infra)} test(s) skipped because a "
            "dependency (sim binary / Docker / ROS) is missing — this run did "
            "NOT cover them."
        )
        for s in infra[:10]:
            terminalreporter.write_line(f"  {s.nodeid}")
        if len(infra) > 10:
            terminalreporter.write_line(f"  ... and {len(infra) - 10} more")
