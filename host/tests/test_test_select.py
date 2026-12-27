"""Verify test-runner selections and build artifacts."""

import os
import subprocess
from pathlib import Path

import pytest

REPO_ROOT = Path(__file__).resolve().parents[2]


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
        ARLBOT_BUILD_DIR="build-tools",
        ARLBOT_TEST_JOBS="1",
        PYTEST_ARGS_FILE=str(args_file),
    )
    env.pop("ARLBOT_PYTEST_JOBS", None)
    if jobs is not None:
        env["ARLBOT_PYTEST_JOBS"] = jobs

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
        ARLBOT_BUILD_DIR=str(build_dir),
        ARLBOT_BUILD_JOBS="1",
        ARLBOT_TEST_JOBS="1",
        ARLBOT_SKIP_TOOLCHAIN_CHECK="1",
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
