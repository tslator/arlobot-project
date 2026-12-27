> **Provenance** — Kind: `derived-guide` · Follows the frozen specs in
> [`../specs/`](../specs/) and never overrides them. Set index:
> [arlo-index.md](arlo-index.md). Evidence IDs `[E##]` →
> [arlo-evidence.md](arlo-evidence.md).

# ArloBot Core — Safety

**Viewpoint:** Cross-cutting (safety). **Question:** which six layers keep the
motors safe, and what does each one do when it fails to catch the fault?

![Six time-ordered safety layers — bridge link-loss (500 ms), PID command
timeout (2 s), RAW watchdog (200 ms), loop-health monitor (~100 ms), PSoC
hardware WDT (200 ms, reset mode), and the firmware-independent relay backstop
— with the escalation chain between them, the ESTOP/ESTOP_CLEAR condition, the
ROM-bounds guard on the command path, and the S1–S18 sim test matrix](arlo-safety-layers.svg)
Source: [`src/arlo-safety-layers.puml`](src/arlo-safety-layers.puml)

## The six layers (time-ordered)

Each layer catches what the one above it can miss; the last column is the
escalation edge in the diagram — what happens when a layer does **not** fire.

| # | Layer | Trigger | Action on fire | If it misses → next layer | Evidence |
|---|---|---|---|---|---|
| L1 | Bridge link-loss detector (host side) | 500 ms of telemetry silence | bridge zeroes `cmd_vel`, marks status stale | bridge itself dead / host crash on the ROS side → L2 (board-side) | [E90], [E91], [E24], [E25] |
| L2 | PID command timeout | no fresh `CMD_VEL` for 2 s (`tmo.cmd_s`) | command ramps to zero through the accel limiter; STATUS bit1 `cmd_timeout_active` | stream stalled in RAW mode (PID timeout bypassed) → L3 | [E90], [E92], [E48] |
| L3 | RAW watchdog | no `RAW_MOTOR`/`PING` for 200 ms in RAW (liveness client-blind, protocol v0.9) | zero motors → IDLE; late `RAW_MOTOR` rejected until RAW re-entry | control task starved → L4 | [E90], [E93], [E46] |
| L4 | Loop-health monitor | 5 consecutive missed 50 Hz ticks (= 100 ms) | `fw_fault(loop_overrun)` → force IDLE (zero PWM, relay off) + latch | firmware wedged (stops feeding the WDT) → L5 | [E90], [E94], [E50] |
| L5 | PSoC hardware WDT | 200 ms without a feed (reset mode, not interrupt) | warm reset → HW initial pin states → relay opens; boot latches `fw_fault(wdt_reset)` | reset pin states open the relay anyway — L6 is physical | [E90], [E95], [E97] |
| L6 | Relay backstop | relay de-energized | motor power cut — physical backstop independent of MCU firmware progress | — (final cut) | [E90], [E96] |

L4 fires before L5 deliberately: a recoverable overrun is reported on the wire
instead of silently resetting (safety §1). The L4 monitor is **suspended**
during an in-flight NVRAM commit or `NVM_ERASE` (bounded, sanctioned blockers
that feed the WDT between rows); near-miss loop gaps > 50 ms only increment a
counter, and on resume the blocker gap is **absorbed** — near-miss only, never a
missed tick (safety §4 C20, [E94]). The WDT is fed once per superloop by the adapter,
**gated on control-task liveness** (last 50 Hz pass within 50 ms), so a
spinning-but-starved loop is not fed; it is not locked after enable [E95].
Hard fault / NMI: the handler writes a `.noinit` marker and spins without
feeding → WDT reset → boot reports `fw_fault(hard_fault)` [E104].

## ESTOP — the always-available cut

`ESTOP` (0x12) is accepted in **all** modes including IDLE; its semantics are
uniform in every state (IDLE, PID, RAW, mid-ramp, RAW pre-arm): relay cut +
PWM center + latch (`estop_latched`, STATUS bit0) [E33], [E43]. `ESTOP_CLEAR`
(0x13, magic `0x53544F50` "STOP") is the **only** release — no auto-restart;
a `false` on the bridge's `/emergency_stop` topic never clears it [E44], [E108].
Mode entry while latched is `NACK(ESTOP_ACTIVE)` [E45].

**Latency budget.** L1's 500 ms detector is only trustworthy because of the B6
amendment: the bridge forces `telem.status_hz ≥ 1` (live `CFG_SET`, never
`CFG_SAVE`) for the session's duration, so a ≥ 1 Hz STATUS heartbeat always
exists to watch [E30], [E109]. **Accepted worst case (C6):** an `ESTOP`
arriving during an in-flight NVRAM commit is handled at commit completion —
added latency ≈ 200 ms (10 rows × 20 ms max row writes) — recorded as an
accepted bounded risk, mitigated by the L6 relay backstop, which cuts the
motors independently of firmware progress [E96], [E73]. **C12 condition:**
the backstop claim is a physical-hardware claim the firmware cannot observe
(no relay feedback line), so the acceptance holds only while the F4 relay
verification passes — safety §8.1 R1–R4 make the physical ESTOP interlock,
overcurrent cutoff, and relay/motor-driver measurement criteria **F4 hardware
requirements**. R1 requires ≤ 100 ms independent isolation, R2 requires
measured cutoff/thermal behavior, R3 requires relay opening in ≤ 100 ms across
five reset/abort repetitions, and R4 requires ten init-abort repetitions.
R1–R3 failure reopens C6; R4 failure prohibits crewed use until corrected
[E132], [E101], [E102]. **C17/C18 report requirements:** the F4 report content
for the pre-existing on-target items is frozen in safety §8.2 V1–V6 — T14
golden-blob parity, T16 reset-during-write guard, S15 on-target, a *measured*
WDT timeout (±10% of nominal, ≥ 10× worst-case row write), real motor and
encoder behavior, and (C18) LVD configuration and behavior against the frozen
§2 DLVI configuration — measured trip window, interrupt-not-reset evidence,
and a timestamped trip→ISR→IDLE→relay-command chain; F4 closes only when
R1–R4 and V1–V6 each carry a report entry, and a V6 trip that resets the
device is UNSAFE / CREWED USE PROHIBITED [E139], [E140].

## ROM bounds — a guard on the command path, not a time layer

The frozen ROM bounds table is enforced at three points: `CFG_SET` apply,
`CFG_SAVE` pre-commit, and NVRAM load [E54]. Out-of-range `CFG_SET` →
`NACK(BAD_PAYLOAD)` with the live config untouched; a load-time violation
invalidates the whole slot → defaults + `nvm_error` [E55], [E79]. The
`tmo.raw_watchdog_ms` bound is **[50, 500] ms** (C5 amendment): L3's timeout is
a safety envelope, not a free knob [E103].

## FAULT entry and reporting

`fw_fault` is STATUS flags **bit9** (error code 11 `FW_FAULT`), an internal
firmware-health fault distinct from `estop_latched` (bit0) and `nvm_error`
(bit3) [E29], [E38], [E98]. Codes: 1 `loop_overrun`, 2 `wdt_reset`,
3 `hard_fault`, 4 `encoder_implausible`; code 5 `config_out_of_range` is
unused in v0 — load violations invalidate the slot instead [E98]. Any latched
fault forces IDLE (zero PWM, relay off) and blocks PID/RAW entry with
`NACK(FW_FAULT)`; faults latch until `RESET` (magic) — no live clear [E50],
[E98]. On the wire: `FAULT` (0x50) is pushed whenever the active/latched mask
changes, `FAULT_GET` (0x51) polls it, and neither is ever ACKed [E27], [E28].
The WDT reset class is **not** a separate STATUS fault: a WDT-caused boot
surfaces as `fw_fault(wdt_reset)` and the board stays IDLE [E97].

## Evidence: the S1–S18 sim fault-injection matrix

Every layer is proven end-to-end on the Sim board (same `arlobot_core` code)
by fault injection [E99], [E111]:

| Layer / condition | Sim tests |
|---|---|
| L2 PID timeout | S1 (link drop mid-`CMD_VEL` → ramp at 2 s), S11 (NaN `CMD_VEL` still times out) |
| L3 RAW watchdog | S2 (200 ms → zero → IDLE; late `RAW_MOTOR` rejected) |
| L4 loop health | S3 (near-miss counter only), S4 (`fw_fault(loop_overrun)` + event `FAULT` frame), S17/S18 (monitor suspended during commit / `NVM_ERASE` — no false fault, no WDT reset) |
| L5 hardware WDT | S5 (sim watchdog expiry → re-init to boot table, `fw_fault(wdt_reset)`, relay never closed), S6 (hard-fault marker) — **there is no `WDT_TEST` message or mode**; S5 fault injection is the proof [E100] |
| ESTOP | S12 (latch in every mode incl. mid-ramp and RAW pre-arm; `ESTOP_CLEAR` releases) |
| ROM bounds | S8 (planted out-of-range slot → INVALID + `nvm_error`), S14 (bound-edge `CFG_SET` in/out) |
| Relay / settle | S13 (500 ms settle hold blocks off-center PWM), S15 (`RESET` while driving → instant relay open) |
| Encoder faults | S9 (single spike substituted), S10 (≥ 5 implausible → `fw_fault(encoder_implausible)`) |

## Unknowns and out-of-scope items

- **Physical e-stop button / hardware interlock: unknown (U)** — **F4 hardware
  requirement R1 (C12)**: F4 must confirm a firmware-independent motor-power
  interlock exists and isolates in ≤ 100 ms; **UNSAFE / CREWED USE
  PROHIBITED** applies if R1 cannot be verified [E101], [E132].
- **Motor-driver overcurrent cutoff: unknown (U)** — **F4 hardware requirement
  R2 (C12)**: F4 must confirm the driver's current-limit / thermal shutdown and
  record the cutoff and 125%-load trip-time ≤ 100 ms; unresolved R2 requires
  an approved operational disposition before crewed use [E102], [E132].
- **Fault-log persistence across resets: unknown (U)** — latches live in RAM
  and are cleared by `RESET`; an NVRAM fault log is not spec'd [E105].
- No PWM output readback verify in v0; the relay, center default, and the
  500 ms compile-time settle hold are the mitigations (safety §7, [E49]).
