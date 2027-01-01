"""conftest.py — layer + area + acceptance taxonomy for the host test suite
(beads arlobot-xif, arlobot-rz4.2, arlobot-rz4.5, arlobot-ourl.2).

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

A third, orthogonal axis marks the *acceptance* evidence: the scenarios that
the inventory in docs/architecture/arlo-acceptance-inventory.md cites as
proof for a numbered requirement (B1, C2, H0, ...). Unlike layer and area,
acceptance is opt-in — a file absent from the maps below is simply not
acceptance evidence — and it is per-scenario where one file mixes acceptance
and non-acceptance tests (see ACCEPTANCE_SCENARIOS). The sanctioned runner
is ``make test-acceptance`` (tools/test_select.sh ``acceptance``), which
also covers the C side (CTest label ``acceptance``) and the checks that run
outside pytest host/.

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
    "test_acceptance_select": "system",
    "test_bridge_failsafe": "unit",
    "test_bridge_flock": "system",
    "test_bridge_reconnect": "unit",
    "test_bridge_relay": "integration",
    "test_bridge_ros_contract": "unit",
    "test_bridge_ros_docker": "system",
    "test_bridge_sim": "system",
    "test_cal_assembly": "unit",
    "test_cal_ci_acceptance": "system",
    "test_cal_e2e_sim": "system",
    "test_cal_ladder": "unit",
    "test_cal_run": "unit",
    "test_check_codegen": "unit",
    "test_cli": "unit",
    "test_cli_e2e": "system",
    "test_console_pose": "unit",
    "test_console_session": "unit",
    "test_console_verbs": "unit",
    "test_fi_stall_pin": "system",
    "test_link_framing": "unit",
    "test_link_serial": "integration",
    "test_link_session": "unit",
    "test_link_tcp": "integration",
    "test_link_vectors": "integration",
    "test_make_bench_targets": "unit",
    "test_make_sh_operator_targets": "unit",
    "test_make_sh_stale_cache": "system",
    "test_managed_relay_prototype": "unit",
    "test_packaging_tui_extra": "system",
    "test_port_mocks": "system",
    "test_psoc_source_roots": "unit",
    "test_render_codec_c": "unit",
    "test_run_sh_network": "system",
    "test_run_sh_tty": "unit",
    "test_security_relay_default_bind": "integration",
    "test_security_sim_usage_contract": "system",
    "test_session_conformance_sim": "system",
    "test_smoke": "unit",
    "test_spec_crc_kat": "unit",
    "test_test_select": "system",
    "test_tui_app": "integration",
    "test_tui_keys": "integration",
    "test_tui_repl": "integration",
    "test_tui_safety_journey_sim": "system",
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
    "test_vectors_selfcheck": "unit",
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
    "test_acceptance_select": "cli",
    "test_bridge_failsafe": "bridge",
    "test_bridge_flock": "bridge",
    "test_bridge_reconnect": "bridge",
    "test_bridge_relay": "bridge",
    "test_bridge_ros_contract": "bridge",
    "test_bridge_ros_docker": "bridge",
    "test_bridge_sim": "bridge",
    "test_cal_assembly": "cal",
    "test_cal_ci_acceptance": "cal",
    "test_cal_e2e_sim": "cal",
    "test_cal_ladder": "cal",
    "test_cal_run": "cal",
    "test_check_codegen": "protocol",
    "test_cli": "cli",
    "test_cli_e2e": "cli",
    "test_console_pose": "tui",
    "test_console_session": "tui",
    "test_console_verbs": "tui",
    "test_fi_stall_pin": "cal",
    "test_link_framing": "link",
    "test_link_serial": "link",
    "test_link_session": "link",
    "test_link_tcp": "link",
    "test_link_vectors": "link",
    "test_make_bench_targets": "control",
    "test_make_sh_operator_targets": "control",
    "test_make_sh_stale_cache": "cli",
    "test_managed_relay_prototype": "bridge",
    "test_packaging_tui_extra": "tui",
    "test_port_mocks": "control",
    "test_psoc_source_roots": "control",
    "test_render_codec_c": "protocol",
    "test_run_sh_network": "control",
    "test_run_sh_tty": "control",
    "test_security_relay_default_bind": "bridge",
    "test_security_sim_usage_contract": "bridge",
    "test_session_conformance_sim": "protocol",
    "test_smoke": "cli",
    "test_spec_crc_kat": "protocol",
    "test_test_select": "cli",
    "test_tui_app": "tui",
    "test_tui_keys": "tui",
    "test_tui_repl": "tui",
    "test_tui_safety_journey_sim": "tui",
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
    "test_vectors_selfcheck": "protocol",
}

# ---------------------------------------------------------------------------
# Acceptance axis (bead arlobot-ourl.2)
#
# Orthogonal to layer and area: marks the tests the acceptance inventory
# (docs/architecture/arlo-acceptance-inventory.md) cites as evidence for a
# numbered requirement. Values are the inventory requirement IDs so a mapping
# change is traceable to an inventory row. Absence from these maps means
# "not acceptance evidence" — unlike layer/area there is no fail-loud, because
# most of the suite is regression coverage, not acceptance evidence.
#
# To add or change a mapping: find the requirement row in the inventory, then
# add the file stem here (whole file) or list the specific test names in
# ACCEPTANCE_SCENARIOS (mixed files). C-side evidence is labeled in
# firmware/CMakeLists.txt (ctest -L acceptance); cal and sim-smoke evidence
# lives outside host/tests and is invoked by tools/test_select.sh directly.
# ---------------------------------------------------------------------------

# File stem -> inventory requirement IDs (every test in the file is evidence).
ACCEPTANCE_BY_FILE: dict[str, str] = {
    "test_bridge_failsafe": "B1",  # §7.1 T4-T6, T9 ROS-free mirrors
    "test_bridge_flock": "B1, H0",  # flock hold + "port busy" contract
    "test_bridge_reconnect": "B1",  # §7.1 T8 backoff/re-HELLO/no-replay
    "test_cal_e2e_sim": "C2",  # cal-capture §3-§9 headless e2e
    "test_cli_e2e": "H1",  # §10.2 CLI verbs + binary discovery
    "test_link_framing": "H0",  # §10.1 framing resync rules
    "test_link_serial": "H0",  # §10.1 pyserial transport + flock
    "test_link_session": "H0",  # §10.1 retry/ack budgets
    "test_link_tcp": "H0",  # §10.1 TCP transport
    "test_link_vectors": "H0",  # §10.1 golden-vector replay
    "test_psoc_source_roots": "F1",  # §9 source-root gate
    "test_session_conformance_sim": "E2",  # §8 session conformance (a)-(e)
    "test_tui_safety_journey_sim": "S12",  # operator-facing ESTOP latch/clear mirror
    "test_vectors": "D1",  # §5.6 golden-vector corpus parity
}

# File stem -> the specific test names that are acceptance evidence, for
# files that mix acceptance and non-acceptance tests. Parametrized cases
# match on the base function name (bracket ids stripped).
ACCEPTANCE_SCENARIOS: dict[str, set[str]] = {
    # B2 ROS-free contract mirrors (inventory §4 rows citing this file).
    "test_bridge_ros_contract": {
        "test_rows_match_seven_one_table",  # §7.1 topic table (T1)
        "test_qos_profiles_match_seven_one_table",  # §7.1 QoS profiles (T1)
        "test_fault_bits_pass_through_verbatim",  # safety §8 flag passthrough
        "test_rising_edge_fires_once_held_true_is_silent",  # §7.1 T2
        "test_port_busy_is_terminal_with_frozen_diagnostic",  # §7.1 T7
        "test_deadline_is_pinned_at_200ms",  # §7.1 T9 (C15)
        "test_250ms_stall_fires_on_next_iteration",  # §7.1 T9 (C15)
    },
}

# File stem -> requirement IDs for evidence that needs an *external
# environment* (ROS container). These get the ``acceptance_env`` marker so
# ``make test-acceptance`` can list them as NOT VERIFIED instead of silently
# passing or silently omitting them; they never run in the sanctioned runner.
ACCEPTANCE_ENV_BY_FILE: dict[str, str] = {
    "test_bridge_ros_docker": "B2",  # §7.1 T1-T10 inside ros:humble
}


def _scenario_name(item: pytest.Item) -> str:
    """Base test-function name for an item, with any parametrization id
    stripped so ACCEPTANCE_SCENARIOS can list plain function names."""
    name = getattr(item, "originalname", None) or item.name
    return name.split("[", 1)[0]


# Substrings that mark a skip as an infrastructure gap rather than a
# deliberate conditional skip (skipif reasons in the sim/ROS modules).
_INFRA_SKIP_MARKERS = ("not built", "docker", "ros")


def pytest_collection_modifyitems(
    config: pytest.Config, items: list[pytest.Item]
) -> None:
    """Tag every collected item with its file's layer and area markers; fail
    loudly on test files missing from either map so new files get classified
    on both axes. Then apply the opt-in acceptance axis (whole-file maps or
    per-scenario sets for mixed files)."""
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
        # Acceptance axis: opt-in, per-scenario where the file is mixed.
        is_env = stem in ACCEPTANCE_ENV_BY_FILE
        if is_env or stem in ACCEPTANCE_BY_FILE or stem in ACCEPTANCE_SCENARIOS:
            scenarios = ACCEPTANCE_SCENARIOS.get(stem)
            if scenarios is None or _scenario_name(item) in scenarios:
                item.add_marker(
                    getattr(pytest.mark, "acceptance_env" if is_env else "acceptance")
                )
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
