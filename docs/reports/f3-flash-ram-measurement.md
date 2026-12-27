# F3 — PSoC 5LP flash/RAM measurement: boot-infrastructure **floor** only

Status: **MEASURED — FLOOR ONLY** (Creator build 2026-12-27, map-file
analysis 2026-12-27). This is **not** the real firmware budget: the built
image is a boot stub — `main` is a 4-byte function and the entire arlobot
core was linker-eliminated (zero `arlo_*` symbols in placed output
sections, evidence in §3). The figures below are the first recorded
numbers for [mcu-firmware §9 D2](../design/mcu-firmware.md), which
previously recorded that **no frozen budget exists**. The real budget
measurement is gated on F2 `psoc_main` wiring (§5).

Bead: `arlobot-7ms`. Design basis: [mcu-firmware §7/§9 D2](../design/mcu-firmware.md).

## 1. Artifacts and provenance

| Item | Value |
| --- | --- |
| `firmware.elf` | `firmware/adapters/psoc5/docs/firmware.elf` — sha256 `b74581ebeb5a9258768fec7d3fc444bd87a5a22ab6042f09d43a4ae7a2d211ff` |
| `firmware.map` | `firmware/adapters/psoc5/docs/firmware.map` — sha256 `45e6ed1737d352d6e7022dc5f19ba5a4c3e0bee8608ef65178f3f5e2648f1fcd` |
| Build operator | Tim Slator (owner report; not derivable from the map) |
| Build date | 2026-12-27 (owner report) |
| Verification | hashes and every figure below re-derived independently from the map file by the worker agent, 2026-12-27 |

### Toolchain identity (from map paths and `Memory Configuration`)

| Item | Value |
| --- | --- |
| IDE | PSoC Creator 4.4 (`…/cypress/psoc creator/4.4/…`) |
| Compiler | ARM GCC 5.4.1 (`ARM_GCC_541`, `arm-none-eabi`) |
| C library | newlib-nano (`libg_nano.a` / `libc_nano.a` linked) |
| Build config | **Debug** (`.\CortexM3\ARM_GCC_541\Debug\`) — not the Release config a flight image would use |
| Target | CY8C5888LTI-LP097 (Cortex-M3, PSoC 5LP; owner report — the map names regions, not the part) |
| `rom` region | origin `0x00000000`, length `0x40000` = 256 KB flash |
| `ram` region | origin `0x1fff8000`, length `0x10000` = 64 KB SRAM |

## 2. Measured figures

### Flash (load image in `rom`)

| Output section | Address | Size |
| --- | --- | --- |
| `.text` (incl. `.romvectors` 0x10, `Reset`, crt0/crtbegin glue, `main`, `cyfitter_cfg`, `Cm3Start`, `CyBootAsmGnu`, newlib `errno`/`init`/`memcpy`/`memset`) | `0x00000000` | `0x44e` = 1,102 B |
| `.eh_frame` | `0x00000450` | `0x4` = 4 B |
| `.ARM.exidx` | `0x00000454` | 0 B (`__exidx_start == __exidx_end`) |
| `.rodata` (incl. `.init`/`.fini`/`.init_array`/`.fini_array`, the `__cy_regions` init table, alignment fill) | `0x00000454` | `0x74` = 116 B |
| `.data` init image (LMA; VMA in RAM) | `0x000004c8` | `0x68` = 104 B |
| **Load image end** | **`0x00000530`** | **1,328 B = 0.51 % of 256 KB** |

The `.cymetadata` sections (config ECC `0x908`, customer NVL, WOT, flash
protect, meta) place in the NVL address space (`0x80000000`/`0x9xxxxxxx`),
not in application flash, and are excluded from the figure above.

### RAM (`ram` region + reserved stack)

| Output section | Address | Size |
| --- | --- | --- |
| `.ramvectors` (Cm3Start `CyRamVectors`) | `0x1fff8000` | `0xc0` = 192 B |
| `.noinit` (`CyResetStatus`) | `0x1fff80c0` | `0x1` = 1 B |
| `.data` (dominated by newlib `_impure_data` 0x60) | `0x1fff80c8` | `0x68` = 104 B |
| `.bss` (crtbegin only) | `0x1fff8130` | `0x20` = 32 B |
| static span to `_end` (`0x1fff8150`, incl. 7 B alignment padding) | — | `0x150` = 336 B |
| `.heap` (Creator default) | `0x1fff8150` | `0x80` = 128 B |
| `.stack` (Creator default, top of RAM) | `0x20007800` | `0x800` = 2,048 B |
| **Total footprint** (static span `0x1d0` + heap + stack) | — | **2,512 B = 3.8 % of 64 KB** |

Stack (2,048 B) dominates the RAM footprint; every static data section
combined is 336 B.

## 3. Why this is a floor, not the firmware budget

The linker's discarded-input-sections table shows the arlobot core was
compiled and offered to the link but **entirely dead-code-eliminated**:

- 161 `arlo_*` entries appear in the discarded region of the map (TUs
  `app`, `caltab`, `config`, `framing`, `modectl`, `nvmcore`, `odom`,
  `pid`, `safety`, `session`, `arlobot_codec`, `sincos_bench`); **zero**
  `arlo_*` symbols appear in any placed output section.
- `.text.main` is `0x4` bytes: `adapters/psoc_main.c` is still the bare
  boot stub (`CyGlobalIntEnable` + empty `for(;;)`; `ARLO_SINCOS_BENCH 0`)
  pending the F2 boot-table wiring.

So the image contains only PSoC boot infrastructure (vectors, reset,
`cyfitter_cfg`, `initialize_psoc`, minimal newlib). The figures above are
the **floor** any firmware built on this design pays unconditionally; they
say nothing about the cost of the framing/PID/odom/NVM/session stack,
which contributes exactly 0 bytes here.

**Over-budget check:** vacuous at floor figures — no frozen budget exists
(§7 size row), and 1,328 B flash / 2,512 B RAM are far below the device
ceilings (256 KB / 64 KB). **No sizing work item is triggered by this
measurement.**

## 4. Caveats

- **Debug config**: Creator's Debug build does not optimize for size;
  Release figures will be smaller per byte of code. Any future budget
  must be defined and measured against a Release config.
- Heap (128 B) and stack (2,048 B) are Creator `.cydwr` defaults, not
  design-derived values; the real firmware will need a stack derived from
  the §5 superloop's deepest call chain.
- The `.cydwr` component set may change at F2 (adapter wiring), which
  moves the floor itself (e.g. USBFS/EEPROM/PWM component code entering
  the image).

## 5. Real-budget gate

The D2 budget check becomes meaningful only when the arlobot core is
actually linked:

1. **F2 wiring** — `adapters/psoc_main.c` binds the port adapters and
   drives the `arlo_app_*` contract (bead `arlobot-v1o.2`, parked
   2026-12-23 with revised scope).
2. Rebuild in a **Release** config and re-run this map-file analysis.
3. Freeze the byte budget from those numbers (or record a sizing work
   item if the image approaches the 256 KB / 64 KB ceilings).

Until then §9 D2 stays open with these floor figures as the recorded
baseline.

## 6. Reproducing

1. Hash the artifacts: `sha256sum firmware/adapters/psoc5/docs/firmware.{elf,map}`
   and compare against §1.
2. In `firmware.map`: `Memory Configuration` gives the region table; the
   placed output sections follow `Linker script and memory map` (flash
   load image = `.text` start through the end of the `.data` LMA; RAM =
   `.ramvectors` … `_end`, `.heap`, `.stack`).
3. GC evidence: count `arlo_` occurrences before vs. after the
   `Linker script and memory map` header (161 vs. 0).
4. Rebuild (Windows/Creator 4.4): open
   `firmware/adapters/psoc5/firmware.cydsn`, build the chosen config,
   read the same fields from the regenerated `firmware.map`.
