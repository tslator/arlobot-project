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
#   tools/test_select.sh area <AREA>     # ctest -L <AREA> + pytest -m <AREA> (functional axis)
#   tools/test_select.sh acceptance      # inventoried acceptance evidence across all runners
#                                        # (exit 0 pass / 1 fail / 3 incomplete; writes a
#                                        # per-scenario summary to $build_dir/acceptance-summary.txt)
#   tools/test_select.sh changed         # git-diff-driven selection (selector table below)
#   tools/test_select.sh quick           # unit subset + format leg
#   tools/test_select.sh ctest [REGEX]   # ctest -R REGEX (default: all)
#   tools/test_select.sh pytest [ARGS]   # pytest with the given args
#   tools/test_select.sh times           # full ctest + pytest --durations baseline
set -eu
(set -o pipefail) 2>/dev/null && set -o pipefail  # bash/zsh/new dash only

repo_root=$(cd "$(dirname "$0")/.." && pwd)
cd "$repo_root"
build_dir=${ARLOBOT_BUILD_DIR:-build-tools}
ARLOBOT_BUILD_DIR=$build_dir
export ARLOBOT_BUILD_DIR

test_jobs=${ARLOBOT_TEST_JOBS:-}
if [ -z "$test_jobs" ]; then
  if command -v nproc >/dev/null 2>&1; then
    test_jobs=$(nproc)
  elif command -v getconf >/dev/null 2>&1; then
    test_jobs=$(getconf _NPROCESSORS_ONLN)
  else
    test_jobs=1
  fi
fi
case "$test_jobs" in
  ''|*[!0-9]*|0)
    printf 'ERROR: ARLOBOT_TEST_JOBS="%s" must be a positive integer\n' "$test_jobs" >&2
    exit 2
    ;;
esac
echo "ctest jobs: $test_jobs"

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
  ctest --test-dir "$build_dir" -L "$label" --parallel "$test_jobs" --output-on-failure || rc=$?
  if [ "$rc" -eq 8 ]; then
    printf '  (no ctest tests labeled "%s")\n' "$label"
  elif [ "$rc" -ne 0 ]; then
    exit "$rc"
  fi
}

# Acceptance-leg classification (bead arlobot-ourl.2): fold one pytest-style
# leg's result into the aggregate verdict flags. $1 leg name, $2 exit code,
# $3 captured output. A pytest exit 5 means zero tests were selected — a
# broken selection, never a pass — and a "N skipped" summary means required
# cases did not execute (missing binary or dependency). Sets acc_fail /
# acc_incomplete in the caller (never in a subshell pipeline), and records the
# leg's verdict in the durable per-scenario summary (bead arlobot-ourl.6).
classify_acceptance_leg() {
  leg=$1 rc=$2 out=$3
  case "$leg" in
    host) leg_desc="pytest host/ -m acceptance (host acceptance scenarios)" ;;
    cal)  leg_desc="cal-capture §10 headless acceptance" ;;
    *)    leg_desc="$leg leg" ;;
  esac
  if [ "$rc" -eq 5 ]; then
    printf 'acceptance: %s leg INCOMPLETE (zero tests selected)\n' "$leg"
    acc_incomplete=1
    acc_note "NOT VERIFIED" "$leg_desc — zero tests selected (required scenarios did not run)"
  elif [ "$rc" -ne 0 ]; then
    printf 'acceptance: %s leg FAIL (exit %s)\n' "$leg" "$rc"
    acc_fail=1
    acc_note "FAIL" "$leg_desc — exit $rc"
  elif printf '%s' "$out" | grep -qE '[0-9]+ skipped'; then
    printf 'acceptance: %s leg INCOMPLETE (required cases skipped; reasons above)\n' "$leg"
    acc_incomplete=1
    acc_note "NOT VERIFIED" "$leg_desc — required cases skipped (see run output)"
  else
    printf 'acceptance: %s leg PASS\n' "$leg"
    acc_note "PASS" "$leg_desc"
  fi
}

# Durable per-scenario acceptance summary (bead arlobot-ourl.6): accumulate
# one "<verdict>  <scenario>" line per inventoried scenario group so the
# acceptance command can report which required scenarios ran, passed, failed,
# or were NOT VERIFIED. $1 verdict keyword (PASS / FAIL / NOT VERIFIED),
# $2 scenario description. Appends to the global $acc_summary in the caller's
# shell (never call from a subshell pipeline). The summary is written to
# $build_dir/acceptance-summary.txt and echoed to stdout at the end of the
# acceptance command; the exit-code contract (0/1/3) is unchanged.
acc_summary=""
acc_note() {
  line=$(printf '%-13s %s' "$1" "$2")
  if [ -n "$acc_summary" ]; then
    acc_summary="$acc_summary
$line"
  else
    acc_summary="$line"
  fi
}

cmd=${1:-}
[ $# -gt 0 ] && shift || :

case "$cmd" in
  unit)
    ctest_label unit
    "$pytest_bin" host/ -m unit -n "${ARLOBOT_PYTEST_JOBS:-4}"
    ;;
  integration)
    ctest_label integration
    "$pytest_bin" host/ -m integration -n "${ARLOBOT_PYTEST_JOBS:-4}"
    ;;
  system)
    ctest_label system
    "$pytest_bin" host/ -m system
    ;;
  area)
    # Functional-area axis (bead arlobot-rz4.5): same selection mechanism as
    # the layers, but the label/marker names a functional area so one command
    # spans the C and Python stacks. Validate the name so a typo fails loudly
    # instead of silently selecting nothing.
    area=${1:-}
    case "$area" in
      protocol|control|nvm|cal|tune|link|bridge|tui|cli) ;;
      *)
        echo "usage: tools/test_select.sh area <protocol|control|nvm|cal|tune|link|bridge|tui|cli>" >&2
        exit 2
        ;;
    esac
    ctest_label "$area"
    "$pytest_bin" host/ -m "$area"
    ;;
  acceptance)
    # Acceptance axis (bead arlobot-ourl.2): run every leg of the evidence
    # inventoried in docs/architecture/arlo-acceptance-inventory.md and print
    # one aggregate verdict. Orthogonal to the layer/area commands above —
    # nothing here changes what they select. Legs:
    #   1. ctest -L acceptance (firmware/CMakeLists.txt; minus sim_smoke,
    #      which has its own direct leg, mirroring ci.sh)
    #   2. pytest host/ -m acceptance (ACCEPTANCE_* maps in conftest.py)
    #   3. firmware/test/test_cal_ci_acceptance.py — cal-capture §10 evidence
    #      living outside host/, so pytest -m cannot reach it
    #   4. firmware/test/sim_smoke.py — separate scripted invocation
    #   5. external-environment checks (ROS container, hardware): listed as
    #      NOT VERIFIED, never run, never counted as passes.
    # Verdict: FAIL if any leg ran and failed; INCOMPLETE if a required leg
    # could not run (missing binary, zero selected tests) or skipped required
    # cases; PASS only when every runnable leg passed. An incomplete run is
    # never reported as acceptance success.
    # Exit codes: 0 PASS, 1 FAIL, 3 INCOMPLETE.
    acc_fail=0
    acc_incomplete=0
    sim_bin="$build_dir/arlobot_sim"
    fi_sim_bin="$build_dir/arlobot_sim_fi"

    echo "--- acceptance leg 1/5: ctest -L acceptance (C evidence) ---"
    rc=0
    ctest --test-dir "$build_dir" -L acceptance -E '^sim_smoke$' \
      --parallel "$test_jobs" --output-on-failure || rc=$?
    if [ "$rc" -eq 0 ]; then
      echo "acceptance: ctest leg PASS"
      acc_note "PASS" "ctest -L acceptance (C acceptance evidence)"
    elif [ "$rc" -eq 8 ]; then
      echo "acceptance: ctest leg INCOMPLETE (no tests carry the acceptance label — reconfigure the build?)"
      acc_incomplete=1
      acc_note "NOT VERIFIED" "ctest -L acceptance (C acceptance evidence) — no tests carry the label"
    else
      echo "acceptance: ctest leg FAIL (ctest exit $rc)"
      acc_fail=1
      acc_note "FAIL" "ctest -L acceptance (C acceptance evidence) — ctest exit $rc"
    fi

    echo "--- acceptance leg 2/5: pytest host/ -m acceptance ---"
    rc=0
    host_out=$("$pytest_bin" host/ -m acceptance -rs 2>&1) || rc=$?
    printf '%s\n' "$host_out"
    classify_acceptance_leg host "$rc" "$host_out"

    echo "--- acceptance leg 3/5: cal-capture headless acceptance ---"
    if [ ! -x "$sim_bin" ] || [ ! -x "$fi_sim_bin" ]; then
      echo "acceptance: cal leg INCOMPLETE (missing $sim_bin or $fi_sim_bin — build first)"
      acc_incomplete=1
      acc_note "NOT VERIFIED" "cal-capture §10 headless acceptance — simulator binaries missing (build first)"
    else
      rc=0
      cal_out=$(ARLOBOT_SIM="$sim_bin" ARLO_FI_SIM_BIN="$fi_sim_bin" \
        "$pytest_bin" firmware/test/test_cal_ci_acceptance.py -rs 2>&1) || rc=$?
      printf '%s\n' "$cal_out"
      classify_acceptance_leg cal "$rc" "$cal_out"
    fi

    echo "--- acceptance leg 4/5: simulator smoke ---"
    smoke_python=""
    if [ -x "$repo_root/.venv/bin/python" ]; then
      smoke_python="$repo_root/.venv/bin/python"
    elif command -v python3 >/dev/null 2>&1; then
      smoke_python=python3
    fi
    if [ ! -x "$sim_bin" ]; then
      echo "acceptance: sim-smoke leg INCOMPLETE (missing $sim_bin — build first)"
      acc_incomplete=1
      acc_note "NOT VERIFIED" "simulator smoke (firmware/test/sim_smoke.py) — simulator binary missing (build first)"
    elif [ -z "$smoke_python" ]; then
      echo "acceptance: sim-smoke leg INCOMPLETE (no python interpreter available)"
      acc_incomplete=1
      acc_note "NOT VERIFIED" "simulator smoke (firmware/test/sim_smoke.py) — no python interpreter available"
    else
      rc=0
      "$smoke_python" firmware/test/sim_smoke.py "$sim_bin" || rc=$?
      if [ "$rc" -eq 0 ]; then
        echo "acceptance: sim-smoke leg PASS"
        acc_note "PASS" "simulator smoke (firmware/test/sim_smoke.py)"
      else
        echo "acceptance: sim-smoke leg FAIL (exit $rc)"
        acc_fail=1
        acc_note "FAIL" "simulator smoke (firmware/test/sim_smoke.py) — exit $rc"
      fi
    fi

    echo "--- acceptance leg 5/5: external-environment checks (listed, never run) ---"
    rc=0
    env_out=$("$pytest_bin" host/ -m acceptance_env --collect-only -q 2>&1) || rc=$?
    if [ "$rc" -ne 0 ]; then
      printf '%s\n' "$env_out"
      echo "acceptance: external-env listing INCOMPLETE (collection failed, exit $rc)"
      acc_incomplete=1
      acc_note "NOT VERIFIED" "external-environment scenario listing — collection failed (exit $rc)"
    else
      printf '%s\n' "$env_out" | grep '::' || true
      echo "acceptance: NOT VERIFIED — ROS 2 Humble container: host/tests/test_bridge_ros_docker.py (B2, §7.1 T1-T10) and docker/smoke_compose.py (B3): run './tools/make.sh test-ros' on a designated daemon host (tools/ros_acceptance.sh)"
      echo "acceptance: NOT VERIFIED — PSoC Creator build (F3) and on-target hardware reports (F4, §8.1/§8.2): physical CY8CKIT-062S2-43012 required (inventory §7)"
      echo "acceptance: NOT VERIFIED — USB-UART bridge soak (H0, protocol §10.1): physical adapter required"
      acc_note "NOT VERIFIED" "ROS 2 Humble container B2 contract cases T1-T10 (host/tests/test_bridge_ros_docker.py) — run ./tools/make.sh test-ros on a designated daemon host"
      acc_note "NOT VERIFIED" "ROS 2 B3 cross-container Compose smoke (docker/smoke_compose.py) — run ./tools/make.sh test-ros on a designated daemon host"
      acc_note "NOT VERIFIED" "PSoC Creator build (F3) — physical CY8CKIT-062S2-43012 required (ADR-0011, inventory §7)"
      acc_note "NOT VERIFIED" "on-target hardware reports (F4, safety spec §8.1/§8.2) — physical hardware required (ADR-0011)"
      acc_note "NOT VERIFIED" "USB-UART bridge soak (H0, protocol §10.1) — physical adapter required"
    fi

    echo "--- acceptance verdict ---"
    if [ "$acc_fail" -ne 0 ]; then
      result_line="RESULT: FAIL — at least one acceptance leg failed (see leg summaries above)"
      result_code=1
    elif [ "$acc_incomplete" -ne 0 ]; then
      result_line="RESULT: INCOMPLETE — legs that ran passed, but at least one required leg could not run or skipped required cases (see leg summaries above)"
      result_code=3
    else
      result_line="RESULT: PASS — every runnable acceptance leg passed; the external-environment checks listed above remain NOT VERIFIED"
      result_code=0
    fi
    echo "$result_line"

    # Durable per-scenario summary (bead arlobot-ourl.6): one
    # "<verdict>  <scenario>" line per inventoried scenario group plus the
    # aggregate RESULT line, echoed to stdout and written under the build
    # dir so CI can upload it as an artifact (the hosted workflow fails the
    # job on any nonzero exit, so a missing or failed scenario can never be
    # published as a passing result). The exit-code contract (0/1/3) and the
    # RESULT line above are unchanged.
    summary_file="$build_dir/acceptance-summary.txt"
    report="acceptance summary — generated $(date -u +%Y-%m-%dT%H:%M:%SZ)
$acc_summary
$result_line"
    printf '%s\n' "$report"
    if printf '%s\n' "$report" > "$summary_file" 2>/dev/null; then
      echo "acceptance: summary written to $summary_file"
    else
      echo "acceptance: WARNING — could not write $summary_file (durable evidence missing)" >&2
    fi
    exit "$result_code"
    ;;
  changed)
    # Diff-driven selection (bead arlobot-rz4.6): map every changed path
    # (tracked edits vs HEAD + untracked files) through the selector table
    # below, run the selected tests in this one container entry, and fall
    # back to the unit layer whenever anything is unmapped or the diff is
    # empty, so nothing silently goes untested. git ships in the tools image
    # (tools/Dockerfile); a missing git or a non-repo tree counts as an
    # empty diff -> unit layer.
    changed_paths=""
    if command -v git >/dev/null 2>&1 && git rev-parse --git-dir >/dev/null 2>&1; then
      changed_paths=$( { git diff --name-only HEAD; git ls-files --others --exclude-standard; } 2>/dev/null | sort -u )
    fi

    # Selector accumulators (newline-separated; deduped before running).
    ctest_names="" areas="" pytest_files="" unmapped=0
    add_ctest() {
      for n in "$@"; do ctest_names="$ctest_names
$n"; done
    }
    add_area() {
      for n in "$@"; do areas="$areas
$n"; done
    }
    add_pytest() {
      for n in "$@"; do pytest_files="$pytest_files
$n"; done
    }

    # ---- selector table: changed path -> test selector ---------------------
    # The documented mapping (AC): one glob per line, sorted, reason in the
    # trailing comment. Firmware source files that map 1:1 to a Unity binary
    # select it by name (ctest -R); shared firmware areas and host packages
    # select the functional-area axis (ctest -L + pytest -m, bead
    # arlobot-rz4.5); a test file selects itself. Anything not matched here
    # is UNMAPPED and forces the unit-layer fallback.
    while IFS= read -r p; do
      [ -n "$p" ] || continue
      case "$p" in
        firmware/adapters/sim/faultinj.[ch]) add_ctest test_faultinj ;;                # sim fault-injection hooks
        firmware/adapters/sim/main.[ch]) add_ctest sim_smoke ;;                        # sim CLI/link entry (system smoke)
        firmware/adapters/sim/nvm_file.[ch]) add_ctest test_nvm_file test_nvram ;;     # sim file-NVRAM adapter
        firmware/adapters/sim/plant.[ch]) add_ctest test_plant test_faultinj ;;        # sim motor plant
        firmware/adapters/sim/wdt.[ch]) add_ctest test_wdt test_wdt_seam ;;            # sim WDT monitor (both builds)
        firmware/core/app.[ch]) add_ctest test_app ;;                                  # superloop policy
        firmware/core/caltab.[ch]) add_ctest test_caltab ;;                            # cal table module
        firmware/core/config.[ch]) add_ctest test_config ;;                            # runtime config store
        firmware/core/dbc.h) add_ctest test_dbc test_dbc_disabled ;;                   # design-by-contract header
        firmware/core/framing.[ch]) add_ctest test_framing ;;                          # framing reader
        firmware/core/modectl.[ch]) add_ctest test_modectl ;;                          # mode FSM + estop latch
        firmware/core/nvmcore.[ch]) add_ctest test_nvram test_nvm_boot ;;              # NVRAM blob core
        firmware/core/odom.[ch]) add_ctest test_odom ;;                                # odometry + arlo_sincos
        firmware/core/pid.[ch]) add_ctest test_pid ;;                                  # PID + accel limiter
        firmware/core/safety.[ch]) add_ctest test_safety ;;                            # safety monitor
        firmware/core/session.[ch]) add_ctest test_session ;;                          # session state machine
        firmware/gen/*) add_ctest test_vectors ;;                                      # generated protocol codec
        firmware/test/sim_smoke.py) add_ctest sim_smoke ;;                             # sim loopback smoke
        firmware/test/test_cal_ci_acceptance.py) add_area cal ;;                       # cal-capture acceptance
        firmware/test/test_fi_stall_pin.py) add_ctest fi_stall_pin ;;                  # plant-stall fault pin
        firmware/test/test_port_mocks.py) add_area control ;;                          # port-mock guard
        firmware/test/test_wdt.c) add_ctest test_wdt test_wdt_seam ;;                   # one source, two binaries
        firmware/test/test_*.c) add_ctest "$(basename "$p" .c)" ;;                     # Unity suite -> its own binary
        host/src/arlobot/bridge/*) add_area bridge ;;                                  # ROS bridge package
        host/src/arlobot/cal/*) add_area cal ;;                                        # calibration package
        host/src/arlobot/cli/*) add_area cli ;;                                        # arlo CLI package
        host/src/arlobot/console/*) add_area tui ;;                                    # console core behind the TUI
        host/src/arlobot/gen/*) add_area protocol ;;                                   # generated Python codec
        host/src/arlobot/link/*) add_area link ;;                                      # serial/TCP link package
        host/src/arlobot/tui/*) add_area tui ;;                                        # Textual TUI package
        host/src/arlobot/tune/*) add_area tune ;;                                      # tuning package
        host/tests/test_*.py) add_pytest "$p" ;;                                       # a test file guards itself
        protocol/*) add_ctest test_vectors ;;                                          # spec/codegen/golden vectors
        *) unmapped=1 ;;
      esac
    done <<PATHS
$changed_paths
PATHS

    # Dedupe the collected selectors (sort -u over the newline lists).
    names_sel=$(printf '%s\n' "$ctest_names" | sed '/^$/d' | sort -u)
    areas_sel=$(printf '%s\n' "$areas" | sed '/^$/d' | sort -u)
    files_sel=$(printf '%s\n' "$pytest_files" | sed '/^$/d' | sort -u)

    # Report the computed selection before running it (transparency: the
    # reader can see what was mapped and what forced the fallback).
    echo "test-changed: changed paths:"
    if [ -n "$changed_paths" ]; then
      printf '%s\n' "$changed_paths" | sed 's/^/  /'
    else
      echo "  (none)"
    fi
    show_sel() { # $1 label, $2 newline-list
      if [ -n "$2" ]; then
        printf '  %s: %s\n' "$1" "$(printf '%s' "$2" | tr '\n' ' ')"
      fi
    }
    echo "test-changed: mapped selection:"
    show_sel "ctest -R" "$names_sel"
    show_sel "areas (ctest -L + pytest -m)" "$areas_sel"
    show_sel "pytest files" "$files_sel"
    if [ "$unmapped" -eq 1 ]; then
      echo "  unmapped path present -> unit-layer fallback will also run"
    fi

    for a in $areas_sel; do
      ctest_label "$a"
      "$pytest_bin" host/ -m "$a"
    done
    if [ -n "$names_sel" ]; then
      re=""
      for n in $names_sel; do
        if [ -n "$re" ]; then re="$re|$n"; else re="$n"; fi
      done
      rc=0
      ctest --test-dir "$build_dir" -R "^($re)\$" --parallel "$test_jobs" --output-on-failure || rc=$?
      if [ "$rc" -eq 8 ]; then
        printf '  (no ctest tests matched the selected names)\n'
      elif [ "$rc" -ne 0 ]; then
        exit "$rc"
      fi
    fi
    if [ -n "$files_sel" ]; then
      # Reuse the positional params to hold the file list (test paths are
      # repo-controlled and whitespace-free by convention).
      set --
      for f in $files_sel; do set -- "$@" "$f"; done
      "$pytest_bin" "$@"
    fi
    if [ "$unmapped" -eq 1 ] || \
       { [ -z "$names_sel" ] && [ -z "$areas_sel" ] && [ -z "$files_sel" ]; }; then
      echo "test-changed: running unit layer (unmapped path or empty selection)"
      ctest_label unit
      "$pytest_bin" host/ -m unit -n "${ARLOBOT_PYTEST_JOBS:-4}"
    fi
    ;;
  quick)
    # Subagent inner loop: unit layers + the format leg (fast, catches the
    # most common review nits). Sanitizer/valgrind legs stay gate-only.
    ctest_label unit
    "$pytest_bin" host/ -m unit -n "${ARLOBOT_PYTEST_JOBS:-4}"
    sh tools/ci.sh format
    ;;
  ctest)
    if [ $# -gt 0 ]; then
      ctest --test-dir "$build_dir" -R "$1" --parallel "$test_jobs" --output-on-failure
    else
      ctest --test-dir "$build_dir" --parallel "$test_jobs" --output-on-failure
    fi
    ;;
  pytest)
    "$pytest_bin" "$@"
    ;;
  times)
    # Baseline for the 30-50 min gate tax (bead arlobot-rz4.1): per-test ctest
    # times (printed per test, persisted in Testing/*/Test.xml) plus the
    # slowest pytest tests.
    ctest --test-dir "$build_dir" --parallel "$test_jobs" --output-on-failure
    "$pytest_bin" host/ --durations=20 -q
    ;;
  *)
    echo "usage: tools/test_select.sh [unit|integration|system|area <AREA>|acceptance|changed|quick|ctest [REGEX]|pytest [ARGS]|times]" >&2
    exit 2
    ;;
esac
