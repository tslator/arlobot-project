"""Stale-CMake-cache guard in tools/make.sh (bead arlobot-8bw).

A CMakeCache.txt configured with paths from a different environment (host
``/workspace`` vs the tools container's ``/work`` mount) let ``make.sh
build|sim`` no-op against stale binaries and print PASS without rebuilding
current sources. The guard must reject such a cache *before* any step runs.

Hermetic by construction: ``ARLOBOT_CONTAINER_CLI`` points at a nonexistent
binary, so a run that passes the guard fails at the container launch in
``tools/run.sh`` — never touching a real engine — while a run the guard
rejects fails earlier with the cache-mismatch message.
"""

import subprocess
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
MAKE_SH = REPO_ROOT / "tools" / "make.sh"

# Distinctive substring of the guard's error (vs. run.sh's daemon error).
GUARD_MARKER = "configured from a different environment"


def _write_cache(build_dir: Path, home_dir: str) -> None:
    """Write a minimal CMakeCache.txt recording the given origin paths."""
    build_dir.mkdir(parents=True, exist_ok=True)
    (build_dir / "CMakeCache.txt").write_text(
        "# Fake cache for the make.sh guard test.\n"
        f"CMAKE_CACHEFILE_DIR:INTERNAL={build_dir}\n"
        f"CMAKE_HOME_DIRECTORY:INTERNAL={home_dir}\n"
    )


def _run_make(cmd: str, build_dir: Path) -> subprocess.CompletedProcess[str]:
    env = {
        "PATH": "/usr/bin:/bin",
        "ARLOBOT_BUILD_DIR": str(build_dir),
        # Hermetic: any run that reaches the container launch fails there.
        "ARLOBOT_CONTAINER_CLI": "/nonexistent-container-cli",
    }
    return subprocess.run(
        [str(MAKE_SH), cmd],
        check=False,
        cwd=REPO_ROOT,
        env=env,
        capture_output=True,
        text=True,
        timeout=60,
    )


def test_missing_cache_passes_the_guard(tmp_path: Path) -> None:
    # Unconfigured tree: nothing stale, so the guard stays silent and the run
    # proceeds (and fails later at the container launch, not at the guard).
    result = _run_make("build", tmp_path / "build")
    assert GUARD_MARKER not in result.stderr
    assert result.returncode != 0  # no container CLI, by design


def test_stale_cachefile_dir_fails_loudly(tmp_path: Path) -> None:
    build_dir = tmp_path / "build"
    _write_cache(build_dir, "/work/firmware")
    # Simulate a cache configured under a different root than this run uses.
    cache = build_dir / "CMakeCache.txt"
    cache.write_text(
        cache.read_text().replace(
            f"CMAKE_CACHEFILE_DIR:INTERNAL={build_dir}",
            "CMAKE_CACHEFILE_DIR:INTERNAL=/workspace/build",
        )
    )
    result = _run_make("build", build_dir)
    assert result.returncode != 0
    assert GUARD_MARKER in result.stderr
    assert "/workspace/build" in result.stderr


def test_stale_home_directory_fails_loudly(tmp_path: Path) -> None:
    build_dir = tmp_path / "build"
    _write_cache(build_dir, "/workspace/firmware")
    result = _run_make("sim-smoke", build_dir)
    assert result.returncode != 0
    assert GUARD_MARKER in result.stderr
    assert "CMAKE_HOME_DIRECTORY" in result.stderr


def test_matching_cache_passes_the_guard(tmp_path: Path) -> None:
    # A cache whose recorded paths match what this run will use: the guard
    # stays silent and the run proceeds to the (hermetically failing) launch.
    build_dir = tmp_path / "build"
    _write_cache(build_dir, "/work/firmware")
    result = _run_make("build", build_dir)
    assert GUARD_MARKER not in result.stderr
    assert result.returncode != 0  # no container CLI, by design


def test_sanitize_guards_its_own_tree(tmp_path: Path) -> None:
    # The sanitize leg builds "${ARLOBOT_BUILD_DIR}-sanitize"; a stale cache
    # there must be caught even though the plain tree is clean.
    _write_cache(tmp_path / "build", "/work/firmware")
    san_dir = tmp_path / "build-sanitize"
    _write_cache(san_dir, "/work/firmware")
    cache = san_dir / "CMakeCache.txt"
    cache.write_text(
        cache.read_text().replace(
            f"CMAKE_CACHEFILE_DIR:INTERNAL={san_dir}",
            "CMAKE_CACHEFILE_DIR:INTERNAL=/workspace/build-sanitize",
        )
    )
    result = _run_make("sanitize", tmp_path / "build")
    assert result.returncode != 0
    assert GUARD_MARKER in result.stderr
    assert "build-sanitize" in result.stderr


def test_coverage_guards_its_own_tree(tmp_path: Path) -> None:
    _write_cache(tmp_path / "build", "/work/firmware")
    coverage_dir = tmp_path / "build-coverage"
    _write_cache(coverage_dir, "/workspace/firmware")

    result = _run_make("coverage", tmp_path / "build")
    assert result.returncode != 0
    assert GUARD_MARKER in result.stderr
    assert "build-coverage" in result.stderr
