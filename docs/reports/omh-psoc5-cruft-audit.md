# OMH — `firmware.cydsn` USBUART-sample cruft audit vs. the F2 design

Status: **DONE** (audited and executed 2026-12-26). The Creator-gated work
(no Windows/Creator in the agent environment, decision D11) was executed
by the maintainer and landed as commit `972515f`; see §2 for evidence and
the one deviation (orphan `UART_IntClock` group in `.cydwr`) — since
resolved: the maintainer removed it in the 2026-12-27 Creator session
(commit `337a0d0`, `arlobot-0ck` closed), build successful.

> **Amendment (2026-12-26, same day):** the maintainer confirmed — and this
> report re-verified — that the USBUART class sources **cannot be suppressed**
> by component configuration: the component always generates them. They are
> `#ifdef`-disabled and not linked into the image (link-map evidence in §2).
> The class-file rows below were therefore re-classified from REMOVE to
> ACCEPT-AS-ARTIFACT; the only component removal left is the SCB UART.

> **Amendment (2026-12-27, `arlobot-4uj`):** the 2026-12-26 `psoc_main.c`
> decision below is **superseded**: the boot translation unit now lives at
> `adapters/psoc_main.c` (the original Option A) and `firmware.cydsn/main.c`
> was folded into it and deleted. The two-`main()` trap is removed the other
> way round — exactly one entry-point TU exists and no `main.c` remains in
> the psoc5 tree. The `.cyprj` references `..\adapters\psoc_main.c` and
> `..\adapters` is on the include path. §0 describes the pre-rewire state
> and is kept as the audit record.

Bead: `arlobot-omh`. Design basis: [mcu-firmware §4.1/§9](../design/mcu-firmware.md),
[psoc5-adapter-mapping](../design/psoc5-adapter-mapping.md) (F2 = CDC UART,
EEPROM nvm, PWM/encoder/timer, WDT/LVD adapters + boot table).

## 0. Premise check — the `.cyprj` rewire is in place

Verified at HEAD (commit 559c1c7, `arlobot-xho`) in
`firmware/adapters/psoc5/firmware.cydsn/firmware.cyprj`:

- Source Files reference the canonical roots only: `..\..\..\core\*`
  (app, caltab, config, dbc.h, framing, modectl, nvmcore, odom, pid,
  safety, session — 12 pairs), `..\..\..\gen\arlobot_codec.{c,h}`,
  `..\..\..\ports\{encoder,fault,link,motor,nvm,time}.h`, plus the local
  `main.c` stub. No `..\src\` or vendored-copy references remain.
- "Additional Include Directories" = `..\..\..\core;..\..\..\gen;..\..\..\ports`
  for all three toolchains (GCC/ARM/IAR) in both Debug and Release.
- Every referenced path resolves against the working tree (source-set parity).
- `Generated_Source/`, `codegentemp/`, `CortexM3/`, `Export/` are gitignored
  (Creator-regenerated); the tracked project state is `.cyprj`, `.cydwr`,
  `TopDesign.cysch`, `cyapicallbacks.h`, `main.c`.

## 1. Component inventory and verdicts

Derived from the `.cyprj` generated-file manifest and `Generated_Source/PSoC5`
(144 files). The imported project descends from the Cypress USBUART demo;
the demo's extra USB classes and its debug SCB UART are the cruft.

| Component | Generated evidence | F2 role | Verdict |
|---|---|---|---|
| `USBUART` (CDC) | `USBUART.c`, `_cdc.*`, `_drv.c`, `_std.c`, `_cls.c`, `_vnd.c`, `_descr.c`, `_episr.c`, `_pm.c`, `_boot.c`, `_Dm/_Dp` | host link (link port binding) | **KEEP** — verify class state per §2 (no reconfiguration possible or needed) |
| `USBUART` Audio class | `USBUART_audio.c/.h` | none | **ACCEPT-AS-ARTIFACT** — files always generated; `USBUART_ENABLE_AUDIO_CLASS` is undefined, so the body compiles to nothing |
| `USBUART` MSC class | `USBUART_msc.c/.h` | none | **ACCEPT-AS-ARTIFACT** — `USBUART_ENABLE_MSC_CLASS (0u)`; not compiled |
| `USBUART` MIDI class | `USBUART_midi.c/.h` | none | **ACCEPT-AS-ARTIFACT** — `USBUART_ENABLE_MIDI_CLASS (0u)`; not compiled |
| `USBUART` HID class | `USBUART_hid.c/.h` | none | **ACCEPT-AS-ARTIFACT (watch)** — `USBUART_ENABLE_HID_CLASS` is defined, so the code *compiles*; link map shows zero HID symbols today, but re-check the map once F2 links the CDC adapter (the class dispatcher could pull it in) |
| `UART` (SCB, demo debug terminal) | `UART.c/.h`, `UART_BOOT.c`, `UART_INT.c`, `UART_PM.c`, `UART_IntClock.*` | none — F2 link is USB CDC only; the legacy design also never called it ([adapter-mapping §1](../design/psoc5-adapter-mapping.md)) | **REMOVE** (component + `UART_IntClock`) |
| `EEPROM` | `EEPROM.c/.h`, `cy_em_eeprom.c/.h` | nvm port binding (F2 `nvm_eeprom` adapter, geometry 2048 B / 16 B rows per `ports/nvm.h`) | **KEEP** |
| `Left/Right_QuadDec` (+`_Cnt16`, `_INT`, `_PM`, `_PVT`, `_isr`) | full set present | encoder port binding | **KEEP** |
| `Left/Right_Encoder_A/B` pins, `Encoder_Clock` | present | encoder inputs + timebase | **KEEP** |
| `Left/Right_HB25_PWM` (+`_Pin`, `_PM`), `*_HB25_Enable_Pin`, `PWM_Clock` | present | motor port binding (PWM + relay/enable) | **KEEP** |
| System (CyLib, cyPm, CyFlash, CySpc, CyDmac, Cm3Start, cyfitter_cfg, CMSIS, linker scripts, `project.h`) | present | boot/platform | **KEEP** |

No other demo cruft remains: the earlier import already dropped the
freesoc-only CAN, EZI2C_Slave, LED, Diag/Test/Mainloop pins, Status_Reg_1,
and I2C pins (compare the legacy inventory in
[adapter-mapping §1](../design/psoc5-adapter-mapping.md) — none of those
components exist in `firmware.cydsn`).

## 2. Creator-gated actions (follow-up bead)

> Full step-by-step session guide with verification criteria and checklist:
> [psoc5-creator-cruft-removal.md](../runbooks/psoc5-creator-cruft-removal.md)
> (bead `arlobot-ah9`).

Per the maintainer finding (2026-12-26), the USBUART class sources are
**always generated** by the component and cannot be suppressed by
configuration. They are inert: the class bodies sit behind
`#if defined(USBUART_ENABLE_AUDIO_CLASS)` / `#if (USBUART_ENABLE_MSC_CLASS)`
/ MIDI equivalents, and the link map contains no class symbols. So the
class files are **not** a removal target — the session verifies their
inert state instead. The one real component removal is the SCB UART:

1. Open `firmware.cydsn` in PSoC Creator 4.4.
2. Record the USBUART class macro state from `Generated_Source/PSoC5/USBUART.h`
   (Audio undefined, MSC `(0u)`, MIDI `(0u)`, HID defined — see §1 watch note).
3. Select the **UART** SCB component → Delete (removes `UART.*`,
   `UART_BOOT.c`, `UART_INT.c`, `UART_PM.c`, and the `UART_IntClock`
   clock). Confirm nothing in the regenerated tree references `UART_`.
4. Clean rebuild: 0 errors, no new warnings; confirm no `^UART` files remain
   in `Generated_Source/PSoC5` (the `USBUART_*` class files remaining is
   expected), and the link map contains no `USBUART_(audio|msc|midi|hid)`
   or `UART_*` symbols.
5. Flash smoke test on the target (maintainer workflow).
6. Commit the updated `.cysch`, `.cydwr`, `.cyprj` together.

**Session evidence (2026-12-26):** build and flash steps executed
successfully on a separate Windows machine (separate checkout; build
output not available in this repo environment — maintainer-reported).
The session landed as commit `972515f` ("fix(firmware): disable
arlo_sincos_bench…"), which verifies in this checkout as:

- `.cyprj`: `UART` component and `UART_IntClock` entries removed
  (zero non-USBUART `UART*` references remain); `.cysch` re-stamped.
- `main.c`: `ARLO_SINCOS_BENCH` set to `0`.

**One deviation:** `.cydwr` was not modified by the session — it still
contains the orphan `UART_IntClock` clock group (netlist
`\UART:IntClock\`, 921.6 kHz from MASTER_CLK). The build and flash
succeeded, so the entry is inert metadata, but the Clock List state
(runbook V2) was not confirmed. Tracked as follow-up bead `arlobot-0ck`:
next Creator session, open the Clock List and remove `UART_IntClock`
if it is still listed, then save (Creator re-stamps `.cydwr`).

## 3. Gaps and adjacent findings (not cruft)

- **WDT/LVD absent — expected.** No WDT component and no LVD/DLVI
  configuration exists (`.cydwr` System3 has only the crystal watchdog
  reference level). This matches [adapter-mapping §2](../design/psoc5-adapter-mapping.md):
  the safety-v0 watchdog/low-voltage work is net-new F2 work, not sample cruft.
- **`main.c` a4r bench — RESOLVED 2026-12-26.** `ARLO_SINCOS_BENCH` was
  `1` in `firmware.cydsn/main.c` (the a4r harness, reported in
  [a4r-sincos-psoc5-timing.md](a4r-sincos-psoc5-timing.md)). Set to `0`
  in commit `972515f`; the harness files under `adapters/` remain for
  reproducibility.
- **`adapters/psoc_main.c` orphan — RESOLVED 2026-12-26 (deleted).**
  It was a fossil of the retired sync-pipeline design (a placeholder
  `main()` for the never-built `src/` sync tree) and was never in the
  Creator source set. Superseded decision (maintainer, 2026-12-26):
  rather than keeping it as F2's boot TU (original Option A), it is
  **deleted** — `firmware.cydsn/main.c` is on the `core` include path
  and becomes the boot translation unit directly: include `app.h`,
  bind the `adapters/` port adapters, and drive
  `arlo_app_init`/`arlo_app_step` exactly like the sim's
  `adapters/sim/main.c` reference shell. This removes the future
  two-`main()` trap. *(Superseded 2026-12-27 — see the amendment above.)*

## 4. Evidence

- `firmware.cyprj` source manifest + include dirs: lines with
  `persistent="..\..\..\core\..."`, `..\..\..\gen\...`, `..\..\..\ports\...`
  and `Additional Include Directories` name_val_pairs (Debug/Release × 3 toolchains).
- Class-file presence (expected, not removable):
  `Generated_Source/PSoC5/USBUART_{audio,msc,midi,hid}.{c,h}` (untracked;
  regenerated output).
- Class-inertness (confirms the maintainer finding):
  - `USBUART_audio.c:23` — `#if defined(USBUART_ENABLE_AUDIO_CLASS)`; that
    macro is defined nowhere in the generated tree → body compiles to nothing.
  - `USBUART.h:50–51` — `USBUART_ENABLE_MIDI_CLASS (0u)`,
    `USBUART_ENABLE_MSC_CLASS (0u)` → not compiled.
  - `USBUART.h:58` — `USBUART_ENABLE_HID_CLASS` defined (empty) → HID code
    *does* compile; see the §1 watch note.
  - Link map `CortexM3/ARM_GCC_541/Debug/firmware.map`: zero matches for
    `USBUART_(audio|msc|midi|hid)` symbols → nothing class-related is linked
    into the image.
- SCB UART cruft (removal target): `Generated_Source/PSoC5/UART*.{c,h}`
  (untracked; regenerated output).
- `.gitignore`: `firmware.cydsn/Generated_Source/` excluded.
- Maintainer-reported (2026-12-26, separate Windows machine, separate
  checkout): Creator build and flash steps completed successfully. Build
  output is not present in this repo environment; treat as reported, not
  independently verified here.
