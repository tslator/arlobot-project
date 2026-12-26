# Runbook — Strip USBUART-sample cruft from `firmware.cydsn` (Creator session)

Bead: `arlobot-ah9` (human-gated per D11 — no Windows/Creator in the agent
environment). Audit basis: [omh-psoc5-cruft-audit.md](../reports/omh-psoc5-cruft-audit.md).
Design basis: [psoc5-adapter-mapping](../design/psoc5-adapter-mapping.md),
[mcu-firmware §4.1](../design/mcu-firmware.md).

**What this session achieves:** the imported Creator project descends from the
Cypress USBUART demo. Two pieces of that lineage must go:

1. The USBUART component's unused USB classes — **Audio, MSC, MIDI, HID** —
   which generate `USBUART_audio.*`, `USBUART_msc.*`, `USBUART_midi.*`,
   `USBUART_hid.*`. Only **CDC** (virtual COM port) is used (F2 host link).
2. The demo's SCB **UART** component (debug terminal, never called in this
   design): `UART.*`, `UART_BOOT.c`, `UART_INT.c`, `UART_PM.c`, `UART_IntClock.*`.

Two cleanups ride along: disable the closed a4r benchmark stub in `main.c`,
and resolve the orphaned `adapters/psoc_main.c`.

**What must NOT change:** USBUART CDC itself, the `EEPROM` component,
`Left/Right_QuadDec` + encoder pins + `Encoder_Clock`, `Left/Right_HB25_PWM`
+ enable pins + `PWM_Clock`, and all system files. These are the F2 adapter
components.

Target device: **CY8C5888LTI-LP097**. Tool: **PSoC Creator 4.4** (project last
saved with 4.4.0.80). No target hardware is required — this is a build-only
session.

---

## Hard rules (read first)

- **Never hand-edit `firmware.cyprj`, `TopDesign.cysch`, or `firmware.cydwr`
  in a text editor.** They are Creator-serialized (`.cysch` is binary; the
  `.cyprj` header forbids hand edits). All changes happen through the Creator
  GUI so the three files stay mutually consistent.
- **Never delete files under `Generated_Source/`, `codegentemp/`, `CortexM3/`,
  or `Export/` by hand.** They are regenerated output and are gitignored;
  hand-deletion changes nothing durable and can desynchronize the build.
- **Do not commit `Generated_Source/` or build intermediates.** They are
  gitignored; do not `git add -f` them.
- Touch **only** the two components named above. If Creator warns about
  anything else, stop and record the warning in the session notes rather than
  clicking through.

## Prerequisites

- [ ] Windows machine with **PSoC Creator 4.4** installed (4.4.0.80 or newer
      4.4 patch; PSoC 5LP device pack included).
- [ ] Git for Windows; a fresh clone (or `git pull`) of the arlobot repo.
- [ ] A dedicated branch, e.g. `git switch -c arlobot-ah9-psoc5-cruft`.
- [ ] No firmware flashing or board needed.

## Session steps

### 1. Baseline snapshot

1. Open `firmware/adapters/psoc5/arlobot.cywrk` in Creator (double-click in
   Explorer). Accept any "convert/upgrade" prompts only if Creator states the
   project format is older than 4.4 — it should not prompt.
2. Confirm the baseline state before touching anything:
   - **TopDesign.cysch** shows components: `USBUART`, `UART`, `EEPROM`,
     `Left_QuadDec`, `Right_QuadDec`, `Left_HB25_PWM`, `Right_HB25_PWM`,
     enable pins, encoder pins, clocks.
   - **Solution Explorer → Source Files** lists `..\..\..\core\*`,
     `..\..\..\gen\arlobot_codec.c`, `..\..\..\ports\*.h`, and `main.c`.
3. Baseline build: **Build → Clean “firmware"**, then **Build → Build firmware**
   (F7). Record in the session notes: error count (must be 0) and the full
   warning list (this is the comparison baseline — the post-change build must
   add no new warnings).
4. Baseline cruft presence (PowerShell, from `firmware/adapters/psoc5`):

   ```powershell
   Get-ChildItem firmware.cydsn\Generated_Source\PSoC5 |
     Where-Object { $_.Name -match 'audio|msc|midi|hid|^UART' } |
     Select-Object -ExpandProperty Name
   ```

   Expect ~12 files: `USBUART_audio.c/.h`, `USBUART_msc.c/.h`,
   `USBUART_midi.c/.h`, `USBUART_hid.c/.h`, `UART.c/.h`, `UART_BOOT.c`,
   `UART_INT.c`, `UART_PM.c`, `UART_IntClock.c/.h`. If this list is empty,
   the cruft was already removed — stop and reconcile with the bead before
   proceeding.

### 2. Reconfigure USBUART to CDC-only

1. In **TopDesign.cysch**, double-click the **USBUART** component to open the
   Component dialog. If it opens read-only, first right-click the component →
   **Unlock** (Creator sometimes locks imported components).
2. Go to the **Classes** tab (the tab listing USB class interfaces with
   checkboxes). Uncheck **Audio**, **MSC**, **MIDI**, and **HID**. Leave
   **CDC** checked. Leave **Vendor** as found (it is part of the base driver,
   not a demo class).
3. Check the **USB Settings** / **Device Description** tab still shows CDC
   endpoint buffers (TX/RX sizes as found — do not change them in this
   session).
4. Click **OK**. Creator marks the project dirty and schedules regeneration.

### 3. Delete the SCB UART component

1. In **TopDesign.cysch**, single-click the **UART** component and press
   **Delete** (or right-click → **Delete**). Confirm the prompt.
2. Open **Clock Finder / Clock List** (Tools menu or the clock icon) and
   confirm `UART_IntClock` is gone from the UDB/derived clock list. If an
   orphan `UART_IntClock` remains, delete it there.
3. Open **Pin Editor** (TopDesign → Pin Editor) and note any pin that was
   assigned to the UART SCB; it should now show as free/unassigned. Do not
   reassign pins in this session.

### 4. Regenerate and rebuild

1. **Build → Clean “firmware”**.
2. **Build → Build firmware** (F7). Creator regenerates
   `Generated_Source/PSoC5` from the edited `.cysch`.
3. Build result must be **0 errors** and **no new warnings** versus the
   §1.3 baseline. (The core/gen sources compile in this build — any error
   there means the project was disturbed beyond the two components; stop and
   roll back.)

### 5. Verify the cruft is gone

1. Re-run the §1.4 PowerShell check. **Expected result: empty.**
2. Open `Generated_Source/PSoC5/project.h` and confirm no `#include` lines
   reference `UART.h`, `UART_BOOT.h`, `USBUART_audio.h`, `USBUART_msc.h`,
   `USBUART_midi.h`, or `USBUART_hid.h`.
3. Confirm the F2 components' generated files are still present:
   `USBUART_cdc.c`, `EEPROM.c`, `cy_em_eeprom.c`, `Left_QuadDec.c`,
   `Right_QuadDec.c`, `Left_HB25_PWM.c`, `Right_HB25_PWM.c`, `PWM_Clock.c`,
   `Encoder_Clock.c`.

### 6. Disable the a4r benchmark stub in `main.c`

In `firmware.cydsn/main.c`, change:

```c
#define ARLO_SINCOS_BENCH 1
```

to `0`. (The a4r measurement is closed and reported in
[a4r-sincos-psoc5-timing.md](../reports/a4r-sincos-psoc5-timing.md); the
harness files under `adapters/` stay for reproducibility.) This is a plain
text edit — `main.c` is ordinary source, not Creator-serialized.

### 7. Resolve the orphaned `adapters/psoc_main.c`

`adapters/psoc_main.c` is not in the Creator source set and its header
comment still describes the retired sync-manifest flow. Pick **one**:

- **Option A (preferred, minimal):** keep the file for F2, and edit only its
  stale header comment to describe the direct-path build model (see
  `firmware/adapters/psoc5/README.md`). No Creator change. F2 adopts it as
  the boot translation unit in its own bead.
- **Option B:** delete the file and note the deletion in the commit message.

Do **not** wire `psoc_main.c` into the project in this session — two `main()`
definitions would break the build, and the boot-table work is F2 scope.

### 8. Final build and diff review

1. **Build → Clean**, **Build → Build**: 0 errors, warnings ≤ baseline.
2. Close Creator (save all when prompted).
3. `git status` — the expected changed-file set is:
   - `firmware.cydsn/TopDesign/TopDesign.cysch`
   - `firmware.cydsn/firmware.cydwr`
   - `firmware.cydsn/firmware.cyprj`
   - `firmware.cydsn/main.c`
   - `adapters/psoc_main.c` (Option A edit or deletion) — optional
   - possibly `firmware.cydsn/firmware.cycdx` or `.cyfit` if Creator
     re-stamped them — include them if changed.
   Anything else (especially anything under `Generated_Source/`) means the
   gitignore was bypassed — unstage it.

### 9. Commit and hand back

```bash
git add firmware/adapters/psoc5
git commit -m "chore(psoc5): strip USBUART demo cruft (audio/msc/midi/hid classes, SCB UART) (arlobot-ah9)"
git push
```

Then, from any environment: `bd close arlobot-ah9 --reason "<session date,
verification evidence>"` and mark §2 of the audit report done.

### 10. Rollback (if anything fails)

```bash
git restore firmware/adapters/psoc5
```

then reopen the workspace, **Clean**, **Build**, and confirm the §1.4 baseline
list returns. No other cleanup is needed because generated trees are
gitignored and regenerable.

---

## Verification criteria (all must hold to call the session done)

| # | Criterion | How checked |
|---|---|---|
| V1 | No cruft files regenerate | §5.1 PowerShell filter returns empty after clean rebuild |
| V2 | `project.h` references no removed headers | §5.2 manual read |
| V3 | F2 components intact | §5.3 file presence check |
| V4 | Clean build, 0 errors, no new warnings vs baseline | Creator build output vs §1.3 |
| V5 | USBUART component shows CDC-only classes | Component dialog screenshot or notes |
| V6 | UART component and `UART_IntClock` absent | TopDesign + Clock List inspection |
| V7 | `ARLO_SINCOS_BENCH` is 0 in `main.c` | text search |
| V8 | `psoc_main.c` adopted or deleted, no stale sync-manifest claim | file content |
| V9 | Commit contains only the expected tracked files | `git show --stat` |
| V10 | Linux-side gate still green after pull | `tools/ci.sh` (Creator output is gitignored, so this mainly guards the `main.c`/`psoc_main.c` edits) |

## Session checklist

- [ ] Branch created; Creator 4.4 opened `arlobot.cywrk` without conversion prompts
- [ ] Baseline build: 0 errors; warning list recorded
- [ ] Baseline cruft list captured (~12 files)
- [ ] USBUART: Audio/MSC/MIDI/HID unchecked, CDC kept
- [ ] UART SCB component deleted; `UART_IntClock` gone from Clock List
- [ ] Clean + rebuild: 0 errors, no new warnings
- [ ] Cruft file filter returns empty
- [ ] `project.h` clean of removed headers
- [ ] F2 component files present (CDC, EEPROM, QuadDec ×2, PWM ×2, clocks)
- [ ] `ARLO_SINCOS_BENCH` set to 0
- [ ] `psoc_main.c` resolved (Option A or B)
- [ ] `git status` shows only expected files; nothing from `Generated_Source/`
- [ ] Committed and pushed with `arlobot-ah9` in the message
- [ ] `arlobot-ah9` closed with session evidence; audit report §2 marked done
