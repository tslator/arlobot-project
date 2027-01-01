"""Verify test-runner selections and build artifacts."""

import json
import math
import os
import shlex
import subprocess
import sys
from pathlib import Path

import pytest

REPO_ROOT = Path(__file__).resolve().parents[2]


def test_firmware_ctest_timeouts() -> None:
    build_dir = REPO_ROOT / os.environ.get("ARLOBOT_BUILD_DIR", "build-tools")
    result = subprocess.run(
        ["ctest", "--test-dir", str(build_dir), "--show-only=json-v1"],
        capture_output=True,
        text=True,
        check=True,
        timeout=30,
    )
    tests = json.loads(result.stdout)["tests"]
    assert tests
    timeouts = {}
    for test in tests:
        timeout = next(
            (prop["value"] for prop in test["properties"] if prop["name"] == "TIMEOUT"),
            None,
        )
        assert (
            isinstance(timeout, (int, float)) and math.isfinite(timeout) and timeout > 0
        ), f'{test["name"]} has no finite positive CTest timeout: {timeout!r}'
        timeouts[test["name"]] = timeout
    assert timeouts["test_odom"] == 60
    if "sim_smoke" in timeouts:
        assert timeouts["sim_smoke"] == 120


@pytest.mark.parametrize(
    ("layer", "jobs", "expected_jobs"),
    [("unit", None, "4"), ("integration", "2", "2"), ("unit", "0", "0")],
)
def test_layer_pytest_workers(
    tmp_path: Path, layer: str, jobs: str | None, expected_jobs: str
) -> None:
    tools = tmp_path / "tools"
    tools.mkdir()
    script = tools / "test_select.sh"
    script.write_text((REPO_ROOT / "tools/test_select.sh").read_text())

    ctest = tools / "ctest"
    ctest.write_text("#!/bin/sh\nexit 0\n")
    ctest.chmod(0o755)
    pytest_bin = tmp_path / ".venv/bin/pytest"
    pytest_bin.parent.mkdir(parents=True)
    pytest_bin.write_text('#!/bin/sh\nprintf "%s\\n" "$@" > "$PYTEST_ARGS_FILE"\n')
    pytest_bin.chmod(0o755)
    build_dir = tmp_path / "build-tools"
    build_dir.mkdir()
    (build_dir / "CMakeCache.txt").touch()

    args_file = tmp_path / "pytest-args"
    env = os.environ.copy()
    env.update(
        PATH=f"{tools}{os.pathsep}{env.get('PATH', '')}",
        ARLOBOT_BUILD_DIR="build-tools",
        ARLOBOT_TEST_JOBS="1",
        PYTEST_ARGS_FILE=str(args_file),
    )
    env.pop("ARLOBOT_PYTEST_JOBS", None)
    if jobs is not None:
        env["ARLOBOT_PYTEST_JOBS"] = jobs

    result = subprocess.run(
        ["sh", str(script), layer],
        cwd=tmp_path,
        env=env,
        capture_output=True,
        text=True,
        check=False,
        timeout=10,
    )

    assert result.returncode == 0, result.stderr
    assert args_file.read_text().splitlines() == [
        "host/",
        "-m",
        layer,
        "-n",
        expected_jobs,
    ]


def test_cal_gate_uses_selected_build_simulators(tmp_path: Path) -> None:
    tools = tmp_path / "tools"
    tools.mkdir()
    script = tools / "ci.sh"
    script.write_text((REPO_ROOT / "tools/ci.sh").read_text())

    build_dir = tmp_path / "custom-build"
    build_dir.mkdir()
    for binary in ("arlobot_sim", "arlobot_sim_fi"):
        path = build_dir / binary
        path.touch()
        path.chmod(0o755)
    pytest_bin = tmp_path / ".venv/bin/pytest"
    pytest_bin.parent.mkdir(parents=True)
    pytest_bin.write_text(
        '#!/bin/sh\nprintf "%s\\n" "$ARLOBOT_SIM" "$ARLO_FI_SIM_BIN" "$@" > "$PYTEST_ARGS_FILE"\n'
    )
    pytest_bin.chmod(0o755)

    args_file = tmp_path / "pytest-args"
    env = os.environ.copy()
    env.update(
        ARLOBOT_BUILD_DIR=str(build_dir),
        ARLOBOT_BUILD_JOBS="1",
        ARLOBOT_TEST_JOBS="1",
        ARLOBOT_SKIP_TOOLCHAIN_CHECK="1",
        PYTEST_ARGS_FILE=str(args_file),
    )
    env.pop("ARLOBOT_SIM", None)
    env.pop("ARLO_FI_SIM_BIN", None)
    result = subprocess.run(
        ["sh", str(script), "cal"],
        cwd=tmp_path,
        env=env,
        capture_output=True,
        text=True,
        check=False,
        timeout=10,
    )

    assert result.returncode == 0, result.stderr
    assert args_file.read_text().splitlines() == [
        str(build_dir / "arlobot_sim"),
        str(build_dir / "arlobot_sim_fi"),
        "firmware/test/test_cal_ci_acceptance.py",
    ]


def test_host_random_order_reports_and_reproduces_seed(tmp_path: Path) -> None:
    test_file = tmp_path / "test_order.py"
    test_file.write_text(
        "".join(f"def test_{index}():\n    assert False\n" for index in range(12))
    )
    env = os.environ.copy()
    env.update(PYTEST_DISABLE_PLUGIN_AUTOLOAD="1", PYTEST_PLUGINS="random_order.plugin")
    env.pop("PYTEST_ADDOPTS", None)

    def run_pytest(seed: int, *args: str) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [
                sys.executable,
                "-m",
                "pytest",
                "-c",
                str(REPO_ROOT / "host/pyproject.toml"),
                str(test_file),
                f"--random-order-seed={seed}",
                *args,
            ],
            env=env,
            capture_output=True,
            text=True,
            check=False,
            timeout=30,
        )

    def collected(seed: int) -> list[str]:
        result = run_pytest(seed, "--collect-only", "-q")
        assert result.returncode == 0, result.stdout + result.stderr
        return [line for line in result.stdout.splitlines() if "::test_" in line]

    first = collected(101)
    assert len(first) == 12
    assert collected(101) == first
    other = collected(202)
    assert set(other) == set(first)
    assert other != first

    failed = run_pytest(101, "-x")
    assert failed.returncode == 1
    assert "Using --random-order-seed=101" in failed.stdout


@pytest.mark.parametrize("workers", ["0", "2"])
def test_host_coverage_combines_phases_and_resets_previous_run(
    tmp_path: Path, workers: str
) -> None:
    tools = tmp_path / "tools"
    tools.mkdir()
    script = tools / "ci.sh"
    script.write_text((REPO_ROOT / "tools/ci.sh").read_text())
    ctest = tools / "ctest"
    ctest.write_text("#!/bin/sh\nexit 0\n")
    ctest.chmod(0o755)
    pytest_bin = tmp_path / ".venv/bin/pytest"
    pytest_bin.parent.mkdir(parents=True)
    pytest_bin.write_text(
        f'#!/bin/sh\nexec {shlex.quote(sys.executable)} -m pytest "$@"\n'
    )
    pytest_bin.chmod(0o755)
    build_dir = tmp_path / "build"
    build_dir.mkdir()
    (build_dir / "CMakeCache.txt").touch()

    host = tmp_path / "host"
    host.mkdir()
    (host / "pyproject.toml").write_text(
        '[tool.pytest.ini_options]\nmarkers = ["unit", "system"]\n'
        '[tool.coverage.run]\nsource = ["sample_coverage"]\npatch = ["subprocess"]\n'
        "[tool.coverage.report]\nfail_under = 100\n"
    )
    (host / "sample_coverage.py").write_text(
        "def first():\n    return 1\n\ndef second():\n    return 2\n"
    )
    unit_test = host / "test_unit.py"
    unit_test.write_text(
        "import pytest\nimport sample_coverage\n"
        "@pytest.mark.unit\ndef test_first():\n    assert sample_coverage.first() == 1\n"
    )
    (host / "test_system.py").write_text(
        "import subprocess\nimport sys\nimport pytest\n"
        "@pytest.mark.system\ndef test_second():\n"
        '    subprocess.run([sys.executable, "-c", '
        '"import sample_coverage; assert sample_coverage.second() == 2"], check=True)\n'
    )
    codegen_tests = tmp_path / "protocol/codegen/tests"
    codegen_tests.mkdir(parents=True)
    (codegen_tests / "test_dummy.py").write_text("def test_dummy():\n    pass\n")
    firmware_tests = tmp_path / "firmware/test"
    firmware_tests.mkdir(parents=True)
    (firmware_tests / "test_port_mocks.py").write_text("def test_dummy():\n    pass\n")

    env = os.environ.copy()
    env.update(
        PATH=f"{tools}{os.pathsep}{env.get('PATH', '')}",
        PYTHONPATH=str(host),
        PYTEST_DISABLE_PLUGIN_AUTOLOAD="1",
        PYTEST_PLUGINS="pytest_cov.plugin,xdist.plugin",
        ARLOBOT_BUILD_DIR=str(build_dir),
        ARLOBOT_BUILD_JOBS="1",
        ARLOBOT_TEST_JOBS="1",
        ARLOBOT_PYTEST_JOBS=workers,
        ARLOBOT_SKIP_TOOLCHAIN_CHECK="1",
    )
    for key in ("COVERAGE_FILE", "COVERAGE_PROCESS_START", "PYTEST_ADDOPTS"):
        env.pop(key, None)

    def run_gate() -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            ["sh", str(script), "test"],
            cwd=tmp_path,
            env=env,
            capture_output=True,
            text=True,
            check=False,
            timeout=60,
        )

    combined = run_gate()
    assert combined.returncode == 0, combined.stdout + combined.stderr
    assert "Required test coverage of 100" in combined.stdout

    # The previous run's covered first() must not mask a later regression.
    unit_test.write_text(
        "import pytest\nimport sample_coverage\n"
        "@pytest.mark.unit\ndef test_second():\n    assert sample_coverage.second() == 2\n"
    )
    regressed = run_gate()
    assert regressed.returncode != 0
    assert "Coverage failure: total of" in regressed.stdout, (
        regressed.stdout + regressed.stderr
    )
