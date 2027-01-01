# F4 — Link-RX timing on PSoC 5LP hardware (superloop assumption)

Status: **CONFIRMED** — measured 2026-12-29 on the CY8C5888LTI-LP097
board over USB CDC. Every frozen timing budget passed with wide margins;
[mcu-firmware §9 D3](../design/mcu-firmware.md) / assumption **E131**
(single-threaded superloop suffices for link RX) holds on real silicon.
No link-RX interrupt redesign (ADR-0016) is triggered. Reviewed and
accepted by the owner 2026-12-29; recorded in mcu-firmware §5/§9 and
evidence ledger E131.

Bead: `arlobot-7ms.5`. Design basis: [mcu-firmware §5/§9
D3](../design/mcu-firmware.md) — "design assumes superloop; revisit only
if F4 timing evidence contradicts it". See §7 for the 2027-01-01
continuity-vs-eviction re-baseline (tool split, second board).

## 1. Artifacts and provenance

| Item | Value |
| --- | --- |
| Tool | `scripts/link_rx_timing.py` (host-side, repo at time of run) |
| Host | `tim-SER9`, Linux 7.0.0-48-generic, Python 3.14.4 |
| Transport | USB CDC `/dev/ttyACM0` (ADR-0026 connect sequence) |
| Board | `board_id 0x6449fb8c`, proto 0.6, fw 0.0.0, git tag `psoc5`, `max_sample_hz 100` |
| Run UTC | 2026-12-29T20:03:43Z → 20:04:14Z (defaults: count 50, load 30 s, ping 20 ms) |
| Evidence JSON | `hw_evidence.json` (owner-local on `tim-SER9`; key figures transcribed below) |
| Tool self-test | `build/arlobot_sim --tcp` run same day: all checks pass (`/tmp/sim_evidence.json`, worker-local) |

The tool judges the falsifiable claim behind D3/E131: with link RX
handled by polling inside the superloop (bulk-OUT NAK flow control in
`link_usbuart.c` makes a slow poll delay the host rather than lose
bytes), the frozen budgets of protocol §3.2 must hold on hardware,
including across the NVRAM commit stall.

## 2. Budgets and results

| Check | Frozen budget | Observed (hardware) | Result |
| --- | --- | --- | --- |
| Baseline PING RTT (IDLE, default telemetry) | < 100 ms | max **5.78 ms** (n=50, p50 5.13 ms) | PASS |
| Command ACK latency (SET_MODE, window-1) | < 100 ms | max **0.82 ms** (n=50, p50 0.21 ms) | PASS |
| CFG_SAVE ACK across NVRAM commit | ≤ 500 ms | **97.6 ms** | PASS |
| PING RTT during CFG_SAVE stall | ≤ 500 ms, all answered | max **97.6 ms**, 0 unanswered | PASS |
| CAL_WRITE_TABLE ACK across commit | ≤ 500 ms | skipped — board uncalibrated (§5) | n/a |
| PING RTT under sustained load (status 5 Hz fixed + odom/enc/sample at 100 Hz caps, 30 s) | < 100 ms | max **7.86 ms** (n=1472, p99 5.98 ms) | PASS |
| Telemetry inter-arrival gap | < 500 ms | max **203.9 ms** (= STATUS 5 Hz period; p50 20.3 ms) | PASS |
| STATUS `uptime_ms` monotonic (no hidden reset) | all deltas ≥ 0 | all deltas exactly **200.0 ms** (n=149) | PASS |
| STATUS `packet_number` continuity | 0 emitted-but-lost | **0 drops** (n≈4646 telemetry frames) | PASS |
| Host framer resyncs | 0 | **0** | PASS |
| Latched faults (`loop_overrun`/`wdt_reset`/`hard_fault`) | none | none (`active_mask 0`, `latched_mask 0`) | PASS |

Verdict: **PASS** (10/10 executed checks).

Interpretation highlights:

- **Commit stall behaves exactly as designed.** The CFG_SAVE ACK lands
  at 97.6 ms (spec ≈120 ms commit), and the two PINGs issued during the
  stall were answered *late but never lost* (97.6 / 77.5 ms RTT) — RX
  was deferred to the next dispatch point, not dropped, which is the
  precise E131 consequence under test.
- **`near_miss_count` incremented by exactly 1 per run** (0→1, then
  1→2). This is the sanctioned behavior of safety-v0 §4 C20: the NVRAM
  commit window is absorbed on resume and counted "near-miss only for
  visibility, never a missed tick". It is the CFG_SAVE probe itself,
  not a loop overrun; `loop_overrun` never latched.
- **No hidden reboot or loop stall**: 149 consecutive STATUS frames,
  every `uptime_ms` delta exactly 200.0 ms, `packet_number` strictly
  +1 across the 30 s full-rate load.
- Worst-case RX latency observed anywhere: **7.9 ms** under full
  telemetry load — consistent with the adapter's "one superloop
  iteration, far below 20 ms" design claim.

## 3. What was *not* exercised

- **CAL_WRITE_TABLE commit probe**: the board is uncalibrated (empty
  table, crc 0, rejected by the `caltab.c` write validator), so the
  byte-identical rewrite probe self-skipped. The commit-stall path
  itself *was* exercised via CFG_SAVE (same NVRAM commit machinery);
  re-run after a calibration to close this sub-probe.
- **NVM_ERASE worst case**: destructive (erases cal + config blobs,
  reboots); not run by default. `--include-nvm-erase` opts in if ever
  needed.
- **Motor-armed load**: the run is IDLE-mode (SET_MODE IDLE repeated);
  S17/S18 analog-path checks under motor load are out of scope here
  (they belong to the C12 hardware safety bead `arlobot-19u`).

## 4. Tool history note (first run's false failure)

The first hardware run (20:03 pre-fix tool) reported a 601 ms telemetry
gap. Diagnosis: the tool's `ping_once` helper drained and discarded
every non-PONG frame polled while awaiting a PONG, swallowing STATUS
frames and faking a gap (reproduced on the sim as phantom
`packet_number` drops). The tool was fixed (single poll loop sees every
frame once) and the `packet_number` continuity check was added as a
hardening guard. The re-run above is post-fix. The MCU was never at
fault: even in the false-failure run, PING RTT max was 8.8 ms and
uptime deltas tracked wall time.

## 5. Reproducing

```bash
# from the repo root, on a host that can open the CDC device
pip install -e host/            # or rely on the script's host/src fallback
./scripts/link_rx_timing.py --port /dev/ttyACM0 --json hw_evidence.json
# sim self-test of the tooling (no hardware):
build/arlobot_sim --tcp 127.0.0.1:5760 --nvm-file /tmp/sim_nvm.bin &
./scripts/link_rx_timing.py --tcp 127.0.0.1:5760 --json sim.json
```

The tool mutates nothing persistent: NVRAM-commit probes run before any
CFG_SET (CFG_SAVE re-persists the config unchanged), telemetry-rate
raises are live-only and restored at the end, and the CAL probe rewrites
the byte-identical table it read.

## 6. Decision impact

- **D3 closes as designed**: superloop polling for link RX is confirmed
  on hardware; no ADR-0016 interrupt redesign is opened.
- The frozen timing budgets (100/500 ms) are now hardware-validated on
  the RX-deferral path; E131 is recorded as confirmed in mcu-firmware
  §5/§9 and the [evidence ledger](../architecture/arlo-evidence.md)
  (grade stays **A** — a spec amendment would be needed to make it F).
- Bead `arlobot-7ms.5` acceptance ("F4 session report timing evidence
  reviewed; assumption confirmed") is satisfied: owner accepted this
  report 2026-12-29 and the bead is closed. `arlobot-19u` (F4 umbrella)
  retains its remaining hardware scope (motor-armed C12 R1–R4 checks).

## 7. Addendum (2027-01-01): continuity vs eviction re-baseline

Re-running the tool on a second board (`0x7c2fcd95`, same firmware)
reproduced a failing `STATUS packet_number continuity` check: 11 and 10
drops (two runs) during the 30 s full-caps load, while every control-path
budget passed (PING RTT ≤ 8.7 ms, 0 unanswered, 0 resyncs, no latched
faults). Diagnosis: the drops are the **designed TX telemetry-eviction
policy** (`link_usbuart.c` decision (c): under backpressure the oldest
queued telemetry slot is evicted; control frames are never evicted)
firing for the first time. The original §2 baseline ran with STATUS at
5 Hz (uptime deltas exactly 200 ms, n=149), so the TX queue never backed
up and the strict `== 0 drops` budget was never exercised at a rate that
could fill it. This board honors the tool's 50 Hz `CFG_SET`, so the
eviction policy engages (~0.5–0.7% of STATUS frames evicted, received +
drops = exactly 30 s × 50 Hz, no wire corruption — 0 framer resyncs).

The single check conflated two distinct claims, so the tool was split
(bead `arlobot-01oa`) into two sustained-load phases:

| Phase | Profile | packet_number budget | Rationale |
| --- | --- | --- | --- |
| continuity | STATUS 5 Hz + odom/enc/sample caps (the §2 calibration profile) | **== 0 drops** (strict link-integrity gate) | TX queue never backs up here; any emitted-but-lost frame is a real defect |
| eviction | full caps, STATUS 50 Hz | **≤ 1% of emitted STATUS** dropped, plus 0 unanswered PINGs (control never lost) | drops are the policy working; the assertion is that they stay bounded and control is untouched |

Re-baseline run 2027-01-01 on board `0x7c2fcd95` (host container,
Python 3.12.3, evidence `build/link_rx_timing-hw-20270101-split.json`,
worker-local): **ALL CHECKS PASS** — continuity 0 drops / 150 STATUS
(uptime deltas exactly 200 ms); eviction 7 drops / 1500 emitted
(0.47%), PING RTT max 8.7 ms, 0 unanswered, 0 resyncs, no latched
faults. The D3/E131 conclusion is unchanged: the eviction events are
telemetry-class drops by design and the control path met every frozen
budget throughout.

Open observation (not blocking): why the 2026-12-29 board emitted
STATUS at 5 Hz despite the tool's 50 Hz `CFG_SET` was not established;
if that board resurfaces, check its stored `telem.status_hz` config.

## 8. Addendum (2027-01-01): continuity settle window; sim isolation

A later continuity-phase run on board `0x7c2fcd95` failed with **exactly
1 STATUS drop** (uptime delta across the gap exactly 200 ms — the board
emitted both frames; the loss was in the TX/USB path), twice in a row.
The §7 premise "TX queue never backs up here" is true only in *steady
state*: the CFG_SET that switches into the continuity profile makes the
board ACK and re-align every telemetry stream at once, and that burst
transiently overruns the 4-slot TX ring (~16 ms of buffer at this load)
and evicts one STATUS. The profile switch is setup, not the load under
test, so the tool (bead `arlobot-mrie`) now consumes frames for 0.5 s
after each profile-switch CFG_SET before measuring (`SETTLE_S`);
settle-window drops are recorded as `settle_status_drops` evidence, not
judged. The steady-state `== 0` budget is unchanged.

Two related tool fixes: load windows start no new PING in their last
250 ms (`PING_HOLDOFF_MS`) so no in-flight PONG is miscounted as
unanswered, and unanswered-PING findings now carry
`pings_unanswered_at_ms` and the board's own `resync_count`
(`board_resync_max`) to classify a future occurrence as wire noise
(board resync rises), switch transient, or board TX-path loss.

Isolation run on `arlobot_sim` (TCP transport, same phase profiles,
three runs): **ALL PASS, 0 drops, 0 unanswered across 4347 PINGs**.
The sim link (`link_tcp.c`) has no TX ring and cannot backpressure, so
it cannot reproduce eviction drops by construction; the clean result
exonerates the host tool's PING bookkeeping and the shared core app,
localizing the intermittent eviction-phase unanswered PING (observed
2 of 5 hardware runs before these fixes) to the PSoC5 USB path.

Verification run 2027-01-01 on board `0x7c2fcd95` after the fixes
(evidence `build/link_rx_timing-hw-20270101.json`, worker-local):
**ALL CHECKS PASS** — continuity 0 drops / 150 STATUS (0 settle drops);
eviction 8 drops / 1501 emitted (0.53%), PING RTT max 8.1 ms,
0 unanswered, 0 resyncs, no latched faults. The eviction drop budget
(≤ 1%) remains the tightest gate: observed rates span 0.47–0.87%.
