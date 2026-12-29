# Glossary

**Kind:** `derived-guide` · Ubiquitous language shared by the specs, code, beads, and
commit messages. Section citations point into [specs/](README.md#specs--specs-source-of-truth).

## Link protocol (`arlobot-protocol-v0`)

| Term | Meaning |
|---|---|
| **COBS** | Consistent Overhead Byte Stuffing — framing that removes zero bytes from the payload; the zero byte is the frame delimiter (protocol §1). |
| **CRC-16/CCITT-FALSE** | The pinned CRC variant (poly 0x1021, init 0xFFFF, no reflection, xorout 0x0000; KAT: ASCII `123456789` → 0x29B1), pinned by amendment v0.3 (protocol §1.4, nvram A2). |
| **HELLO gate** | No command is honored before a successful `HELLO`; pre-HELLO commands get `NACK(NOT_READY)`. Major version mismatch → `NACK(VERSION_MISMATCH)`; minor mismatch never rejects (protocol §2). |
| **window-1 dispatch** | At most one un-ACKed command in flight; the command window applies to the controlling client only (protocol §3.1). |
| **control transfer** | Sim multi-client rule: the controlling client holds control; commands from non-controlling clients are `NACK(BUSY)` until they re-send `HELLO` (protocol §2). |
| **control handover (repeated HELLO)** | A repeated `HELLO` forces IDLE (zero PWM, relay off), disarms the RAW watchdog, and frees the command window; safety latches, live config, and NVRAM state survive; a failed `HELLO` changes nothing (protocol §2.2, amendment v0.4). |
| **flock port ownership** | Host-side serialization: the bridge holds an `flock` on the serial device and relays raw COBS frames; other tools report "port busy — use --via-bridge" (protocol §2). |
| **golden / negative vectors** | Committed hex conformance cases in `protocol/vectors/`: one golden per message ID plus negatives (bad CRC, truncated, unknown ID, oversized). C and Python suites replay the same files (repo-plan §4). |
| **parity gate** | The rule that C (`test_vectors.c`) and Python (`test_vectors.py`) replay identical vector files. |
| **FW_FAULT (err 11)** | Error code added by amendment v0.2: firmware-side fault; blocks PID/RAW entry via `NACK(FW_FAULT)` (protocol §5.3, safety §10). |
| **design stamp** | Header comment `/* design: <doc-id> §N */` in every generated file and core module, resolving to `docs/specs/` (repo-plan §6). |

## Safety (`safety-v0`)

| Term | Meaning |
|---|---|
| **mode FSM** | Firmware mode state machine: IDLE / PID / RAW (+ estop and fault latches) (protocol §5.2, safety §3). |
| **two-step RAW arm** | `SET_MODE(RAW)` only *arms* RAW; motors energize on a second explicit step, so a stray mode command cannot spin the motors (protocol §5.2). |
| **RAW watchdog** | 200 ms host-traffic watchdog in RAW mode → zero + IDLE (safety §3). |
| **PID ramp-to-zero** | 2 s command-timeout ramp: host silence ramps commanded velocity to zero rather than cutting (safety layer 2). |
| **settle hold** | 500 ms compile-time hold at PWM center after relay close, before any off-center PWM — mitigation for undetectable PWM-init failure (safety §3). |
| **ESTOP / estop latch** | Emergency stop, accepted in **every** mode including IDLE (v0.2 correction); in IDLE it latches. Cleared by explicit `ESTOP_CLEAR` (protocol §5.2, safety §8). |
| **fw_fault** | Software loop-health fault (control-task starvation, 5-consecutive-late-tick overrun rule — per-tick counting, safety §4 C20): forces IDLE + latch, reported on the wire via 0x50 `FAULT` / 0x51 `FAULT_GET`, STATUS bit9 (safety §4–§6). |
| **`.noinit` marker** | Magic word written to non-initialized RAM by the hard-fault/NMI handler before reset; presence at boot ⇒ `hard_fault` latch (safety §2). |
| **boot table** | The HW-safe initial state after any reset (relay open, PWM center): the state a WDT reset returns the robot to (safety §2, S5). |
| **LVD** | Low-voltage detect: interrupt (not reset) forces IDLE (safety §2). |
| **WDT** | PSoC hardware watchdog, 256–384 ms fixed window (safety §2 C23; was the unrealizable 200 ms design value): last-resort warm reset with relay de-energized (safety layer 5). |

## NVRAM (`nvram-blob-v0`)

| Term | Meaning |
|---|---|
| **NVRAM blob** | The persistent store layout on PSoC5LP emulated EEPROM (2048 B, 128×16 B rows) and its sim file twin. |
| **slot / VALID** | Each blob has slots; a slot is VALID only if header, CRC, and value range-checks against the safety-v0 ROM bounds table all pass (nvram §5 + safety amendment). |
| **FACTORY state** | Erased EEPROM reads all **0x00** (A1 datasheet correction — not 0xFF); boot on FACTORY loads in-code defaults, no fault (nvram §1, T1). |
| **torn write** | A write interrupted by power loss/reset; the slot state machine + CRC make a torn slot INVALID, never half-trusted (nvram §3–§5, T7). |
| **row-write budget** | 10 ms typ / 20 ms max per 16 B row (A1); a full config save can stall the loop, hence the extended 500 ms ACK timeout for `CFG_SAVE`/`CAL_WRITE_TABLE` only (v0.1). |
| **caps bit1** | `CAL_TABLES_PRESENT` capability flag: cal blob VALID at boot; FACTORY/INVALID clears it (nvram §10). Config has no equivalent bit (accepted for v0, C8). |
| **reset-during-write prohibition** | Resetting mid-write is forbidden behavior; guarded design per nvram T16 (hardware half deferred to bead F4). |

## Calibration (`cal-capture-v0`)

| Term | Meaning |
|---|---|
| **ladder** | The fixed 14-point PWM setpoint ladder per motor, dense across the deadband/low-speed region (cal-capture §3). |
| **deadband / zero band** | PWM range below the knee (~1480–1490 µs on the reference) where the motor measures 0 cps; two zero points are never stored (strict monotonicity) (cal-capture §5). |
| **PAVA** | Pool-adjacent-violators smoothing applied to cps to restore monotonicity; merged points are logged (cal-capture §5). |
| **plateau collapse** | PAVA produces non-decreasing plateaus; each plateau collapses to a single stored point (cal-capture §5). |
| **strict monotonicity** | Stored tables require `pwm` strictly monotonic in [1000, 2000] µs and `cps` in [0, 8000]; `CAL_WRITE_TABLE` rejects violations with `NACK(BAD_PAYLOAD)` (protocol §6, cal-capture §5.3). |
| **mirror-reverse convention** | One magnitude table per motor; the MCU mirrors it for negative commanded CPS via \|pwm−1500\| ↔ \|cps\|, and the validator rejects any `pwm` point < 1500 µs (cal-capture §2, bead E3). |
| **JSONL artifact** | The per-run capture record (raw samples, gate verdicts, PAVA merges, exit verdict) written by `arlo cal capture` (cal-capture §9). |

## Build & tooling (`repo-plan-v0`)

| Term | Meaning |
|---|---|
| **sim** | Linux superloop twin (`arlobot_sim`): TCP link port, 2048 B file NVRAM twin, first-order-lag + quantization plant, watchdog thread with the PSoC gating rule (repo-plan §3.1). |
| **plant** | The sim's motor model: first-order lag plus encoder quantization, matching the cal-capture §10 acceptance model. |
| **fault-injection hooks** | `adapters/sim/faultinj.c` hooks (scenarios S1–S17) compiled only under `-DARLO_FAULT_INJECTION=1`. |
| **regen-diff gate** | CI step 1: regenerate all codegen outputs, `git diff --exit-code` must be clean ([ADR-0010](adr/0010-committed-generated-files.md)). |
| **source-root gate** | `host/tests/test_psoc_source_roots.py`: every `.cyprj` source/include path resolves inside a canonical root (`firmware/core|ports|gen` or the psoc5 `adapters/`), and Creator's core source set matches CMake `arlobot_core` (plan §3.2 as amended, [ADR-0043](adr/0043-psoc-source-roots.md); replaces the retired sync-check of ADR-0002). |
| **milestone tags** | `m1-sim-e2e` … `m5-parity` on trunk `main` — **waived** (owner decision 2026-12-23, plan C19); the project works directly out of `main` and the F3/F4 session-report close rules apply without tags ([ADR-0012](adr/0012-trunk-milestone-tags-commits.md)). |
| **bead** | A tracked work item in `bd`; leaf-level with doc-cited acceptance criteria ([ADR-0008](adr/0008-bead-granularity.md)). |
| **human-gated step** | A verification that cannot run in CI (Creator build F3, on-target F4); performed by a human with a session report attached to the bead ([ADR-0011](adr/0011-acceptance-environment-no-hw.md)). |
