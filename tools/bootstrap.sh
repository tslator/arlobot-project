#!/bin/sh
# tools/bootstrap.sh — idempotent dev-toolchain bootstrap (bead workspace-6zf.1.1)
#
# Why this exists: the pilot sandbox has no apt/make/cmake/gcc/clang/pip
# (and no bash — this script is POSIX sh on purpose). Everything the build
# needs is installed into a project-local uv venv (.venv/) from the pinned
# dev group in the root pyproject.toml, locked by uv.lock. Re-running this
# script is always safe (uv sync is idempotent).
#
# C-compiler policy (ADR-0027, ADR-0042):
#   * The tools container (tools/Dockerfile, run via tools/run.sh or
#     tools/make.sh) is the compiler source: it ships the real §3.3 gcc and
#     clang matrix. This .venv owns policy tools only (cmake/ninja pins,
#     pytest, ruff, black, clang-format) — it provides no C compiler.
#   * There is no in-venv C compiler fallback: the retired `ziglang` wheel
#     workaround was removed (ADR-0042). Compiling without a system C
#     compiler requires the tools container: ./tools/make.sh ci.
#   * On real machines with system gcc/clang (the CI matrix in repo-plan-v0
#     §3.3 builds with both), this script simply keeps the Python-side tools
#     in sync.
#
# Usage:  sh tools/bootstrap.sh
# Verify: uv run cmake --version   (or .venv/bin/cmake --version, etc.)
set -eu

repo_root="$(cd "$(dirname "$0")/.." && pwd)"
cd "$repo_root"

command -v uv >/dev/null 2>&1 || {
  echo "ERROR: uv is required but not on PATH (https://docs.astral.sh/uv/)" >&2
  exit 1
}

# Create/refresh .venv from pyproject.toml + uv.lock (idempotent).
uv sync --locked

# Smoke-check every tool the acceptance criteria require.
fail=0
check() {
  label="$1"; shift
  if "$@" >/dev/null 2>&1; then
    printf 'ok   %-8s %s\n' "$label" "$("$@" 2>&1 | head -1)"
  else
    printf 'FAIL %-8s (%s)\n' "$label" "$*"
    fail=1
  fi
}
check cmake  .venv/bin/cmake --version
check ninja  .venv/bin/ninja --version
check pytest .venv/bin/pytest --version
check ruff   .venv/bin/ruff --version
check black  .venv/bin/black --version

if [ "$fail" -ne 0 ]; then
  echo "bootstrap incomplete — see FAIL lines above" >&2
  exit 1
fi
# ADR-0028: the tools container defines the canonical versions; verify this
# environment matches the manifest (regenerate: tools/gen_toolchain_manifest.py).
.venv/bin/python tools/check_toolchain.py
echo "bootstrap complete: toolchain ready in $repo_root/.venv"
