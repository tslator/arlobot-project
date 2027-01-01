> **Provenance** — Kind: `derived-guide` · Derived from the read-only legacy
> reference (`/workspace/arlobot_freesoc`, cited `path:line`), the frozen specs in
> [`../specs/`](../specs/), and [`mcu-firmware.md`](mcu-firmware.md); never overriding
> them. Purpose: working analysis for beads **F2/F4** (PSoC adapter implementation
> and on-target verification). Evidence IDs `[E##]` → [arlo-evidence.md](../architecture/arlo-evidence.md).

# Analysis — Legacy PSoC5 generated-code call sites vs. the new adapter seam

**Question this answers:** the legacy firmware calls the PSoC Creator–generated
APIs (`.cydsn/Generated_Source/PSoC5`) directly from its business modules; the
new firmware admits hardware only through `firmware/ports/` headers bound per
target at link time ([mcu-firmware §4.1](mcu-firmware.md)). What exactly has to
move across that seam, what maps cleanly, and what must still be investigated
before F2 can be implemented?

**Method.** Every legacy claim is cited `path:line` under `/workspace/arlobot_freesoc`
(read-only reference). Every new-side claim is cited to this repo. Items not
confirmed from code are marked **[assumed]**. This document is a live worklist:
resolved questions keep their answer; new findings append, they do not rewrite
history.

---

## 1. Generated-component inventory (`Generated_Source/PSoC5`)

| Group | Files (representative) | Function on the board |
|---|---|---|
| USB CDC | `USBUART.c`, `USBUART_cdc.c`, `USBUART_drv.c`, `USBUART_Dp/Dm` | USB serial console + host link |
| I²C slave | `EZI2C_Slave.c`, `_INT.c`, `_PM.c`, `_PVT.h` | I²C register-map control channel |
| CAN | `CAN.c`, `CAN_INT.c`, `CAN_RX.c`, `CAN_TX.c` | CAN channel (mailbox registers + ISR callbacks) |
| Quadrature encoders | `Left/Right_QuadDec.c`, `…_Cnt16.c`, `…_INT.c`, `…_isr.c`, `…_PVT.h` | hardware quadrature decode, 16-bit counters |
| Motor PWM | `Left/Right_HB25_PWM.c`, `…_PM.c`, `…_Pin.c`; `Left/Right_HB25_Enable_Pin.*` | servo-style PWM (TCPWM) + HB-25 enable GPIO |
| Clocks | `Encoder_Clock.*`, `PWM_Clock.*`, `UART_IntClock.*` | PLL-derived timebases |
| EEPROM | `EEPROM.c/.h` (raw SPC wrapper), plus `cy_em_eeprom.c/.h` in the folder | 2 KB emulated EEPROM, 16 B rows |
| GPIO status | `LED.*`, `Diag_Pin.*`, `I2C_SCL/SDA.*` | status/diag pins, I²C pins |
| UART | `UART.c`, `UART_BOOT.c`, `UART_PM.c` | **generated but never called** from `source/` (dead in the design) |
| System | `CyLib.c`, `cyPm.c`, `CyFlash.c`, `CySpc.c`, `Cm3Start.c`, `cyfitter_cfg.c`, linker scripts, `project.h` | boot, clocks, flash/SPC, pin fit |

## 2. Legacy call-site map

Direct generated-API calls live in nine modules; everything else in `source/`
is hardware-independent (and several modules are dead weight per the
[current-state reference](../arlobot_freesoc/README.md)).

| Module | Generated APIs called | Context / notes |
|---|---|---|
| `main.c:53–83` | `CyGlobalIntEnable`; module `Init/Start` chain | hand-ordered boot; superloop at `main.c:87–114` |
| `usbif.c:88,69,119,135,156` | `USBUART_Start/CDC_Init/PutString/GetAll/GetChar`, `CDCIsReady`, `DataIsReady`, `IsConfigurationChanged` | polled from superloop; `serial.c:120,132` is a thin veneer over it |
| `i2cif.c:211–215` | `EZI2C_Slave_Start`, `EZI2C_Slave_SetBuffer1` (×2), `EZI2C_Slave_GetActivity` | 40-byte register struct mapped onto buffer 1 (layout comment `i2cif.c:59–95`); host writes cmd velocities, reads odometry floats |
| `canif.c:147` | `CAN_Start`; raw mailbox macros `CAN_TX_DATA_BYTE1..8`, `CAN_RX_DATA_BYTE1..8` | callbacks `CAN_Rx_RX_Command_Callback` / `CAN_Rx_RX_Control_Callback` (`canif.c:95,110`) run **in ISR context**; module guards shared state with manual interrupt masking (`canif.c:92` comment) |
| `encoder.c:108,119,257–272` | `Left/Right_QuadDec_Start/GetCounter/SetCounter` | function-pointer tables (host-test seam); speed = counter zeroed each sample period (`SetCounter(0)` at `:257,262`) |
| `motor.c:90–104` | `Left/Right_HB25_Enable_Pin_Write`, `*_HB25_PWM_Start/Stop/WriteCompare/ReadCompare` | function-pointer tables; enable/start/stop sequencing at `:140–168,261–266` |
| `nvstore.c:63,90–133,158–178` | `EEPROM_Start`, `EEPROM_WriteByte`, `EEPROM_Write`, `EEPROM_EraseSector` | hand-rolled row-boundary split: `WriteByte` for partial rows, `Write` for full rows, using `CYDEV_EEPROM_ROW_SIZE` |
| `time.c:93–103` | `CySysTickStart/Clear/SetCallback` | 1 kHz SysTick → `ms_counter` |
| `diag.c:62,108` | `Diag_Pin_Write`, `LED_Write/Read` | heartbeat blink + diag pin |

**Generated-code facts that matter for the port:**

- The legacy `EEPROM` component wrapper (`Generated_Source/PSoC5/EEPROM.c:106,345,273`)
  is the **raw synchronous SPC API** — `CySpcLock` → `CySpcLoadRow`/`CySpcLoadMultiByte`
  → busy-wait `CY_SPC_BUSY` → `CySpcWriteRow(…, dieTemperature[0], dieTemperature[1])`.
  It is *not* the `cy_em_eeprom` RAM-shadow library (that file is generated in the
  folder but unused by the design). Row writes **block with interrupts live and no
  watchdog exists to feed** — acceptable in the legacy design only because there is
  no WDT at all.
- `dieTemperature` must be initialized (the component does it in `EEPROM_Start`)
  before any row write — a real SPC requirement any new EEPROM adapter inherits.
- The design contains **no WDT, no LVD/DLVI, no reset-cause handling**: no WDT
  component in `freesoc.cydwr`, no `CySysWdt`/`CySysLvd` calls anywhere in `source/`.
  Everything safety-v0 §2 requires here is net-new, not a port.

## 3. New-side seam (this repo)

- Core (`firmware/core` + `gen`) is pure C11, zero hardware calls; ports are
  include-only headers bound at link time; sim is a twin, not a mock-up
  ([mcu-firmware §3–§4](mcu-firmware.md), repo-plan D2/ADR-0002).
- **Ports defined today: only [`ports/nvm.h`](../../firmware/ports/nvm.h)** —
  `nvm_read` / `nvm_write_rows` / `nvm_erase_rows`, geometry 2048 B / 16 B rows /
  erased = `0x00` (lines 21–23), exactly the CY8C58LP EEPROM geometry `nvstore.c`
  used. Blob policy (A/B slots, CRC, commit) lives in `core/nvmcore.c`.
- Sim bindings: `adapters/sim/nvm_file.c:181–197` implements the nvm port;
  `link_tcp.c`, `plant.c`, `wdt.c`, `faultinj.c` cover the link/motor+encoder/
  time/fault roles **informally inside `main.c`** — those port headers are designed
  (mcu-firmware §4.1 table) but not yet extracted into `ports/`.
- PSoC adapter: `adapters/psoc_main.c` is the entry point and the F2 boot
  translation unit (include `app.h`, bind the `adapters/` port adapters,
  drive `arlo_app_init`/`arlo_app_step` like the sim's `main.c`). The
  `sync-manifest.json`/`src/` vendoring scheme was retired (arlobot-9r6 /
  ADR-0002 supersession) and `firmware.cydsn/main.c` was folded into
  `adapters/psoc_main.c` and deleted 2026-12-27 (arlobot-4uj): the
  Creator project references `core|ports|gen|adapters` in place and no
  user source lives inside the `.cydsn`.
- Bead scope (repo-plan §, lines 436–439): **F2** = CDC UART, EEPROM nvm,
  PWM/encoder/timer, WDT/LVD adapters + boot table, reviewed against safety §2/§3;
  **F3** = Creator build session report; **F4** = on-target gate (safety §8.1 R1–R4,
  §8.2 V1–V6, incl. ADR-0024 LVD evidence).

## 4. Mapping: legacy call site → new seam

| Legacy call site | New counterpart | Status / gap |
|---|---|---|
| `usbif.c` + `serial.c` (USBUART CDC) | `link.h` port → PSoC USB CDC adapter (F2) | port landed (`ports/link.h`); adapter design recorded in §11 (F2 `link_usbuart.c` pending) |
| `i2cif.c` EZI2C register map | **dropped** — replaced by the COBS+CRC framed protocol (`framing.c`/`session.c`), one host at a time (protocol §1–§2) | nothing to port; confirm no consumer still needs I²C |
| `canif.c` CAN mailbox + ISR callbacks | out of v0 scope | nothing to port |
| `encoder.c` QuadDec tables | `encoder.h` port: raw counter read; quadrature decode stays adapter-side → keep hardware QuadDec counters | header landed (`ports/encoder.h`); read design recorded in §10 (F2 `encoder_hw.c` pending) |
| `motor.c` PWM/enable tables | `motor.h` port: PWM µs (1500 µs center) + relay enable | header pending; init/relay policy is safety §3, not `motor.c`'s old policy |
| `nvstore.c` row-split writes | `ports/nvm.h` + `core/nvmcore.c`; PSoC binding `nvm_eeprom.c` (F2) | port defined; PSoC binding pending (Q1) |
| `time.c` SysTick ms counter | `time.h` port: monotonic ms `t_ms` | header pending; 1 kHz tick vs 20 ms control tick (Q8) |
| `diag.c` LED/Diag pins | debug heartbeat; no port in §4.1 table | decide: keep as adapter-local diag, or fold into `fault.h` (Q9) |
| *(nothing — absent in legacy)* | `fault.h` port: WDT feed, reset-cause query, `.noinit` hard-fault marker, DLVI interrupt | **net-new** per safety §2; sim models it in `wdt.c` (Q3) |
| `main.c` init chain + superloop | `app_init()`/`app_step()`; adapter owns the loop, feeds WDT per gating rule | safety §3 frozen init order differs from legacy order (Q6) |

## 5. Structural differences (the reviewable deltas)

1. **Coupling direction inverted.** Legacy: nine modules include `project.h` and
   call generated APIs inline; the only seams are the `motor.c`/`encoder.c`
   function-pointer tables for host tests. New: the core never sees `project.h`;
   only hand-written files under `adapters/psoc5/adapters/` may include generated
   headers, and Creator references the canonical source roots in place
   (`core`/`gen`/psoc `adapters`, [ADR-0043](../adr/0043-psoc-source-roots.md)).
2. **ISR-context marshalling.** `canif.c` ran protocol logic in ISRs with manual
   interrupt masking. The new framing/session are polled from the superloop, so
   the CDC adapter must move ISR-received bytes into a ring buffer feeding the
   `link.h` read — no protocol work in interrupt context.
3. **NVRAM policy moved into the core.** `nvstore.c`'s partial-row/full-row
   splitting is subsumed by `nvmcore.c`'s commit algorithm on top of three
   synchronous row ops; the geometry constants match exactly.
4. **Protocol replaced.** The I²C register-map and CAN channels are gone; the
   single framed protocol over USB CDC is the only link (protocol §1–§2, §10).
5. **Safety scaffolding is net-new.** WDT, DLVI, reset-cause classification,
   `.noinit` hard-fault marker, relay-open-until-mode-entry, settle hold — none
   exist in the legacy design; F2 implements them, F4 measures them.

## 6. Open questions and investigation items

Each item states what to investigate, why it matters, and where the answer lands.

- **Q1 — EEPROM adapter shape (F2, `nvm_eeprom.c`).** The legacy wrapper is raw
  SPC (blocking busy-wait, `dieTemperature`-parameterized `CySpcWriteRow`).
  Decide: reuse the Creator-generated `EEPROM` component wrapper vs. call
  `CySpc*`/`CyFlash` row APIs directly from the adapter. Constraints to honor:
  `nvm.h` synchronous row semantics; safety §2 requires WDT feeding **between
  rows** during commits (busy-wait inside one row is fine, ≤ 5 ms ≪ 200 ms);
  DLVI must interrupt, never reset, mid-row-write (safety §2, frozen
  `LVI_D_SEL = 0101b`, ADR-0024); `dieTemperature` init dependency. *Lands in:
  F2 adapter + adapter unit tests against mocked Creator APIs.* Recorded: §9
  (write_rows contract checklist + three-layer verification plan; hardware
  deferred per owner directive 2026-12-23). Shape decided + both C4/C8
  assumptions resolved 2026-12-27: §9.5 (raw `CySpc*` adapter, verified
  generated-code facts; bead arlobot-v1o.2.3).
- **Q2 — Missing port headers.** `link.h`, `motor.h`, `encoder.h`, `time.h`,
  `fault.h` exist only as the §4.1 design table; the sim implements those roles
  ad hoc in `adapters/sim/main.c`. Extract them so sim and PSoC bindings are
  symmetric and the seam is reviewable. *Lands in: a pre-F2 refactor bead (or
  early F2 slice); update mcu-firmware §4.1 bindings column.* Recorded
  (2026-12-29, bead arlobot-m09): all five headers plus `nvm.h` are
  contract-complete under `firmware/ports/` (spec-cited, zero implementation),
  CMock-parseability gated by `tools/check_port_mocks.py`; the sim rebinds
  symmetrically through `adapters/sim/sim_ports.c` (+ `nvm_file.c`,
  `link_tcp.c`, `wdt.c`) and the PSoC side binds via
  `firmware/adapters/psoc5/adapters/`.
- **Q3 — WDT/DLVI/reset-cause bring-up.** No legacy precedent. Investigate the
  PSoC5LP register path (WDT in the low-voltage domain, `CySysWdt` APIs, RESC
  reset-cause bits, DLVI interrupt routing) and pin it to safety §2's frozen
  numbers (200 ms window, ±10 % measured at F4 V4). The `firmware.cydsn` scaffold
  needs the components added on Windows (F3 dependency). *Lands in: F2 + F3
  session report.*
- **Q4 — Encoder delta semantics.** Legacy speed = `GetCounter` after periodic
  `SetCounter(0)`; the new odometer consumes **wrap-safe i32 deltas at fixed
  20 ms dt** (protocol §4.1). The PSoC adapter must compute deltas from the
  16-bit QuadDec counter between ticks (wrap-carry handling) rather than rely
  on the app zeroing counters. Also confirm `Encoder_Clock` divider vs. the
  frozen 2000 counts/rev constant. *Lands in: F2 encoder adapter + odom parity
  check at F4 V5.* Recorded: §10 (component 32-bit extension kept — no
  adapter-side wrap-carry; `GetEvents()` polling forbidden; `INVALID_IN`
  diagnostic via ISR user-code marker; `Encoder_Clock` divider verified at 1 MHz).
- **Q5 — USB CDC link adapter.** Legacy polls `USBUART_GetChar/GetAll/PutString`
  and handles `IsConfigurationChanged` inline. New adapter must: ring-buffer RX
  bytes (ISR → superloop), honor the §1.3 byte-gap flush timing via the
  `time.h` port, and define TX behavior when the host is gone (NACK-free drop
  policy). Confirm USBFS component config (5 V op, CDC-only) matches what the
  new `.cydsn` will generate. *Lands in: F2 link adapter.* Recorded: §11
   (polling `link_usbuart.c` design — Manual buffer management verified as the
   only CDC-compatible mode; RX/TX rings are superloop-only state, no ISR user
   code; no ZLP for the delimiter-framed stream; bounded 50 ms flush; bead
   arlobot-v1o.2.4).
- **Q6 — Init-order delta.** Legacy `main.c:55–83` starts NVRAM and link early;
  safety §3 freezes: clocks → pins (verify relay low) → PWM compare=1500 → PWM
  start → encoders → 1 kHz tick → **WDT enable** → NVRAM load → link up. F2's
  boot table must follow the spec, not the legacy order; the review checklist
  is safety §2/§3 (repo-plan F2 acceptance row). *Lands in: F2 `firmware/adapters/psoc5/adapters/psoc_main.c`.*
  Recorded (bead arlobot-v1o.2.1, implemented): the PWM row lands as
  `motor_hw_boot()` — per wheel `*_HB25_PWM_Start()` then an explicit
  `*_HB25_PWM_WriteCompare(MOTOR_PWM_CENTER_US)`, so "compare=1500 → PWM
  start" is auditable in our code rather than riding on the customizer
  default (Init internally writes counter → period → compare, so no
  spurious pulse precedes the explicit write). The compare-update mode is
  resolved by the PWM_v3_30 datasheet p.23 WriteCompare side-effect:
  writes take effect immediately, not zero-synchronized ("double buffered"
  on p.1 is the registered output stage, not a compare latch) — the
  bounded mid-cycle transient is accepted and documented (§12.4).
  Hardware-Only enable consequences: `Start()` is mandatory in the boot
  table (datasheet p.10) and `Stop()` is a hardware no-op, so estop is
  relay-only. Quantization facts: actual period = period + 1 = 20001 µs
  and pulse = compare + 1 µs (Less-or-Equal CMP), constant offsets the
  HB-25 learns at power-up — no software compensation. Full record: §12.
- **Q7 — Dropped channels.** Confirm no host-side or hardware consumer still
  needs EZI2C or CAN before deleting them from the new `.cydsn`; also do **not**
  replicate the legacy dead `UART` component. *Lands in: F2/F3 cydsn config;
  note in F3 session report.*
- **Q8 — Tick architecture.** Legacy: 1 kHz SysTick callback increments
  `ms_counter`; superloop free-runs. New: 20 ms control tick with loop-overrun
  detection (safety §4) and WDT feed gated on control-task liveness. Decide
  whether the PSoC `time.h` port is the same SysTick-callback pattern (simplest,
  matches `CySysTickSetCallback` slot availability) and where the 20 ms tick
  deadline check lives (core `safety.c` already owns overrun). *Lands in: F2
  time adapter.* Recorded (2026-12-29, bead arlobot-9ate): `time_tick.c`
  implements the SysTick-callback pattern — `CySysTickStart()` then owned
  callback slot 0 increments a volatile ms counter exposed through the
  `time.h` port (single load/store in ISR context, no timing policy in the
  adapter; the callback must be registered AFTER Start because Init wipes the
  table). The 20 ms control-tick deadline check stays in core `safety.c`.
- **Q9 — `.noinit` hard-fault marker + fault handlers.** Legacy has none
  (`assertion.c` is console-level). F2 must add a HardFault handler that writes
  the `.noinit` marker and loops until WDT reset (safety §2), plus the linker
  section for `.noinit` in the Creator project. Investigate Creator's
  `.cydwr`/linker-script hooks for a noinit section. *Lands in: F2 + F3 build
  report.*
- **Q10 — Sync-rule interaction with generated code.** *(Resolved
  2026-12-27.)* The successor gate is `host/tests/test_psoc_source_roots.py`
  (bead arlobot-9r6.3): it whitelists Creator-managed content
  (`Generated_Source/`, `TopDesign/`, the `.cydwr`, `cyapicallbacks.h`) and
  requires every *user* reference to resolve inside a canonical source root.
  The **[assumed]** item was confirmed on the Windows session: Creator adds
  `Generated_Source` implicitly, and adapter `.c` files including
  `project.h` pass the gate (the gate checks references, not includes).

## 7. Risks

- **R1 (from Q1):** an EEPROM adapter that busy-waits rows without inter-row WDT
  feeding, or that runs on the cached `cy_em_eeprom` library, silently violates
  safety §2 (WDT gap budget, torn-write model the nvram spec assumes).
- **R2 (from Q3/Q6):** porting the legacy init order verbatim would enable the
  link before the relay/PWM safe state is proven — safety §3 forbids it.
- **R3 (from Q4):** reusing legacy counter-zeroing habits breaks the frozen odom
  model's wrap-safe delta contract (protocol §4.1).
- **R4 (from Q10):** discovering mid-F3 that the sync gate rejects the real
  Creator project layout; cheap to pre-check by dry-running the checker against
  a representative `.cyprj`. *(Moot as of 2026-12-27: the sync gate was
  superseded by the source-root gate before it could bite — see Q10 resolution.)*

## 8. Suggested sequencing

1. Q2 (port-header extraction) — unblocks symmetric sim/PSoC bindings.
2. Q1 + Q5 + Q8 (nvm, link, time adapters) — the F2 core, testable against
   mocked Creator APIs.
3. Q3 + Q9 (WDT/DLVI/reset-cause, hard-fault marker) — safety-critical net-new.
4. Q4 + Q6 (encoder deltas, boot table) — completes the F2 boot/review checklist.
5. Q7 + Q10 — housekeeping verified during the first Windows/Creator session (F3).

## 9. Q1 landing record — F2 `nvm_eeprom.c` write_rows contract checklist and verification plan

**Deferred, not dropped.** Hardware and PSoC Creator work is deferred per owner
directive 2026-12-23 (F2-gated); nothing in this section is scheduled. It records
the checklist and verification plan so they fold into the F2 epic scope when
hardware work resumes, landing the *Lands in* line of §6 Q1 and mirroring the
adapter-verification section of the NVRAM commit-verification plan
(`/app/.opencode/plan/nvram-commit-verify-plan.md` §5). Port-contract wording
(nvram-blob amendments A3/A7) is normatively in
[`ports/nvm.h`](../../firmware/ports/nvm.h) and is cited here through that
header and the plan doc.

### 9.1 Three verification layers — none substitutable

| # | Layer | Runs where | Proves | Cannot prove |
|---|---|---|---|---|
| L1 | Core + real sim | host CI (exists today) | observable port/core behavior — the real `nvm_file.c` adapter driven through `nvmcore.c` (commit/verify/erase tests) | erase/program semantics — the sim has no erase state below `pwrite` |
| L2 | PSoC adapter host tests against mocked Creator/SPC APIs | host CI (F2 deliverable, gated by §9.3) | adapter logic: command selection, row handling, error propagation, init ordering (checklist C1–C6) | silicon behavior or timing — mocked APIs only echo what the code asked for |
| L3 | F4 on-target hardware evidence | hardware session (deferred) | actual erase+program effect, 10 ms typ / 20 ms max row-write timing, endurance, WDT/LVD mid-row behavior (nvram T14/T16, safety §8.2 V1/V2/V4/V6) | — |

L3 is discharged only on silicon: no CI step may substitute for the §8.2
reports (safety §8.2 close rule, ADR-0011), and L1/L2 passing must never be
reported as hardware evidence.

### 9.2 Host test plan (L2) — mocked Creator/SPC headers

**Precondition.** The Creator project must be folded in so the component `.h`
files and generated implementation are available (F3 dependency; see also the
Q10 source-root-gate check). `nvm_eeprom.c` then compiles on the host against
stub/mock `EEPROM_*`/`CySpc*`/`CyFlash` headers — no target toolchain needed.

**Stub design.** The mocks record the ordered call sequence (lock / row-buffer
load / row write / row erase / unlock, die-temperature init, WDT feeds) and can
inject an SPC error status at any call site. Tests assert on the recorded
sequence and return values, never on timing.

**Test matrix** (each row discharges a §9.3 checklist item):

| Test | Injection | Assertion |
|---|---|---|
| Command selection | single-row write | row-buffer load + row-write per row; no program-only/multi-byte path; no `cy_em_eeprom` entry point (R1) |
| Alignment/bounds | `off % 16 != 0`; `off + n_rows*16 > 2048`; `buf == NULL` | returns `false` with zero SPC calls |
| Row iteration | multi-row write | one row-write per row, ascending; row address = `off/16 + i` |
| WDT feeding (C3, arlobot-kalu.1) | multi-row write / erase | adapter emits **no** feeds at all (the core owns the row loop and the feed — ADR-0031 addendum); the composed one-feed-per-row schedule is proven by `test_nvm_feed_compose`; every WDT gap ≤ 20 ms ≪ 200 ms (safety §2) |
| dieTemperature ordering | fresh adapter, first write | die-temperature init recorded before the first row-write |
| Error propagation | SPC error at each call site (lock, load, write, erase) | returns `false`; SPC lock released; no subsequent row writes (no partial-success `true`) |
| Durability | mock medium reflects data only after the row write completes | after `write_rows` returns true, read-back equals the intended image (A3 wording via `nvm.h`) |

### 9.3 write_rows contract checklist (F2 `nvm_eeprom.c`)

Each item states the port/spec basis and what discharges it.

- **C1 — Command selection.** Row ops map to the SPC row-write flow (row-buffer
  load → `CySpcWriteRow(…, dieTemperature[0], dieTemperature[1])`, the
  erase+program cycle of the §2 generated-code facts) — never a program-only or
  multi-byte path for row ops, and never the `cy_em_eeprom` RAM-shadow library
  (§2, R1). Basis: `nvm.h` "each row write is a blocking erase+program"; nvram
  §4 step 4. Discharged by: L2 command-selection test.
- **C2 — Geometry/alignment.** Validate `off % NVM_ROW_SIZE == 0`,
  `off + n_rows*NVM_ROW_SIZE <= NVM_SIZE`, and non-NULL `buf` **before**
  touching the SPC; a rejected request returns `false` with zero SPC calls.
  Row address = `off / NVM_ROW_SIZE`. Basis: `nvm.h` bounds rules. Discharged
  by: L2 alignment/bounds test.
- **C3 — Per-row iteration + feed ownership.** Loop row-by-row; the adapter
  performs **no watchdog feeding** (arlobot-kalu.1, ADR-0031 addendum): the
  owner of the row loop owns the feed, and for every core-driven operation
  that is `core/nvmcore.c` feeding after each completed row through the
  composition's feed binding (default composition: `nvm_wdt_feed` →
  `fault_wdt_feed`). The core only ever requests one row per call, so every
  WDT gap stays ≤ 20 ms ≪ 200 ms (safety §2) without adapter-side feeding;
  a direct multi-row `ports/nvm.h` call outside the core is unfed and the
  caller's responsibility. Discharged by: L2 feed-absence test +
  `test_nvm_feed_compose` (composed one-feed-per-row schedule); the timing
  itself is L3.
- **C4 — dieTemperature init before writes.** Die temperature must be
  initialized before the first row write (the legacy component did it in
  `EEPROM_Start`; a direct-`CySpc*` adapter must reproduce that dependency).
  Basis: §2 generated-code facts. **Resolved 2026-12-27:** the init call is
  `CySetTemp()` (verified — §9.5.1/§9.5.3). Discharged by: L2 ordering test.
- **C5 — Error propagation.** Any SPC failure (lock, load, write, erase) → stop
  at the first failed row, release the SPC lock, return `false`. The port's
  bool contract has no partial success: `true` means every row in the range
  succeeded. Basis: `nvm.h` "underlying I/O failure". Discharged by: L2
  error-propagation test.
- **C6 — Durability on true.** Return `true` only after every row's
  erase+program has completed (busy-wait done); no caching or write-back
  deferral — a `write_rows`/`erase_rows` that returns true is durable with
  respect to storage-subsystem reset (nvram-blob A3 port wording, mirrored in
  `nvm.h` and plan §2). Discharged by: L2 durability test; medium-level
  fidelity is L3.
- **C7 — No new mid-row reset source.** The adapter must not introduce any
  reset path mid-row-write: WDT stays fed around rows (C3) and the DLVI stays
  interrupt-not-reset at the frozen safety §2 config (owned by the WDT/DLVI
  adapter, Q3 — the nvm adapter's obligation is only to keep every WDT gap
  ≤ 20 ms). Real mid-row disturbance behavior is L3 (nvram T16, safety §8.2
  V2/V6).
- **C8 — erase_rows mapping.** `nvm_erase_rows` maps to a row-granular SPC
  erase leaving `0x00`, with the same bounds checks (C2), per-row iteration
  and feed discipline (C3), error propagation (C5), and bool contract. Note: the
  legacy component wrapper exposed only `EEPROM_EraseSector` (sector-granular)
  while the port is row-granular. **Resolved 2026-12-27:** the raw SPC exposes
  row-granular `CySpcEraseRow(array, address, tempPolarity, tempMagnitude)`
  (verified in the folded-in generated headers — §9.5.1); the adapter uses it
  directly.

### 9.4 Deferred to F4 on-target (L3)

Silicon + SPC properties no host layer can discharge: actual erase+program
effect and golden-blob parity (V1), the reset-during-write guard under POR/WDT/
`RESET`/LVD disturbance (V2), measured row-write timing against 10 ms typ /
20 ms max and the measured WDT timeout (V4), endurance, and WDT/LVD behavior
mid-row-write. All deferred per owner directive 2026-12-23; fold into F4 scope
when hardware work resumes.

### 9.5 Adapter design resolved — `nvm_eeprom.c` (datasheet + generated code verified)

Design groundwork for the NVRAM half of F2 (bead arlobot-v1o.2.3), recorded
2026-12-27; no implementation yet. All hardware facts were verified against the
synced `.cydsn` generated code
(`firmware/adapters/psoc5/firmware.cydsn/Generated_Source/PSoC5/`) and the
EEPROM_v3_0 component datasheet (Doc 001-96734 Rev. *A, markdown conversion at
`firmware/adapters/psoc5/docs/EEPROM_v3_0.md`). This section is the normative
answer to the §6 Q1 shape decision and discharges the **[assumed]** markers of
§9.3 C4/C8.

#### 9.5.1 Verified generated-code facts

| Item | Fact | Evidence |
|---|---|---|
| Geometry | `CYDEV_EE_SIZE = 0x800` (2048 B), `CYDEV_EEPROM_ROW_SIZE = 0x10` — exact match with `NVM_SIZE`/`NVM_ROW_SIZE` | `cydevice_trm.h:3047-3048,5337`; aliases `CY_EEPROM_SIZE`/`CY_EEPROM_SIZEOF_ROW` in `CyFlash.h:49-51` |
| EEPROM array id | `CY_SPC_FIRST_EE_ARRAYID = 0x40` | `CySpc.h:68` |
| Row write flow | `CySpcStart` → `CySpcLock` → `CySpcLoadRow(0x40, row, 16)` → busy-wait `CY_SPC_BUSY` + status check → `CySpcWriteRow(0x40, row, dieTemperature[0], dieTemperature[1])` → busy-wait + status check → `CySpcUnlock` — erase+program in one command | `EEPROM.c:345-405` (`EEPROM_Write`) |
| Row erase exists | `CySpcEraseRow(array, address, tempPolarity, tempMagnitude)` — row-granular erase at the raw SPC layer (the component wrapper only exposes sector-granular `EEPROM_EraseSector`) | `CySpc.h:45`; contrast `EEPROM.c:273` |
| Die temperature | global `uint8 dieTemperature[2]`, filled by `CySetTemp()` (SPC get-temp algorithm + readback); `EEPROM_Enable()` = `CySetTemp()` + `CyEEPROM_Start()` | `CyFlash.h:26-28,70`, `CyFlash.c:318,661`, `EEPROM.c:35-40` |
| Temperature refresh API | `EEPROM_UpdateTemperature()` is exactly `CySetTemp()` | `EEPROM.c` (`EEPROM_UpdateTemperature`) |
| SPC lock | `CySpcLock`/`CySpcUnlock` = critical-section-guarded software lock (`SpcLockState`) + PSoC 5 CPU-waitpipe handling; `CYRET_LOCKED` if held | `CySpc.c` |
| Read path | EEPROM is memory-mapped and byte-readable at `CYDEV_EE_BASE` once the block is started; datasheet: "contents will not be available until the block was started" | datasheet p.2–3; `cydevice_trm.h:3047` |
| Start settle | after `EEPROM_Start`/`EEPROM_Enable` the block needs 5 µs before write requests | datasheet p.4–5 |
| Write hazard | during a row write (~10 ms typ / 20 ms max) no reset source may fire (XRES, software reset, WDT); LVD must interrupt, not reset | datasheet p.3; safety §2 (C18, ADR-0024) |

#### 9.5.2 Shape decision — raw `CySpc*`, not the component wrapper

The adapter calls `CySpc*`/`CyFlash` directly and does **not** route row ops
through the generated `EEPROM_Write`/`EEPROM_EraseSector` wrapper:

- The wrapper busy-waits the full row inside the API with no inter-row hook, so
  a multi-row commit through it is exactly risk R1 (no WDT feed between rows at
  the layer the safety §2 budget needs).
- The wrapper's erase is sector-granular (64 rows); the port is row-granular.
  The raw SPC `CySpcEraseRow` is row-granular — this resolves the §9.3 **C8
  [assumed]** marker.
- The wrapper is still the reference for the correct command sequence (§9.5.1
  row-write flow) — the adapter mirrors that sequence per row.
- `cy_em_eeprom` (cached RAM-shadow library) stays banned (R1), unchanged.

The component may remain in the schematic solely for `EEPROM_Enable()`
(`CySetTemp()` + `CyEEPROM_Start()`); the adapter may also call those two
directly — either satisfies init as long as §9.5.3 ordering holds.

#### 9.5.3 Init (`nvm_eeprom_init`, boot-table position)

1. `CySetTemp()` — initializes `dieTemperature[2]` before any row op. Resolves
   the §9.3 **C4 [assumed]** marker: the exact init call is `CySetTemp()`
   (what `EEPROM_Enable` performs).
2. `CyEEPROM_Start()` — powers the EEPROM block (reads are unavailable before
   this; 5 µs settle before the first write, trivially met because init runs in
   the boot table long before any commit).
3. Ordering in the frozen safety §3 boot table: **after WDT enable, before
   `arlo_nvm_boot`** — boot reads the medium, and any erase/commit loop needs
   the watchdog already live.

#### 9.5.4 Ops implementation

- **`nvm_read`**: bounds-check per `ports/nvm.h`, then `memcpy` from
  `(const volatile uint8_t *)CYDEV_EE_BASE + off`. No SPC involvement; fastest
  path; datasheet-sanctioned direct addressing.
- **`nvm_write_rows`**: validate bounds/alignment first (C2 — zero SPC calls on
  reject); refresh die temperature once per batch via `CySetTemp()` (see below);
  then per row `i`: `CySpcLock` → `CySpcLoadRow(0x40, buf + i·16, 16)` →
  busy-wait + `CY_SPC_STATUS_SUCCESS` check → `CySpcWriteRow(0x40, off/16 + i,
  dieTemperature[0], dieTemperature[1])` → busy-wait + status check →
  `CySpcUnlock`. Any failure: unlock, stop at the first failed row, return
  `false` (C5 — no partial success). `true` only after every row's busy-wait
  completed successfully — durable by construction (C6). Row address =
  `off / NVM_ROW_SIZE + i` (C2).
- **`nvm_erase_rows`**: same skeleton, but the per-row command is
  `CySpcEraseRow(0x40, off/16 + i, dieTemperature[0], dieTemperature[1])`
  (no row-buffer load). Same bounds checks, error propagation, bool contract;
  erased state is `0x00` (C8, resolved).
- **Die-temperature refresh policy**: the datasheet requires a refresh whenever
  the die may have moved > 10 °C since the last read. `CySetTemp()` is a fast
  SPC transaction and must run with the SPC unlocked, so the adapter refreshes
  **once per `write_rows`/`erase_rows` batch before the row loop**. This is
  always-conforming, removes any staleness policy from callers, and costs
  microseconds per batch.
- **Watchdog feeding (C3, arlobot-kalu.1)**: the adapter never feeds. The
  core owns the row loops and feeds via `arlo_nvm_ops_t.feed` after each
  completed row (ADR-0031 and its addendum); with the default composition
  (`ops == NULL`, what `psoc_main.c` uses) the core's binding routes
  `nvm_wdt_feed` (defined here) straight to `fault_wdt_feed`. The former
  optional adapter feed callback was removed: with the core's
  one-row-per-call discipline it was unreachable from the core, and keeping
  two feed paths made the "exactly one feed per row" invariant arguable
  instead of structural. Never feed inside a row busy-wait; the in-row gap
  ≤ 20 ms ≪ 200 ms.
- **Compile-time geometry lock**: `_Static_assert(CYDEV_EE_SIZE == NVM_SIZE &&
  CYDEV_EEPROM_ROW_SIZE == NVM_ROW_SIZE)` — a device swap fails the build, not
  the robot.
- **SPC exclusivity**: `CySpcLock` is a software lock; nothing else in the v0
  design touches the SPC/flash at runtime. Documented assumption in the
  adapter header; revisit if any runtime firmware-update path is ever added.

#### 9.5.5 Composition-root wiring (`psoc_main.c`)

As landed (beads arlobot-6tgc/arlobot-6s6k, corrected by arlobot-kalu.1):
`psoc_main.c` uses the **default composition** — `arlo_nvm_init` with
`nvm_ops == NULL`, binding the `ports/nvm.h` globals implemented in
`nvm_eeprom.c` (same shape as `nvm_file.c:174-204`). No ops table and no
feed hook are wired: the core's default-ops binding feeds through
`nvm_wdt_feed` → `fault_wdt_feed` (ADR-0031 addendum). The sim
(`adapters/sim/main.c`) instead injects an explicit `arlo_nvm_ops_t` to
add fault-injection gates around the same globals; both compositions
satisfy the same feed invariant (one feed per completed row).

#### 9.5.6 Host-test landing (L2)

`nvm_eeprom.c` includes only Creator-shaped headers, so it compiles on the host
against new mocks in `firmware/test/mocks/` (`CySpc.h`/`CyFlash.h` stubs that
record the ordered call sequence — lock / load / write-row / erase-row / unlock,
`CySetTemp` position, feed calls — and inject an SPC error at any call site).
The §9.2 matrix discharges C1–C6 and C8 unchanged; the dieTemperature-ordering
row now asserts the concrete `CySetTemp()` call. Landing tasks: the adapter
file + mocks + `test_nvm_eeprom.c` + CMake host-test target, plus the one-time
Creator *Add Existing Item* action for the new `.c` (README rule).

## 10. Q4 landing record — F2 `encoder_hw.c` read design (Creator config + QuadDec datasheet verified)

Design groundwork for the encoder half of F2 (bead arlobot-v1o.2.2), recorded
2026-12-27; no implementation yet. All hardware facts were verified against the
synced `.cydsn` generated code
(`firmware/adapters/psoc5/firmware.cydsn/Generated_Source/PSoC5/`), the Creator
customizer screenshots (`firmware/adapters/psoc5/docs/Screenshot 2026-12-27
1045*.png`), and the QuadDec_v3_0 component datasheet (Doc 001-96233 Rev. *B,
markdown conversion at `firmware/adapters/psoc5/docs/QuadDec_v3_0.md`). This
section is the normative answer to §6 Q4 and the §4 encoder row.

### 10.1 Verified component configuration

| Item | Value | Evidence |
|---|---|---|
| Components | `Left_QuadDec` / `Right_QuadDec`, QuadDec v3.0, UDB implementation | generated file set (`…_Cnt16.*`, `…_INT.c`, `…_isr.*`, `…_PM.c`) |
| Counter size | 32-bit (`Left_QuadDec_COUNTER_SIZE == 32u`) | `Left_QuadDec.h:32`, screenshot 104507 |
| Resolution | 4× (`COUNTER_RESOLUTION == 4u`) — matches the frozen ×4 decode of `ports/encoder.h` / protocol §4.1 | `Left_QuadDec.h:53`, screenshot 104535 |
| Glitch filtering | enabled (3 successive equal samples) | screenshot 104612 |
| Index input | **not used** — no Index pin in any QuadDec generated file | grep of `Generated_Source/PSoC5/` |
| Sample clock | `Encoder_Clock` = MASTER_CLK ÷ 24 = **1 MHz** (MASTER_CLK = IMO 24 MHz, divider 1) | `firmware.cydwr` clock groups |
| Inputs | dedicated pins `Left/Right_Encoder_A/B` | pin alias files |
| Decode ISR | enabled; mandatory and unmaskable for the 32-bit config (datasheet p.8) | `…_INT.c`, datasheet §SetInterruptMask |

Owner confirmed 2026-12-27: Left and Right are configured identically (the
screenshots show only `Left_QuadDec`); F3 re-verifies in Creator after any
regeneration.

### 10.2 How the 32-bit count is maintained (and its one quirk)

The UDB holds only a 16-bit up/down counter (raw center `0x8000` = logical 0,
range −32768…+32767). The top 16 bits live in software (`…_count32SoftPart`):

- On overflow/underflow the hardware sets a sticky status bit and fires the
  component ISR, which adjusts the software high word by `+0x7FFF` / `−0x8000`
  (`Left_QuadDec_INT.c:61-68`).
- `GetCounter()` disables the component ISR, captures the 16-bit counter (the
  UDB read is capture/FIFO-based — `…_Cnt16_ReadCounter` forces a software
  capture first — so the snapshot is consistent), adds the software part, and
  re-enables. `SetCounter()` is the mirror image. Both are atomic against the
  decode path, which is exactly the `ports/encoder.h` snapshot contract.
- **Quirk (datasheet p.12):** overflow represents 32767 counts and the ±limit
  values are unreadable (folded into the events), so each overflow/underflow
  wrap leaves a permanent ∓1 count error: worst case ≈ 1 count per 32767
  counts ≈ 1 count per 16.4 wheel revolutions at `kin.cpr = 2000`
  (~0.003 %/rev). Far below odometry tolerance; record in the adapter header
  and confirm against the F4 V5 odom-parity budget rather than rediscover.

### 10.3 Timing budget (huge margin)

- Glitch filter = 3 samples = 3 µs debounce at 1 MHz.
- Datasheet rule `fCLOCK ≥ 10 × fAB` → max A/B edge rate 100 kHz → 25 kHz
  square wave → 100 k counts/s at 4× → **50 wheel rev/s** (3000 rpm at the
  wheel), orders of magnitude above the robot's capability.
- Even at a wildly generous 50 rev/s the counter moves ≤ ~2000 counts per
  20 ms tick — the 16-bit hardware counter never wraps between reads at any
  real speed. The overflow ISR is insurance (towed wheel, hand-spin) and fires
  at most once every several seconds at trivial cost.
- Consequence for Q4: the suggested "adapter computes wrap-carry deltas from
  the 16-bit counter between ticks" is **not needed** — the component's own
  32-bit extension already provides the free-running i32 the port wants, and
  it is built and placed in `firmware.cydsn`. Keep the 32-bit config.

### 10.4 Adapter design (`encoder_hw.c`, binding `ports/encoder.h`)

- `encoder_hw_boot(void)`: `Encoder_Clock_Start()`, then
  `Left_QuadDec_Start()` / `Right_QuadDec_Start()` (each resets the counter to
  0 and enables the decode ISR). Called from the `psoc_main.c` boot table at
  the safety §3 position (after `motor_hw_boot`, before the 1 kHz tick and
  WDT enable).
- `encoder_get_counts(which)`: return `sign × …_GetCounter()` with per-wheel
  sign constants (§10.6). Nonblocking; atomicity guaranteed by the component
  (§10.2).
- `encoder_clear(which)`: `…_SetCounter(0)`; race-free against the decode ISR
  by construction (ISR-guarded inside the component API).
- The core owns everything else: `app.c` reads the seam every 20 ms tick and
  computes wrap-safe `(int32_t)(now − last)` deltas (`app.c:708`, `:854`);
  the adapter never needs to know about the tick.
- `QuadDec_Sleep()/Wakeup()`: out of v0 scope (no low-power mode planned).

### 10.5 Concurrency rules (both decided 2026-12-27)

1. **Never call `QuadDec_GetEvents()` from the superloop.** The status
   register is clear-on-read, and in the 32-bit config the ISR *depends* on
   reading it to decide the software-high correction. A superloop
   `GetEvents()` that steals a pending overflow bit immediately before the ISR
   runs silently loses 32767 counts. The ISR owns the status register, full
   stop.
2. **`INVALID_IN` diagnostics go through the ISR, not polling.** Invalid A/B
   transitions (missed edges = encoder too fast / bad signal) are the one
   event worth surfacing. Enable the `INVALID_IN` interrupt bit via
   `…_SetInterruptMask()` and use the hook at the
   `#START …_ISR_END` marker in `…_INT.c`. The generated ISR reads the status
   into its local `swStatus` before that marker, so the hook can test
   `swStatus & …_INVALID_IN` and increment a `volatile uint32_t` counter.
   In v0 the STATUS codec is frozen and carries no bit for this, so it lands
   as an F4 diagnostic counter (same bucket as the Q9 diag-pin question).

**Tracked ISR hooks.** The two `…_QuadDec_INT.c` files are exceptions to the
`Generated_Source/` ignore rule. Creator normally preserves user-marker
content across codegen; after regeneration, check the tracked files for
unexpected changes and confirm the hooks remain. The body inside the
`Left_QuadDec_ISR_END` marker is:

```c
    #include "encoder_hw.h"
    encoder_hw_isr_note(ENCODER_LEFT, Left_QuadDec_swStatus);
```

`Right_QuadDec_INT.c` uses the identical body with Left→Right substituted
(`ENCODER_RIGHT`, `Right_QuadDec_swStatus`).

### 10.6 Direction convention

The datasheet defines positive = "B before A"; whether that is "forward" per
wheel is pure wiring/mirroring. The port contract (protocol §4.1) requires
forward motion of either wheel = increasing count. Resolution: per-wheel sign
constants in `encoder_hw.c`, determined at F4 by hand-turning each wheel
forward and confirming counts rise; prefer fixing polarity by swapping A/B in
the `.cysch` if the check fails, keeping the sign constants as the documented
fallback.

### 10.7 Verification items (F3 / F4)

- **F3:** confirm Right config symmetry in Creator after any regeneration
  (owner-confirmed today; regeneration can silently revert customizer edits);
  confirm `Encoder_Clock` actually runs at 1 MHz in the STA/timing report —
  the §10.3 margin argument rides on it.
- **F4:** hand-spin direction check per wheel (§10.6); odom-parity V5 with the
  ±1-per-wrap quirk accounted for; optionally inject contact-bounce noise to
  demonstrate the 3-sample filter and confirm `INVALID_IN` stays quiet.

## 11. Q5 landing record — F2 `link_usbuart.c` design (USBFS v3.20 CDC, Creator config + datasheet verified)

Design groundwork for the link half of F2 (bead arlobot-v1o.2.4), recorded
2026-12-27; no implementation yet (an implementation bead follows, mirroring the
v1o.2.3 / v1o.2.3.1 split). All hardware facts were verified against the synced
`.cydsn` generated code
(`firmware/adapters/psoc5/firmware.cydsn/Generated_Source/PSoC5/`) and the
USBFS v3.20 component datasheet (Doc 002-19744 Rev. *A, markdown conversion at
`firmware/adapters/psoc5/docs/USBFS_v3_20.md`). This section is the normative
answer to §6 Q5 and the `usbif.c`/`serial.c` row of §4.

### 11.1 Verified component configuration

| Item | Value | Evidence |
|---|---|---|
| Component | `USBUART`, USBFS v3.20, CDC class with the CDC API enabled | generated `USBUART_cdc.*` file set; config descriptor carries the two CDC interfaces |
| Endpoint buffer management | **Manual** (`USBUART_EP_MM == 0u`) | `USBUART.h:69` |
| Endpoints | EP1 IN interrupt 8 B / interval 10 (CDC notification — unused); EP2 IN bulk 64 B (CDC data TX); EP3 OUT bulk 64 B (CDC data RX) | config descriptor in `USBUART_descr.c` (0x81/0x08, 0x82/0x40, 0x03/0x40) |
| EP ISRs | generated and active (`EP1..3_ISR_REMOVE == 0`), but in Manual mode the OUT ISR only maintains CDC-layer state (`apiEpState = EVENT_PENDING`) — no user code, no data copy | `USBUART.h:105-107`, `USBUART_episr.c` EP3 handler |
| USB clock | IMO 24 MHz + `usb_imox2` → 48 MHz into the USB block — exactly the datasheet Quick-Start recipe for PSoC 5LP (“IMO at 24 MHz, doubler for USB”, ±0.25 % trimmed by USB) | `firmware.cydwr` (`imo_oscillator=IMO_24MHZ`, `usb_imox2=True`); datasheet Quick Start |
| Pins | dedicated `USBUART_Dp` / `USBUART_Dm` | pin alias files |
| Legacy start call | `USBUART_Start(USBFS_DEVICE, USBUART_5V_OPERATION)` (FreeSoC2 is 5 V from VBUS) | `arlobot_freesoc/source/usbif.c:88` |

Manual buffer management is not just what the `.cydsn` happens to hold — it is
the **only correct mode** for this design. The datasheet’s CDC function table
states outright that the CDC APIs “do not support DMA with Automatic Memory
Management”, which rules out DMA-Auto; and errata 227772 (IN endpoints) and
284043 (OUT endpoints) both hit PSoC 3/5LP in “DMA with Manual Buffer” mode,
with the datasheet’s own workaround being “use … Manual”. Keep Manual.

### 11.2 CDC API facts the design is built on

- **Lifecycle.** `Start` → poll `GetConfiguration()` (returns 0 while
  unconfigured) → `CDC_Init()` once the host has configured the device
  (datasheet `CDC_Init` example). The example busy-waits for configuration;
  the new adapter must **not** — the superloop keeps running (WDT, and safety
  §3 puts link-up last).
- **TX.** `CDCIsReady()` before every `PutData`/`PutChar`; `PutData` accepts
  **≤ 64 bytes** (“data will be lost if length is greater than Max Packet
  Size”); a final packet of exactly 64 B must be followed by a zero-length
  packet (`PutData(p, 0)`) to end the segment.
- **RX.** `DataIsReady()` → `GetAll()` (or `GetCount()` → `GetData()` with the
  exact count — no partial reads; unread bytes are lost). `GetChar()` is
  explicitly unsafe when more than one byte arrived — legacy
  `usbif.c:147-157` used it anyway; the new adapter never calls it.
- **Bulk OUT flow control.** The OUT endpoint stays NAK’d until the firmware
  reads the buffer (the datasheet’s DataIsReady wording: read data “and
  reinitialize the OUT endpoint”), so a slow poll **delays** the host instead
  of losing bytes. This is what makes the polling design legal under
  `link.h`’s “adapter must not lose bytes between polls”.
- **Line coding** (`IsLineChanged`/`GetDTERate`/…): the protocol ignores CDC
  line coding entirely (protocol §1; ADR-0026 decision 3 — the host opens at a
  nominal 1 Mbps that CDC ignores). The adapter never consumes these; the
  clear-on-read changed-flag may stay set, which is harmless.
- **Config changes.** `IsConfigurationChanged()` is clear-on-read; legacy
  observed (`usbif.c:96-99` comment) that cable **removal signals no event**.
  Consistent with `link.h`: the port does not distinguish idle from
  disconnected — liveness is decided above the seam.

### 11.3 Adapter design (`link_usbuart.c`, binding `ports/link.h`)

State (all file-static, all superloop-only — §11.5): `s_cdc_ready` (CDC_Init
has run for the current configuration), an RX ring of 256 B, and a **TX
frame-slot ring**: `LINK_TX_SLOTS` = 4 slots of `LINK_TX_MAX_FRAME` = 162 B
each (one encoded frame per slot, tagged `TELEMETRY` or `CONTROL` by the
class argument of `link_write_all`), with per-slot length/bytes-sent/class
and free-running head/tail indices (648 B total, ≈ the earlier 512 B byte
ring). Sizing rationale: the largest encoded frame is 162 B
(`ARLO_FRAME_MAX_PAYLOAD_BYTES` = 160 + COBS code + delimiter,
`gen/arlobot_codec.h:21`, `core/framing.h:75`); commands are window-1
(protocol §2–§3) so 256 B RX is a full frame plus slack; a slot ring lets
drop-oldest-telemetry eviction (§11.4) drop a whole telemetry frame without
touching bytes of others. Diagnostic counters:
`link_usbuart_rx_drop_count()` (RX ring-full packet drops) and
`link_usbuart_tx_drop_count()` (TX evictions, refusals, and flush-cap/sticky
discards; config-edge discards are not counted — a fresh configuration is a
fresh session, not a drop).

API:

- `link_usbuart_boot()` — `USBUART_Start(0u, USBUART_5V_OPERATION)` at the
  safety §3 boot-table position (last, after NVRAM load). Does **not** wait
  for enumeration. The 5-V mode copies legacy (`usbif.c:88`); confirm against
  the arlobot board’s actual VBUS rail at F3 (§11.6).
- `link_usbuart_service()` — called once per superloop iteration from
  `psoc_main.c`, before `arlo_app_step()`:
  1. **Config edge:** on `IsConfigurationChanged()` — configured: clear both
     rings, `CDC_Init()`, `s_cdc_ready = true`, return `UP`; unconfigured:
     discard the TX ring, `s_cdc_ready = false`, return `DOWN`.
  2. **RX pump:** while `s_cdc_ready && DataIsReady()`: `n = GetAll(tmp64)`;
     append `n` bytes to the RX ring (ring full → drop the packet and bump a
     diagnostic counter — `GetAll` has already re-armed the OUT endpoint
     either way).
  3. **TX pump:** while `s_cdc_ready && CDCIsReady() && tx_slots_queued`:
     pop ≤ 64 B from the head slot, `PutData`; a fully sent slot retires.
  Returns `{NONE, UP, DOWN}`; the `psoc_main.c` shell maps UP/DOWN to
  `arlo_app_link_up()` / `arlo_app_link_down()` (the `app.h` contract — the
  same role the sim shell gives TCP accept/client-loss).
- `link_read(buf, cap)` — drain the RX ring; never blocks; 0 when empty.
- `link_write_all(data, len, cls)` — tri-state (`arlo_link_tx_t`),
  all-or-nothing per frame, never blocks: `DEAD` when `!s_cdc_ready` (no
  link — the core latches `tx_error` and tears the session down); `OK` for
  `len == 0`; `DROPPED` (counted) when `len > LINK_TX_MAX_FRAME` (not a
  frame this link can carry) or when the slot ring is full and **nothing is
  evictable** (every queued slot is a control frame); otherwise the frame is
  queued whole, evicting the oldest queued `TELEMETRY` slot if needed to
  make room (§11.4). This is the fix for the failure mode the legacy code
  documented (`usbif.c:113-118`: `PutString` could stick in an internal loop
  until replug when the cable was pulled mid-send).
- `link_flush()` — run the TX pump until the slot ring is empty, bounded by
  a 50 ms wall-clock cap via the `time.h` port; on cap expiry the backlog is
  **discarded** and counted (drop policy (c): lost, never re-queued), and
  the stall is sticky so later flushes fast-drop the refill backlog until
  `CDCIsReady()` shows the host consuming again. It never waits on
  `CDCIsReady()` with an empty ring: a host that stopped polling IN (serial
  port closed while VBUS/config stay up) holds `CDCIsReady()` low
  indefinitely, and waiting on it stalled every superloop iteration ~50 ms
  → five >20 ms tick gaps → spurious `loop_overrun` latch (bench, bead
  arlobot-j8og; the C21 flush-then-reset rule is unaffected — with a live
  host the ring still drains fully before the reset). 50 ms ≪ the 200 ms
  WDT window, so no WDT feed is needed inside the loop. This is
  the primitive behind the frozen safety §3 C21 “flush, then reset” rule.

Decisions:

- **No ZLP.** The zero-length-packet end-of-segment rule exists for
  message-packet readers; our protocol is a delimiter-framed byte stream
  (COBS + 0x00 delimiter + 50 ms byte-gap flush, protocol §1) and the host
  side (cdc-acm/pyserial) reads it as a stream. 64 B chunk boundaries are
  invisible to the framing layer.
- **No EP ISR user code, no `cyapicallbacks.h` hooks.** The §5.2 requirement
  (“move ISR-received bytes into a ring buffer — no protocol work in
  interrupt context”) is satisfied in the stronger form: nothing of ours runs
  in ISR context at all, and bulk NAK flow control (§11.2) means the polling
  loop cannot lose bytes — worst-case RX latency is one superloop iteration,
  far below 20 ms.
- **RX ring survives link_down** (`link.h`: “bytes already received remain
  readable after the peer disconnects”); the **TX slot ring is discarded**
  on both link_down and link_up (flush contract: “undelivered frames are
  lost, never re-queued”; a fresh configuration is a fresh session — HELLO
  required, protocol §2). These config-edge discards are **not** counted in
  the TX drop counter: they are session lifecycle, not backpressure loss.
- **Notification EP1 / `SendSerialState` unused** — the port has no
  disconnect concept, so there is nothing to report on the notification pipe.

### 11.4 TX drop policy (the Q5 “host is gone” question)

Drop-oldest telemetry per `link.h` and protocol §1 (“drop-oldest telemetry,
never block control replies”; bead arlobot-y531.2): with the host gone but
VBUS present (or the bus suspended), `CDCIsReady()` stays false, the TX pump
stalls, the slot ring fills, and `link_write_all` **evicts the oldest queued
TELEMETRY slot** to make room for the new frame — a CONTROL reply is never
evicted, and if nothing is evictable the new frame is refused. Either way
the write returns `DROPPED`, the core counts it
(`arlo_app_tx_drop_count`, a diagnostic accessor, not a wire field) and the **session survives**: transient
backpressure is a sanctioned frame loss, not a teardown; only `DEAD` (no
link at all: `!s_cdc_ready`) latches `tx_error` in the core. Evicting a
partially sent slot truncates that frame on the wire — the host framer
resyncs at the next delimiter (§1.3), the same precedent as the flush-cap
discard. Bandwidth sanity: full-speed bulk IN carries ≥ 64 B per
host-scheduled slot, two orders of magnitude above the protocol’s telemetry
caps (STATUS 5 Hz plus the gated streams, frames ≤ 162 B) — the ring only
fills when the host is genuinely absent. Recovery is automatic: when the
host returns, `CDCIsReady()` goes true and the pump resumes; no
Suspend/Resume API calls are needed (no low-power modes in v0).

### 11.5 Concurrency rules

1. **The rings are superloop-only state.** The generated EP ISRs touch only
   CDC-layer internals (`apiEpState`, data toggle), never adapter memory →
   this adapter has **no critical sections anywhere**.
2. All `USBUART_*` CDC calls happen in superloop context only (`service`,
   `link_*`). Never call them from an ISR or the SysTick callback.
3. `IsConfigurationChanged()` is clear-on-read → exactly one poller:
   `link_usbuart_service()`.

### 11.6 Verification items (F3 / F4)

- **F3:** confirm in Creator that the component still shows Manual buffer
  management + CDC API enabled after any regeneration (customizer edits can
  silently revert — same warning as §10.7); confirm the Notice List is clean
  (USB clock legality, incl. the datasheet’s ILO-100 kHz leg of the PSoC 5LP
  recipe); confirm `USBUART_Start` mode against the arlobot board’s actual
  VBUS/5-V rail (legacy used `USBUART_5V_OPERATION` on FreeSoC2).
- **F4:** replug cycles → UP/DOWN edges reach the app and HELLO re-sessions
  (note: an unplug may only surface as a re-configuration on replug, per the
  legacy comment — fine, liveness lives above the seam); the ADR-0022
  telemetry-flood test exercises the TX pump and the drop path; C21
  flush-then-reset timing — the ACK frame is fully on the wire before RESET
  and the flush finishes well inside the 50 ms cap. The host-side flock/DTR
  checklist is ADR-0026’s F4 list, not this adapter’s.

## 12. Q6 (PWM half) landing record — F2 `motor_hw.c` adapter (Creator config + PWM_v3_30 datasheet verified)

Design groundwork *and implementation* for the PWM half of F2 (bead
arlobot-v1o.2.1), recorded 2026-12-28. All hardware facts were verified
against the synced `.cydsn` generated code
(`firmware/adapters/psoc5/firmware.cydsn/Generated_Source/PSoC5/`), the
Creator customizer screenshots (`firmware/adapters/psoc5/docs/Screenshot
2026-12-27 *.png`), and the PWM_v3_30 component datasheet (Doc 001-97110
Rev. D, markdown conversion at `firmware/adapters/psoc5/docs/PWM_v3_30.md`).
This section is the normative answer to §6 Q6's PWM row and the §4
`motor_set_pwm`/`motor_set_relay` rows. The adapter is implemented:
`firmware/adapters/psoc5/adapters/motor_hw.c` (+ `motor_hw.h` boot entry),
called from the `psoc_main.c` boot table at the safety §3 position.

### 12.1 Verified component configuration

| Item | Value | Evidence |
| --- | --- | --- |
| Components | `Left_HB25_PWM` / `Right_HB25_PWM`, PWM_v3_30, UDB, 16-bit | generated `*_HB25_PWM.[ch]` |
| PWM Mode | One Output; Dead Band disabled | customizer screenshot |
| CMP Type 1 / Value 1 | Less or Equal / 1500 | `INIT_COMPARE_VALUE1 = 1500u` |
| Clock | `PWM_Clock` = 1 MHz → 1 TCPWM tick = 1 µs | `firmware_timing.html` "Required Frequency 1 MHz" |
| Period | 20000 (`INIT_PERIOD_VALUE`) → customizer shows 20.001 ms | generated header |
| Enable Mode | Hardware Only; enable input tied to Constant 1; `UseControl = 0` | generated `*_HB25_PWM.h` (`UseControl (0u)`) |
| Run / Trigger / Kill / Capture / Interrupts | Continuous / None / Disabled / None / None | customizer screenshot |
| Enable pins | `Left/Right_HB25_Enable_Pin` GPIO output, `*_Pin_Write(uint8)` | generated pin headers |

Errata check: 209259 (spurious interrupt at Start) and the KILL
status-mask erratum are not applicable — Interrupts = None, Kill =
Disabled.

### 12.2 Clock and waveform mapping (1:1, no scaling)

Down-counter 20000→0 at 1 MHz; output high while counter ≤ compare.
The port's µs value maps 1:1 to `*_HB25_PWM_WriteCompare(uint16)` —
no scaling happens anywhere in the adapter. **Quantization** (datasheet
p.31): the actual period is period + 1 counts = **20001 µs**, and with
Less-or-Equal the output pulse is **compare + 1 µs** (1501 µs at
compare 1500). These are constant 1-count offsets present on every
pulse, and the HB-25 learns its endpoint widths at power-up — the
endpoints it learns already include the offset, so **do not compensate
in software**.

### 12.3 Boot design (`motor_hw_boot`, safety §3 row)

Per wheel: `*_HB25_PWM_Start()` (Init writes counter = period, then
period, then the default compare — in that internal order, so no
spurious off-center pulse is emitted during init; then Enable), then an
explicit `*_HB25_PWM_WriteCompare(MOTOR_PWM_CENTER_US)` so the
center-before-active guarantee is auditable in our code and independent
of the customizer default. `Start()` **must** stay in the boot table:
datasheet p.10 requires `PWM_Start()` to be called for proper
initialization under Hardware-Only enable. Relay pins are untouched at
boot (strong-low POR state; relay close is core modectl policy). Boot
table position in `psoc_main.c`: clocks → pins (verify relay low) →
`motor_hw_boot()` → encoders → 1 kHz tick → WDT enable → NVRAM load →
link up; the clock/pin rows insert above and the remaining rows below
as their F2 slices land.

HB-25 bring-up note (legacy `motor.c:152–157` rationale): the HB-25 runs
its own endpoint-learning at power-up and ignores the PWM input until
ready. PWM already running at center before the relay can ever close is
exactly what that hardware wants.

### 12.4 Compare-update behavior and glitch policy (decided)

Datasheet p.23 WriteCompare side-effect: a compare write while running
takes effect **immediately** (next clock), not zero-synchronized. The
p.1 claim that "PWM outputs are double buffered to avoid glitches"
refers to the registered output stage (v2.0 changelog), **not** a
compare latch — the WriteCompare side-effect note is authoritative.
Consequence: a mid-cycle write can transiently truncate (narrowing
during the high phase) or early-start (widening) ONE pulse per update;
the period register reloads at zero so the period is never disturbed;
every transient width stays ≤ the new commanded width and within the
commanded band; sub-window truncated pulses are rejected by the HB-25
servo input. Probability per update ≤ ~10 % (high phase ≤ 2 ms of the
20 ms cycle) and only when narrowing.

**Decision: accept and document** — no component config change, no
software zero-latch. `motor_set_pwm` is a defensive saturating clamp to
[MOTOR_PWM_MIN_US, MOTOR_PWM_MAX_US] (1000/2000, added to
`ports/motor.h` so adapter and tests share one constant) followed by a
single `WriteCompare` — never reinterpret, never assert: a bad value
must not stall the 20 ms control tick. Fallback if a future review
demands strict glitch-free updates: gate writes on `ReadCounter() >
2000` (safe window 18 ms of 20 ms; the UDB exposes ReadCounter) —
rejected because it adds pending state with no flush point between 20 ms
ticks.

### 12.5 E-stop path (safety-critical)

`*_HB25_PWM_Stop()` is a **hardware no-op** in this configuration
(Hardware-Only enable, `UseControl = 0`; datasheet p.16–17 side-effect
notes) and can never gate motion. **E-stop = `motor_set_relay(false)`
(relay open), the only actuator.** The adapter carries an explicit
comment so nobody "fixes" estop by adding a `Stop()` call later.

### 12.6 Host tests (L2)

`firmware/test/test_motor_hw.c` compiles `motor_hw.c` on the host
against the mocked Creator APIs in `firmware/test/mocks/psoc5/`
(recording `project.h`/`mock_psoc5.[ch]` mirroring the real generated
signatures: `uint16` compare, `uint8` pin). Asserts on the ordered call
log and last-written values only — never timing. Coverage: boot order
(Start → explicit center compare, per wheel, relay untouched);
identity µs→compare mapping with left/right isolation; saturating clamp
(999→1000, 2001→2000, negative→1000, band edges pass through); relay
drives both enable pins and is idempotent. Wired into `make quick`
(ctest label `unit;control`).

### 12.7 Verification items (F3 / F4)

- **F3:** confirm in Creator that CMP Type 1 stays "Less or Equal" and
  that no Firmware-Control compare mode sneaks in on regeneration
  (customizer edits can silently revert — same warning as §10.7); the
  adapter's pulse-width claims and the §12.2 quantization note both ride
  on Less-or-Equal, and a Firmware-Control compare mode would change
  which register `WriteCompare` targets.
- **F4:** logic-analyzer capture on a PWM output: command a
  1700→1300 µs step **mid-pulse** and confirm at most one in-band
  shortened/early pulse and a stable 20.001 ms period (§12.4 transient
  bound); confirm measured pulse = compare + 1 µs (§12.2 quantization).
  Also verify the relay-open estop actually cuts motion (the §12.5
  no-op claim end-to-end).
