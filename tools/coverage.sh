#!/bin/sh
# Generate reports inside the tools container after ci.sh build test.
set -eu

repo_root=$(cd "$(dirname "$0")/.." && pwd)
cd "$repo_root"

build_dir=${ARLOBOT_BUILD_DIR:-build}
coverage_build="${build_dir}-coverage"
report_dir="${build_dir}/coverage-html"

if [ ! -f "$build_dir/.coverage" ]; then
  echo "ERROR: $build_dir/.coverage is missing; run tools/ci.sh build test first" >&2
  exit 1
fi

mkdir -p "$report_dir/c" "$report_dir/python"
COVERAGE_FILE="$build_dir/.coverage" .venv/bin/coverage html \
  --rcfile=host/pyproject.toml --directory="$report_dir/python"

# A separate tree prevents coverage instrumentation from changing the normal
# build. Clear old counters so reruns measure only this test run.
PATH="$repo_root/.venv/bin:$PATH" cmake -S firmware -B "$coverage_build" \
  -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_C_FLAGS="--coverage -O0 -g" \
  -DCMAKE_EXE_LINKER_FLAGS="--coverage"
cmake --build "$coverage_build" --parallel "${ARLOBOT_BUILD_JOBS:-2}"
find "$coverage_build" -type f -name '*.gcda' -delete
ctest --test-dir "$coverage_build" -L unit --no-tests=error --output-on-failure

# Exclude generated codec, vendored code and tests: report maintained C.
gcovr --root . --filter 'firmware/(core|adapters)/' \
  --html-details "$report_dir/c/index.html" --print-summary \
  --fail-under-line 0.01 --fail-under-branch 0.01 "$coverage_build"
