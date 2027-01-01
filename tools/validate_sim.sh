#!/bin/sh
# validate_sim.sh — one-command motion validation against the sim
# (X2, bead arlobot-5b5.2.2). Runs INSIDE the tools container; the
# supported entry point is `make validate` (tools/make.sh), which
# bootstraps, builds, and invokes this script in one container.
#
# What it does: starts arlobot_sim on a free loopback port, seeds the
# calibration table once via `arlo cal capture` (the wheel-sweep
# profiles need a stored CAL_TABLE; the NVRAM twin is reused across
# runs so the seeding is a one-time cost), then runs
# `arlo validate run <profile>|all` and propagates its exit class:
# 0 all pass, 3 link abort, 4 board NACK, 5 precondition, 6 a metric
# failed its baseline gate (X2 design §(c)).
#
# Usage (inside the container, after bootstrap + build):
#   sh tools/validate_sim.sh [PROFILE [extra "arlo validate run" args]]
# PROFILE defaults to `all`.
#
# Environment:
#   ARLOBOT_BUILD_DIR      CMake tree holding arlobot_sim (default build-tools)
#   ARLOBOT_VALIDATE_NVM   sim NVRAM twin to reuse (default /tmp/arlobot-validate-nvm.bin)
#   FORCE_CAL=1           re-seed the calibration table even if the NVRAM exists
#   ARLOBOT_VALIDATE_OUT   parent dir for run artifacts
#                         (default $ARLOBOT_BUILD_DIR/validate-runs)
set -eu

repo_root=$(cd "$(dirname "$0")/.." && pwd)
cd "$repo_root"

build_dir=${ARLOBOT_BUILD_DIR:-build-tools}
case "$build_dir" in
  /*) sim_bin="$build_dir/arlobot_sim" ;;
  *)  sim_bin="$repo_root/$build_dir/arlobot_sim" ;;
esac
[ -x "$sim_bin" ] || {
  echo "ERROR: $sim_bin not built — run ./tools/make.sh build first" >&2
  exit 1
}
arlo_bin="$repo_root/.venv/bin/arlo"
[ -x "$arlo_bin" ] || {
  echo "ERROR: $arlo_bin missing — tools/bootstrap.sh did not complete" >&2
  exit 1
}

nvm=${ARLOBOT_VALIDATE_NVM:-/tmp/arlobot-validate-nvm.bin}
out_root=${ARLOBOT_VALIDATE_OUT:-$build_dir/validate-runs}
profile=${1:-all}
[ $# -gt 0 ] && shift || :
[ -n "$profile" ] || profile=all

# The sim creates a missing NVRAM file itself, so the seed decision must
# be taken before it starts.
needs_cal=0
[ -f "$nvm" ] || needs_cal=1
[ "${FORCE_CAL:-0}" = "1" ] && needs_cal=1

port=$(python3 -c 'import socket; s = socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1])')
"$sim_bin" --tcp "127.0.0.1:$port" --nvm-file "$nvm" &
sim_pid=$!
# wait reaps the sim after kill so it cannot linger as a zombie under a
# parent that does not reap (the socket-mode docker shim).
trap 'kill "$sim_pid" 2>/dev/null || true; wait "$sim_pid" 2>/dev/null || true' EXIT INT TERM

python3 - "$port" <<'EOF'
import socket
import sys
import time

port = int(sys.argv[1])
deadline = time.time() + 10.0
while time.time() < deadline:
    try:
        socket.create_connection(("127.0.0.1", port), 0.5).close()
    except OSError:
        time.sleep(0.1)
        continue
    sys.exit(0)
sys.exit(f"sim did not start listening on port {port}")
EOF

mkdir -p "$out_root"

if [ "$needs_cal" = "1" ]; then
  echo "== seeding calibration table (one-time; $nvm)"
  "$arlo_bin" cal capture --port "$port" --yes \
    --out "$out_root/cal-seed-$(date -u +%Y%m%dT%H%M%SZ).jsonl"
fi

run_dir="$out_root/validate-sim-$(date -u +%Y%m%dT%H%M%SZ)"
echo "== arlo validate run $profile (run dir: $run_dir)"
"$arlo_bin" validate run "$profile" --port "$port" --out "$run_dir" "$@"
