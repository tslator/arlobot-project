# Runbook — PSoC 5LP Creator session: remove SCB UART cruft + verify USBUART class artifacts

Bead: `arlobot-ah9` (human-gated per D11 — no Windows/Creator in the agent
environment). Audit basis: [omh-psoc5-cruft-audit.md](../reports/omh-psoc5-cruft-audit.md).
Design basis: [psoc5-adapter-mapping](../design/psoc5-adapter-mapping.md),
[mcu-firmware §4.1](../design/mcu-firmware.md).

**Session status (2026-12-26): EXECUTED.** The maintainer ran the session
on a separate Windows machine; build and flash succeeded, and the changes
landed as commit `972515f` (`.cyprj`/`.cysch` UART component removed,
`ARLO_SINCOS_BENCH` → 0). One deviation from V2: `.cydwr` still carries an
orphan `UART_IntClock` clock group (inert — build and flash passed); a
follow-up bead tracks removing it via the Creator Clock List on the next
session. This runbook remains the authoritative procedure for that
follow-up and any re-run.

> **Follow-up closed (2026-12-27, `arlobot-0ck`):** the maintainer's next
> Creator session removed the orphan `UART_IntClock` clock group (commit
> `337a0d0`); build successful. V2 is now fully satisfied.

> **Superseded (2026-12-27, `arlobot-4uj`):** the boot translation unit
> moved. `firmware.cydsn/main.c` was folded into `adapters/psoc_main.c`
> and deleted; the `.cyprj` now references `..\adapters\psoc_main.c` and
> `..\adapters` is on the include path. §6 and §7 below describe the
> 2026-12-26 state and are kept as the executed-session record; on any
> re-run the `ARLO_SINCOS_BENCH` toggle lives in `adapters/psoc_main.c`
> and `psoc_main.c` is expected **present** (it is the entry point).

## Scope — what this session does and does not do

**Does:**

1. **Delete the demo SCB `UART` component** (the USBUART-sample debug
   terminal, never called in this design). This removes `UART.*`,
   `UART_BOOT.c`, `UART_INT.c`, `UART_PM.c`, and the `UART_IntClock` clock.
2. **Verify** the USBUART class artifacts (`USBUART_audio/msc/midi/hid.*`)
   are in their inert state (see below) and record the evidence.
3. Disable the closed a4r benchmark stub in `main.c`
   (`ARLO_SINCOS_BENCH` → `0`).
4. Confirm the retired `adapters/psoc_main.c` placeholder stays deleted (see §7).

**Does not — and cannot — remove the USBUART class files.** The USBUART
component always generates all four class source pairs; component
configuration cannot suppress them (maintainer finding, 2026-12-26,
re-verified against the generated tree). They are inert:

| Class file pair | Guard macro in `USBUART.h` | Effect |
|---|---|---|
| `USBUART_audio.*` | `USBUART_ENABLE_AUDIO_CLASS` — **not defined** | body compiles to nothing |
| `USBUART_msc.*` | `USBUART_ENABLE_MSC_CLASS (0u)` | not compiled |
| `USBUART_midi.*` | `USBUART_ENABLE_MIDI_CLASS (0u)` | not compiled |
| `USBUART_hid.*` | `USBUART_ENABLE_HID_CLASS` — **defined (empty)** | **compiles**; link map shows zero HID symbols today. **Watch item:** re-check the map after F2 links the CDC adapter — the class dispatcher could pull HID code in. |

**Must NOT change:** USBUART itself, `EEPROM`, `Left/Right_QuadDec` +
encoder pins + `Encoder_Clock`, `Left/Right_HB25_PWM` + enable pins +
`PWM_Clock`, all system files. These are the F2 adapter components.

Target device: **CY8C5888LTI-LP097**. Tool: **PSoC Creator 4.4** (project
last saved with 4.4.0.80). Flash step needs a board + programmer
(KitProg/MiniProg3, SWD).

---

## Hard rules (read first)

- **Never hand-edit `firmware.cyprj`, `TopDesign.cysch`, or `firmware.cydwr`
  in a text editor.** They are Creator-serialized (`.cysch` is binary; the
  `.cyprj` header forbids hand edits). All project changes go through the
  Creator GUI so the three files stay mutually consistent.
- **Never delete files under `Generated_Source/`, `codegentemp/`, `CortexM3/`,
  or `Export/` by hand.** Regenerated output, gitignored; hand-deletion
  changes nothing durable and can desynchronize the build.
- **Do not commit `Generated_Source/` or build intermediates.** They are
  gitignored; do not `git add -f` them.
- Touch **only** the `UART` component. If Creator warns about anything else,
  stop and record the warning in the session notes rather than clicking
  through.

## Prerequisites

- [ ] Windows machine with **PSoC Creator 4.4** (4.4.0.80 or newer 4.4 patch).
- [ ] Git for Windows; fresh clone or `git pull` of the arlobot repo.
- [ ] Dedicated branch: `git switch -c arlobot-ah9-psoc5-cruft`.
- [ ] For the flash step: CY8C5888LTI-LP097 board + SWD programmer + USB cable.

## Session steps

### 1. Baseline snapshot

1. Open `firmware/adapters/psoc5/arlobot.cywrk` in Creator. Do not accept
   any project-format conversion prompts (project is already 4.4).
2. Confirm baseline state:
   - **TopDesign.cysch** shows: `USBUART`, `UART`, `EEPROM`,
     `Left/Right_QuadDec`, `Left/Right_HB25_PWM`, enable + encoder pins.
   - **Solution Explorer → Source Files**: `..\..\..\core\*`,
     `..\..\..\gen\arlobot_codec.c`, `..\..\..\ports\*.h`, `main.c`.
3. Baseline build: **Build → Clean "firmware"**, then **Build → Build
   firmware** (F7). Record error count (0) and the full warning list —
   the post-change build must add no new warnings.
4. Baseline UART-cruft presence (PowerShell, from `firmware/adapters/psoc5`):

   ```powershell
   Get-ChildItem firmware.cydsn\Generated_Source\PSoC5 |
     Where-Object { $_.Name -match '^UART' } |
     Select-Object -ExpandProperty Name
   ```

   Expect: `UART.c`, `UART.h`, `UART_BOOT.c`, `UART_INT.c`, `UART_PM.c`,
   `UART_IntClock.c`, `UART_IntClock.h`. Empty result = already removed;
   stop and reconcile with the bead before proceeding.
5. Record the USBUART class macro state — open
   `firmware.cydsn\Generated_Source\PSoC5\USBUART.h` and note the "Initial
   Parameter Constants" block:

   ```powershell
   Select-String -Path firmware.cydsn\Generated_Source\PSoC5\USBUART.h `
     -Pattern 'ENABLE_(AUDIO|MSC|MIDI|HID)_CLASS'
   ```

   Expected: `MIDI (0u)`, `MSC (0u)`, `HID` defined-empty, `AUDIO` absent.
   If a class macro is *enabled* differently from this, stop and record it.

### 2. Delete the SCB UART component

1. In **TopDesign.cysch**, single-click the **UART** component and press
   **Delete** (or right-click → **Delete**). Confirm the prompt. If the
   component is locked: right-click → **Unlock** first.
2. Open the **Clock List / Clock Finder** and confirm `UART_IntClock` is
   gone from the UDB/derived clocks. If an orphan remains, delete it there.
3. Open **TopDesign → Pin Editor**: the SCB UART's pins should now show
   unassigned. Do not reassign any pins in this session.

### 3. Regenerate and rebuild

1. **Build → Clean "firmware"**, then **Build → Build firmware**.
2. Result: **0 errors**, no new warnings vs §1.3. (The `core`/`gen` sources
   compile in this build — an error there means the project was disturbed
   beyond the UART component; roll back.)

### 4. Verify

1. UART files gone:

   ```powershell
   Get-ChildItem firmware.cydsn\Generated_Source\PSoC5 |
     Where-Object { $_.Name -match '^UART' }
   ```

   **Expected: empty.**
2. Class files still present — **this is expected and correct** (they
   cannot be suppressed):

   ```powershell
   Get-ChildItem firmware.cydsn\Generated_Source\PSoC5 |
     Where-Object { $_.Name -match 'USBUART_(audio|msc|midi|hid)' } |
     Select-Object -ExpandProperty Name
   ```

   Expect the 8 `USBUART_{audio,msc,midi,hid}.{c,h}` files.
3. Nothing class-related or UART-related is linked — check the linker map:

   ```powershell
   Select-String -Path firmware.cydsn\CortexM3\ARM_GCC_541\Debug\firmware.map `
     -Pattern 'USBUART_(audio|msc|midi|hid)|UART_BOOT|UART_INT|UART_PM|UART_IntClock'
   ```

   **Expected: no matches.** (Reference: the pre-change map in the main
   checkout already shows zero class symbols; the current stub build links
   no USBUART code at all.)
4. `Generated_Source/PSoC5/project.h` contains no `#include` of `UART.h` or
   the class headers.
5. F2 components intact: `USBUART_cdc.c`, `EEPROM.c`, `cy_em_eeprom.c`,
   `Left_QuadDec.c`, `Right_QuadDec.c`, `Left_HB25_PWM.c`,
   `Right_HB25_PWM.c`, `PWM_Clock.c`, `Encoder_Clock.c` all present.

### 5. Flash smoke test (with board attached)

1. **Debug → program** (F5/Program) to flash the Debug image to the
   CY8C5888LTI-LP097.
2. Confirm: programming completes without errors; board boots (with
   `ARLO_SINCOS_BENCH` still 1 at this point, the a4r bench runs at startup —
   live-watch `arlo_bench` in the debugger and confirm
   `arlo_bench.ready == 0xA4B7C0DE`, per the a4r report).
3. If step 2 passes, proceed to §6 to disable the bench, rebuild, and
   re-flash once more.

### 6. Disable the a4r benchmark stub in `main.c`

In `firmware.cydsn/main.c`, change `#define ARLO_SINCOS_BENCH 1` to `0`.
The a4r measurement is closed and reported
([a4r-sincos-psoc5-timing.md](../reports/a4r-sincos-psoc5-timing.md)); the
harness files under `adapters/` stay for reproducibility. `main.c` is
ordinary source — a plain text edit is fine here.

### 7. `adapters/psoc_main.c` — resolved (deleted)

This placeholder was a fossil of the retired sync-pipeline design and was
never in the Creator source set. Decision (maintainer, 2026-12-26):
**deleted** outright. `firmware.cydsn/main.c` is the boot translation
unit: F2 includes `app.h` there (it is on the include path), binds the
`adapters/` port adapters, and drives `arlo_app_init`/`arlo_app_step`
like the sim's `adapters/sim/main.c` reference shell. Nothing to do in
this session beyond confirming the file is gone.

### 8. Final build + diff review

1. **Clean** + **Build**: 0 errors, warnings ≤ baseline. Re-flash if you
   want the shipped image to be the bench-off build.
2. Close Creator (save all).
3. `git status` — expected changed-file set:
   - `firmware.cydsn/TopDesign/TopDesign.cysch`
   - `firmware.cydsn/firmware.cydwr`
   - `firmware.cydsn/firmware.cyprj`
   - `firmware.cydsn/main.c`
   - `adapters/psoc_main.c` deletion (already landed separately) — optional
   - possibly `firmware.cydsn/firmware.cycdx` / `.cyfit` if re-stamped
   Anything under `Generated_Source/` in the status means the gitignore was
   bypassed — unstage it.

### 9. Commit and hand back

```bash
git add firmware/adapters/psoc5
git commit -m "chore(psoc5): remove demo SCB UART component; verify USBUART class artifacts inert (arlobot-ah9)"
git push
```

Then: `bd close arlobot-ah9 --reason "<session date + V1–V10 evidence>"`
and mark §2 of the audit report done.

### 10. Rollback (if anything fails)

```bash
git restore firmware/adapters/psoc5
```

Reopen the workspace, **Clean**, **Build**, and confirm the §1.4 baseline
UART list returns. No other cleanup needed — generated trees are gitignored
and regenerable.

---

## Verification criteria (all must hold to call the session done)

| # | Criterion | How checked |
|---|---|---|
| V1 | `UART.*`, `UART_BOOT/INT/PM`, `UART_IntClock.*` gone after clean rebuild | §4.1 filter empty |
| V2 | `UART_IntClock` absent from Clock List; UART pins unassigned | §2.2–2.3 |
| V3 | USBUART class files present (expected) with inert macro state: Audio undefined, MSC `(0u)`, MIDI `(0u)`; HID state recorded | §1.5 + §4.2 |
| V4 | Link map contains no `USBUART_(audio\|msc\|midi\|hid)` / `UART_*` symbols | §4.3 |
| V5 | `project.h` references no removed headers | §4.4 |
| V6 | F2 component files intact | §4.5 |
| V7 | Clean build: 0 errors, no new warnings vs baseline | §3.2 |
| V8 | Flash succeeds; board boots (bench readback OK while bench still on) | §5 |
| V9 | `ARLO_SINCOS_BENCH` is 0 in `main.c`; `psoc_main.c` stays deleted | §6–§7 |
| V10 | Commit contains only the expected tracked files; Linux-side `tools/ci.sh` green after pull | §8.3, §9 |

**Standing watch item (not a gate for this session):** after F2 links the
CDC adapter, re-run the V4 map check — `USBUART_ENABLE_HID_CLASS` is
defined, so HID code compiles and could be pulled in by the class
dispatcher once USBUART symbols are referenced.

## Session checklist

- [ ] Branch created; Creator 4.4 opened `arlobot.cywrk` with no conversion prompts
- [ ] Baseline build: 0 errors; warning list recorded
- [ ] Baseline UART file list captured (7 files)
- [ ] USBUART class macro state recorded (Audio absent, MSC/MIDI `(0u)`, HID defined-empty)
- [ ] UART SCB component deleted; `UART_IntClock` gone from Clock List; pins free
- [ ] Clean + rebuild: 0 errors, no new warnings
- [ ] `^UART` file filter returns empty
- [ ] Class files present (8) — expected, not deleted
- [ ] Link map: no class / UART symbols
- [ ] `project.h` clean of removed headers
- [ ] F2 component files present (CDC, EEPROM, QuadDec ×2, PWM ×2, clocks)
- [ ] Flash smoke test passed (board boots; bench readback valid if bench still on)
- [ ] `ARLO_SINCOS_BENCH` set to 0
- [ ] `psoc_main.c` confirmed absent (deleted 2026-12-26; must not return)
- [ ] `git status` shows only expected files; nothing from `Generated_Source/`
- [ ] Committed and pushed with `arlobot-ah9` in the message
- [ ] `arlobot-ah9` closed with V1–V10 evidence; audit report §2 marked done
