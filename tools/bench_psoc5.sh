#!/bin/sh
# tools/bench_psoc5.sh — PSoC 5LP bench suite against a live board
# (bead arlobot-vi1x). Runs INSIDE the tools container: `make bench psoc5
# <device>` (tools/make.sh) passes the device node through via
# ARLOBOT_DEVICE (tools/run.sh) and invokes this script with it. The steps
# are the automatable checks from docs/runbooks/psoc5-core-integration.md:
#
#   1. psoc_probe gate      — HELLO / fault state / PING / telemetry /
#                             odom cadence / CRC / no-faults verdicts
#   2. port-close re-query  — the board must not latch LOOP_OVERRUN when
#                             the host hangs up: wait >=10 s closed, then
#                             require active=0 latched=0 (faultcheck verb)
#   3. link RX timing       — STATUS continuity at 5 Hz (zero drops) and
#                             eviction at 50 Hz (bounded drop rate, zero
#                             unanswered PINGs); JSON evidence under build/
#
# POSIX sh, same contract as the other tools/*.sh scripts.
set -eu

dev="${1:-}"
if [ -z "$dev" ]; then
  echo "usage: tools/bench_psoc5.sh <device>   (e.g. /dev/ttyACM1 or COM5)" >&2
  exit 2
fi

# The container venv carries pyserial and the arlobot host package that
# scripts/link_rx_timing.py imports; bootstrap is idempotent when warm.
[ -x .venv/bin/python ] || sh tools/bootstrap.sh

echo "== 1/3 psoc_probe gate ($dev)"
.venv/bin/python tools/psoc_probe.py "$dev" gate 5

echo "== 2/3 port-close fault re-query ($dev)"
# The pre-link_flush LOOP_OVERRUN signature appears within seconds of the
# host stopping its IN polling, so 12 s closed is a solid window.
sleep 12
.venv/bin/python tools/psoc_probe.py "$dev" faultcheck

echo "== 3/3 link RX timing: continuity + eviction ($dev)"
mkdir -p build
evidence="build/link_rx_timing-psoc5-$(date +%Y%m%d).json"
.venv/bin/python scripts/link_rx_timing.py --port "$dev" --json "$evidence"

echo "bench psoc5: ALL CHECKS PASS — evidence: $evidence"
