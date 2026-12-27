#!/bin/sh
# tools/test_select.sh — targeted test selection, run INSIDE the tools
# container (beads arlobot-rz4.3/rz4.4, arlobot-xif). Not meant to be called
# directly: tools/make.sh enters the container, runs the incremental build
# (ci.sh build), then invokes this script. Layer taxonomy: ctest LABELS in
# firmware/CMakeLists.txt + the LAYER_BY_FILE map in host/tests/conftest.py.
#
# The full gate (tools/ci.sh) is unfiltered and stays authoritative; these are
# fast inner loops for iterating on a targeted change.
#
# POSIX sh on purpose (same contract as ci.sh / run.sh).
#
# Usage (inside the container, after a build):
#   tools/test_select.sh unit            # ctest -L unit + pytest -m unit
#   tools/test_select.sh integration     # ctest -L integration + pytest -m integration
#   tools/test_select.sh system          # ctest -L system + pytest -m system
#   tools/test_select.sh quick           # unit subset + format leg
#   tools/test_select.sh ctest [REGEX]   # ctest -R REGEX (default: all)
#   tools/test_select.sh pytest [ARGS]   # pytest with the given args
#   tools/test_select.sh times           # full ctest + pytest --durations baseline
set -eu
(set -o pipefail) 2>/dev/null && set -o pipefail  # bash/zsh/new dash only

repo_root=$(cd "$(dirname "$0")/.." && pwd)
cd "$repo_root"
build_dir=${ARLBOT_BUILD_DIR:-build-tools}
# Tool resolution mirrors ci.sh policy (ADR-0027/0028): system cmake/ctest
# stay on PATH (prepending .venv/bin would shadow them and trip the
# toolchain-drift check in any ci.sh step invoked later, e.g. `quick`'s
# format leg); pytest resolves to the pinned venv copy with a PATH fallback.
if [ -x "$repo_root/.venv/bin/pytest" ]; then
  pytest_bin="$repo_root/.venv/bin/pytest"
else
  pytest_bin=pytest
fi

if [ ! -f "$build_dir/CMakeCache.txt" ]; then
  echo "ERROR: $build_dir is not configured — tools/make.sh runs the build step first" >&2
  exit 1
fi

# ctest by LABEL, tolerating "no tests match" (exit 8): the integration layer
# currently has no C tests, which is an empty set, not a failure.
ctest_label() {
  label=$1
  rc=0
  ctest --test-dir "$build_dir" -L "$label" --output-on-failure || rc=$?
  if [ "$rc" -eq 8 ]; then
    printf '  (no ctest tests labeled "%s")\n' "$label"
  elif [ "$rc" -ne 0 ]; then
    exit "$rc"
  fi
}

cmd=${1:-}
[ $# -gt 0 ] && shift || :

case "$cmd" in
  unit)
    ctest_label unit
    "$pytest_bin" host/ -m unit
    ;;
  integration)
    ctest_label integration
    "$pytest_bin" host/ -m integration
    ;;
  system)
    ctest_label system
    "$pytest_bin" host/ -m system
    ;;
  quick)
    # Subagent inner loop: unit layers + the format leg (fast, catches the
    # most common review nits). Sanitizer/valgrind legs stay gate-only.
    ctest_label unit
    "$pytest_bin" host/ -m unit
    sh tools/ci.sh format
    ;;
  ctest)
    if [ $# -gt 0 ]; then
      ctest --test-dir "$build_dir" -R "$1" --output-on-failure
    else
      ctest --test-dir "$build_dir" --output-on-failure
    fi
    ;;
  pytest)
    "$pytest_bin" "$@"
    ;;
  times)
    # Baseline for the 30-50 min gate tax (bead arlobot-rz4.1): per-test ctest
    # times (printed per test, persisted in Testing/*/Test.xml) plus the
    # slowest pytest tests.
    ctest --test-dir "$build_dir" --output-on-failure
    "$pytest_bin" host/ --durations=20 -q
    ;;
  *)
    echo "usage: tools/test_select.sh [unit|integration|system|quick|ctest [REGEX]|pytest [ARGS]|times]" >&2
    exit 2
    ;;
esac
