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
- PSoC adapter: `adapters/psoc5/adapters/psoc_main.c` is an F1 placeholder
  (`for(;;)`); `firmware.cydsn/` is a scaffold; `sync-manifest.json` vendors
  `core|ports|gen|adapters` into `src/`, and CI (`tools/sync_psoc_sources.py --check`,
  `host/tests/test_sync_psoc_sources.py`) enforces that the Creator project only
  references `..\src\` paths.
- Bead scope (repo-plan §, lines 436–439): **F2** = CDC UART, EEPROM nvm,
  PWM/encoder/timer, WDT/LVD adapters + boot table, reviewed against safety §2/§3;
  **F3** = Creator build session report; **F4** = on-target gate (safety §8.1 R1–R4,
  §8.2 V1–V6, incl. ADR-0024 LVD evidence).

## 4. Mapping: legacy call site → new seam

| Legacy call site | New counterpart | Status / gap |
|---|---|---|
| `usbif.c` + `serial.c` (USBUART CDC) | `link.h` port → PSoC USB CDC adapter (F2) | port header missing; core framing/session done |
| `i2cif.c` EZI2C register map | **dropped** — replaced by the COBS+CRC framed protocol (`framing.c`/`session.c`), one host at a time (protocol §1–§2) | nothing to port; confirm no consumer still needs I²C |
| `canif.c` CAN mailbox + ISR callbacks | out of v0 scope | nothing to port |
| `encoder.c` QuadDec tables | `encoder.h` port: raw counter read; quadrature decode stays adapter-side → keep hardware QuadDec counters | header pending; delta semantics differ (Q4) |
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
   headers, and Creator only ever sees the synced `..\src\` neighborhood.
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
  F2 adapter + adapter unit tests against mocked Creator APIs.*
- **Q2 — Missing port headers.** `link.h`, `motor.h`, `encoder.h`, `time.h`,
  `fault.h` exist only as the §4.1 design table; the sim implements those roles
  ad hoc in `adapters/sim/main.c`. Extract them so sim and PSoC bindings are
  symmetric and the seam is reviewable. *Lands in: a pre-F2 refactor bead (or
  early F2 slice); update mcu-firmware §4.1 bindings column.*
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
  check at F4 V5.*
- **Q5 — USB CDC link adapter.** Legacy polls `USBUART_GetChar/GetAll/PutString`
  and handles `IsConfigurationChanged` inline. New adapter must: ring-buffer RX
  bytes (ISR → superloop), honor the §1.3 byte-gap flush timing via the
  `time.h` port, and define TX behavior when the host is gone (NACK-free drop
  policy). Confirm USBFS component config (5 V op, CDC-only) matches what the
  new `.cydsn` will generate. *Lands in: F2 link adapter.*
- **Q6 — Init-order delta.** Legacy `main.c:55–83` starts NVRAM and link early;
  safety §3 freezes: clocks → pins (verify relay low) → PWM compare=1500 → PWM
  start → encoders → 1 kHz tick → **WDT enable** → NVRAM load → link up. F2's
  boot table must follow the spec, not the legacy order; the review checklist
  is safety §2/§3 (repo-plan F2 acceptance row). *Lands in: F2 `psoc_main.c`.*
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
  time adapter.*
- **Q9 — `.noinit` hard-fault marker + fault handlers.** Legacy has none
  (`assertion.c` is console-level). F2 must add a HardFault handler that writes
  the `.noinit` marker and loops until WDT reset (safety §2), plus the linker
  section for `.noinit` in the Creator project. Investigate Creator's
  `.cydwr`/linker-script hooks for a noinit section. *Lands in: F2 + F3 build
  report.*
- **Q10 — Sync-rule interaction with generated code.** The CI path check fails
  `.cydsn` path tokens resolving outside `src/`; generated code (`project.h`,
  component headers) lives in `firmware.cydsn/Generated_Source`, which Creator
  adds implicitly. Verify the check tolerates Creator's own generated include
  paths and that adapter `.c` files including `project.h` still pass the gate.
  **[assumed]** Creator adds `Generated_Source` automatically; confirm on the
  first Windows session (F3). *Lands in: F2/F3; extend
  `host/tests/test_sync_psoc_sources.py` if needed.*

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
  a representative `.cyprj`.

## 8. Suggested sequencing

1. Q2 (port-header extraction) — unblocks symmetric sim/PSoC bindings.
2. Q1 + Q5 + Q8 (nvm, link, time adapters) — the F2 core, testable against
   mocked Creator APIs.
3. Q3 + Q9 (WDT/DLVI/reset-cause, hard-fault marker) — safety-critical net-new.
4. Q4 + Q6 (encoder deltas, boot table) — completes the F2 boot/review checklist.
5. Q7 + Q10 — housekeeping verified during the first Windows/Creator session (F3).
