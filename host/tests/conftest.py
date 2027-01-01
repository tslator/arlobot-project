"""conftest.py — layer + area taxonomy for the host test suite (beads
arlobot-xif, arlobot-rz4.2, arlobot-rz4.5).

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

A second, orthogonal axis tags every file with exactly one functional
*area* (``protocol`` / ``control`` / ``nvm`` / ``cal`` / ``tune`` / ``link``
/ ``bridge`` / ``tui`` / ``cli``) so ``make test-area cal`` selects the same
functional slice across the C and Python stacks (arlobot-rz4.5).

The maps below are the single source of truth: a new test file that is not
listed fails collection, so the taxonomy cannot silently drift. Selection
entry points live in tools/make.sh; the full gate (ci.sh step_test) runs
unit/integration tests in parallel and the remaining tests serially.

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
    "test_make_sh_operator_targets": "unit",
    "test_make_sh_stale_cache": "system",
    "test_managed_relay_prototype": "unit",
    "test_packaging_tui_extra": "system",
    "test_psoc_source_roots": "unit",
    "test_run_sh_network": "system",
    "test_run_sh_tty": "unit",
    "test_security_relay_default_bind": "integration",
    "test_security_sim_usage_contract": "system",
    "test_session_conformance_sim": "system",
    "test_smoke": "unit",
    "test_test_select": "system",
    "test_tui_app": "integration",
    "test_tui_keys": "integration",
    "test_tui_repl": "integration",
    "test_tui_teleop": "integration",
    "test_tui_topdown": "integration",
    "test_tune_capture_fake": "unit",
    "test_tune_e2e_sim": "system",
    "test_tune_fit": "unit",
    "test_unit_naming": "unit",
    "test_unity_exit_codes": "unit",
    "test_validate_metrics": "unit",
    "test_validate_e2e_sim": "system",
    "test_validate_run": "unit",
    "test_vectors": "unit",
}

# File stem (no .py) -> functional area (bead arlobot-rz4.5). Orthogonal to
# the layer axis: every file gets exactly one area, and the two axes combine
# (e.g. ``pytest -m cal`` vs ``pytest -m "cal and system"``). Keep one line
# per file; sorted for diffability. Judgment calls (noted in the bead):
# console_* files test the framework-agnostic console core behind the Textual
# TUI -> tui; test_packaging_tui_extra guards the [tui] extra -> tui; the
# packaging/make.sh harness files (test_smoke, test_cli, test_make_sh_stale_cache)
# are CLI-surface tooling -> cli; test_psoc_source_roots guards the firmware
# project trees -> control.
AREA_BY_FILE: dict[str, str] = {
    "test_bridge_failsafe": "bridge",
    "test_bridge_flock": "bridge",
    "test_bridge_reconnect": "bridge",
    "test_bridge_relay": "bridge",
    "test_bridge_ros_contract": "bridge",
    "test_bridge_ros_docker": "bridge",
    "test_bridge_sim": "bridge",
    "test_cal_assembly": "cal",
    "test_cal_e2e_sim": "cal",
    "test_cal_ladder": "cal",
    "test_cal_run": "cal",
    "test_cli": "cli",
    "test_cli_e2e": "cli",
    "test_console_pose": "tui",
    "test_console_session": "tui",
    "test_console_verbs": "tui",
    "test_link_framing": "link",
    "test_link_serial": "link",
    "test_link_session": "link",
    "test_link_tcp": "link",
    "test_link_vectors": "link",
    "test_make_sh_operator_targets": "control",
    "test_make_sh_stale_cache": "cli",
    "test_managed_relay_prototype": "bridge",
    "test_packaging_tui_extra": "tui",
    "test_psoc_source_roots": "control",
    "test_run_sh_network": "control",
    "test_run_sh_tty": "control",
    "test_security_relay_default_bind": "bridge",
    "test_security_sim_usage_contract": "bridge",
    "test_session_conformance_sim": "protocol",
    "test_smoke": "cli",
    "test_test_select": "cli",
    "test_tui_app": "tui",
    "test_tui_keys": "tui",
    "test_tui_repl": "tui",
    "test_tui_teleop": "tui",
    "test_tui_topdown": "tui",
    "test_tune_capture_fake": "tune",
    "test_tune_e2e_sim": "tune",
    "test_tune_fit": "tune",
    "test_unit_naming": "protocol",
    "test_unity_exit_codes": "control",
    "test_validate_e2e_sim": "cal",
    "test_validate_metrics": "cal",
    "test_validate_run": "cal",
    "test_vectors": "protocol",
}

# Substrings that mark a skip as an infrastructure gap rather than a
# deliberate conditional skip (skipif reasons in the sim/ROS modules).
_INFRA_SKIP_MARKERS = ("not built", "docker", "ros")


def pytest_collection_modifyitems(
    config: pytest.Config, items: list[pytest.Item]
) -> None:
    """Tag every collected item with its file's layer and area markers; fail
    loudly on test files missing from either map so new files get classified
    on both axes."""
    untagged_layer: set[str] = set()
    untagged_area: set[str] = set()
    for item in items:
        stem = item.path.stem
        layer = LAYER_BY_FILE.get(stem)
        if layer is None:
            untagged_layer.add(stem)
        else:
            item.add_marker(getattr(pytest.mark, layer))
        area = AREA_BY_FILE.get(stem)
        if area is None:
            untagged_area.add(stem)
        else:
            item.add_marker(getattr(pytest.mark, area))
    if untagged_layer:
        pytest.exit(
            "conftest.py LAYER_BY_FILE is missing entries for: "
            + ", ".join(sorted(untagged_layer))
            + " — add each file with its layer (unit|integration|system)",
            returncode=1,
        )
    if untagged_area:
        pytest.exit(
            "conftest.py AREA_BY_FILE is missing entries for: "
            + ", ".join(sorted(untagged_area))
            + " — add each file with its area (protocol|control|nvm|cal|tune"
            "|link|bridge|tui|cli)",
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
