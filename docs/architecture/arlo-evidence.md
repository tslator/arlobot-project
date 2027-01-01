> **Provenance** — Kind: `derived-guide` · Follows the frozen specs in
> [`../specs/`](../specs/) and never overrides them. On conflict the spec wins;
> file a doc bug. Set index: [arlo-index.md](./arlo-index.md).

# ArloBot Core — Evidence Ledger

**Purpose:** every element and relationship drawn in this set is graded here —
**F** (frozen-spec requirement), **A** (assumption), or **U** (unknown) — with
its source. Because no implementation code exists yet, evidence citations are
**spec-section references** rather than `file:line` (recorded deviation, see
[index](./arlo-index.md#deviations-from-the-template)).

Citation keys are defined in the [index](./arlo-index.md#citation-keys).
Viewpoint docs reference rows by ID (`[E12]`); diagrams label elements with
the same IDs.

## Context and scope

| ID | Element / relationship | Grade | Source |
|---|---|---|---|
| E1 | New ArloBot Core tree (`firmware/`, `host/`, `protocol/`, `tools/`, `docker/`) is the system being designed | F | plan §1 D1, §2 |
| E2 | `arlobot_freesoc/` is read-only reference material; no build/codegen artifact ever writes into it | F | plan §2 ownership rule |
| E3 | Acceptance environment uses no physical hardware and no native ROS; on-target checks are deferred to bead F4 | F | plan D11, §7 F4, ADR-0011 |
| E4 | Operator (student/hobbyist persona) drives the console CLI | A | plan §2, §5 (CLI exists; audience persona implied, not enumerated) |
| E5 | ROS 2 Humble subscriber is an external consumer of the bridge | F | plan §2 (`docker/Dockerfile.bridge`), §5, §7 B2–B3 |
| E6 | Cypress/PSoC Creator 4.x (Windows-only) is an external tool dependency for on-target builds | F | plan §3.2, D2 |
| E7 | Datasheet (CY8C58LP, 001-84932 Rev *O) is the hardware ground truth for flash/NVRAM facts | F | nvram §1 (A1) |
| E8 | Physical board / motor rig is out of scope until bead F4 | F | plan §7 F4, §8, ADR-0011 |
| E141 | Deployment (M1–M4 and the F4 rig): **off-board host** — one Linux host runs bridge + CLI, USB CDC to the PSoC, ROS graph on the host, single `flock` link owner; the compose dev loop is its sim analog | A | ADR-0025 (decision 1); plan D11, §7.1; protocol §2 |
| E142 | **Onboard-SBC deployment is an open decision**: intended operational target, deferred to the F4 timeframe; criteria named in ADR-0025 (battery budget, WiFi control-path acceptability, SBC imaging ownership, F4 rig impact); network-attached-MCU (TCP over radio) rejected for now — radio hop in the control path | U | ADR-0025 (decisions 2–3) |

## Transport and framing

| ID | Element / relationship | Grade | Source |
|---|---|---|---|
| E9 | Frame = `COBS( msg_id ‖ seq ‖ body ‖ crc16 )` terminated by a `0x00` delimiter | F | protocol §1.1 |
| E10 | CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF, no reflection, xorout 0); KAT `"123456789"` → 0x29B1 | F | protocol §1.4 (amendment v0.3) |
| E11 | Max payload 160 B (post-CRC, pre-COBS); little-endian integers | F | protocol §1 |
| E12 | Physical transport: USB CDC virtual COM (hardware) or TCP socket (sim); nominal 1 Mbps, framing is baud-independent | F | protocol §1 |
| E13 | HELLO gate: MCU accepts only `HELLO` and `PING` until a successful `HELLO` exchange; other commands → `NACK(NOT_READY)` | F | protocol §2 |
| E14 | DROPPED — fabricated; no `link_epoch`/boot-counter concept exists in any spec. Session identity is the HELLO-gated session with `board_id` (§2); in sim, control transfers to the client that most recently completed `HELLO`, others get `NACK(BUSY)` (C7) | — | protocol §2 (correct facts) |
| E15 | Sim board_id constant `0x51C7_0001` (fixed u32 sim constant, C1) | F | protocol §2 |
| E16 | Sim exposes the same framing over a TCP socket endpoint; both ends must set `TCP_NODELAY` before any frame traffic (B7) | F | protocol §1, §1.3 (B7), §2; plan §3.1 (sim `--tcp` contract) |

## Session and reliability

| ID | Element / relationship | Grade | Source |
|---|---|---|---|
| E17 | Envelope `seq` is u8: host commands use a free-running counter (wraps); telemetry uses 0 (unused) | F | protocol §1.2 |
| E18 | Command window = 1: host must receive `ACK`/`NACK` before the next command; all commands are idempotent; carve-outs (v0.9): `HELLO` answered by `HELLO_ACK` (frees the slot, §2.2), `PING` and `RAW_MOTOR` window-exempt | F | protocol §3.1 |
| E19 | ACK scope: System (except ACK/NACK/PONG/PING), Control, Calibration, Config commands are ACKed (`HELLO` discharged by `HELLO_ACK`); telemetry (0x2x), `PONG`, `PING` (answered by `PONG`, never `ACK`; malformed body → `NACK(BAD_PAYLOAD)` error-rejection exception), and `RAW_MOTOR` (0x34) are never ACKed (B2, v0.9) | F | protocol §3.4 |
| E20 | `ACK` = message 0x06 with `ref_id` + `ref_seq` echo | F | protocol §4 (0x0 System) |
| E21 | `NACK` = message 0x07 with `ref_id` + `ref_seq` + `err_code` | F | protocol §4 (0x0 System) |
| E22 | ACK timeout 100 ms; command retries ≤ 3, then report link fault (host-owned) | F | protocol §3.2, §9 |
| E23 | Extended ACK timeout 500 ms for `CFG_SAVE` and `CAL_WRITE_TABLE` only (amendment v0.1) | F | protocol §3.2, §9; nvram §4 step 6 |
| E24 | Host link-loss detection: no telemetry for 500 ms → bridge zeroes `cmd_vel`, marks status stale | F | protocol §3.2 |
| E25 | On link loss the bridge zeroes `cmd_vel` and marks status stale; board-side safety is handled by the MCU's own watchdogs, not the host | F | protocol §3.2; safety §1 |
| E26 | A host may re-send `HELLO` to take control (sim multi-client rule, C7); a repeated `HELLO` is a control handover, not a safety reset: forces IDLE (zero PWM, relay off), disarms the RAW watchdog, frees the window-1 slot, flushes a partial frame; safety latches (`estop_latched`, `fw_fault`, `nvm_error`), live config, NVRAM contents, and in-flight NVRAM commits survive; a failed `HELLO` changes nothing (amendment v0.4) | F | protocol §2, §2.2 (amendment v0.4, [ADR-0018](../adr/0018-repeated-hello-reset-semantics.md)) |
| E27 | `FAULT` (0x50) is event-driven (pushed on active/latched mask change) + on-query, and never ACKed | F | safety §5.1; protocol amendment v0.2 |
| E28 | `FAULT_GET` (0x51) polls the latched fault (MCU replies `FAULT`) | F | safety §5.1; protocol amendment v0.2 |
| E29 | `fw_fault` = STATUS flags bit 9, error code 11 (`FW_FAULT`) | F | safety §5; protocol amendment v0.2 |
| E30 | Bridge forces `telem.status_hz ≥ 1` for the session's duration so the 500 ms loss timer always has traffic (B6) | F | protocol §3.2 (B6); safety §1 (B6 cross-ref) |

## Message classes

| ID | Element / relationship | Grade | Source |
|---|---|---|---|
| E31 | Classes (high nibble): 0x0 System, 0x1 Control, 0x2 Telemetry, 0x3 Calibration, 0x4 Config, 0x5 Fault (`FAULT`/`FAULT_GET`, amendment v0.2 — stamped into the §4 body 2026-12-20) | F | protocol §4, amendment v0.2 |
| E32 | `SET_MODE` (0x11) with modes 0 IDLE / 1 PID / 2 RAW | F | protocol §4 (0x1 Control), §5.2 |
| E33 | `ESTOP` (0x12) accepted in **all** modes including IDLE (amendment v0.2) | F | protocol §4, §5.2; safety §8 |
| E34 | `RAW_MOTOR` (0x34): 2×i16 PWM µs (`pwm_l_us`, `pwm_r_us`), RAW mode only, fire-and-forget, feeds the RAW watchdog | F | protocol §4 (0x3 Calibration), §3.4 |
| E35 | `STATUS` (0x20) u16 flags: bit0 estop_latched, bit1 cmd_timeout_active, bit2 cal_valid, bit3 nvm_error, bit4 motor_relay_on, bit5 pid_enabled, bit6 new_cmd_pending, bit7 sim_active, bit8 resynced; bit9 fw_fault (amendment v0.2) | F | protocol §5.1; safety §5 |
| E36 | `STATUS` (0x20) at `telem.status_hz` (default 10 Hz, cap 50); `ODOM` (0x21) at `telem.odom_hz` (default 50 Hz, cap 100) | F | protocol §4 (0x2 Telemetry), §7 |
| E37 | `CFG_GET`/`CFG_SET`/`CFG_SAVE` (0x40/0x42/0x43); `CAL_GET_TABLE`/`CAL_WRITE_TABLE` (0x30/0x32) | F | protocol §4 (0x3, 0x4 tables) |
| E38 | Error codes 1–10 (`UNKNOWN_MSG` … `NOT_READY`) per §5.3, plus 11 `FW_FAULT` added by amendment v0.2 | F | protocol §5.3, amendment v0.2; safety §5 |
| E39 | DROPPED — fabricated; no `WDT_TEST` message or mode exists in any spec (0x14 is `ODOM_CLEAR`). The hardware-WDT layer is proven end-to-end in sim by fault injection S5 instead | — | protocol §4 (0x1 Control); safety §2, §9 S5 (correct facts) |
| E40 | `CAL_CLEAR` (0x33, magic `0x43414C30`) restores the identity fallback table in RAM only; it never writes NVRAM | F | protocol §4 (0x3), §6; nvram §4 |
| E41 | `CAL_WRITE_TABLE` is single-shot and carries the full 134 B table (header + points + CRC) in one message | F | protocol §6, §1 (160 B cap) |

## Mode and control runtime

| ID | Element / relationship | Grade | Source |
|---|---|---|---|
| E42 | Mode FSM states: IDLE, PID, RAW, plus the latched ESTOP condition (all modes) and latched `fw_fault` (forces IDLE); no WDT_TEST mode exists | F | protocol §5.2; safety §5, §8 |
| E43 | ESTOP applies in every state (IDLE, PID, RAW, mid-ramp, RAW pre-arm): relay cut + PWM center + latch | F | safety §8; protocol §5.2 |
| E44 | ESTOP release is `ESTOP_CLEAR` (0x13, magic `0x53544F50`) only — no auto-restart, `false` on the ROS topic never clears | F | protocol §4 (0x1), §5.2; safety §8 |
| E45 | `estop_latched` (STATUS bit 0) set on ESTOP entry, cleared only by `ESTOP_CLEAR`; mode entry while latched → `NACK(ESTOP_ACTIVE)` | F | protocol §5.1, §5.2; safety §8 |
| E46 | RAW watchdog: no `RAW_MOTOR`/`PING` within 200 ms → zero motors → IDLE; late `RAW_MOTOR` rejected until RAW re-entry; feeding is client-blind (any decodable `PING`/`RAW_MOTOR` while READY refreshes, regardless of sending client) and expiry is observable at control-tick granularity (v0.9) | F | protocol §3.2, §5.2; safety §1 L3 |
| E47 | Cal capture sends `RAW_MOTOR` at a fixed 20 Hz fire-and-forget heartbeat for the whole run (B2) | F | cal §4, §8; protocol §3.4 |
| E48 | PID mode: 50 Hz control tick; no fresh `CMD_VEL` for 2 s (`tmo.cmd_s`) → ramp command to zero through the accel limiter; STATUS bit1 `cmd_timeout_active` | F | protocol §3.2, §5.1, §7; safety §1 L2, §9 S1; plan §3.1 (50 Hz control task) |
| E49 | Settle hold: 500 ms compile-time constant after relay energizes blocks off-center PWM (deliberately not a config key) | F | safety §3 |
| E50 | Latched `fw_fault` (`loop_overrun`, `wdt_reset`, `hard_fault`, `encoder_implausible`) forces IDLE (zero PWM, relay off) and blocks mode entry with `NACK(FW_FAULT)` | F | safety §4, §5 |
| E51 | No libm in core: odometry heading trig uses core-internal `arlo_sincos` (float, 7th-order odd minimax, max abs error ≤ 5e-7 per component) | F | plan §3.1 (A6), ADR-0013 |
| E131 | Core runs as a single-threaded superloop: control tick, link RX, watchdog feeding, and NVRAM writes are sequential steps — no preemption inside the core (the 1 kHz timer ISR only increments a tick counter) | A | plan §2 (`app.c` superloop; core "no OS/libc deps"); safety §4 (tick-delta health design); nvram §1 B10 (blocking commit stalls the control tick) — implied by the single-loop timing budgets, not stated as a requirement; **confirmed on hardware 2026-12-29** — [f4-link-rx-timing](../reports/f4-link-rx-timing.md) |

## Configuration model

| ID | Element / relationship | Grade | Source |
|---|---|---|---|
| E52 | Config keys: 19 × f32 — `pid.kp/ki/kd_l/_r`, `kin.wheel_radius/track_width/cpr`, `lim.v_max/w_max/accel/accel_w`, `tmo.cmd_s/raw_watchdog_ms`, `telem.status_hz/odom_hz/enc_hz/sample_hz` | F | protocol §7 |
| E53 | `CFG_SET` applies live (RAM) and does not persist; `CFG_SAVE` persists the whole config blob to NVRAM | F | protocol §4 (0x4 Config), §7; nvram §4 |
| E54 | ROM bounds table enforced at three points: `CFG_SET` apply, `CFG_SAVE` pre-commit, and NVRAM load | F | safety §7; nvram §4, §5 |
| E55 | Out-of-range `CFG_SET` → `NACK(BAD_PAYLOAD)` (live config untouched); `telem.*` above cap → `NACK(RATE_LIMIT)` | F | protocol §7, §5.3; safety §7, §9 S14 |
| E56 | `CFG_SAVE` ACK is sent only after commit + read-back verify, under the 500 ms extended timeout | F | nvram §4 step 6; protocol §3.2 |

## Calibration model

| ID | Element / relationship | Grade | Source |
|---|---|---|---|
| E57 | Cal table: up to 16 points per motor (n = 0 → linear identity fallback); capture produces a fixed 14-point ladder; CPS→PWM inverse derived by interpolation at load | F | protocol §6; cal §1, §3 |
| E58 | Validator requires every stored `pwm` point in [1500, 2000] µs (B4: the table is a magnitude curve mirrored about 1500 µs); the deadband anchor `(pwm_z, 0)` is the only zero-cps point | F | protocol §6 (B4); cal §2, §5 rule 2 |
| E59 | Validator: strict monotonicity of both arrays; cps ∈ [0, 8000]; fixed 134 B table size | F | protocol §6; cal §5 rules 3–5 |
| E60 | STATUS bit2 `cal_valid`; `caps` bit1 `CAL_TABLES_PRESENT` = cal blob VALID at boot; an uncalibrated (FACTORY) robot falls back to the identity table and PID/RAW remain allowed | F | protocol §4 (caps), §5.1; nvram §5, §10, T1 |
| E61 | Capture is entirely host-side; the MCU only stores and applies tables every 50 Hz control tick | F | cal §1; protocol §6 |
| E62 | Capture ladder: 14 points 1500→2000 µs; per point 700 ms transient discard + 800 ms sample window (median); 20 Hz `RAW_MOTOR` heartbeat | F | cal §3, §4 |
| E63 | Capture gates: 1500-anchor gate (\|median cps\| ≤ 30), settling gate (stddev < max(2 %, 30 cps)), full-scale gate (2000 µs point < 3000 cps → fail), per-point plausibility [0, 8000] | F | cal §3, §4, §5 |
| E64 | Capture exit codes 0–5 (0 success/dry-run … 5 usage/precondition error) | F | cal §9 |
| E65 | Write flow: single-shot `CAL_WRITE_TABLE` → `CAL_GET_TABLE` readback byte-compare → warn-only validation spin; the MCU applies the table after its validated NVRAM commit | F | cal §7; nvram §4 |
| E66 | `arlo cal capture [--wheels left\|right\|both] [--out FILE] [--dry-run] [--yes] [--dwell-ms N]` CLI surface | F | cal §8 |
| E67 | Capture start gate: one typed confirmation with a safety checklist (wheels off ground, battery healthy); abort-fast on observed ESTOP latch, RAW watchdog expiry, or link loss | F | cal §6 |
| E68 | Per-point measurement window is pinned: 800 ms (~80 samples @ 100 Hz), median aggregation, one 2.5 s unsettled extension | F | cal §4 |
| E69 | MCU applies the table (derived inverse) every 50 Hz control tick | F | cal §1 |
| E70 | Encoder cps → chassis v/w conversion uses the `kin.*` keys (wheel_radius, track_width, cpr); the frozen model specifies wrap-safe i32 encoder deltas, the forward (cps → chassis) and inverse (chassis → cps) conversions, and fixed-`dt` (20 ms) midpoint integration (amendment v0.5) | F | protocol §4.1 (frozen formulas, amendment v0.5, [ADR-0019](../adr/0019-odom-model-frozen-midpoint.md)), §7 (keys) |
| E71 | Temperature drift of the deadband edge | U | not addressed in any spec |

## NVRAM and persistence

| ID | Element / relationship | Grade | Source |
|---|---|---|---|
| E72 | NVRAM = PSoC 5LP emulated EEPROM, 2048 B total, 16 B rows, erased state 0x00 | F | nvram §1 (A1, datasheet-verified) |
| E73 | Row write time 10 ms typ / 20 ms max | F | nvram §1, §4 (A1) |
| E74 | Four 256 B slots: config A @0x0000, config B @0x0100, cal A @0x0200, cal B @0x0300 (0x0400+ reserved) | F | nvram §2 |
| E75 | Slot = 16 B header + payload; header: magic, fmt_version, payload_size, seq, crc16, reserved | F | nvram §3 |
| E76 | Config payload 76 B; cal payload 134 B | F | nvram §3.1; protocol §6–§7 |
| E77 | Commit target = the non-VALID slot (lower-seq slot if both VALID); `seq = max(valid) + 1`; boot loads the highest-seq VALID slot; never erase the only VALID copy | F | nvram §4, §5 |
| E78 | Slot states ERASED / VALID / INVALID; blob states FACTORY / VALID / INVALID | F | nvram §5 |
| E79 | Config slot VALIDity includes ROM range-checks on all 19 values (amendment from safety §7) | F | nvram §5 (amendment); safety §7 |
| E80 | Reset-during-write prohibition: no reset source may fire mid-row-write (WDT ≫ 20 ms, LVD interrupts, RESET deferred mid-commit) | F | nvram §1, §4 step 7 |
| E81 | Power-loss safety: a torn write leaves at most one torn slot; boot falls back to the intact copy or FACTORY state | F | nvram §4 |
| E82 | Endurance 100k row cycles (10k at T_A ≥ 85 °C); ≥ 10k saves per slot even hot-derated; wear is a non-issue; no wear leveling | F | nvram §1, §8 |
| E83 | Config blob INVALID (no VALID slot, ≥1 INVALID) → defaults loaded + config-blob fault → `nvm_error` (STATUS bit3) | F | nvram §5, §10 |
| E84 | Cal blob INVALID → identity fallback defaults + cal-blob fault → `nvm_error`; `SET_MODE(PID/RAW)` → `NACK(NVM_ERROR)` | F | nvram §5, §10; protocol §5.2 |
| E85 | `CAL_CLEAR`/`CFG_CLEAR` are RAM-only and never write NVRAM; persistence requires an explicit SAVE | F | nvram §4; protocol §4 (0x3, 0x4) |
| E86 | crc16 variant pinned by protocol §1.4 (CCITT-FALSE) — amendment A2 | F | nvram §3 (A2) |
| E87 | Byte-level payload layouts: config = fixed array of 19 × f32 in frozen protocol §7 key order; cal = protocol §6 body verbatim (one codec for wire and NVRAM) | F | nvram §3.1 |
| E88 | fmt_version: no auto-migration in v0 — mismatch/unknown magic → INVALID → defaults + fault; fields exist for future per-version migration code | F | nvram §7 |
| E89 | Factory defaults are fully pinned: protocol §7 Default column (all 19 values, A3 amendment); FACTORY boot loads them from the in-code ROM table | F | protocol §7 (A3); nvram §6 |
| E144 | NVRAM watchdog-feed invariant — *the owner of the row loop owns the feed*: the core (`nvmcore.c`) is the exclusive feeder, feeding after each successfully completed row of its one-row-per-call loops, never inside a row operation, never after a failed row; adapters perform no feeding for any call shape. A direct multi-row `ports/nvm.h` call outside the core is unfed and is the caller's responsibility. Direct-consumer audit (2027-01-01): the only multi-row consumers are core-owned (`nvmcore.c` loops via the default ops binding) — adapter-owned code only implements the port (`nvm_file.c`, `nvm_eeprom.c`) or binds it for the core (sim `main.c` ops table; PSoC `psoc_main.c` binds `nvm_ops = NULL`); no direct multi-row call exists outside the core; tests exercise the port directly (`test_nvm_*`, `test_app`, `test_safety`) | F | [ADR-0031 addendum](../adr/0031-nvm-erase-wdt-feed-hook.md) (2027-01-01, "the core is the exclusive feeder"); confirmed by `test_nvm_eeprom` (adapter never feeds) + `test_nvm_feed_compose` (exactly one feed per row, none after a failed row); owner: firmware core |

## Safety layers

| ID | Element / relationship | Grade | Source |
|---|---|---|---|
| E90 | Six time-ordered layers: L1 bridge link-loss → zero `cmd_vel` (500 ms) → L2 PID cmd timeout → ramp to zero (2 s) → L3 RAW watchdog → zero + IDLE (200 ms) → L4 loop-health monitor → `fw_fault` → force IDLE (~100 ms) → L5 PSoC WDT → warm reset → HW initial pin states, relay open (200 ms) → L6 relay de-energized = motor power cut (physical backstop) | F | safety §1 |
| E91 | L1: host-side 500 ms telemetry-silence detector; bridge zeroes `cmd_vel` and marks status stale; needs the guaranteed ≥ 1 Hz STATUS heartbeat (B6) | F | safety §1 (incl. B6 cross-ref); protocol §3.2 |
| E92 | L2: PID mode with no fresh `CMD_VEL` for 2 s (`tmo.cmd_s`) → command ramps to zero through the accel limiter; `cmd_timeout_active` (STATUS bit1) set | F | safety §1; protocol §3.2, §5.1 |
| E93 | L3: RAW mode without `RAW_MOTOR`/`PING` for 200 ms → zero motors → IDLE; liveness feeding is client-blind (v0.9) | F | safety §1; protocol §3.2 |
| E94 | L4: 5 consecutive missed 50 Hz control ticks (= 100 ms) → `fw_fault(loop_overrun)` → force IDLE (zero PWM, relay off) + latch; monitor suspended during in-flight NVRAM commit / `NVM_ERASE`, and resume absorbs the blocker gap as near-miss only (§4 C20); near-miss (> 50 ms loop gap) is counter-only | F | safety §4 |
| E95 | L5: PSoC WDT configured for **reset** (not interrupt), 200 ms timeout, fed once per superloop by the adapter gated on control-task liveness (last 50 Hz pass within 50 ms); NVRAM commit and `NVM_ERASE` loops are fed by the core between rows — after each successfully completed row ([E144], ADR-0031 addendum); gap ≤ 20 ms ≪ 200 ms; not locked after enable | F | safety §2 (incl. ADR-0031 addendum amendment) |
| E96 | L6: relay de-energized = motor power cut — physical backstop independent of MCU firmware progress (also the mitigation for ESTOP deferral during an in-flight commit, C6) | F | safety §1, §4 (C6), §8 |
| E97 | Boot reset-cause detection: WDT-caused boot latches `fw_fault(wdt_reset)` (code 2), reports on the wire, stays IDLE; no `watchdog_fault` STATUS bit exists (bit1 is `cmd_timeout_active`) | F | safety §2, §5 |
| E98 | Fault taxonomy: `fw_fault` codes 1–5 (`loop_overrun`, `wdt_reset`, `hard_fault`, `encoder_implausible`, `config_out_of_range` unused in v0 — load violations invalidate the slot instead); latched until `RESET` magic, no live clear; any latched fault forces IDLE and blocks PID/RAW with `NACK(FW_FAULT)`; `estop_latched` (bit0) and `nvm_error` (bit3) are distinct STATUS faults | F | safety §5; nvram §5 |
| E99 | S1–S18 sim fault-injection test matrix maps each layer/fault to an observable sim test | F | safety §9 |
| E100 | The WDT layer is proven in sim by fault injection S5 (sim watchdog thread expiry → re-init to boot table + `fw_fault(wdt_reset)`, relay never closed); no `WDT_TEST` message or mode exists | F | safety §2 (sim twin), §9 S5 |
| E101 | Physical e-stop button / hardware interlock | U | **F4 hardware requirement R1 (C12)**; safety §8.1 defines ≤ 100 ms isolation, repetition, supply extremes, and VERIFIED/DOCUMENTED GAP/UNSAFE classifications; unresolved or failed R1 reopens C6 and prohibits crewed use |
| E102 | Motor-driver-level overcurrent cutoff | U | **F4 hardware requirement R2 (C12)**; safety §8.1 requires measured cutoff/thermal behavior and a 125% trip-time ≤ 100 ms; unresolved R2 requires an approved operational disposition before crewed use |
| E103 | `tmo.raw_watchdog_ms` ROM bound tightened to [50, 500] ms (C5 amendment; default 200 ms) — the layer-3 safety envelope is bounded, not a free knob | F | safety §7 (C5); protocol §7 |
| E104 | Hard-fault/NMI handling: handler writes a magic marker to a `.noinit` RAM word, spins without feeding → WDT resets → boot reports `fw_fault(hard_fault)` (code 3) | F | safety §2, §5 |
| E105 | Fault log persistence across resets | U | safety §5 latches in RAM only (cleared by RESET); NVRAM fault log not spec'd |
| E132 | C12 amendment (ADR-0017): physical ESTOP interlock and motor-driver overcurrent cutoff are **F4 hardware requirements** (R1–R2); relay backstop verification criteria (R3: opens ≤ 100 ms on POR / WDT reset / LVD / RESET / aborted init, five repetitions) and relay-init verification (R4: ten init-abort repetitions) are required; report classifications are VERIFIED, DOCUMENTED GAP, or UNSAFE / CREWED USE PROHIBITED; R1–R3 failure reopens C6 and R4 failure prohibits crewed use | F | safety §4 (C12 condition), §8.1; plan §7 F4 (C12); ADR-0017 |

## Host tools and bridge

| ID | Element / relationship | Grade | Source |
|---|---|---|---|
| E106 | `arlo` console CLI (dist `arlobot`, console `arlo`, D5): v1 verbs `hello`, `status` (stream), `mode`, `cmd`, `estop`, `estop-clear`, `ping` with `--tcp`/`--port` connect, plus `arlo cal capture`; no teleop/cfg/link/sim verbs are spec'd | F | plan D5, §7 H1; cal §8 |
| E107 | Python floor: the `arlobot` dist sets `requires-python = ">=3.10"` (ROS 2 Humble runtime, A7); codegen separately requires Python ≥ 3.11 (dev-time only) | F | plan §5 (A7), §4; ADR-0014 |
| E108 | Bridge: holds the serial `flock`, relays raw COBS frames over a local TCP socket (session-blind), 500 ms link-loss → zero `cmd_vel` + status stale (B1); ROS 2 Humble node publishes `odom`/`status`/`cmd_vel` and maps `/emergency_stop` (`std_msgs/Bool`) rising edge → `ESTOP` (B2) | F | plan §7 B1–B2; protocol §2, §3.2; safety §8 |
| E109 | Bridge forces `telem.status_hz ≥ 1` for the session's duration via live `CFG_SET` (never `CFG_SAVE`), restoring on teardown (B6); both ends of the sim TCP link set `TCP_NODELAY` (B7) | F | protocol §3.2 (B6), §1.3 (B7) |
| E110 | `flock`-based serial port ownership: the bridge holds the lock; a direct-connect CLI fails with "port busy — use --via-bridge" | F | protocol §2; plan §7 H0 |
| E111 | Sim board (`firmware/adapters/sim/main.c`) is a superloop **twin** of the firmware: same `arlobot_core` code with sim port adapters (TCP link, file-backed NVRAM, plant model, WDT thread, fault-injection hooks) | F | plan §2, §3.1 |
| E112 | Link diagnostics come from the protocol itself: `PING`/`PONG` (0x03/0x04) echo `t_ms` for RTT; STATUS carries `packet_number` (freshness) and `resync_count` (decoder resync events since boot); no standalone `arlo link` diagnostic tool is spec'd | F | protocol §4 (0x0), §5.1, §1.3 |
| E113 | Bridge ROS contract is frozen (amendment C14): topic names, message types, and QoS per direction — `cmd_vel` `geometry_msgs/Twist` (sub, reliable keep-last(10)), `odom` `nav_msgs/Odometry` (pub, reliable keep-last(1)), `status` `arlobot_msgs/Status` (pub, reliable keep-last(1), ≥ 1 Hz), `/emergency_stop` `std_msgs/Bool` (sub, reliable keep-last(1)). Earlier wording ("names/types are spec'd") overstated: only names were spec'd before C14 | F | plan §7.1 (C14); safety §8; ADR-0020 |
| E133 | `flock` acquisition failure at bridge startup is terminal: immediate exit, non-zero code, "port busy — use --via-bridge" diagnostic; no silent retry loop | F | protocol §2 (v0.6); ADR-0020 |
| E134 | Reconnect policy: transport loss observed as link loss (zero `cmd_vel` + stale), then backoff 0.5 s → 1 s → 2 s cap 5 s; on return re-`flock` + re-`HELLO` (§2.2 forces IDLE) + B6 re-apply; no session resumption, no `cmd_vel` replay | F | protocol §3.2 (v0.6); ADR-0020 |
| E135 | B6 teardown edge cases: abnormal teardown persists the raised live `telem.status_hz` until board reset (accepted; next session re-reads and re-applies); restore-on-teardown only writes back if the live value still equals the bridge's value — a third-party change is left untouched and logged | F | protocol §3.2 (v0.6); ADR-0020 |
| E136 | ROS-side stale representation: on link loss the bridge stops `odom`, keeps publishing `status` at ≥ 1 Hz with `stale=true`, zeroes `cmd_vel` once and ignores input until the link returns; STATUS fault bits map verbatim onto `Status.flags`; bridge loop deadline miss is fail-safe (zero + stale, same as link loss) | F | plan §7.1 (C14); ADR-0020 |
| E137 | Bridge loop deadline pinned: **200 ms, non-configurable** (same design value as the frozen RAW watchdog, inside the [50, 500] ms safe-stop envelope); checked at the start of each loop iteration against the previous iteration's wall time (stall-safe — the check rides the recovery path); violation → zero `cmd_vel` once + stale, forwarding resumes only via the link-loss recovery path; test T9 | F | plan §7.1 (C15); safety §2; ADR-0021 |
| E138 | Telemetry-flood conformance (T10): with all `telem.*` keys at ROM caps, the control/ACK path is unaffected (ACKs within budget, `ESTOP` immediate), telemetry relay is best-effort (drops permitted, serial RX never back-pressured), and every loop iteration stays under the 200 ms deadline — no self-zero, no stale flag | F | plan §7.1 (C16); ADR-0022 |

## Build, codegen, CI

| ID | Element / relationship | Grade | Source |
|---|---|---|---|
| E114 | CMake graph: `arlobot_core` STATIC (core/*.c + gen/*.c, `ports/` include-only), `arlobot_sim` EXE (core + adapters/sim, links pthread), one test EXE per `test_*.c` registered with CTest | F | plan §3.1 |
| E115 | Core compiles `-std=c11 -Wall -Wextra -Werror`; no libc beyond `<stdint.h>`/`<string.h>`; no libm in core (odometry trig via core-internal `arlo_sincos`, A6) | F | plan §2 (core note), §3.1 (A6); ADR-0013 |
| E116 | Codegen: `protocol/spec.yaml` → `firmware/gen/arlobot_codec.{h,c}` + `host/src/arlobot/gen/codec.py` + `protocol/DESIGN.md` + `protocol/vectors/*.json` (single source of truth) | F | plan §4 |
| E117 | Codegen deps: Python ≥ 3.11 + PyYAML only (D3, ADR-0003); generated outputs are committed (D10, ADR-0010) | F | plan D3, D10, §4 |
| E118 | `tools/check_codegen.py` regenerates all four outputs + `git diff --exit-code` gate (deterministic double-run byte-identical) | F | plan D10, §2, §3.3 step 1 |
| E119 | PSoC Creator project references the canonical source roots in place: `.cyprj` per-file relative refs into `firmware/core`, `firmware/gen`, the psoc5 `adapters/` dir, plus relative include dirs; the source-root gate (`host/tests/test_psoc_source_roots.py`) enforces path policy and Creator↔CMake source-set parity | F | plan §3.2 (amended by C20); ADR-0043 (supersedes ADR-0002) |
| E120 | `tools/ci.sh` is THE authoritative gate (local + Docker identical), fail-fast; `make ci` is the only entry point (D6) | F | plan D6, §3.3; ADR-0006 |
| E121 | CI step order: 1 spec audit + codegen regen-diff → 2 cmake configure + build → 3 ctest + `pytest host/` (incl. the source-root gate) + vector-corpus self-check + port-header gate → 4 sim smoke (scripted `arlo` session over loopback TCP) → 5 cal-capture headless acceptance → 6 ruff + black --check + clang-format; later beads appended steps 7–12 (bridge image, valgrind, ASan+UBSan, bead lint, TSan) | F | plan §3.3 (as amended) |
| E122 | Unity + CMock vendored at pinned versions under `firmware/vendor/` (D7) | F | plan D7, §2; ADR-0007 |
| E123 | Trunk `main` + milestone tags `m1-sim-e2e`, `m2-cal-config`, `m3-bridge`, `m4-psoc`, `m5-parity`; Conventional Commits with scopes `firmware: protocol: host: tools: plan:` (D12) | F | plan D12, §6; ADR-0012 |
| E124 | `docker/compose.dev.yaml` runs sim + bridge as the local dev loop (compose smoke: ROS cmd_vel → sim odom moves) | F | plan §2, §7 B3 |
| E125 | `make test \| codegen \| sim \| ci` targets in the root Makefile (the retired `sync-check` target was removed with the sync tooling, ADR-0043) | F | plan §2 (as amended by C20) |
| E126 | On-target work is deferred: F3 (Creator build) is explicitly human-gated (no Windows/Creator in the acceptance environment, B9/D11); F4 (on-target verification: nvram T14/T16, safety S15, WDT prescaler math) is hardware-gated | F | plan D11, §7 F3–F4; ADR-0011 |
| E139 | C17 amendment (ADR-0023): milestone tags are **code-complete markers only** — F3/F4 beads stay open until their session reports are attached, and no status surface may report PSoC parity or on-target completion from CI evidence alone; the F4 report content for the pre-existing items is frozen as safety §8.2 V1–V5 (T14 byte-identical images + hashes, T16 per-reset-source results, S15 on-target with measured relay-open time, **measured** WDT timeout within ±10% of nominal and ≥ 10× worst-case row write, real motor/encoder behavior); F4 closes only when R1–R4 and V1–V5 each carry a report entry | F | plan §6, §7 F3–F4 (C17); safety §8.2 (C17); ADR-0023 |

| E140 | C18 amendment (ADR-0024): the LVD configuration is **frozen** in safety §2 — PSoC 5LP **DLVI on VDDD**, interrupt output enabled and reset output **not** enabled, `LVI_D_SEL = 0101b`, trip window **2.87 / 2.95 / 3.04 V** (datasheet Table 11-73), response ≤ 1 µs (Table 11-74), selected above the 2.0 V brown-out floor and above the PRES reset band with an IDLE-force voltage window — and its on-target verification is safety §8.2 item **V6**: measured trip voltage for ≥ 3 descending ramps against the frozen window, interrupt-not-reset evidence (ISR counter + unchanged reset-cause register + no reboot), a common timestamped trace per event (threshold crossing → ISR entry → IDLE assignment → relay GPIO command), trip-to-IDLE and trip-to-relay times, and motor-rail isolation cross-referenced to R3; V6 joins the blocking group ("V1–V3 or V6 failure blocks F4 close") and a V6 trip that **resets** the device is UNSAFE / CREWED USE PROHIBITED because it invalidates the nvram §4 req. 7 mid-write guard; V2's LVD row runs under the same frozen configuration and must record interrupt presentation per repetition | F | safety §2, §8.2 (C18); plan §6, §7 F2/F4 (C18); nvram §4 req. 7; datasheet Tables 11-71/73/74; ADR-0024 |
| E143 | C19 amendment: milestone tags are **waived** by owner decision (2026-12-23) — the project works directly out of `main` and no milestone tag is cut; the C17 milestone status rule survives unchanged as a bead-close and status-surface rule (F3/F4 close only on their session reports; no status surface may present PSoC parity or on-target behavior as complete on CI evidence alone); recurring gates that keyed off tag cuts (the §9 design-doc review) now fire at natural gates (F3/F4 session reports, ADR-0025 adjudication, M5 promotion decisions) | F | plan §6 (C19), ADR-0012 addendum, ADR-0023 addendum |

## Versioning and identity

| ID | Element / relationship | Grade | Source |
|---|---|---|---|
| E127 | Version negotiation in `HELLO`/`HELLO_ACK`: **major** mismatch is refused both ways — host refuses to start; MCU replies `NACK(VERSION_MISMATCH)` (err 9) and the session stays unestablished; **minor** mismatch never rejects (unknown-ID NACK bounds additive compatibility) | F | protocol §2, §2.1, §5.3 (err 9) |
| E128 | `fmt_version` in the NVRAM slot header guards payload-layout changes (mismatch → slot INVALID, no auto-migration in v0) | F | nvram §3, §7 |
| E129 | `board_id` (u32) = CRC32 of the PSoC 96-bit unique ID; sim reports the fixed constant `0x51C7_0001` (C1) | F | protocol §2 |
| E130 | Firmware version is reported in `HELLO_ACK`: `fw_maj`, `fw_min`, `fw_patch` fields (plus `git_hash[8]` and `build_date` = YYYYMMDD, 0 for sim) | F | protocol §4 (0x0 System) |

## Assumptions and unknowns (roll-up)

Rows graded **A** or **U** above are the authoritative list; the viewpoint
diagrams mark those elements with dashed borders and the `<<A>>` / `<<U>>`
stereotypes. Summary:

- **Assumptions (A):** E4 (operator persona),
  E131 (single-threaded superloop execution model — hardware-confirmed
  2026-12-29, [f4-link-rx-timing](../reports/f4-link-rx-timing.md)),
  E141 (off-board-host deployment assumed for M1–M4/F4 rig) — plausible,
  derived from spec intent, but not literally stated.
- **Unknowns (U):** E71 (deadband temperature drift), E101 (physical e-stop
  interlock), E102 (motor-driver overcurrent cutoff), E105 (fault log
  persistence) — deferred by the specs (mostly to bead F4 / hardware bring-up)
  or not addressed. E101/E102 are **F4 hardware requirements** (R1/R2) per the
  C12 amendment [E132], not optional enhancements. E142 (onboard-SBC
  deployment decision) is open with named criteria per ADR-0025.
- **Tombstones:** E14 (`link_epoch` — fabricated) and E39 (`WDT_TEST` —
  fabricated) carry no grade; each row records the correct spec fact instead.

No element in this set is drawn as frozen (solid) without an F row here.
