#!/bin/sh
# tools/ci.sh — CI gate: ten default steps (ALL_STEPS) plus two opt-in
# extras, plt-scan and tsan (EXTRA_STEPS) — the twelve numbered steps below
# (bead workspace-6zf.1.5, repo-plan-v0 §3.3/D6; later steps added by beads
# arlobot-n2x, arlobot-aw3, arlobot-pry.4)
#
# Runs identically on a dev machine and in this pilot sandbox; steps run in
# §3.3 order and fail fast (any real-step failure exits nonzero immediately).
# Steps whose inputs land in later beads are explicit SKIPPED stubs that
# print the bead that replaces them.
#
# POSIX sh on purpose (like tools/bootstrap.sh): the pilot sandbox has no
# bash. `set -o pipefail` is enabled where the shell supports it (bash/zsh
# and newer dashes); older dashes (e.g. Ubuntu 24.04's dash 0.5.12) treat an
# unknown `set -o` option as a *fatal* error that exits the shell — `|| :`
# cannot catch it — so the option is probed in a subshell first.
#
# Gate order (§3.3 steps 1–7, plus the B3 image-build addition):
#   1. spec.yaml audit + codegen regen-diff check  [REAL]
#   2. cmake configure + build                  [REAL]
#   3. ctest + pytest host/ + vector corpus self-check + port-header
#      CMock gate  [REAL]
#   4. sim smoke                                [REAL]
#   5. cal-capture headless acceptance          — SKIPPED (lands later)
#   6. ruff + black --check + clang-format      [REAL]
#   7. bridge image build (B3)                — SKIPPED without a Docker
#                                                   daemon (design
#                                                   ros-bridge-deployment §8:
#                                                   the image build is part
#                                                   of the gate; the pilot
#                                                   sandbox has the CLI only)
#   8. valgrind memcheck over the test binaries — REAL (skips without
#                                                   valgrind; catches the
#                                                   libc-internal overruns
#                                                   ASan cannot see)
#   9. ASan+UBSan build + ctest                [REAL] (dedicated tree)
#  10. bead description gate     [REAL] (bd lint sections + readability over
#                                                   open beads, bead
#                                                   arlobot-aw3; skips
#                                                   without bd)
#  11. PLT over-read scan over the test binaries [OPT-IN] (static T15-pattern
#                                                   check, bead arlobot-okk;
#                                                   skips without objdump)
#  12. TSan build + ctest                        [OPT-IN] (bead arlobot-pry.4;
#                                                   dedicated tree, cannot share
#                                                   the ASan tree; hard-FAILS —
#                                                   never skips — on runners
#                                                   whose kernel blocks the
#                                                   TSan runtime, see the
#                                                   runner diagnosis in
#                                                   step_tsan)
#
# Toolchain policy:
#   * cmake/ctest and clang-format: prefer the system binaries (real machines,
#     where §3.3 wants the gcc/clang matrix); fall back to the pinned .venv
#     copies. A system C compiler is mandatory: without one the build steps
#     hard-fail and point at the tools container (ADR-0027, ADR-0042 — the
#     old zig cc sandbox fallback is retired).
#   * pytest/ruff/black: prefer the pinned .venv copies (reproducible); fall
#     back to system copies if no .venv exists.
#   * ARLOBOT_TOOL_PREFERENCE=system|venv (default system) makes the above
#     explicit (ADR-0027 follow-up, bead arlobot-vlh): `venv` forbids the
#     silent system fallback — a missing pinned copy is a hard error, so gate
#     results are reproducible regardless of host fatness (tools-container
#     design §4).
#   * ARLOBOT_BUILD_DIR (default build) selects the CMake build tree — one
#     cache per toolchain; never share a cache between host and container
#     flows (ADR-0027 decision 2).
#   * ADR-0028: the tools container image + uv.lock are the source of truth
#     for toolchain versions. A startup check (tools/check_toolchain.py vs
#     tools/toolchain.json) hard-fails on drift in any environment.
#
# Usage (from anywhere):
#   tools/ci.sh                 # all steps
#   tools/ci.sh build test      # only the named steps (canonical order kept)
# Step names: codegen build test sim cal format docker valgrind sanitize beads-lint (default) + plt-scan tsan (opt-in)
# Environment: ARLOBOT_BUILD_DIR, ARLOBOT_TOOL_PREFERENCE (see policy above),
#   ARLOBOT_SANITIZE_BUILD_DIR (default "${ARLOBOT_BUILD_DIR}-sanitize"),
#   ARLOBOT_TSAN_BUILD_DIR (default "${ARLOBOT_BUILD_DIR}-tsan"),
#   ARLOBOT_BUILD_JOBS (default: container-visible CPUs),
#   ARLOBOT_TEST_JOBS (default: container-visible CPUs),
#   ARLOBOT_PYTEST_JOBS (default: 4; 0 runs pytest serially).
set -eu
(set -o pipefail) 2>/dev/null && set -o pipefail  # bash/zsh/new dash only

repo_root=$(cd "$(dirname "$0")/.." && pwd)
cd "$repo_root"

build_dir=${ARLOBOT_BUILD_DIR:-build}
case "$build_dir" in
  /*) build_path=$build_dir ;;
  *) build_path="$repo_root/$build_dir" ;;
esac
tool_pref=${ARLOBOT_TOOL_PREFERENCE:-system}
case "$tool_pref" in
  system|venv) ;;
  *)
    printf 'ERROR: ARLOBOT_TOOL_PREFERENCE="%s" (known: system|venv)\n' "$tool_pref" >&2
    exit 2
    ;;
esac

resolve_jobs() {
    name=$1
    value=$2
    if [ -z "$value" ]; then
      if command -v nproc >/dev/null 2>&1; then
        value=$(nproc)
      elif command -v getconf >/dev/null 2>&1; then
        value=$(getconf _NPROCESSORS_ONLN)
      else
        value=1
      fi
    fi
    case "$value" in
      ''|*[!0-9]*|0)
        printf 'ERROR: %s="%s" must be a positive integer\n' "$name" "$value" >&2
        exit 2
        ;;
    esac
    printf '%s\n' "$value"
}

build_jobs=$(resolve_jobs ARLOBOT_BUILD_JOBS "${ARLOBOT_BUILD_JOBS:-}")
test_jobs=$(resolve_jobs ARLOBOT_TEST_JOBS "${ARLOBOT_TEST_JOBS:-}")

ALL_STEPS="codegen build test sim cal format docker valgrind sanitize beads-lint"
# Opt-in steps: valid when named explicitly (tools/ci.sh build plt-scan),
# but not part of the default ci run. tsan is opt-in because it hard-fails
# (by design, never false-passes) on runners whose kernel blocks the TSan
# runtime — see the runner diagnosis in step_tsan.
EXTRA_STEPS="plt-scan tsan"
current_step="startup"
on_exit() {
  status=$?
  if [ "$status" -ne 0 ]; then
    printf 'FAILED: %s (exit %s)\n' "$current_step" "$status" >&2
  fi
}
trap on_exit EXIT

# Toolchain policy (ADR-0028): the tools container image + uv.lock define the
# canonical versions; drift in any environment is a hard error. The check runs
# under the resolved venv python so it inspects the interpreter the gate will
# actually use. Escape hatch for bootstrapping only: ARLOBOT_SKIP_TOOLCHAIN_CHECK=1.
if [ "${ARLOBOT_SKIP_TOOLCHAIN_CHECK:-}" != 1 ]; then
  current_step="toolchain check"
  if [ -x "$repo_root/.venv/bin/python" ]; then
    py_bin="$repo_root/.venv/bin/python"
  elif command -v python3 >/dev/null 2>&1; then
    py_bin=python3
  else
    echo "ERROR: no usable python — run tools/bootstrap.sh first" >&2
    exit 1
  fi
  "$py_bin" "$repo_root/tools/check_toolchain.py"
  current_step="startup"
fi

# Resolve a tool under the active ARLOBOT_TOOL_PREFERENCE. These run inside
# $(...) substitutions, so failures must `return 1` (set -e then aborts the
# assignment in the parent) rather than exit.
require_venv() {
  printf 'ERROR: ARLOBOT_TOOL_PREFERENCE=venv but %s/.venv/bin/%s is missing — run tools/bootstrap.sh first\n' \
    "$repo_root" "$1" >&2
  return 1
}

# Prefer a system binary (real machines); fall back to the pinned .venv copy.
# Under preference=venv the system path is forbidden: the pinned copy is
# required (no silent fallback).
prefer_system() {
  if [ "$tool_pref" = venv ]; then
    if [ ! -x "$repo_root/.venv/bin/$1" ]; then
      require_venv "$1"
      return 1
    fi
    printf '%s\n' "$repo_root/.venv/bin/$1"
  elif command -v "$1" >/dev/null 2>&1; then
    printf '%s\n' "$1"
  else
    printf '%s\n' "$repo_root/.venv/bin/$1"
  fi
}

# Prefer the pinned .venv binary (reproducibility); fall back to system.
# Under preference=venv the system fallback is forbidden.
prefer_venv() {
  if [ -x "$repo_root/.venv/bin/$1" ]; then
    printf '%s\n' "$repo_root/.venv/bin/$1"
  elif [ "$tool_pref" = venv ]; then
    require_venv "$1"
  else
    printf '%s\n' "$1"
  fi
}

skip() { printf 'SKIPPED: %s (%s)\n' "$1" "$2"; }

# ---- step implementations ----------------------------------------------------

step_codegen() {
  # spec.yaml completeness audit vs the frozen docs (bead workspace-vbx.2.3).
  python_bin=$(prefer_venv python)
  "$python_bin" protocol/codegen/audit_spec.py
  # regen-diff checker: regenerate all outputs into a temp dir, assert
  # double-run determinism, diff against the committed files (bead
  # workspace-vbx.3.3, repo-plan-v0 §3.3 step 1 / D10).
  "$python_bin" tools/check_codegen.py
}

step_build() {
  # Purely build-only (bead arlobot-bkz): configure + compile, no test run —
  # ctest lives in step_test so `ci.sh build` is a standalone build gate.
  # Tool resolution follows ARLOBOT_TOOL_PREFERENCE (see header). The C
  # compiler is resolved by compiler availability only, independent of which
  # cmake binary is in use (ADR-0027 design §4: pinned cmake + real
  # compilers is a valid combination).
  cmake_bin=$(prefer_system cmake)
  echo "  cmake: $("$cmake_bin" --version | head -1) ($cmake_bin); build dir: $build_dir; build jobs: $build_jobs"
  cmake_recipe
  PATH="$repo_root/.venv/bin:$PATH" "$cmake_bin" -B "$build_dir" $cmake_gen -S firmware $cmake_comp $cmake_launcher
  "$cmake_bin" --build "$build_dir" --parallel "$build_jobs"
}

# Resolve the CMake configure recipe for the current environment into
# $cmake_gen (generator flag), $cmake_comp (compiler flags), and
# $cmake_launcher (compiler-launcher flag), shared by the plain build and
# the sanitizer tree. System cc is required — keeping the default (Unix
# Makefiles) generator where make exists so existing caches stay valid,
# falling back to the pinned Ninja where it doesn't (.venv/bin goes on PATH
# for the invocation). Without a system C compiler there is no fallback:
# the tools container is the compiler source (ADR-0027; the retired zig cc
# sandbox stand-in was removed by ADR-0042).
cmake_recipe() {
  if command -v cc >/dev/null 2>&1; then
    echo "  compiler: system cc ($(cc --version 2>/dev/null | head -1))"
    cmake_gen=""
    if ! command -v make >/dev/null 2>&1; then cmake_gen="-G Ninja"; fi
    cmake_comp=""
  else
    echo "ERROR: no system C compiler — run the gate in the tools container: ./tools/make.sh ci (ADR-0027)" >&2
    exit 1
  fi
  # ccache integration (bead arlobot-q4m, tools-container design §5.5): route
  # compiles through ccache when the environment ships it — the tools image
  # does, with CCACHE_DIR=/ccache backed by the arlobot-tools-ccache volume
  # that tools/run.sh mounts. Kept here (build harness) rather than in
  # CMakeLists.txt so the launcher stays an environment concern: direct cmake
  # users of firmware/ are unaffected, and hosts without ccache configure
  # unchanged. C only: firmware/CMakeLists.txt declares LANGUAGES C.
  cmake_launcher=""
  if command -v ccache >/dev/null 2>&1; then
    cmake_launcher="-DCMAKE_C_COMPILER_LAUNCHER=ccache"
    echo "  ccache launcher: $cmake_launcher (CCACHE_DIR=${CCACHE_DIR:-unset})"
  fi
}

step_test() {
  # ctest moved here from step_build (bead arlobot-bkz) so the build step is
  # purely configure + compile; the order (ctest before pytest) is unchanged.
  ctest_bin=$(prefer_system ctest)
  echo "  ctest jobs: $test_jobs"
  if [ ! -f "$build_dir/CMakeCache.txt" ]; then
    echo "ERROR: $build_dir is not configured — run the build step first (tools/ci.sh build)" >&2
    exit 1
  fi
  # sim_smoke runs in the dedicated sim step; retain its CTest registration
  # for targeted selections and sanitizer builds.
  "$ctest_bin" --test-dir "$build_dir" --parallel "$test_jobs" \
    -E '^sim_smoke$' --output-on-failure
  pytest_bin=$(prefer_venv pytest)
  ARLOBOT_BUILD_DIR=$build_dir
  export ARLOBOT_BUILD_DIR
  # Reset coverage for the parallel phase, then enforce the threshold on the
  # combined result after the serial phase.
  COVERAGE_FILE="$build_path/.coverage" \
    "$pytest_bin" host/ -m 'unit or integration' -n "${ARLOBOT_PYTEST_JOBS:-4}" \
    --cov --cov-config=host/pyproject.toml --cov-report= --cov-fail-under=0
  COVERAGE_FILE="$build_path/.coverage" \
    "$pytest_bin" host/ -m 'not (unit or integration)' -n 0 \
    --cov --cov-config=host/pyproject.toml --cov-append --cov-report=term-missing:skip-covered
  # P3b corpus self-check (bead workspace-vbx.4.2): replay every golden
  # vector in protocol/vectors/ through the generated Python codec and
  # assert every negative vector is rejected with its expected error code.
  "$pytest_bin" protocol/codegen/tests/
  # Port-header CMock-parseability gate (bead arlobot-8ei): firmware/ports/*.h
  # are the source of the core's CMock test seams, so drift out of the
  # CMock-parsable declaration subset must fail the gate. The test lives under
  # firmware/test/ (like the cal acceptance below), so neither `pytest host/`
  # above nor ctest reached it — it must be named explicitly here. Runs
  # tools/check_port_mocks.py: ruby mode (real CMock generator) when Ruby is
  # available, else the structural declaration-subset fallback, which still
  # gates the expected-API map against the headers.
  "$pytest_bin" firmware/test/test_port_mocks.py
}

step_sim() {
  # Step 5 — sim smoke (bead arlobot-jk6.1, Z1): the scripted loopback
  # session against the step-3 build (firmware/test/sim_smoke.py). Covers
  # the CLI contract, HELLO/PING, the tick driver, config + persistence,
  # the plant, the fault-injection cases, and the M1 vertical slice
  # (hello -> status stream -> SET_MODE(PID) -> CMD_VEL -> ESTOP ->
  # ESTOP_CLEAR) both raw-on-the-wire and end-to-end through the
  # committed `arlo` CLI subprocess. Needs a Python that can import the
  # generated codec — the pinned venv (prefer_venv).
  python_bin=$(prefer_venv python)
  sim_bin="$build_path/arlobot_sim"
  if [ ! -x "$sim_bin" ]; then
    echo "ERROR: $sim_bin not built — run the build step first (tools/ci.sh build)" >&2
    exit 1
  fi
  "$python_bin" firmware/test/sim_smoke.py "$sim_bin"
}

step_cal() {
  # Step 6 — cal-capture headless acceptance (bead arlobot-jk6.2,
  # cal-capture-v0 §10): the clean-plant capture on the plain sim and the
  # motion-triggered plant-stall fault case on the fi sim, both driven
  # through the `arlo cal capture` CLI against the step-3 builds. The
  # stall must exit 2 with the failed point recorded in the JSONL artifact
  # (point failure, not a link-loss abort). Needs the pinned venv;
  # kept out of step 4's `pytest host/` by living under firmware/test/.
  for b in "$build_path/arlobot_sim" "$build_path/arlobot_sim_fi"; do
    if [ ! -x "$b" ]; then
      echo "ERROR: $b not built — run the build step first (tools/ci.sh build)" >&2
      exit 1
    fi
  done
  pytest_bin=$(prefer_venv pytest)
  ARLOBOT_SIM="$build_path/arlobot_sim" ARLO_FI_SIM_BIN="$build_path/arlobot_sim_fi" \
    "$pytest_bin" firmware/test/test_cal_ci_acceptance.py
}

step_format() {
  ruff_bin=$(prefer_venv ruff)
  black_bin=$(prefer_venv black)
  "$ruff_bin" check host/ protocol/
  "$black_bin" --check host/ protocol/
  clang_format=$(prefer_system clang-format)
  echo "  clang-format: $("$clang_format" --version)"
  # firmware/vendor/** is vendored third-party code — never format-gated (§2).
  # firmware/adapters/psoc5/firmware.cydsn/** is the PSoC Creator project
  # tree: Generated_Source/ and codegentemp/ are Creator codegen output and
  # the surviving user file (cyapicallbacks.h) is edited on the
  # Windows side, where Creator does not emit clang-format-clean code. The
  # whole tree is therefore excluded like vendor; the directory is kept
  # read-only in container trees to prevent drift from the Windows project.
  # firmware/gen/** is codegen output, but the renderer emits it already
  # clang-format clean, so it is format-gated like the rest of firmware/.
  find firmware -path firmware/vendor -prune -o \
    -path firmware/adapters/psoc5/firmware.cydsn -prune -o \
    \( -name '*.c' -o -name '*.h' \) \
    -exec "$clang_format" --dry-run -Werror {} +
}

step_docker() {
  # Step 8 — bridge image build (bead arlobot-mb9.3; design
  # ros-bridge-deployment §8: the image build is part of the gate). Needs a
  # reachable Docker daemon; environments with the CLI only (this sandbox,
  # D11) print an explicit SKIP. The compose smoke
  # (docker compose -f docker/compose.dev.yaml run --rm smoke) is the B3
  # acceptance run on a daemon host — see docker/README.md.
  if ! command -v docker >/dev/null 2>&1 || ! docker info >/dev/null 2>&1; then
    skip docker "no Docker daemon reachable (CLI-only environment; see docker/README.md)"
    return
  fi
  docker build -f docker/Dockerfile.bridge -t arlobot-bridge:dev .
}

step_valgrind() {
  # Step 9 — memcheck leg (bead arlobot-n2x): every Unity test binary from
  # the step-3 build under valgrind memcheck. This is the leg that catches
  # buffer overruns that happen INSIDE libc — e.g. an fwrite whose size
  # argument exceeds the source buffer — which ASan cannot see because it
  # does not intercept fwrite/fread copies (the flaky test_nvram segfault
  # hunt is the cautionary tale). Leaks are out of scope here
  # (--leak-check=no): the leg gates memory errors, not allocation
  # hygiene; --track-origins=yes points at the origin of uninitialized
  # values. Needs the step-3 build (tools/ci.sh build valgrind).
  if ! command -v valgrind >/dev/null 2>&1; then
    skip valgrind "valgrind not installed (the tools container ships it)"
    return
  fi
  found=0
  for exe in "$build_dir"/test_*; do
    [ -f "$exe" ] && [ -x "$exe" ] || continue
    found=1
    name=$(basename "$exe")
    printf '  memcheck: %s\n' "$name"
    # cwd matches ctest's (the build dir) so tests see the same relative paths.
    ( cd "$build_dir" && valgrind -q --error-exitcode=99 --leak-check=no \
        --track-origins=yes "./$name" )
  done
  if [ "$found" -eq 0 ]; then
    echo "ERROR: no test binaries in $build_dir — run the build step first (tools/ci.sh build)" >&2
    exit 1
  fi
}

step_beads_lint() {
  # Step 12 — bead description gate (bead arlobot-aw3): type-required
  # sections (bd lint is advisory and always exits 0, so tools/beads_lint.py
  # parses its JSON and gates) plus the readability rule — no open bead may
  # carry a >400-char flattened description. Closed beads are historical
  # records and are not gated.
  if ! command -v bd >/dev/null 2>&1; then
    skip beads-lint "bd not installed"
    return 0
  fi
  python3 tools/beads_lint.py
}

step_plt_scan() {
  # Step 11 — PLT over-read scan (bead arlobot-okk): disassemble every Unity
  # test binary from the step-3 build and recover the constant byte-count of
  # each memcpy/memset/fread/fwrite@plt call site. A stack-slot source whose
  # constant length exceeds the slot's distance below %rbp cannot fit — the
  # T15 pattern (buf[300] handed to fwrite(buf, 1, NVM_SIZE)). This is a
  # static complement to the valgrind leg: it flags definite over-reads at
  # build time without running the binaries. Needs objdump + the step-3
  # build (tools/ci.sh build plt-scan).
  if ! command -v objdump >/dev/null 2>&1; then
    skip plt-scan "objdump not installed"
    return
  fi
  python_bin=$(prefer_venv python)
  found=0
  listings=""
  for exe in "$build_dir"/test_*; do
    [ -f "$exe" ] && [ -x "$exe" ] || continue
    found=1
    name=$(basename "$exe")
    objdump -d "$exe" > "/tmp/plt_$name.s"
    listings="$listings /tmp/plt_$name.s"
  done
  if [ "$found" -eq 0 ]; then
    echo "ERROR: no test binaries in $build_dir — run the build step first (tools/ci.sh build)" >&2
    exit 1
  fi
  rc=0
  # shellcheck disable=SC2086  # intentional word-split of the listing list
  "$python_bin" tools/plt_scan.py $listings || rc=$?
  rm -f /tmp/plt_test_*.s
  return $rc
}

step_sanitize() {
  # Step 10 — ASan+UBSan leg (bead arlobot-n2x): a dedicated sanitizer
  # build tree; never shares a CMake cache with the plain build (ADR-0027
  # decision 2). ASan gates heap/stack/global overflows and use-after-free
  # at the point of use; UBSan gates undefined behavior. Leak detection is
  # off — this leg hunts memory errors in short-lived test processes, and
  # the valgrind leg owns allocation hygiene. Remember the ASan blind spot:
  # libc-internal copies (fwrite/fread) are invisible here; that is what
  # the valgrind leg is for.
  cmake_bin=$(prefer_system cmake)
  ctest_bin=$(prefer_system ctest)
  san_dir=${ARLOBOT_SANITIZE_BUILD_DIR:-${build_dir}-sanitize}
  san_flags="-fsanitize=address,undefined -fno-omit-frame-pointer -g"
  echo "  cmake: $("$cmake_bin" --version | head -1) ($cmake_bin); build dir: $san_dir"
  cmake_recipe
  if [ ! -f "$san_dir/CMakeCache.txt" ]; then
    PATH="$repo_root/.venv/bin:$PATH" "$cmake_bin" -B "$san_dir" $cmake_gen -S firmware $cmake_comp $cmake_launcher \
      -DCMAKE_C_FLAGS="$san_flags" -DCMAKE_EXE_LINKER_FLAGS="$san_flags"
  fi
  "$cmake_bin" --build "$san_dir" --parallel "$build_jobs"
  ASAN_OPTIONS=detect_leaks=0 \
  UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
    "$ctest_bin" --test-dir "$san_dir" --parallel "$test_jobs" --output-on-failure
}

step_tsan() {
  # Step 12 — ThreadSanitizer leg (bead arlobot-pry.4). TSan cannot share
  # the ASan+UBSan tree (step 10): -fsanitize=thread is mutually exclusive
  # with -fsanitize=address, so this leg configures its own dedicated build
  # tree, mirroring step_sanitize's flag-driven recipe (no CMake option —
  # sanitizer selection stays in the gate scripts, ADR-0027 decision 2).
  # It gates the sim WDT mutex/condvar fix (bead arlobot-pry: test_wdt and
  # test_wdt_seam must be race-clean).
  #
  # Runner diagnosis (measured 2026-12-27 in the pilot sandbox):
  #   TSan maps a fixed shadow-memory layout at startup and aborts on
  #   kernels with high ASLR entropy (vm.mmap_rnd_bits > 30; Ubuntu
  #   LP #2056762, google/sanitizers #1716). Observed here (the zig-cc
  #   entry is historical: that retired sandbox compiler was removed by
  #   ADR-0042; the ASLR conclusion holds for the container compilers too):
  #     * zig cc (retired sandbox recipe): "FATAL: ThreadSanitizer:
  #       encountered an incompatible memory layout but was unable to
  #       disable ASLR" (runtime abort);
  #     * tools-container gcc 13.3: "FATAL: ThreadSanitizer: unexpected
  #       memory mapping", exit 66;
  #     * tools-container clang 18.1 ships without the TSan runtime
  #       (libclang_rt.tsan-x86_64.a missing; apt install libclang-rt-18-dev
  #       provides it) and then CHECK-fails at
  #       tsan_platform_linux.cpp:282 personality(ADDR_NO_RANDOMIZE) -> SIGSEGV.
  #   Documented remedies, each tested here:
  #     1. sysctl vm.mmap_rnd_bits<=30 (plus mmap_rnd_bits_compat): needs
  #        root; /proc/sys/vm/mmap_rnd_bits is Permission denied in the
  #        sandbox. Works on ordinary machines.
  #     2. `setarch -R <cmd>` (disable ASLR via personality): the sandbox
  #        seccomp blocks personality() — "setarch: failed to set
  #        personality to (null): Function not implemented".
  #     3. TSan's own ASLR-off re-exec (LLVM >= 18.1 / GCC >= 15 re-exec
  #        with ADDR_NO_RANDOMIZE): personality-based, so it fails exactly
  #        like remedy 2 inside the sandbox (clang evidence above).
  #   Conclusion: no remedy works inside this sandbox; on a normal dev
  #   machine remedy 1 or 2 suffices. The preflight below detects the abort
  #   and fails the leg loudly — a TSan leg that cannot run must never
  #   report PASS.
  cmake_bin=$(prefer_system cmake)
  ctest_bin=$(prefer_system ctest)
  tsan_dir=${ARLOBOT_TSAN_BUILD_DIR:-${build_dir}-tsan}
  tsan_flags="-fsanitize=thread -fno-omit-frame-pointer -g"
  cmake_recipe

  # Resolve the C compiler cmake_recipe hands to CMake: always the system
  # default cc (cmake_recipe hard-fails when there is none; the tools
  # container ships gcc/clang as cc).
  cc_probe=cc

  # Preflight: compile and run a race-free two-thread program under TSan.
  # pthread_join establishes happens-before for the write, so a healthy
  # runtime exits 0 with no ThreadSanitizer output. Anything else (FATAL
  # abort, CHECK failure, signal) means this runner cannot execute TSan.
  # The abort is probabilistic under high ASLR entropy (measured 2026-12-27
  # with the then-current zig cc recipe — since retired by ADR-0042: it
  # started cleanly 2/8 runs here before every later process died at
  # runtime), so the probe runs repeatedly — one lucky layout must
  # not let the leg proceed to a build that cannot run.
  probe_dir="${TMPDIR:-/tmp}/arlobot-tsan-preflight-$$"
  mkdir -p "$probe_dir"
  cat > "$probe_dir/preflight.c" <<'EOF'
#include <pthread.h>
static int shared;
static void *worker(void *arg) { (void)arg; shared = 42; return 0; }
int main(void) {
    pthread_t t;
    if (pthread_create(&t, 0, worker, 0) != 0) return 2;
    if (pthread_join(t, 0) != 0) return 2;
    return shared == 42 ? 0 : 1;
}
EOF
  echo "  preflight: TSan runtime smoke with $cc_probe"
  if ! "$cc_probe" -fsanitize=thread -g -O1 "$probe_dir/preflight.c" \
      -o "$probe_dir/preflight" -pthread 2>"$probe_dir/compile.log"; then
    cat "$probe_dir/compile.log" >&2
    printf 'ERROR: TSan preflight COMPILE failed with %s — the TSan runtime library is missing for this compiler (Debian/Ubuntu clang: apt install libclang-rt-<ver>-dev; gcc ships libtsan with the compiler). See the runner diagnosis in step_tsan.\n' "$cc_probe" >&2
    rm -rf "$probe_dir"
    exit 1
  fi
  rc=0
  probe_out=""
  probe_run=0
  while [ "$probe_run" -lt 5 ]; do
    probe_run=$((probe_run + 1))
    probe_out=$("$probe_dir/preflight" 2>&1) || rc=$?
    case "$probe_out" in
      *ThreadSanitizer*) [ "$rc" -eq 0 ] && rc=66 ;;
    esac
    [ "$rc" -eq 0 ] || break
  done
  if [ "$rc" -ne 0 ]; then
    printf 'ERROR: TSan preflight FAILED (exit %s) — the ThreadSanitizer runtime cannot run on this host.\n' "$rc" >&2
    if [ -n "$probe_out" ]; then
      printf '%s\n' "$probe_out" >&2
    fi
    cat >&2 <<'EOF'
Known cause: kernels with vm.mmap_rnd_bits > 30 (Ubuntu LP #2056762,
google/sanitizers #1716). Remedies, in order of preference:
  1. sysctl -w vm.mmap_rnd_bits=30 vm.mmap_rnd_bits_compat=30 (needs root;
     not permitted inside restricted sandboxes)
  2. run the leg under `setarch -R` (needs personality(), which sandbox
     seccomp profiles often block)
  3. LLVM >= 18.1 / GCC >= 15 re-exec with ASLR off automatically — same
     personality() requirement as remedy 2
This leg fails loudly by design: a TSan step that cannot run must never
report PASS. See step_tsan in tools/ci.sh for this sandbox's evidence.
EOF
    rm -rf "$probe_dir"
    exit 1
  fi
  rm -rf "$probe_dir"

  echo "  cmake: $("$cmake_bin" --version | head -1) ($cmake_bin); build dir: $tsan_dir"
  echo "  flags: $tsan_flags"
  if [ ! -f "$tsan_dir/CMakeCache.txt" ]; then
    PATH="$repo_root/.venv/bin:$PATH" "$cmake_bin" -B "$tsan_dir" $cmake_gen -S firmware $cmake_comp $cmake_launcher \
      -DCMAKE_C_FLAGS="$tsan_flags" -DCMAKE_EXE_LINKER_FLAGS="$tsan_flags"
  fi
  "$cmake_bin" --build "$tsan_dir" --parallel "$build_jobs"
  TSAN_OPTIONS=halt_on_error=1 \
    "$ctest_bin" --test-dir "$tsan_dir" --parallel "$test_jobs" --output-on-failure
  # pry.6: sanitizer-aware smoke runner. ctest above still discards the
  # sim's stdout/stderr (sim_smoke uses DEVNULL), so this re-runs S5 with
  # captured output and asserts HELLO_ACK startup/completion, the full
  # S5 scenario, a clean SIGTERM exit 0, and no ThreadSanitizer WARNING/
  # FATAL lines — plus explicit exit-code checks for the WDT unit suites.
  # It runs only after the preflight above, so a host that cannot execute
  # TSan still fails loudly before this point and never reaches it.
  "$repo_root/.venv/bin/python" "$repo_root/firmware/test/tsan_smoke.py" \
      "${tsan_dir}/arlobot_sim" \
      --test "${tsan_dir}/test_wdt" \
      --test "${tsan_dir}/test_wdt_seam"
}

# ---- runner ------------------------------------------------------------------

requested="$ALL_STEPS"
if [ "$#" -gt 0 ]; then
  requested="$*"
  for name in $requested; do
    case " $ALL_STEPS $EXTRA_STEPS " in
      *" $name "*) ;;
      *)
        printf 'ERROR: unknown step "%s" (known: %s %s)\n' "$name" "$ALL_STEPS" "$EXTRA_STEPS" >&2
        exit 2
        ;;
    esac
  done
fi

total=0
for name in $ALL_STEPS $EXTRA_STEPS; do total=$((total + 1)); done

i=0
for name in $ALL_STEPS $EXTRA_STEPS; do
  i=$((i + 1))
  case " $requested " in
    *" $name "*) ;;
    *) continue ;;
  esac
  current_step="step $i/$total ($name)"
  printf '==> step %s/%s: %s\n' "$i" "$total" "$name"
  case "$name" in
    codegen)    step_codegen ;;
    build)      step_build ;;
    test)       step_test ;;
    sim)        step_sim ;;
    cal)        step_cal ;;
    format)     step_format ;;
    docker)     step_docker ;;
    valgrind)   step_valgrind ;;
    sanitize)   step_sanitize ;;
    beads-lint) step_beads_lint ;;
    plt-scan)   step_plt_scan ;;
    tsan)       step_tsan ;;
  esac
done

trap - EXIT
echo "PASS: ci gate completed (requested steps: $requested)"
