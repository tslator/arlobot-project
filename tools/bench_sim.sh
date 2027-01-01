#!/bin/sh
# tools/bench_sim.sh — bench suite against the sim (parity runner).
# Runs INSIDE the tools container: `make bench sim` (tools/make.sh)
# invokes this script with no arguments; it starts arlobot_sim itself.
#
# Parity contract with tools/bench_psoc5.sh: the same shared steps run
# wherever the transport allows, and every non-applicable step prints an
# explicit SKIP with its reason, so the delta between platforms is
# auditable rather than silent.
#
#   1. psoc_probe gate      — SKIP: deliberately standalone serial probe
#                             (PEP 723, Windows bench machine); its
#                             checks (HELLO/PING/telemetry/fault) are
#                             covered over TCP by link RX timing.
#   2. port-close re-query  — SKIP: the LOOP_OVERRUN latch signature is
#                             USB IN-polling-specific; meaningless over TCP.
#   3. link RX timing       — RUN: continuity + eviction over --tcp, JSON
#                             evidence under build/. The sim link has no
#                             TX ring and cannot backpressure, so the
#                             eviction phase passes by construction; this
#                             runner proves the host tool and the shared
#                             core app, NOT the PSoC5 USB path. A sim
#                             PASS is not board evidence.
#
# POSIX sh, same contract as the other tools/*.sh scripts.
set -eu

[ -x build-tools/arlobot_sim ] || {
  echo "ERROR: build-tools/arlobot_sim not built — run ./tools/make.sh build first" >&2
  exit 1
}
# The container venv carries the arlobot host package that
# scripts/link_rx_timing.py imports; bootstrap is idempotent when warm.
[ -x .venv/bin/python ] || sh tools/bootstrap.sh

# Fresh NVM twin per run: the sim boots uncalibrated with default config,
# the same starting signature as a fresh board (the CAL probe self-skips
# on both).
nvm=$(mktemp /tmp/arlobot-bench-sim-nvm.XXXXXX.bin)
rm -f "$nvm" # the sim creates the file itself; mktemp only picks the name

# Free loopback port (same trick as tools/validate_sim.sh).
port=$(python3 -c 'import socket; s = socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1])')

build-tools/arlobot_sim --tcp "127.0.0.1:$port" --nvm-file "$nvm" \
  >/tmp/arlobot-bench-sim.log 2>&1 &
sim=$!
cleanup() {
  # kill only signals; wait reaps the child so it never lingers as a zombie
  # under a parent that does not reap (the socket-mode docker shim).
  kill "$sim" 2>/dev/null || true
  wait "$sim" 2>/dev/null || true
  rm -f "$nvm"
}
trap 'cleanup' EXIT INT TERM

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

echo "== 1/3 psoc_probe gate"
echo "  SKIP (psoc5-only: standalone serial probe; TCP coverage is in step 3)"

echo "== 2/3 port-close fault re-query"
echo "  SKIP (psoc5-only: LOOP_OVERRUN latch is a USB IN-polling signature)"

echo "== 3/3 link RX timing: continuity + eviction (tcp 127.0.0.1:$port)"
mkdir -p build
evidence="build/link_rx_timing-sim-$(date +%Y%m%d).json"
if ! .venv/bin/python scripts/link_rx_timing.py --tcp "127.0.0.1:$port" \
  --json "$evidence"; then
  rc=$?
  echo "---- sim log (tail) ----"
  tail -20 /tmp/arlobot-bench-sim.log || true
  exit "$rc"
fi

echo "bench sim: ALL CHECKS PASS (sim platform — USB-path checks not"
echo "applicable, see SKIPs above) — evidence: $evidence"
