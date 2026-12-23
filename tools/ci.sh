#!/bin/sh
# tools/ci.sh — seven-step CI gate (bead workspace-6zf.1.5, repo-plan-v0 §3.3/D6)
#
# Runs identically on a dev machine and in this pilot sandbox; steps run in
# §3.3 order and fail fast (any real-step failure exits nonzero immediately).
# Steps whose inputs land in later beads are explicit SKIPPED stubs that
# print the bead that replaces them.
#
# POSIX sh on purpose (like tools/bootstrap.sh): the pilot sandbox has no
# bash. `set -o pipefail` is enabled where the shell supports it (bash/zsh)
# and ignored on dash.
#
# Gate order (§3.3 steps 1–7, plus the B3 image-build addition):
#   1. spec.yaml audit + codegen regen-diff check  [REAL]
#   2. psoc sync-check                               [REAL]
#   3. cmake configure + build + ctest          [REAL]
#   4. pytest host/ + vector corpus self-check      [REAL]
#   5. sim smoke                                [REAL]
#   6. cal-capture headless acceptance          — SKIPPED (lands later)
#   7. ruff + black --check + clang-format      [REAL]
#   8. bridge image build (B3)                — SKIPPED without a Docker
#                                                   daemon (design
#                                                   ros-bridge-deployment §8:
#                                                   the image build is part
#                                                   of the gate; the pilot
#                                                   sandbox has the CLI only)
#
# Toolchain policy:
#   * cmake/ctest and clang-format: prefer the system binaries (real machines,
#     where §3.3 wants the gcc/clang matrix); fall back to the pinned .venv
#     copies. The .venv fallback for cmake uses the sandbox recipe from
#     firmware/CMakeLists.txt: Ninja + zig cc via tools/zig-cc / tools/zig-ar.
#   * pytest/ruff/black: prefer the pinned .venv copies (reproducible); fall
#     back to system copies if no .venv exists.
#
# Usage (from anywhere):
#   tools/ci.sh                 # all steps
#   tools/ci.sh build test      # only the named steps (canonical order kept)
# Step names: codegen sync-check build test sim cal format docker
set -eu
set -o pipefail 2>/dev/null || :  # bash/zsh get pipefail; dash ignores it

repo_root=$(cd "$(dirname "$0")/.." && pwd)
cd "$repo_root"

ALL_STEPS="codegen sync-check build test sim cal format docker"
current_step="startup"
on_exit() {
  status=$?
  if [ "$status" -ne 0 ]; then
    printf 'FAILED: %s (exit %s)\n' "$current_step" "$status" >&2
  fi
}
trap on_exit EXIT

# Prefer a system binary (real machines); fall back to the pinned .venv copy.
prefer_system() {
  if command -v "$1" >/dev/null 2>&1; then
    printf '%s\n' "$1"
  else
    printf '%s\n' "$repo_root/.venv/bin/$1"
  fi
}

# Prefer the pinned .venv binary (reproducibility); fall back to system.
prefer_venv() {
  if [ -x "$repo_root/.venv/bin/$1" ]; then
    printf '%s\n' "$repo_root/.venv/bin/$1"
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

step_sync_check() {
  # Manifest-driven PSoC source sync (repo-plan-v0 §3.2 / D2, bead
  # arlobot-v1o.1): fail if the synced src/ tree drifted from the manifest.
  python_bin=$(prefer_venv python)
  "$python_bin" "$repo_root/tools/sync_psoc_sources.py" --check
}

step_build() {
  if command -v cmake >/dev/null 2>&1 && command -v ctest >/dev/null 2>&1; then
    echo "  cmake: system ($(cmake --version | head -1))"
    cmake -B build -S firmware
    cmake --build build
    ctest --test-dir build --output-on-failure
  else
    echo "  cmake: no system cmake/ctest — using .venv cmake + zig cc (sandbox recipe)"
    PATH="$repo_root/.venv/bin:$PATH" "$repo_root/.venv/bin/cmake" -B build -G Ninja -S firmware \
      -DCMAKE_C_COMPILER="$repo_root/tools/zig-cc" -DCMAKE_AR="$repo_root/tools/zig-ar"
    "$repo_root/.venv/bin/cmake" --build build
    "$repo_root/.venv/bin/ctest" --test-dir build --output-on-failure
  fi
}

step_test() {
  pytest_bin=$(prefer_venv pytest)
  "$pytest_bin" host/
  # P3b corpus self-check (bead workspace-vbx.4.2): replay every golden
  # vector in protocol/vectors/ through the generated Python codec and
  # assert every negative vector is rejected with its expected error code.
  "$pytest_bin" protocol/codegen/tests/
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
  sim_bin="$repo_root/build/arlobot_sim"
  if [ ! -x "$sim_bin" ]; then
    echo "ERROR: $sim_bin not built — run the build step first (tools/ci.sh build)" >&2
    exit 1
  fi
  "$python_bin" firmware/test/sim_smoke.py "$sim_bin"
}

step_cal() {
  # Step 6 — cal-capture headless acceptance (bead arlobot-jk6.2,
  # cal-capture-v0 §10): the clean-plant capture on the plain sim and the
  # pinned plant-stall fault case on the fi sim (za9 plant-stall-only
  # pins), both driven through the committed `arlo cal capture` CLI
  # against the step-3 builds. The pinned stall must exit 2 with the
  # failed point recorded in the JSONL artifact (point failure, not a
  # link-loss abort). Needs the pinned venv (arlobot is installed there);
  # kept out of step 4's `pytest host/` by living under firmware/test/.
  for b in "$repo_root/build/arlobot_sim" "$repo_root/build/arlobot_sim_fi"; do
    if [ ! -x "$b" ]; then
      echo "ERROR: $b not built — run the build step first (tools/ci.sh build)" >&2
      exit 1
    fi
  done
  pytest_bin=$(prefer_venv pytest)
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
  # firmware/gen/** is codegen output, but the renderer emits it already
  # clang-format clean, so it is format-gated like the rest of firmware/.
  find firmware -path firmware/vendor -prune -o \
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

# ---- runner ------------------------------------------------------------------

requested="$ALL_STEPS"
if [ "$#" -gt 0 ]; then
  requested="$*"
  for name in $requested; do
    case " $ALL_STEPS " in
      *" $name "*) ;;
      *)
        printf 'ERROR: unknown step "%s" (known: %s)\n' "$name" "$ALL_STEPS" >&2
        exit 2
        ;;
    esac
  done
fi

total=0
for name in $ALL_STEPS; do total=$((total + 1)); done

i=0
for name in $ALL_STEPS; do
  i=$((i + 1))
  case " $requested " in
    *" $name "*) ;;
    *) continue ;;
  esac
  current_step="step $i/$total ($name)"
  printf '==> step %s/%s: %s\n' "$i" "$total" "$name"
  case "$name" in
    codegen)    step_codegen ;;
    sync-check) step_sync_check ;;
    build)      step_build ;;
    test)       step_test ;;
    sim)        step_sim ;;
    cal)        step_cal ;;
    format)     step_format ;;
    docker)     step_docker ;;
  esac
done

trap - EXIT
echo "PASS: ci gate completed (requested steps: $requested)"
