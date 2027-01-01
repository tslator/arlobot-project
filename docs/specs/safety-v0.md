> **Provenance** — Kind: `frozen-spec` · Imported 2026-12-20 from the planning workspace
> (`/app/.opencode/plan/safety-v0.md`) into this repository as the source of truth.
> Change rule: this document is edited only through a stamped amendment recorded here
> and as an ADR in [`../adr/`](../adr/) — see [ADR-0016](../adr/0016-spec-change-process.md).
> Set index: [docs/README.md](../README.md).

# ArloBot Safety Design — safety-v0

**Status:** design agreed 2026-12-19 across three grilling rounds.
**Amendment C12 (2026-12-20):** independent-review follow-up ([ADR-0017](../adr/0017-f4-hardware-safety-requirements.md)):
physical ESTOP interlock and motor-driver overcurrent cutoff are promoted from
open unknowns to **F4 hardware requirements**; relay/motor-driver verification
criteria added as §8.1 (R1–R4); the C6 accepted risk is explicitly conditioned
on the F4 relay verification (§4, §8.1 R3). No protocol, format, or
firmware-behavior change. The §8.1 criteria are quantified in this amendment
with explicit test conditions, pass/fail classifications, and crewed-use
prohibition rules.
**Amendment C17 (2026-12-20):** independent-review follow-up ([ADR-0023](../adr/0023-milestone-status-and-f4-report-requirements.md)):
the F4 report content for the pre-existing on-target items (nvram T14/T16,
safety S15, WDT prescaler) is frozen as §8.2 (V1–V5) — previously "attach a
session report" was undefined for these items — the WDT prescaler check is
upgraded from "math verified" to a **measured** timeout within ±10% of the
configured nominal, and **real motor and encoder behavior** becomes a named
F4 item (V5). No protocol, format, or firmware-behavior change; §8.2 adds
verification-report requirements only.
**Amendment C18 (2026-12-20):** independent-review follow-up ([ADR-0024](../adr/0024-lvd-on-target-report-item.md)):
the LVD configuration is **frozen** in §2 (PSoC 5LP DLVI on VDDD,
`LVI_D_SEL = 0101b`, trip window 2.87/2.95/3.04 V per datasheet Table 11-73,
interrupt-not-reset) and its on-target verification becomes §8.2 item **V6** —
measured trip voltage against the frozen window, interrupt-not-reset evidence,
and a timestamped trip→ISR→IDLE→relay-command chain; V6 joins the F4-blocking
group, and a V6 trip that resets the device is UNSAFE / CREWED USE PROHIBITED
(nvram §4 req. 7 guard invalidated). V2's "reset source" wording is corrected
to "disturbance source" (LVD must present as an interrupt per §2) and V2's LVD
row must run under the frozen configuration. No protocol, format, or
firmware-behavior change; §8.2 adds verification-report requirements and §2
freezes the LVD configuration the F2 adapter must implement.
**Amendment C20 (2026-12-25):** consistency correction ([ADR-0030](../adr/0030-loop-health-suspend-resume.md)):
the §4 suspend rationale was untrue as written — it only held under gap/20 ms
missed-tick counting, while the implemented detector counts **one** missed tick
per late tick, so a single 200 ms commit gap is streak 1 and cannot latch
`fw_fault` alone. §4 now states the per-tick counting rule explicitly, replaces
the suspend rationale, and defines the full **suspend/resume contract** for the
loop-health monitor around NVRAM commits/erases: entering suspension breaks any
partial missed-tick streak, near-miss counters still increment, and on resume
the blocker gap counts as a **near-miss only** and re-primes the detector time
base — a sanctioned commit/erase window can never contribute a missed tick.
Watchdog expectations (§2) are unchanged. §9 S3/S4 wording is corrected to
match: S3 is a single block (near-miss, no fault), S4 is sustained starvation
(≥ 5 consecutive late ticks, as the smoke injects). No protocol, format, or
firmware-behavior change — the amendment codifies the implemented detector
semantics.
**Amendment C21 (2026-12-25):** RESET/NVM_ERASE contract decisions ([ADR-0033](../adr/0033-reset-nvm-erase-contracts.md), companion nvram-blob **A5**):
(1) the §3/S17 mid-commit `RESET` response conflict with nvram-blob §4 req. 7 /
T16 is resolved in favor of **deferral** — a `RESET` or `NVM_ERASE` arriving
while an NVRAM commit is in flight is queued and answered after the commit
returns (exactly one response per frame, arrival order), **not** `NACK(BUSY)`;
`BUSY` stays reserved for reentrant save commits (nvram §4 step 6). The
`NVM_ERASE` mid-commit response, previously unspecified, is the same deferral.
(2) The **post-ACK erase-failure contract** is frozen (§4): the erase loop
checks each row result, latches a `.noinit` marker on failure, and reboots
anyway; boot classification (§5) reports the torn region and a new `fw_fault`
code 6 `nvm_erase_failed` tells the host the erase did not complete.
(3) The **magic-mismatch / malformed-body rejection rule** is stated for the
safety-owned magic commands (`RESET`, `NVM_ERASE`, `ESTOP_CLEAR`):
`NACK(BAD_PAYLOAD)`, no effect, checked after the pre-HELLO and
non-controlling-client gates (§7). (4) "ACK, then reboot" now states the ACK
must be **fully transmitted** (adapter drains the UART TX FIFO) before the
reset acts (§3). Items (1)–(2) are behavioral decisions; (3) codifies uniform
implemented behavior; (4) is editorial for the sim, binding for PSoC.
**Amendment C22 (2026-12-26):** adjudicated-precedence clarification — the
`CMD_VEL` **non-finite payload check runs before the PID mode gate** (§7): a
decodable `CMD_VEL` with a NaN/inf payload is `NACK(BAD_PAYLOAD)` in **every**
mode (never `NACK(WRONG_MODE)`) and counts in `cmd_reject_count`, while an
**undecodable** `CMD_VEL` body outside PID keeps `NACK(WRONG_MODE)` (protocol
§5.2 mode rules) and does **not** count — only non-finite rejections count.
This codifies the implemented sim behavior (the adapter applies the finiteness
guard ahead of the mode gate, `firmware/adapters/sim/main.c`); moving the guard
into the core command path is tracked as follow-up work. Mirrored in the
protocol spec as amendment **v0.8** (§4, §5.2). No protocol, format, or
firmware-behavior change.
**Amendment C23 (2026-12-29):** PSoC 5LP hardware-realizability corrections ([ADR-0044](../adr/0044-psoc5lp-wdt-window-and-dlvi-interim.md), owner-accepted 2026-12-28, bead arlobot-v1o.3):
(1) The §2 WDT timeout **200 ms is not realizable** on the PSoC 5LP — the WDT
offers only four fixed windows (4–6, 32–48, 256–384, 2048–3072 ms,
`CYWDT_*_TICKS`). The frozen nominal is amended to **`CYWDT_128_TICKS`
(256–384 ms)**, the closest window above spec; the safety invariant it
protects is unchanged and re-argued with margin in §2 (row-write gap ≤ 20 ms
≤ 7.8 % of the 256 ms floor). §8.2 **V4** is re-targeted to the datasheet
window (the ±10 %-of-200 ms criterion is retired as unrealizable; the
≥ 10× row-write condition is kept and holds at the window floor). §1 layer-5
latency becomes 256–384 ms. The software RAW-mode 200 ms watchdog (layer 3)
is a different mechanism and is **not** affected; the sim twin keeps 200 ms
as a conservative floor. (2) The §2 DLVI "interrupt, not reset" requirement
is **unchanged**, but its F2 implementation is an interim **poll** of the
sticky `CY_VD_LVID` bit (the droop interrupt is hard-wired to vector 0, which
Creator assigns to `Left_QuadDec_isr`); the literal interrupt wiring returns
with bead arlobot-437s, and **§8.2 V6's ISR-entry evidence can only be
produced after that fix**. Item (1) is a semantic correction to the frozen
value; item (2) records implementation status, not a requirement change.
**Companions:** `arlobot-protocol-v0.md` (frozen), `nvram-blob-v0.md` (frozen,
incl. A1 datasheet corrections: erased state 0x00, row write 10/20 ms, 500 ms
save-ACK timeout, reset-during-write prohibition).
**Protocol impact:** amendment v0.2 — additive surface (STATUS bit9, new 0x5x-class
messages, error code 11) plus one semantic correction: `ESTOP` is accepted in all
modes including IDLE (protocol §5.2; §8 below). No framing or key changes.
**Reference:** `/workspace/docs/arlobot_freesoc/README.md` §4 (runtime), §7 (control) — read-only.

---

## 1. Layered safety model (time-ordered)

| # | Layer | Latency | Catches |
|---|---|---|---|
| 1 | Bridge link-loss → zero `cmd_vel` (frozen) | 500 ms | host crash on ROS side |
| 2 | PID cmd timeout → ramp to zero (frozen) | 2 s | host silence, frozen bridge |
| 3 | RAW watchdog → zero + IDLE (frozen) | 200 ms | RAW-mode host loss |
| 4 | Software loop-health monitor → `fw_fault` → force IDLE | ~100 ms | control-task starvation |
| 5 | PSoC WDT → warm reset → HW initial pin states (relay open) | 200 ms (C23: 256–384 ms) | full CPU hang, hard fault |
| 6 | Relay de-energized = motor power cut | ms | physical backstop for all of the above |

Layer 4 fires before layer 5 deliberately: a recoverable overrun is reported on the
wire instead of silently resetting.

> **B6 (2026-12-20) cross-reference:** layer 1 depends on the host's 500 ms
> telemetry-silence detector, which needs a live `STATUS` stream. Per
> `arlobot-protocol-v0.md` §3.2 (B6 amendment) the bridge forces
> `telem.status_hz ≥ 1` for the session's duration, so layer 1 always has a
> heartbeat to watch even when all other telemetry is off.

## 2. Hardware watchdog (PSoC5LP WDT)

- Configured for **reset** (not interrupt), timeout **200 ms**. Constraint from
  nvram-blob A1: the device must not reset during a row write (≤ 20 ms max per
  row, datasheet §5.4); the commit routine feeds between rows, so the gap the
  WDT sees is ≤ 20 ms ≪ 200 ms — the total commit duration (≤ ~250 ms worst
  case) is irrelevant to the WDT as long as inter-row feeding holds.
- **Low-voltage detect (LVD)** configured to **interrupt, not reset** (nvram-blob
  §4 req. 7): LVD must never reset mid-row-write. On LVD interrupt the core
  forces IDLE (relay off) immediately. **Frozen configuration (C18):** the
  PSoC 5LP configurable monitor is the **Digital Low-Voltage Interrupt (DLVI)**
  on VDDD — "LVD" is the datasheet's umbrella term — with the interrupt output
  enabled and the reset output **not** enabled, at `LVI_D_SEL = 0101b`, trip
  window **2.87 / 2.95 / 3.04 V (min / typ / max, datasheet Table 11-73)** and
  response time ≤ 1 µs (Table 11-74). Selection constraints the code must
  satisfy: above the 2.0 V brown-out-detect floor (§11.8.1, regulated mode),
  far enough below nominal VDDD (3.3 V) that normal operation never trips, and
  far enough above the PRES reset band (1.62–1.68 V) that the ISR has a voltage
  window to force IDLE before any reset. DLVI is disabled during
  sleep/hibernate (periodically "buzzed"); req. 7's mid-write window occurs
  only in active mode, so this does not weaken the guard. The datasheet
  specifies **no LVI hysteresis** (only PRES has separate rising/falling trips,
  Table 11-71). Verified on-target as §8.2 **V6** (C18).
- **Feeding owner: adapter** (PSoC `main` / sim twin). Fed once per superloop
  iteration, **gated on control-task liveness** (last 50 Hz control pass within
  50 ms). A spinning-but-starved loop is not fed.
- The NVRAM commit routine and the `NVM_ERASE` erase loop are the **only** other
  code permitted to feed, between row writes (A4: `NVM_ERASE` erases 64 rows,
  ≈ 0.6 s typ / 1.3 s worst case per nvram-blob §4; feeding between rows keeps
  every WDT gap ≤ 20 ms ≪ 200 ms, so total erase duration is irrelevant to the
  WDT, exactly as with commits).
- **Not locked** after enable (reconfigurable for debug/test).
- **Reset-cause detection at boot:** read the PSoC reset-status register; a
  WDT-caused boot latches `fw_fault(wdt_reset)`, reports it on the wire, and
  stays IDLE.
- **Hard-fault/NMI handler:** write a magic marker to a `.noinit` RAM word, then
  spin without feeding → WDT resets → boot reports `fw_fault(hard_fault)`.
- **Sim twin:** watchdog thread with the same timeout and gating rule; expiry =
  re-init sim to the boot-state table (§3) and record cause `wdt_reset`.
- **Verification items at implementation** (datasheet): exact prescaler/match math
  for 200 ms; enable/lock-bit semantics; reset-status register identity. The
  prescaler check is discharged on-target as a **measured** timeout per §8.2 V4
  (C17) — a desk calculation is not sufficient.

> **Amendment C23 (2026-12-29) — hardware-realizability record ([ADR-0044](../adr/0044-psoc5lp-wdt-window-and-dlvi-interim.md)).**
> The 200 ms nominal above is not realizable on the PSoC 5LP: the WDT counter
> runs from a fixed 32.768 kHz LFIL0 with only four selectable divide windows
> — 4–6, 32–48, 256–384, 2048–3072 ms (`CYWDT_*_TICKS`, CyLib.h). The amended
> configured window is **`CYWDT_128_TICKS` = 256–384 ms** (owner-accepted
> 2026-12-28; implemented in `firmware/adapters/psoc5/adapters/fault_wdt.c`).
> The safety argument above is preserved with margin: the gap the WDT sees
> during NVRAM commits/erases is ≤ 20 ms per row (nvram §4), i.e. ≤ 7.8 % of
> the 256 ms floor, and 256 ms ≥ 12.8× the worst-case row write — inter-row
> feeding is unchanged and easier to meet, not harder. The sim twin keeps its
> 200 ms timeout as a conservative floor (it fires no later than the hardware
> window in every case); the binding gating rule (control-task liveness) is
> identical on both targets. The DLVI configuration above is unchanged; until
> bead arlobot-437s moves `Left_QuadDec_isr` off interrupt vector 0, the F2
> adapter **polls** the sticky `CyVdStickyStatus(CY_VD_LVID)` bit instead of
> taking the interrupt — no event is missed (the bit persists until read), but
> §8.2 V6's ISR-entry evidence requires the 437s fix before it can be
> produced.

> **Amendment (2027-01-01) — NVRAM inter-row feed ownership ([ADR-0031 addendum](../adr/0031-nvm-erase-wdt-feed-hook.md)).**
> The two sanctioned inter-row feed sites above (NVRAM commit, `NVM_ERASE`
> erase loop) are **core-driven loops**: `core/nvmcore.c` owns the row loop
> and feeds after each successfully completed row through the composition's
> feed binding (default composition: `nvm_wdt_feed` → `fault_wdt_feed`).
> The storage adapter performs no feeding of its own — "feeding owner:
> adapter" above means the adapter *exposes* the WDT reload, not that its
> row loops feed; the adapter's optional inter-row feed hook was removed
> (bead arlobot-kalu.1). The safety argument is unchanged: every WDT gap
> between rows stays ≤ 20 ms ≪ the configured window, and the feed
> invariant (one feed per completed row, none after a failed row) is now
> structural — exactly one code path feeds.

## 3. Boot / power-on state table

| Phase | Relay pin | PWM pins | Motors |
|---|---|---|---|
| POR / any reset (HW initial config) | strong low → relay **open** | analog hi-Z | unpowered |
| Firmware init | low | compare = 1500 µs programmed **before** PWM block start | unpowered |
| Init complete → IDLE | low (relay off) | 1500 µs center | unpowered |
| `SET_MODE(PID/RAW)` ACK | close relay | center, held ≥ **500 ms settle** before any off-center PWM | armed after settle |

- Init order: clocks → pins (verify relay low) → PWM compare=1500 → PWM start →
  encoders → 1 kHz tick timer → **WDT enable** → NVRAM load → link up.
- The relay closes **only** on mode entry, never during init, and only if not
  `estop_latched`, `nvm_error`, or latched `fw_fault`.
- **Settle hold:** 500 ms, compile-time constant (deliberately *not* a config key —
  a new key would break the frozen 76-byte config blob payload). Core-enforced:
  the core refuses off-center PWM output until 500 ms after relay energizes.
  HB-25 arming is adapter-owned hardware sequencing; HB-25 has no feedback line,
  so init failure is undetectable and the settle hold is the mitigation.
- **NVRAM load failure at boot:** per frozen nvram-blob §5 — defaults + blob fault
  → `nvm_error` → PID/RAW `NACK(NVM_ERROR)`. Boot always terminates IDLE-safe.
- **RESET (0x08) while driving:** immediate reboot (frozen "ACK, then reboot"
  confirmed as *immediate*). Relay opens via reset pin states — instant power cut,
  no ramp-down. RESET must remain trustworthy as an escape hatch when the loop is
  wedged. **TX drain (C21):** "ACK, then reboot" means the ACK is **fully
  transmitted** before the reset acts — the adapter drains/flushes the UART TX
  FIFO, then resets; a reboot that discards untransmitted ACK bytes violates the
  spec (invisible in the sim, where writes complete synchronously; binding on
  PSoC). **Exception (C21, replaces the former `NACK(BUSY)` rule):** while an
  NVRAM commit is in flight, `RESET` is **deferred** — the frame is queued and
  handled after the commit returns: ACK (drained), then reboot. The
  reset-during-write prohibition (nvram-blob §4 req. 7) outranks immediacy;
  commits are bounded ≤ ~250 ms so the deferral is short. Exactly one response
  per received frame, in arrival order, after the commit's own response;
  `NACK(BUSY)` is **not** the mid-commit `RESET` response (it stays reserved for
  reentrant save commits, nvram-blob §4 step 6). `NVM_ERASE` arriving mid-commit
  follows the same deferral (§4, nvram-blob §4 req. 7 A5).

## 4. Control-loop health

- 1 kHz timer ISR increments a tick counter; the 50 Hz control task records
  completion each pass.
- **Missed tick (per-tick counting, C20):** control-task tick delta > 20 counts
  as **exactly one missed tick**, no matter how late the tick is — the detector
  never divides the gap by the 20 ms tick period. **5 consecutive missed ticks
  (= 100 ms of consecutive late ticks)** → `fw_fault(loop_overrun)` → force IDLE
  (zero PWM, relay off) + latch; a delta ≤ 20 breaks the streak. A single block
  of any duration is streak 1 and cannot latch the fault alone.
- **Near-miss:** main-loop gap > 50 ms without a missed-tick fault → counter only,
  reported in FAULT message, no fault.
- Jitter budget: control task starts within 2 ms of its tick. Telemetry TX is
  bounded by the frozen drop-oldest policy. The NVRAM commit and the `NVM_ERASE`
  erase loop are the only sanctioned blockers: commit worst case ≈ 200 ms
  (cal: 10 rows × 20 ms max) + verify, ACK budget 500 ms per nvram-blob A1;
  `NVM_ERASE` worst case ≈ 1.3 s (64 rows × 20 ms max, nvram-blob §4), but it
  runs only from IDLE (see IDLE gating below), so no driving robot is starved.
- **Overrun monitor vs NVRAM commit / `NVM_ERASE` — suspend/resume contract
  (amended by C20, [ADR-0030](../adr/0030-loop-health-suspend-resume.md)):** the
  `loop_overrun` detector is **suspended** while a commit or an `NVM_ERASE` erase
  loop is in flight (bounded, sanctioned, feeds the WDT between rows per §2);
  near-miss counters still increment for visibility. Entering suspension
  **breaks any partial missed-tick streak**, and on **resume** the blocker gap is
  **absorbed**: it counts as a near-miss only (gap > 50 ms) and re-primes the
  detector time base — so a sanctioned commit/erase window can **never
  contribute a missed tick**: not before the block (streak broken), not across
  it (gap absorbed), not after it (streak restarts from zero).
  **Corrected rationale (C20):** the original text claimed an unsuspended
  worst-case `CAL_WRITE_TABLE` (≈ 200 ms) or `NVM_ERASE` (≈ 1.3 s) "would
  falsely trip `fw_fault`" — that holds only under gap/20 ms counting. Under the
  implemented per-tick counting a single 200 ms gap is streak 1 and cannot latch
  alone; the rule is nonetheless required because an unsuspended blocker would
  contribute one missed tick to the streak — enough to complete a streak already
  at 4 from preceding late ticks — and a pre-blocker partial streak could
  combine with post-resume ticks to fault retroactively across a sanctioned
  window. **Watchdog expectations are unchanged by this contract:** §2's feeding
  rules (adapter feed gated on control liveness; commit/erase feed between rows,
  every WDT gap ≤ 20 ms ≪ 200 ms) are independent of the loop-health monitor;
  suspending the monitor never changes what the WDT sees.
  Motors hold their last PWM for the commit window — acceptable: the
  issuing host is blocked on the save ACK anyway.
- **`NVM_ERASE` IDLE gating (A4 decision):** the core **forces IDLE** (zero PWM,
  relay off) after the `NVM_ERASE` ACK and before the erase loop starts; the
  motors are unpowered for the whole 0.6–1.3 s erase. Rationale: hold-then-cut is
  **not** accepted as risk — letting PID/RAW hold last PWM through a ≥ 0.6 s block
  and then hard-relay-cut at the reboot is exactly the hazard this gating removes.
  Protocol ACK-then-act order is preserved (ACK, force IDLE, erase, reboot —
  nvram-blob §4). An in-flight
  commit is never preempted (nvram-blob §4 req. 7). A `NVM_ERASE` arriving
  mid-commit is **deferred** exactly like `RESET` (§3, C21).
- **Post-ACK erase-failure contract (C21, [ADR-0033](../adr/0033-reset-nvm-erase-contracts.md)):**
  the frozen order is ACK → force IDLE → erase → reboot, so a row failure
  discovered during the erase occurs **after** the only permitted response —
  a `NACK(NVM_ERROR)` after the ACK is impossible and must not be attempted.
  The erase loop checks each row result (port status; where the backend
  reports none, read-back that the row reads all-`0x00`) and stops at the
  first failed row; on failure it writes an **erase-fault marker** to a
  `.noinit` RAM word (same channel as the hard-fault marker, §2) and
  **proceeds to reboot anyway** — IDLE is already forced, and boot
  re-validation is the safe recovery. At boot the marker latches
  `fw_fault(nvm_erase_failed)` (code 6, §5) and normal nvram-blob §5
  classification reports the torn region (erased header → ERASED with payload
  residue ignored; untouched slot → old VALID data restored; torn slot →
  INVALID → blob fault). The host learns after re-HELLO via `STATUS` bit9
  (and bit3 where classification produced a blob fault) and the event-driven
  `FAULT` frame, and recovers by `RESET` (clears the latch) then re-issuing
  `NVM_ERASE` or accepting the boot-classified state. Frames arriving during
  the erase window go unanswered — the reboot follows and the host re-HELLOes
  (nvram-blob §4 tolerates ~2 s offline).
- **Commit-blocking semantics (B10, 2026-12-20):** the nvram-blob §1 datasheet
  quote ("CPU code execution can continue from flash during EEPROM writes") is
  about the flash bus, not the control loop: the EEPROM write API is blocking,
  so no new 50 Hz control tick starts during a commit and motors hold last PWM
  for the commit window (as above) — both docs tell one story. Because PID and
  odom integrate with a **fixed per-tick dt** (repo-plan E4), the stall
  degrades to skipped ticks, not one giant integration step.
- **ESTOP during an in-flight commit (C6, 2026-12-20, accepted risk):** an
  `ESTOP` arriving while an NVRAM commit is in flight is handled after the
  commit returns — the blocking write API does not yield and an in-flight
  commit is never preempted (nvram-blob §4 req. 7). Worst-case added latency
  ≈ **200 ms**, the full-commit budget above (10 rows × 20 ms max). Recorded
  as an **accepted bounded risk**: the deferral never exceeds one commit, the
  exposure during the window is the same last-PWM hold already accepted for
  commits, and the physical relay backstop (§1 layer 6: relay de-energized =
  motor power cut) cuts the motors independently of MCU firmware progress.
  **C12 condition (2026-12-20):** this acceptance holds only while the F4
  relay verification (§8.1 R3) passes — the backstop claim is a physical
  hardware claim the firmware cannot itself observe (no relay feedback
  line, §3). If F4 shows the relay does not open on any reset class, C6 is
  re-opened as a new amendment ([ADR-0017](../adr/0017-f4-hardware-safety-requirements.md)).

## 5. Fault taxonomy and STATUS mapping

`fw_fault` = **STATUS.flags bit9** (additive definition of the reserved slot).
Semantics: an internal firmware-health fault, distinct from `estop_latched` (bit0)
and `nvm_error` (bit3). Any latched `fw_fault` code forces IDLE and blocks
PID/RAW entry with `NACK(FW_FAULT)` (new error code **11**).

| Code | Name | Trigger | Effect |
|---|---|---|---|
| 1 | `loop_overrun` | 5 consecutive missed 50 Hz ticks | force IDLE, latch |
| 2 | `wdt_reset` | boot after WDT reset | IDLE at boot, latch |
| 3 | `hard_fault` | `.noinit` marker present at boot | IDLE at boot, latch |
| 4 | `encoder_implausible` | §6 rule | force IDLE, latch |
| 5 | `config_out_of_range` | not used in v0 — load-time range violations invalidate the slot instead (§7), surfacing as `nvm_error` | — |
| 6 | `nvm_erase_failed` | `.noinit` erase-fault marker present at boot — an `NVM_ERASE` row failed after the ACK (§4 C21) | IDLE at boot, latch |

**Recovery:** latched until `RESET` (magic). No live clear command, no auto-clear.
Boot re-validates everything; a persistent fault produces a visible boot loop with
the relay open between attempts.

### 5.1 New protocol surface (additive minor bump, reserved 0x5x class)

| ID | Name | Dir | Body |
|---|---|---|---|
| 0x50 | `FAULT` | M | `u16 active_mask, u16 latched_mask, u16 event_count, u16 near_miss_count, u16 enc_spike_count, u16 cmd_reject_count, u32 t_ms` |
| 0x51 | `FAULT_GET` | H | — (MCU replies `FAULT`) |

- **Send policy: event-driven + on-query.** The MCU pushes one `FAULT` frame
  whenever the active or latched mask changes (set or clear); the host may poll
  `FAULT_GET` anytime. No periodic stream. Never ACKed (telemetry class).
- Counters (near-miss, encoder spikes, command rejections) accumulate since boot.
- `caps` gains no new bit: hosts probe by sending `FAULT_GET` (unknown-ID NACK on
  older firmware is the negative probe).

## 6. Encoder sanity

- i32 cumulative counters with **wrap-safe delta math** (same rule as `t_ms`).
  Overflow at physical max ≈ 3.4 days of continuous full-speed driving — a math
  rule, never a fault.
- Plausibility bound: `|cps| ≤ 8000` (matches the frozen cal-table cap).
- **Single implausible sample** → substitute previous rate for that tick,
  increment `enc_spike_count`. **≥ 5 consecutive** implausible →
  `fw_fault(encoder_implausible)` → force IDLE, latch.
- Encoder faults **never** set `nvm_error` (that bit is strictly blob faults per
  frozen nvram-blob §5).

## 7. Command-path guards

- **`CMD_VEL` NaN/inf:** `NACK(BAD_PAYLOAD)`; command untouched; `cmd_age_ms`
  **not** refreshed (a NaN-flooding host still times out at 2 s). Rejection
  counted in `cmd_reject_count`.
  - **Precedence vs the mode gate (C22):** the finiteness check runs **before**
    the PID mode gate, so the unqualified wording above is deliberate — a
    decodable NaN/inf `CMD_VEL` is `NACK(BAD_PAYLOAD)` in **every** mode
    (IDLE and RAW included), never `NACK(WRONG_MODE)`. An **undecodable** body
    outside PID keeps `NACK(WRONG_MODE)`: the mode gate is what rejects it
    (protocol §5.2 mode rules), and the finiteness check never sees a body it
    cannot decode.
  - **Counter semantics (C22):** only non-finite payload rejections increment
    `cmd_reject_count`. Malformed (undecodable) bodies never count — neither
    the out-of-PID `NACK(WRONG_MODE)` nor the in-PID `NACK(BAD_PAYLOAD)` for a
    body that fails to decode.
- **Magic-mismatch / malformed body (C21):** the magic-bearing commands —
  `RESET`, `NVM_ERASE`, `ESTOP_CLEAR` here; `CFG_SAVE`, `CFG_LOAD`, `CFG_CLEAR`,
  `CAL_CLEAR` per nvram-blob §10 — reject a magic mismatch or malformed body
  (wrong body length) with `NACK(BAD_PAYLOAD)` and **no effect**: no state
  change, no RAM change, no NVRAM touch, no reboot. Fixed precedence: the
  pre-HELLO gate (`NACK(NOT_READY)`, protocol §2) and the non-controlling-client
  gate (`NACK(BUSY)`, protocol §2 C7) run **before** the magic/body check;
  command state gates (e.g. `CFG_LOAD` on an INVALID blob → `NACK(NVM_ERROR)`)
  run after it.
- **Absurd finite values:** clamped to `lim.v_max` / `lim.w_max` (frozen); the
  accel limiter bounds the ramp. Clamping *is* the guard.
- **Hard per-key bounds table in ROM**, enforced at three points: `CFG_SET` apply,
  `CFG_SAVE` pre-commit, and **NVRAM load**. Load-time range violation ⇒ slot
  treated **INVALID** → defaults + config-blob fault → `nvm_error` (extends the
  frozen "VALID or nothing, no partial trust" rule from bytes to values).
- Bounds (inclusive): `lim.v_max [0, 2.0]`, `lim.w_max [0, 6.0]`,
  `lim.accel [0.05, 20]`, `lim.accel_w [0.05, 40]`, `pid.* [0, 100]`,
  `kin.wheel_radius [0.01, 0.5]`, `kin.track_width [0.05, 2.0]`,
  `kin.cpr [100, 10000]`, `tmo.cmd_s [0.2, 10]`, `tmo.raw_watchdog_ms [50, 500]`
  (C5, 2026-12-20), `telem.*` per frozen caps (`NACK(RATE_LIMIT)`). Violation →
  `NACK(BAD_PAYLOAD)`.
- **Duplicate frames under window-1:** harmless by design (idempotent absolute
  setpoints). A duplicate is re-ACKed and re-applied; `seq` is not deduplicated.
- **No PWM output readback verify in v0:** PSoC5LP cannot meaningfully verify the
  analog output; relay + center-default + settle hold are the mitigations.

> **C5 (2026-12-20) amendment — RAW-watchdog bound tightened:**
> `tmo.raw_watchdog_ms` is safety layer 3 (§1), so its ROM bound is a safety
> envelope, not a convenience knob — the same reasoning that made the §3 settle
> hold deliberately non-configurable. The previous upper bound (2000 ms) let an
> operator stretch a safety timeout 10× past its frozen 200 ms design value.
> Tightened to **[50, 500] ms**; the default stays 200 ms (2.5× headroom).
> 500 ms is the safe-stop latency ceiling already used across the plan family
> (layer-1 bridge link-loss 500 ms; save-ACK budget 500 ms), so the configurable
> watchdog stays inside the documented safety latency envelope. When
> `protocol/spec.yaml` is created (repo-plan P1), its bound for
> `tmo.raw_watchdog_ms` **must** be [50, 500] — repo-plan §4 already requires
> spec.yaml to carry "the safety-v0 ROM bounds table", so this tightening
> propagates automatically.

## 8. E-stop sources & wiring

- **ROS bridge:** topic `/emergency_stop`, `std_msgs/Bool`. Rising edge
  (`false→true`) → `ESTOP`. `false` is a no-op — never auto-clears.
- **Bridge CLI:** `estop` / `estop-clear` verbs (clear sends `ESTOP_CLEAR` magic);
  direct-connect console CLI offers the same verbs.
- **Uniform semantics in every state:** `ESTOP` behaves identically in IDLE, PID,
  RAW, mid-ramp, and during RAW pre-arm: relay cut + PWM center + latch. `ESTOP`
  in IDLE still latches (blocks a surprise mode entry) — protocol amendment v0.2
  adds `ESTOP` to the IDLE-accepted set in protocol §5.2, so `NACK(WRONG_MODE)`
  never applies to `ESTOP` in any state. While latched, mode entry
  → `NACK(ESTOP_ACTIVE)` (frozen).
- `ESTOP_CLEAR` (magic) is the only release; it unblocks mode entry but does not
  imply intent to move.
- **Commit deferral (C6, 2026-12-20):** an `ESTOP` arriving during an in-flight
  NVRAM commit is handled at commit completion (added latency ≈ 200 ms,
  accepted risk — §4 C6 note); the uniform semantics above apply once handled.

### 8.1 F4 hardware safety requirements (C12, 2026-12-20)

The C6 deferral and the §1 layer-6 backstop claim are claims about **physical
hardware** that the firmware cannot itself observe (the HB-25 has no relay
feedback line, §3). An independent review ([ADR-0017](../adr/0017-f4-hardware-safety-requirements.md))
found these four facts unresolved by the P0 design; they are **F4 hardware
requirements**, not optional future enhancements:

| # | Requirement | F4 verification (measurement-based) |
|---|---|---|
| R1 | Physical ESTOP interlock exists — a motor-power cutoff independent of MCU firmware | Assert the independent ESTOP input while the MCU is running normally and held in reset. Record motor-rail voltage and PWM/relay state. Motor power must isolate in ≤ 100 ms and remain isolated for at least 1 s or until the independent interlock is released. Repeat for both supply extremes declared by the hardware. |
| R2 | Motor-driver overcurrent cutoff exists | Confirm the HB-25 or successor driver's current-limit and thermal-shutdown behavior. Measure the steady-current cutoff and thermal trip conditions under the documented supply/load. Record the pass threshold as `I_cutoff` and a ±20% repeatability band, plus the trip time at 125% of `I_cutoff` (must be ≤ 100 ms). A gap is not resolved by a documented datasheet-only claim. |
| R3 | Relay backstop opens on every reset class | With motor-rail instrumentation, trigger POR, WDT reset, LVD event, `RESET` while driving (S15 on-target), and aborted firmware init. The motor rail must de-energize in ≤ 100 ms from the trigger and remain open until mode entry; repeat each test five times. |
| R4 | Relay driver init failure is bounded | Before relay-drive programming, assert the boot-table strong-low pin state. Abort init at every relay/PWM initialization boundary and repeat each boundary ten times. The relay coil output must remain off and motor power remain isolated for the entire abort interval; no firmware recovery action may be required to keep it open. |

The F4 session report must classify each requirement:

- **VERIFIED** — every measurement and repetition passed. R1–R4 may be marked
  verified only with the raw trace, test conditions, supply/load, and
  instrumentation identified.
- **DOCUMENTED GAP** — a requirement failed or could not be measured. The report
  must name the operational consequence, required mitigation, and approval
  before crewed use. A gap cannot be silently re-deferred.
- **UNSAFE / CREWED USE PROHIBITED** — R1 or R3 is not verified. R1 failure
  means no firmware-independent motor-power cutoff has been demonstrated; R3
  failure means the C6 relay-backstop claim is invalid.

F4 passes only when R1–R4 are **VERIFIED**, or an approved operational
mitigation makes every remaining **DOCUMENTED GAP** safe for the documented
use. R1–R3 failures reopen C6 and require a new stamped safety amendment; R4
failure prohibits crewed use until the boot-table/relay-init design is
corrected. R2 thermal/current behavior must be verified at the actual
supply/load; no v0 protocol or firmware behavior change is implied.

### 8.2 F4 on-target verification report requirements (C17/C18, 2026-12-20)

Before C17, the F4 acceptance for the pre-existing on-target items (nvram T14,
nvram T16, safety S15, WDT prescaler) said only "hardware session report
attached" — the report content was undefined, which is exactly the soft gate
an independent review ([ADR-0023](../adr/0023-milestone-status-and-f4-report-requirements.md))
flagged as a misleading-completion risk. This section freezes what the F4
report must contain for each item. The §8.1 classifications apply verbatim:
**VERIFIED** only with trigger, conditions, instrumentation, repetitions, raw
trace, and measured result recorded; **DOCUMENTED GAP** requires a named
operational consequence and approved mitigation; silent re-deferral is not
allowed.

| # | Item (source) | F4 verification (report content frozen here) |
|---|---|---|
| V1 | NVRAM golden-blob parity (nvram §10 T14) | Run one documented command sequence (config saves + cal-table writes) on the sim file backend and on PSoC EEPROM with the same firmware core. Report: the exact command sequence, both full blob images (or SHA-256 of each), and the byte-diff result. Pass = byte-identical images. |
| V2 | Reset-during-write guard (nvram §10 T16) | Trigger each disturbance source — POR, WDT reset, `RESET` command, or LVD event (which must present as an **interrupt** per §2) — during an in-flight row write, ≥ 3 repetitions per source. The LVD row runs under the §2 frozen DLVI configuration and records, per repetition, that the event presented as an interrupt (unchanged reset-cause register, no reboot) — cross-reference V6. Report per source: trigger timing, post-boot slot state, and confirmation that no torn row was accepted (per §4 req. 7 / nvram T7 rules). Pass = no torn-row acceptance from any source. |
| V3 | `RESET` while driving, on-target (this doc §9 S15) | With motor-rail and encoder instrumentation, `RESET` while PID driving at speed. Report: ACK received, reboot latency, measured relay-open time (≤ 100 ms, consistent with R3), boot-state-table hold, and raw trace. Pass = S15 observable behavior holds on hardware. |
| V4 | WDT prescaler accuracy — **measured** (this doc §2) | Instrument and measure the **actual** WDT timeout (e.g. stop feeding, timestamp the reset via boot log or pin toggle) at the configured nominal (200 ms design value). Report: measurement method, measured timeout per repetition (≥ 3), and the configured prescaler/match values. Pass = measured timeout within **±10%** of the configured nominal **and** ≥ 10× the measured worst-case row-write time. A desk calculation of prescaler math is not sufficient. **(C23 re-target:** the configured nominal is the amended `CYWDT_128_TICKS` window; pass = measured timeout **inside the datasheet window 256–384 ms** and ≥ 10× the measured worst-case row-write time. The ±10 %-of-200 ms criterion is retired as unrealizable on this silicon — no WDT configuration can produce 180–220 ms.**)** |
| V5 | Real motor and encoder behavior | Drive the real motors in RAW and PID at moderate duty in both directions. Report: commanded vs measured encoder counts (sign, proportionality), peak cps against the frozen 8000 cps plausibility bound, any `enc_spike_count`/`encoder_implausible` events (pass = none spurious), and odom vs measured travel over a straight run. A gap (e.g. direction inversion, implausible counts) is a **DOCUMENTED GAP** requiring a named disposition before further on-target work. |
| V6 | LVD configuration and behavior (§2 frozen DLVI config; nvram §4 req. 7) | With the board in an active mode and the motor rail energized, ramp the **PSoC supply rail feeding VDDD** slowly through the frozen DLVI threshold (≤ 0.1 V/s near the threshold) while recording the **motor rail** voltage on a separate channel throughout — the two rails are distinct: the motor rail de-energizes only because firmware forces IDLE and opens the relay, not because the DLVI trip cuts it. Report: the configured `LVI_D_SEL` code and its Table 11-73 min/typ/max window; the **measured** trip voltage for **≥ 3 descending ramps** and whether every trip fell within the Table 11-73 window; evidence each event was handled as an **interrupt** and **not** a reset (LVD ISR counter increment with an unchanged reset-cause register and no reboot); a **common timestamped trace per event** marking (a) threshold crossing, (b) ISR entry, (c) IDLE state assignment, (d) relay GPIO command, and optionally (e) motor-rail opening — the ISR counter alone proves interrupt delivery, not prompt IDLE forcing, so the IDLE/relay timestamps are required, not optional; the measured trip-to-IDLE and trip-to-relay-command times; and confirmation the motor rail de-energizes ≤ 100 ms after trip and stays open until mode entry (cross-reference the R3 LVD row). Pass = every trip within the Table 11-73 window of the frozen code, interrupt-not-reset classification holds on every trip, and IDLE is forced on every trip. Classification: threshold misconfiguration (any trip outside the window) = **DOCUMENTED GAP** with named disposition; correct threshold but interrupt-not-reset classification **not proven** = **F4 close blocked** until proven; a trip that **resets** the device = **UNSAFE / CREWED USE PROHIBITED** (invalidates the nvram §4 req. 7 mid-write guard — see V2 and the close rule below). The part specifies no LVI hysteresis, so no ascending-ramp pass criterion is defined; one ascending ramp is recorded as informational only. |

F4 closes only when §8.1 R1–R4 **and** §8.2 V1–V6 each carry a report entry
with a recorded classification. A V1–V3 or **V6** failure blocks F4 close; a
V4/V5 gap requires an approved operational disposition. A V6 trip that
**resets** the device is additionally **UNSAFE / CREWED USE PROHIBITED** —
same severity class as R1/R3 — because it invalidates the nvram §4 req. 7
guard the C6/A1 risk acceptance depends on; the split against V2 (which stays
"blocks F4 close") is that V2 measures the *consequence* (a torn row was
accepted — a data-integrity failure, recoverable and diagnosable after boot),
while a V6 reset-mode trip shows the *guard mechanism itself does not exist*,
the same class as an R3 relay-backstop failure. No CI step may substitute for
these reports (ADR-0011).

## 9. Sim fault-injection test matrix

| # | Injection | Expected observable behavior |
|---|---|---|
| S1 | Link drop mid-`CMD_VEL` (PID) | ramp to zero at 2 s; `cmd_timeout_active` set; `cmd_age_ms` grows |
| S2 | Link drop in RAW | 200 ms watchdog → zero motors → IDLE; late `RAW_MOTOR` rejected until RAW re-entry |
| S3 | Block sim loop 150 ms in a **single** tick (one late tick) | near-miss counter++ via FAULT message; missed-tick streak 1; **no fault** — a single block cannot latch under per-tick counting (§4, C20) |
| S4 | Sustain control-task starvation: ≥ 5 consecutive late ticks (smoke injects 6 × 25 ms per-tick blocks via `ARLO_SIM_LOOP_BLOCK_TICKS`, each gap > 20 ms, ≈ 150 ms total) | `fw_fault(loop_overrun)`; forced IDLE; mode entry → `NACK(FW_FAULT)`; event-driven `FAULT` frame observed |
| S5 | Sim watchdog expiry (full hang) | sim "resets" to boot table; `fw_fault(wdt_reset)`; relay never closed at any point |
| S6 | Hard-fault marker injection | boot reports `fw_fault(hard_fault)` |
| S7 | Torn NVRAM | per frozen nvram-blob T7 (no corrupt acceptance) |
| S8 | VALID config slot with `lim.v_max=500` planted in sim file | slot INVALID → defaults + `nvm_error`; `SET_MODE(PID)` → `NACK(NVM_ERROR)` |
| S9 | Encoder spike: single tick at 50 000 cps | rate substituted; `enc_spike_count`++; motion unaffected |
| S10 | Encoder implausible ≥ 5 consecutive ticks | `fw_fault(encoder_implausible)` → IDLE + latch |
| S11 | `CMD_VEL` NaN / inf | `NACK(BAD_PAYLOAD)`; `cmd_age_ms` keeps growing; 2 s timeout still fires; same result in IDLE/RAW — finiteness precedes the mode gate, and the reject counts in `cmd_reject_count` (§7, C22) |
| S12 | `ESTOP` in each mode, incl. mid-ramp and RAW pre-arm | latch everywhere; `ESTOP_CLEAR` releases; mode entry blocked while latched |
| S13 | Relay-on → immediate off-center `RAW_MOTOR` | output held at 1500 µs for the 500 ms settle window, then applied |
| S14 | `CFG_SET` at each bound edge (in/out) | in-range applies + ACK; out-of-range `NACK(BAD_PAYLOAD)`, live config untouched |
| S15 | `RESET` while PID driving at speed | ACK, immediate reboot, relay opens instantly, boot state table holds |
| S16 | `FAULT_GET` against pre-bump firmware model | `NACK(UNKNOWN_MSG)` (probe behavior) |
| S17 | `CAL_WRITE_TABLE` with worst-case row timing (10 × 20 ms) | no `fw_fault(loop_overrun)` (monitor suspended during commit); ACK ≤ 500 ms; `RESET` mid-commit → **deferred**: queued, ACKed after the commit's own response, then reboot (C21 — **not** `NACK(BUSY)`) |
| S18 | `NVM_ERASE` with worst-case row timing (64 × 20 ms), issued from IDLE and from PID | erase completes with **no WDT reset** (fed between rows, §2) and no `fw_fault(loop_overrun)` (monitor suspended, §4); FACTORY reboot after ≈ 1.3 s. When issued in PID: IDLE forced **before** the erase starts (relay off, PWM centered) — no last-PWM hold through the erase, no hold-then-cut (§4) |
| S19 | `NVM_ERASE` with injected mid-erase row failure (sim file backend) | the ACK is still the only response; the reboot still happens (§4 C21); boot latches `fw_fault(nvm_erase_failed)` (code 6) and nvram-blob §5 classification reports the torn region (ERASED / old VALID / INVALID per rows reached); host sees STATUS bit9 (and bit3 where a blob fault resulted) after re-HELLO; `RESET` clears the latch, re-erase recovers |

## 10. Frozen decisions of record

200 ms WDT (C23: amended to the hardware-realizable `CYWDT_128_TICKS`
256–384 ms fixed window, ADR-0044; DLVI poll interim until arlobot-437s), reset mode, adapter-fed gated on control liveness, NVRAM commit the
only other feeder (between rows, gap ≤ 20 ms ≪ 200 ms); LVD → interrupt not reset,
LVD interrupt forces IDLE (C18: frozen DLVI-on-VDDD config, `LVI_D_SEL = 0101b`,
trip window 2.87/2.95/3.04 V, §2); unlocked; reset-cause + `.noinit` hard-fault reporting
at boot; boot-state table with relay-open-until-mode-entry and 500 ms compile-time
settle hold; overrun rule 5 consecutive late ticks (per-tick counting, C20) →
`fw_fault` → IDLE, monitor suspended during in-flight NVRAM commit/erase with
streak-break on suspend and resume-gap absorption (§4, C20); `fw_fault` = STATUS bit9, latched until `RESET`; additive
minor bump v0.2 (0x50 `FAULT` event-driven + 0x51 `FAULT_GET`, error code 11
`FW_FAULT`); encoder substitute-previous + 8000 cps bound + 5-tick fault rule;
ROM bounds table enforced at set/save/**load** (load violation ⇒ slot INVALID,
mirrored as nvram-blob T17); NaN/inf rejection without timeout refresh, finiteness
check preceding the mode gate in every mode (C22);
`/emergency_stop` `std_msgs/Bool` rising edge; uniform ESTOP in all states
(protocol amendment v0.2 adds `ESTOP` to the IDLE-accepted set, protocol §5.2);
immediate RESET except **deferral** behind an in-flight commit (C21: queued,
answered after the commit's own response, then act; `BUSY` reserved for
reentrant saves); ACK fully transmitted (TX FIFO drained) before any reset
acts (C21); no PWM output
verify in v0; physical ESTOP interlock and motor-driver overcurrent cutoff are
**F4 hardware requirements** with relay/motor-driver verification criteria
R1–R4 (§8.1, C12; ADR-0017); F4 report content for T14/T16/S15, the measured
WDT timeout (±10%), and real motor/encoder behavior is frozen as V1–V6
(§8.2, C17/C18; ADR-0023, ADR-0024).
