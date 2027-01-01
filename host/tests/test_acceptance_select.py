"""Focused tests for the acceptance axis (bead arlobot-ourl.2).

Two groups:

1. Aggregation (``test_verdict_*``): drive ``tools/test_select.sh acceptance``
   against stub ctest/pytest/python binaries whose exit codes and output are
   controlled by env vars, so every verdict path (pass / fail / incomplete)
   is exercised without a real build. Pins the contract that an incomplete
   run — missing binaries, zero selected tests, skipped required cases —
   never prints as acceptance success.

1b. Durable summary (``test_summary_*``, bead arlobot-ourl.6): the same stub
    runs must always write ``$build_dir/acceptance-summary.txt`` with one
    verdict line per inventoried scenario (PASS / FAIL / NOT VERIFIED) plus
    the aggregate RESULT line, so CI can publish per-scenario evidence and a
    run with unrunnable prerequisites can never be summarized as passing.

2. Selection (``test_marker_*``): run the real pytest against a temp dir
   holding the real host/tests/conftest.py plus fixture files whose stems
   and function names already exist in the ACCEPTANCE_* maps, proving the
   marker application (whole-file, mixed-file scenario granularity,
   parametrized ids, acceptance_env) and that the layer axis is untouched.
"""

from __future__ import annotations

import os
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

REPO_ROOT = Path(__file__).resolve().parents[2]

# ---------------------------------------------------------------------------
# Group 1: aggregation of the `acceptance` command in tools/test_select.sh
# ---------------------------------------------------------------------------

_CTEST_STUB = """#!/bin/sh
printf '%s\\n' "$*" >> "$CTEST_ARGS_FILE"
exit "$CTEST_RC"
"""

_PYTEST_STUB = """#!/bin/sh
printf '%s\\n' "$*" >> "$PYTEST_ARGS_FILE"
case "$*" in
  *test_cal_ci_acceptance.py*)
    printf 'CALENV %s|%s\\n' "$ARLOBOT_SIM" "$ARLO_FI_SIM_BIN"
    printf '%s\\n' "$CAL_OUT"; exit "$CAL_RC" ;;
  *--collect-only*) printf '%s\\n' "$COLLECT_OUT"; exit "$COLLECT_RC" ;;
  *) printf '%s\\n' "$HOST_OUT"; exit "$HOST_RC" ;;
esac
"""

_PYTHON_STUB = """#!/bin/sh
printf '%s\\n' "$*" >> "$SIM_ARGS_FILE"
exit "$SIM_RC"
"""

_PASS_SUMMARY = "5 passed in 1.00s"
_COLLECT_OUT = "test_bridge_ros_docker.py::test_T1_topics_types_qos\n1 test collected"


def _make_repo(tmp_path: Path, *, with_bins: bool) -> Path:
    """Build a stub repo tree: the real test_select.sh plus stub runners and
    a configured build dir. Returns the tmp repo root."""
    tools = tmp_path / "tools"
    tools.mkdir()
    shutil.copyfile(REPO_ROOT / "tools/test_select.sh", tools / "test_select.sh")
    ctest = tools / "ctest"
    ctest.write_text(_CTEST_STUB)
    ctest.chmod(0o755)
    venv_bin = tmp_path / ".venv/bin"
    venv_bin.mkdir(parents=True)
    for name, body in (("pytest", _PYTEST_STUB), ("python", _PYTHON_STUB)):
        script = venv_bin / name
        script.write_text(body)
        script.chmod(0o755)
    build_dir = tmp_path / "build-tools"
    build_dir.mkdir()
    (build_dir / "CMakeCache.txt").touch()
    if with_bins:
        for binary in ("arlobot_sim", "arlobot_sim_fi"):
            path = build_dir / binary
            path.write_text("#!/bin/sh\nexit 0\n")
            path.chmod(0o755)
    return tmp_path


def _run_acceptance(
    tmp_path: Path,
    *,
    ctest_rc: int = 0,
    host_rc: int = 0,
    host_out: str = _PASS_SUMMARY,
    cal_rc: int = 0,
    cal_out: str = _PASS_SUMMARY,
    collect_rc: int = 0,
    sim_rc: int = 0,
    with_bins: bool = True,
) -> subprocess.CompletedProcess[str]:
    repo = _make_repo(tmp_path, with_bins=with_bins)
    env = os.environ.copy()
    env.update(
        PATH=f"{repo / 'tools'}{os.pathsep}{env.get('PATH', '')}",
        ARLOBOT_BUILD_DIR="build-tools",
        ARLOBOT_TEST_JOBS="1",
        CTEST_RC=str(ctest_rc),
        CTEST_ARGS_FILE=str(tmp_path / "ctest-args"),
        HOST_RC=str(host_rc),
        HOST_OUT=host_out,
        CAL_RC=str(cal_rc),
        CAL_OUT=cal_out,
        COLLECT_RC=str(collect_rc),
        COLLECT_OUT=_COLLECT_OUT,
        SIM_RC=str(sim_rc),
        SIM_ARGS_FILE=str(tmp_path / "sim-args"),
        PYTEST_ARGS_FILE=str(tmp_path / "pytest-args"),
    )
    return subprocess.run(
        ["sh", str(repo / "tools/test_select.sh"), "acceptance"],
        cwd=repo,
        env=env,
        capture_output=True,
        text=True,
        check=False,
        timeout=30,
    )


def test_verdict_all_legs_pass(tmp_path: Path) -> None:
    result = _run_acceptance(tmp_path)
    assert result.returncode == 0, result.stdout + result.stderr
    assert "RESULT: PASS" in result.stdout
    assert "NOT VERIFIED" in result.stdout
    # The external-env listing shows the collected ROS-container node ids.
    assert "test_bridge_ros_docker.py::test_T1_topics_types_qos" in result.stdout
    ctest_args = (tmp_path / "ctest-args").read_text()
    assert "-L acceptance" in ctest_args
    assert "-E ^sim_smoke$" in ctest_args  # sim_smoke has its own leg
    pytest_args = (tmp_path / "pytest-args").read_text()
    assert "host/ -m acceptance -rs" in pytest_args
    assert "firmware/test/test_cal_ci_acceptance.py" in pytest_args


def test_verdict_ctest_no_tests_selected_is_incomplete(tmp_path: Path) -> None:
    result = _run_acceptance(tmp_path, ctest_rc=8)
    assert result.returncode == 3
    assert "ctest leg INCOMPLETE" in result.stdout
    assert "RESULT: INCOMPLETE" in result.stdout


def test_verdict_ctest_failure_is_fail(tmp_path: Path) -> None:
    result = _run_acceptance(tmp_path, ctest_rc=6)
    assert result.returncode == 1
    assert "ctest leg FAIL" in result.stdout
    assert "RESULT: FAIL" in result.stdout


def test_verdict_host_zero_selected_is_incomplete(tmp_path: Path) -> None:
    result = _run_acceptance(tmp_path, host_rc=5)
    assert result.returncode == 3
    assert "host leg INCOMPLETE (zero tests selected)" in result.stdout
    assert "RESULT: INCOMPLETE" in result.stdout


def test_verdict_host_skipped_cases_is_incomplete(tmp_path: Path) -> None:
    result = _run_acceptance(tmp_path, host_rc=0, host_out="1 skipped in 0.50s")
    assert result.returncode == 3
    assert "host leg INCOMPLETE (required cases skipped" in result.stdout
    assert "RESULT: INCOMPLETE" in result.stdout


def test_verdict_host_failure_is_fail(tmp_path: Path) -> None:
    result = _run_acceptance(tmp_path, host_rc=1, host_out="1 failed in 0.50s")
    assert result.returncode == 1
    assert "host leg FAIL" in result.stdout
    assert "RESULT: FAIL" in result.stdout


def test_verdict_missing_sim_binaries_is_incomplete(tmp_path: Path) -> None:
    # Even with every other leg green, missing binaries must never print as
    # acceptance success (cal and sim-smoke legs cannot run).
    result = _run_acceptance(tmp_path, with_bins=False)
    assert result.returncode == 3
    assert "cal leg INCOMPLETE" in result.stdout
    assert "sim-smoke leg INCOMPLETE" in result.stdout
    assert "RESULT: INCOMPLETE" in result.stdout


def test_verdict_cal_skipped_case_is_incomplete(tmp_path: Path) -> None:
    result = _run_acceptance(tmp_path, cal_rc=0, cal_out="2 skipped in 0.50s")
    assert result.returncode == 3
    assert "cal leg INCOMPLETE (required cases skipped" in result.stdout


def test_verdict_cal_binary_env_is_passed_through(tmp_path: Path) -> None:
    result = _run_acceptance(tmp_path)
    assert result.returncode == 0
    # The cal leg must point the acceptance file at the configured build.
    assert "CALENV build-tools/arlobot_sim|build-tools/arlobot_sim_fi" in result.stdout


def test_verdict_sim_smoke_failure_is_fail(tmp_path: Path) -> None:
    result = _run_acceptance(tmp_path, sim_rc=1)
    assert result.returncode == 1
    assert "sim-smoke leg FAIL" in result.stdout
    assert "RESULT: FAIL" in result.stdout


def test_verdict_external_env_listing_failure_is_incomplete(tmp_path: Path) -> None:
    result = _run_acceptance(tmp_path, collect_rc=4)
    assert result.returncode == 3
    assert "external-env listing INCOMPLETE" in result.stdout


def test_verdict_fail_outranks_incomplete(tmp_path: Path) -> None:
    result = _run_acceptance(tmp_path, host_rc=1, with_bins=False)
    assert result.returncode == 1
    assert "RESULT: FAIL" in result.stdout


# ---------------------------------------------------------------------------
# Group 1b: durable per-scenario summary file (bead arlobot-ourl.6)
# ---------------------------------------------------------------------------


def _summary(tmp_path: Path) -> str:
    """Read the durable summary the acceptance command must always write."""
    path = tmp_path / "build-tools" / "acceptance-summary.txt"
    assert path.exists(), f"summary file missing: {path}"
    return path.read_text()


def test_summary_all_pass_has_per_scenario_lines(tmp_path: Path) -> None:
    result = _run_acceptance(tmp_path)
    assert result.returncode == 0, result.stdout + result.stderr
    summary = _summary(tmp_path)
    # One PASS line per automated leg that ran...
    assert "PASS" in summary and "ctest -L acceptance" in summary
    assert "pytest host/ -m acceptance" in summary
    assert "cal-capture" in summary
    assert "simulator smoke" in summary
    # ...and one NOT VERIFIED line per external-environment scenario that
    # this runner can never execute (ROS B2, ROS B3 smoke, F3, F4, soak).
    not_verified = [
        line for line in summary.splitlines() if line.startswith("NOT VERIFIED")
    ]
    assert len(not_verified) >= 5, summary
    assert any("B2" in line for line in not_verified)
    assert any("B3" in line for line in not_verified)
    assert any("F3" in line for line in not_verified)
    assert any("F4" in line for line in not_verified)
    assert any("USB-UART" in line for line in not_verified)
    # The aggregate verdict is the last line, and it is echoed to stdout too.
    assert summary.rstrip().endswith(
        "RESULT: PASS — every runnable acceptance leg passed; the external-environment checks listed above remain NOT VERIFIED"
    )
    assert "acceptance summary — generated" in result.stdout
    assert "acceptance-summary.txt" in result.stdout


def test_summary_unavailable_prerequisite_is_never_pass(tmp_path: Path) -> None:
    # Missing simulator binaries: the runner must exit 3 and the durable
    # summary must say INCOMPLETE with the reason — never a passing result.
    result = _run_acceptance(tmp_path, with_bins=False)
    assert result.returncode == 3
    summary = _summary(tmp_path)
    assert "RESULT: INCOMPLETE" in summary
    assert "RESULT: PASS" not in summary
    assert "simulator binaries missing (build first)" in summary
    assert "simulator binary missing (build first)" in summary


def test_summary_failure_records_failed_scenario(tmp_path: Path) -> None:
    result = _run_acceptance(tmp_path, ctest_rc=6)
    assert result.returncode == 1
    summary = _summary(tmp_path)
    assert "RESULT: FAIL" in summary
    assert any(
        line.startswith("FAIL") and "ctest -L acceptance" in line
        for line in summary.splitlines()
    )


# ---------------------------------------------------------------------------
# Group 2: marker selection via the real conftest.py maps
# ---------------------------------------------------------------------------

# Fixture files reuse stems and function names that already exist in the
# conftest maps, so the real maps are exercised without touching real tests.
_FIXTURES = {
    # Whole-file acceptance map entry (D1).
    "test_vectors.py": (
        "def test_corpus_matches_index_manifest():\n    assert True\n"
        "def test_golden_vector_round_trip():\n    assert True\n"
        "def test_negative_rejected():\n    assert True\n"
    ),
    # Not acceptance at all (unit;cli).
    "test_smoke.py": "def test_noop():\n    assert True\n",
    # Mixed file: only the listed scenarios are acceptance (B2 mirrors).
    "test_bridge_ros_contract.py": (
        "import pytest\n"
        "def test_rows_match_seven_one_table():\n    assert True\n"
        "def test_qos_translation_to_profile():\n    assert True\n"
        "@pytest.mark.parametrize('n', [1, 2])\n"
        "def test_deadline_is_pinned_at_200ms(n):\n    assert True\n"
    ),
    # External-environment evidence (B2): acceptance_env, never acceptance.
    "test_bridge_ros_docker.py": ("def test_T1_topics_types_qos():\n    assert True\n"),
}


@pytest.fixture()
def marker_repo(tmp_path: Path) -> Path:
    shutil.copyfile(REPO_ROOT / "host/tests/conftest.py", tmp_path / "conftest.py")
    for name, body in _FIXTURES.items():
        (tmp_path / name).write_text(body)
    return tmp_path


def _collect(repo: Path, expression: str) -> list[str]:
    env = os.environ.copy()
    env.update(PYTEST_DISABLE_PLUGIN_AUTOLOAD="1", PYTEST_PLUGINS="random_order.plugin")
    env.pop("PYTEST_ADDOPTS", None)
    result = subprocess.run(
        [
            sys.executable,
            "-m",
            "pytest",
            "-c",
            str(REPO_ROOT / "host/pyproject.toml"),
            "--collect-only",
            "-q",
            "-m",
            expression,
            str(repo),
        ],
        env=env,
        capture_output=True,
        text=True,
        check=False,
        timeout=60,
    )
    assert result.returncode == 0, result.stdout + result.stderr
    return [line for line in result.stdout.splitlines() if "::" in line]


def test_marker_whole_file_and_mixed_file_selection(marker_repo: Path) -> None:
    selected = set(_collect(marker_repo, "acceptance"))
    joined = "\n".join(selected)
    # Whole-file map: every test in test_vectors.py is acceptance evidence.
    assert "test_vectors.py::test_golden_vector_round_trip" in joined
    assert "test_vectors.py::test_negative_rejected" in joined
    # Mixed file: only the inventoried scenarios are selected...
    assert "test_bridge_ros_contract.py::test_rows_match_seven_one_table" in joined
    # ...including parametrized cases matched on the base function name...
    assert "test_bridge_ros_contract.py::test_deadline_is_pinned_at_200ms[1]" in joined
    assert "test_bridge_ros_contract.py::test_deadline_is_pinned_at_200ms[2]" in joined
    # ...and non-inventoried scenarios in the same file are NOT selected.
    assert "test_qos_translation_to_profile" not in joined
    # Non-acceptance files and external-env files are excluded.
    assert "test_smoke.py::test_noop" not in joined
    assert "test_bridge_ros_docker" not in joined


def test_marker_acceptance_env_is_a_separate_axis(marker_repo: Path) -> None:
    selected = "\n".join(_collect(marker_repo, "acceptance_env"))
    assert "test_bridge_ros_docker.py::test_T1_topics_types_qos" in selected
    assert "test_vectors.py" not in selected
    assert "test_bridge_ros_contract.py" not in selected


def test_marker_axis_is_orthogonal_to_layer(marker_repo: Path) -> None:
    # Layer selection is unchanged by the acceptance axis...
    unit = "\n".join(_collect(marker_repo, "unit"))
    assert "test_smoke.py::test_noop" in unit
    assert "test_bridge_ros_docker.py" not in unit  # docker is system layer
    # ...and the axes compose: acceptance AND unit (test_vectors is unit;D1).
    both = "\n".join(_collect(marker_repo, "acceptance and unit"))
    assert "test_vectors.py::test_golden_vector_round_trip" in both
    assert "test_qos_translation_to_profile" not in both
