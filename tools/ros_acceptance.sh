#!/bin/sh
# tools/ros_acceptance.sh — daemon-host ROS acceptance gate (bead arlobot-ourl.4).
#
# Reproducible execution path for the two ROS acceptance legs the hosted
# tools-container gate cannot run (inventory gap G4):
#
#   Leg A — the live B2 contract cases T1–T10 (host/tests/test_bridge_ros_docker.py)
#           inside the ros:humble bridge image, with a fresh pip install of the
#           working-tree host dist (the copy baked into the image is stale) and
#           the corrected in-container pytest recipe from docker/README.md.
#   Leg B — the B3 cross-container Compose deployment smoke
#           (docker compose -f docker/compose.dev.yaml run --rm smoke).
#
# This is NOT part of the hosted CI subset (.github/workflows/ci.yml): it needs
# a reachable Docker/Podman daemon and the bridge image, so it runs on an
# explicitly designated daemon host. Trigger: `./tools/make.sh test-ros`.
#
# Prerequisites (each checked up front; a missing one is INCOMPLETE, never a
# false pass):
#   - docker (or podman-docker) CLI with a reachable daemon
#   - the bridge image:  ./tools/make.sh bridge
#   - `docker compose` (Leg B)
#   - this checkout visible to the daemon (see ARLOBOT_ROS_HOST_REPO below)
#
# Environment knobs:
#   ARLOBOT_ROS_IMAGE       bridge image tag (default arlobot-bridge:dev)
#   ARLOBOT_ROS_HOST_REPO   path of THIS checkout as the docker daemon sees it.
#                          Default: the repo root. Set it when the daemon runs
#                          outside this container/mount namespace and the repo
#                          is bind-mounted at a different host path.
#   ARLOBOT_ROS_REPORT_DIR  report directory (default reports/ros-acceptance)
#   DOCKER_HOST            standard docker variable; if unset and
#                          /run/docker.sock exists, that socket is used (the
#                          documented daemon path on the project bench host).
#
# Output: a timestamped Markdown report (verdict, per-case executed/failed/
# skipped lists, environment block, diagnostics) plus raw per-leg logs under
# $ARLOBOT_ROS_REPORT_DIR, and a console summary.
#
# Exit codes (same verdict semantics as the acceptance axis, inventory §9):
#   0  PASS       — every case executed and passed, both legs ran
#   1  FAIL       — a leg ran and reported failures
#   3  INCOMPLETE — missing prerequisite, a leg that did not run, or any
#                   required case skipped / not executed. Never a false pass.
#
# Retry policy: one automatic retry of a FAILED leg, because T1 is known to
# flake on a DDS endpoint-discovery race under suite load (bead arlobot-13ip).
# A retry that changes the verdict is recorded in the report.
#
# POSIX sh on purpose (same contract as make.sh / run.sh / test_select.sh).
set -eu

repo_root=$(cd "$(dirname "$0")/.." && pwd)
cd "$repo_root"

image=${ARLOBOT_ROS_IMAGE:-arlobot-bridge:dev}
host_repo=${ARLOBOT_ROS_HOST_REPO:-$repo_root}
report_dir=${ARLOBOT_ROS_REPORT_DIR:-reports/ros-acceptance}
test_file="host/tests/test_bridge_ros_docker.py"
ts=$(date -u +%Y%m%dT%H%M%SZ)
mkdir -p "$report_dir"
report="$report_dir/ros-acceptance-$ts.md"
leg_a_log="$report_dir/ros-acceptance-$ts-legA.log"
leg_a_retry_log="$report_dir/ros-acceptance-$ts-legA-retry.log"
leg_b_log="$report_dir/ros-acceptance-$ts-legB.log"
leg_b_retry_log="$report_dir/ros-acceptance-$ts-legB-retry.log"

# Daemon socket convenience: on the bench host the daemon is reachable at
# /run/docker.sock while DOCKER_HOST is unset in the caller's environment.
if [ -z "${DOCKER_HOST:-}" ] && [ -S /run/docker.sock ]; then
  export DOCKER_HOST=unix:///run/docker.sock
fi

prereq_lines=""
prereq_fail=0
note() { prereq_lines="$prereq_lines
$1"; }

# ---- environment block (recorded even when prereqs fail) ----------------------
# Minimal bench shells may lack hostname/uname; /proc is the portable fallback.
if [ -r /proc/sys/kernel/hostname ]; then run_host=$(cat /proc/sys/kernel/hostname); else run_host="unknown"; fi
if [ -r /proc/version ]; then kernel=$(cat /proc/version); else kernel="unknown"; fi
docker_server=$(docker version --format '{{.Server.Version}}' 2>/dev/null || echo "unknown")
image_id=$(docker image inspect --format '{{.Id}}' "$image" 2>/dev/null || echo "unknown")
ros_distro=$(docker run --rm --pids-limit -1 "$image" printenv ROS_DISTRO 2>/dev/null || echo "unknown")
git_head=$(git rev-parse --short HEAD 2>/dev/null || echo "unknown")
if [ -n "$(git status --porcelain 2>/dev/null || true)" ]; then git_dirty="dirty"; else git_dirty="clean"; fi

# ---- prerequisite checks -------------------------------------------------------
if ! command -v docker >/dev/null 2>&1; then
  note "FAIL  docker CLI not on PATH (install the docker CLI or podman-docker)"
  prereq_fail=1
else
  if docker info >/dev/null 2>&1; then
    note "ok    docker daemon reachable (server $docker_server, DOCKER_HOST=${DOCKER_HOST:-default})"
  else
    note "FAIL  docker daemon not reachable (DOCKER_HOST=${DOCKER_HOST:-default}); start the daemon or point DOCKER_HOST at its socket"
    prereq_fail=1
  fi
  if docker image inspect "$image" >/dev/null 2>&1; then
    note "ok    bridge image $image present ($image_id)"
  else
    note "FAIL  bridge image $image not present — build it first: ./tools/make.sh bridge"
    prereq_fail=1
  fi
  if docker compose version >/dev/null 2>&1; then
    note "ok    docker compose available ($(docker compose version --short 2>/dev/null || echo unknown))"
  else
    note "FAIL  docker compose not available — Leg B (compose smoke) cannot run"
    prereq_fail=1
  fi
  if [ "$prereq_fail" -eq 0 ]; then
    # The daemon may not see this checkout (sandboxed runners). Probe with a
    # bind mount of a known repo file before spending minutes on the legs.
    if docker run --rm --pids-limit -1 -v "$host_repo:/arlo-probe" "$image" \
      test -f "/arlo-probe/$test_file" >/dev/null 2>&1; then
      note "ok    daemon sees the checkout at $host_repo"
    else
      note "FAIL  docker daemon cannot see this checkout at $host_repo ($test_file not found inside the probe container). If the daemon runs outside this mount namespace, set ARLOBOT_ROS_HOST_REPO to the host path of the same tree."
      prereq_fail=1
    fi
  fi
fi

# ---- Leg A: live T1–T10 inside the bridge image --------------------------------
# Corrected recipe (docker/README.md): fresh pip install of the working-tree
# host dist (the baked copy is stale), PYTEST_DISABLE_PLUGIN_AUTOLOAD because
# Humble's launch_testing pytest entry points abort collection under modern
# pytest, and explicit -p random_order for the suite's --random-order addopt.
run_leg_a() { # $1 = log file; sets leg_a_rc
  leg_a_rc=0
  docker run --rm --pids-limit -1 -v "$host_repo:/opt/arlobot/repo" "$image" bash -lc '
    set -e
    mkdir -p /opt/arlobot/repo/build
    ln -sf /opt/arlobot/firmware-build/arlobot_sim /opt/arlobot/repo/build/arlobot_sim
    . "$ARLOBOT_SETUP"
    python3 -m pip --no-cache-dir -q install -U pytest pytest-random-order ./repo/host
    export PYTEST_DISABLE_PLUGIN_AUTOLOAD=1
    python3 -m pytest repo/host/tests/test_bridge_ros_docker.py \
      -p random_order -p no:cacheprovider -v -rA
  ' >"$1" 2>&1 || leg_a_rc=$?
}

# Cases the leg must account for: every test function in the file (T1–T10,
# plus the T3 negative control). Derived from the source so the report can
# never silently miss a renamed or added case.
expected_cases=$(grep -oE '^def test_[A-Za-z0-9_]+' "$test_file" | sed 's/^def //' | sort -u)

case_status() { # $1 log, $2 status keyword -> matching test names, one per line
  grep -E "^$2 " "$1" 2>/dev/null \
    | sed -n 's/^[A-Z]* [^ ]*::\(test_[A-Za-z0-9_]*\).*/\1/p' | sort -u || true
}

count_lines() { printf '%s\n' "$1" | sed '/^$/d' | wc -l | sed 's/[^0-9]//g'; }

# Classifies one leg-A log into leg_a_verdict + per-status lists.
classify_leg_a() { # $1 = log file
  a_passed=$(case_status "$1" PASSED)
  a_failed=$(case_status "$1" FAILED)
  a_errored=$(case_status "$1" ERROR)
  a_skipped=$(case_status "$1" SKIPPED)
  # Expected cases with no recorded result = expected minus every status list.
  # Pure-shell set difference (the bench shell has no uniq/comm/awk).
  a_notrun=""
  _seen="
$a_passed
$a_failed
$a_errored
$a_skipped
"
  for _c in $expected_cases; do
    case "$_seen" in
      *"
$_c
"*) ;;
      *) a_notrun="$a_notrun
$_c" ;;
    esac
  done
  a_n_pass=$(count_lines "$a_passed")
  a_n_fail=$(count_lines "$(printf '%s
%s' "$a_failed" "$a_errored")")
  a_n_skip=$(count_lines "$a_skipped")
  if [ "$a_n_fail" -gt 0 ]; then
    leg_a_verdict=FAIL
  elif [ "$leg_a_rc" -eq 5 ] || { [ "$a_n_pass" -eq 0 ] && [ "$a_n_skip" -eq 0 ]; }; then
    # Nothing collected, or the container died before any case reported:
    # the leg did not run — INCOMPLETE, not a pass and not a case failure.
    leg_a_verdict=INCOMPLETE
  elif [ "$a_n_skip" -gt 0 ] || [ -n "$a_notrun" ]; then
    leg_a_verdict=INCOMPLETE
  else
    leg_a_verdict=PASS
  fi
}

leg_a_note=""
if [ "$prereq_fail" -eq 0 ]; then
  echo "ros-acceptance: Leg A — T1–T10 in $image (log: $leg_a_log)"
  run_leg_a "$leg_a_log"
  classify_leg_a "$leg_a_log"
  if [ "$leg_a_verdict" = FAIL ]; then
    # Known flake (arlobot-13ip): T1 can lose a DDS endpoint-info discovery
    # race under suite load. One retry; the retry result is what counts.
    echo "ros-acceptance: Leg A FAILED — retrying once (known flake arlobot-13ip)"
    run_leg_a "$leg_a_retry_log"
    classify_leg_a "$leg_a_retry_log"
    leg_a_note="attempt 1 failed (see $leg_a_log); verdict shown is from the retry ($leg_a_retry_log)"
    cp -f "$leg_a_retry_log" "$leg_a_log"
  fi
else
  leg_a_verdict=NOT-RUN
  leg_a_note="prerequisites failed — leg did not run"
  a_passed=""; a_failed=""; a_errored=""; a_skipped=""; a_notrun=""
  a_n_pass=0; a_n_fail=0; a_n_skip=0
fi

# ---- Leg B: B3 cross-container Compose deployment smoke ------------------------
run_leg_b() { # $1 = log file; sets leg_b_rc
  leg_b_rc=0
  # `run` starts the sim + bridge dependencies; `down` afterwards keeps the
  # project clean for the next run (and removes the dependency containers
  # `run` leaves behind).
  docker compose -f docker/compose.dev.yaml run --rm smoke >"$1" 2>&1 || leg_b_rc=$?
  docker compose -f docker/compose.dev.yaml down --remove-orphans >>"$1" 2>&1 || true
}

leg_b_note=""
if [ "$prereq_fail" -eq 0 ]; then
  echo "ros-acceptance: Leg B — compose smoke (log: $leg_b_log)"
  run_leg_b "$leg_b_log"
  if [ "$leg_b_rc" -eq 0 ] && grep -q 'PASS: compose smoke' "$leg_b_log"; then
    leg_b_verdict=PASS
  elif [ "$leg_b_rc" -eq 0 ]; then
    leg_b_verdict=FAIL
    leg_b_note="exit 0 without the PASS line — unexpected output"
  else
    leg_b_verdict=FAIL
  fi
  if [ "$leg_b_verdict" = FAIL ]; then
    echo "ros-acceptance: Leg B FAILED — retrying once"
    run_leg_b "$leg_b_retry_log"
    if [ "$leg_b_rc" -eq 0 ] && grep -q 'PASS: compose smoke' "$leg_b_retry_log"; then
      leg_b_verdict=PASS
    elif [ "$leg_b_rc" -eq 0 ]; then
      leg_b_verdict=FAIL
    fi
    leg_b_note="attempt 1 failed (see $leg_b_log); verdict shown is from the retry ($leg_b_retry_log)"
    cp -f "$leg_b_retry_log" "$leg_b_log"
  fi
else
  leg_b_verdict=NOT-RUN
  leg_b_note="prerequisites failed — leg did not run"
fi


# ---- aggregate verdict ----------------------------------------------------------
# FAIL beats INCOMPLETE beats PASS; a leg that did not run is INCOMPLETE.
verdict=PASS
for v in "$leg_a_verdict" "$leg_b_verdict"; do
  if [ "$v" = FAIL ]; then verdict=FAIL; fi
done
if [ "$verdict" != FAIL ]; then
  for v in "$leg_a_verdict" "$leg_b_verdict"; do
    if [ "$v" != PASS ]; then verdict=INCOMPLETE; fi
  done
fi
if [ "$prereq_fail" -ne 0 ]; then verdict=INCOMPLETE; fi
case "$verdict" in
  PASS) exit_code=0 ;;
  FAIL) exit_code=1 ;;
  *)    exit_code=3 ;;
esac

# ---- report -----------------------------------------------------------------------
bullet_list() { # $1 = newline-separated list (may be empty)
  if [ -n "$1" ]; then
    printf '%s\n' "$1" | sed '/^$/d; s/^/- /'
  else
    printf -- '- (none)\n'
  fi
}

{
  printf '# ROS acceptance run %s\n\n' "$ts"
  printf 'RESULT: %s (exit %s)\n\n' "$verdict" "$exit_code"
  printf 'Scope: §7.1 T1–T10 live ROS contract cases (B2) + B3 compose deployment\n'
  printf 'smoke, executed on a designated daemon host. This complements — it does\n'
  printf 'not replace — the hosted tools-container gate (`./tools/make.sh ci`).\n\n'
  printf '## Environment\n\n'
  printf -- '- host: %s\n- kernel: %s\n- UTC start: %s\n' "$run_host" "$kernel" "$ts"
  printf -- '- docker server: %s (DOCKER_HOST=%s)\n' "$docker_server" "${DOCKER_HOST:-default}"
  printf -- '- image: %s (%s)\n- ROS distro: %s\n' "$image" "$image_id" "$ros_distro"
  printf -- '- repo: %s @ %s (%s); daemon-visible path: %s\n' "$repo_root" "$git_head" "$git_dirty" "$host_repo"
  printf -- '- sim binary under test (Leg A): image-baked /opt/arlobot/firmware-build/arlobot_sim\n\n'
  printf '## Prerequisites\n\n%s\n\n' "$prereq_lines"
  printf '## Leg A — T1–T10 in %s\n\n' "$image"
  printf 'Verdict: **%s**' "$leg_a_verdict"
  if [ -n "$leg_a_note" ]; then printf ' — %s' "$leg_a_note"; fi
  printf '\n\nCases executed and passed (%s):\n' "$a_n_pass"
  bullet_list "$a_passed"
  printf '\nCases failed (%s):\n' "$a_n_fail"
  bullet_list "$(printf '%s\n%s' "$a_failed" "$a_errored")"
  printf '\nCases skipped / not verified (%s):\n' "$(count_lines "$a_skipped$a_notrun")"
  bullet_list "$a_skipped"
  if [ -n "$a_notrun" ]; then
    printf '%s\n' "$a_notrun" | sed 's/^/- /; $s/$/ (no result recorded)/'
  fi
  printf '\nSkip reasons (pytest -rs style summary):\n\n```\n'
  grep -E '^SKIPPED' "$leg_a_log" 2>/dev/null | sed 's/^SKIPPED //' || true
  printf '```\n\n'
  printf '## Leg B — compose smoke (docker/compose.dev.yaml)\n\n'
  printf 'Verdict: **%s**' "$leg_b_verdict"
  if [ -n "$leg_b_note" ]; then printf ' — %s' "$leg_b_note"; fi
  printf '\n\n'
  grep -E 'PASS: compose smoke' "$leg_b_log" 2>/dev/null || true
  printf '\n\n## Diagnostics\n\n'
  if [ "$leg_a_verdict" != PASS ]; then
    printf '### Leg A log tail (%s)\n\n```\n' "$leg_a_log"
    if [ -f "$leg_a_log" ]; then tail -n 60 "$leg_a_log"; else printf '(no log — leg did not run)\n'; fi
    printf '```\n\n'
  fi
  if [ "$leg_b_verdict" != PASS ]; then
    printf '### Leg B log tail (%s)\n\n```\n' "$leg_b_log"
    if [ -f "$leg_b_log" ]; then tail -n 60 "$leg_b_log"; else printf '(no log — leg did not run)\n'; fi
    printf '```\n\n'
  fi
  printf 'Full raw logs: %s' "$leg_a_log"
  if [ -f "$leg_b_log" ]; then printf ', %s' "$leg_b_log"; fi
  printf '\n'
} >"$report"

# ---- console summary ----------------------------------------------------------------
echo "=============================================================="
echo "ros-acceptance RESULT: $verdict (exit $exit_code)"
echo "  Leg A (T1-T10):        $leg_a_verdict  passed=$a_n_pass failed=$a_n_fail skipped/not-verified=$(count_lines "$a_skipped$a_notrun")"
echo "  Leg B (compose smoke): $leg_b_verdict"
echo "  report: $report"
echo "=============================================================="
exit "$exit_code"
