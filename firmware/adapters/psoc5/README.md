# `firmware/adapters/psoc5/` — PSoC 5LP adapter directory

PSoC Creator is Windows-only and is **not** part of the CI gate; everything in
this directory is kept checkable from Linux by the rules below.

The Creator project references the shared firmware sources **in place** —
`firmware/core`, `firmware/ports`, and `firmware/gen` are reached by relative
paths from `firmware.cydsn/`. There is no vendored copy of the sources.
(The earlier §3.2/D2 manifest-sync design, which vendored sources into a
generated `src/` folder, was retired: its premise was false and the tooling
was never built. See `arlobot-9r6` / ADR-0002 supersession for the re-derivation.)

## Layout

| Path              | Role                                                                                                                |
| ----------------- | ------------------------------------------------------------------------------------------------------------------- |
| `adapters/`       | Hand-written PSoC adapters (checked in, edited here). `psoc_main.c` is the boot translation unit (entry point). F2 adds CDC UART, EEPROM nvm, PWM/encoder/timer, WDT/LVD adapters here. |
| `firmware.cydsn/` | PSoC Creator 4.x project. Contains only Creator-managed files: `TopDesign.cysch`, `firmware.cydwr`, the Creator user hook `cyapicallbacks.h`, and `Generated_Source/`. No user sources live here (`main.c` was folded into `adapters/psoc_main.c`, `arlobot-4uj`). |

## Source references (direct paths)

The `.cyprj` lists user sources individually, with paths relative to
`firmware.cydsn/`:

- Sources: `..\..\..\core\*.c` (all of `firmware/core`),
  `..\..\..\gen\arlobot_codec.c`, and the production `..\adapters\*.c`
  files. `sincos_bench.c` is optional: add it only when running the
  timing bench; it is excluded from the normal project.
- Headers (Solution Explorer visibility only; the compiler uses the include
  paths below): `firmware/core`, `firmware/gen`, and `firmware/ports` headers.
- Include directories (C/C++ settings, GCC and ARM/RealView platforms, Debug
  and Release; IAR has no such key — its includes go through its command line):
  `..\..\..\core;..\..\..\gen;..\..\..\ports;..\adapters`.

`ports/` must stay on the include path: the core sources include
`encoder.h`, `fault.h`, `link.h`, `motor.h`, `nvm.h`, and `time.h` by bare
name.

Two consequences to know:

- **New production source files need one Creator action.** A `.c` file
  added under `firmware/core` or `adapters/` is *not* picked up
  automatically — Creator 4.4 has no source-root auto-scan (confirmed on
  Windows, `arlobot-9r6.1`); add it via *Add Existing Item* (or extend the
  `.cyprj` entries) so it compiles.
- **Exactly one `main`, in `adapters/psoc_main.c`.** The linker needs one
  `main` symbol, not a file named `main.c`, so the entry point lives under
  a canonical source root like every other user source. F2 turns it into
  the real boot translation unit: include `app.h` (it is on the include
  path), bind the port adapters in `adapters/`, and drive
  `arlo_app_init`/`arlo_app_step` — the same pattern as the sim's
  `adapters/sim/main.c` reference shell. `firmware.cydsn/main.c` was
  folded into it and deleted (2026-12-27, `arlobot-4uj`); do not re-add a
  `main.c` to the `.cydsn` — a second `main()` is a link error.

## Path rules

Every source/include path in the project files must be relative and must
resolve inside `firmware/core`, `firmware/ports`, `firmware/gen`, or this
adapter directory — never an absolute or per-machine path. The only user
file permitted at the `.cydsn` root is the Creator-managed hook
`cyapicallbacks.h`. The CI gate checks these paths, core-source parity with
CMake `arlobot_core`, and adapter-source parity. The explicitly optional
`sincos_bench.c` may be present or absent; other adapter `.c` files must be
referenced, and every reference must resolve on disk.

## Workflow

1. Edit sources in `firmware/core|ports|gen` or `adapters/`.
2. If you added a production `.c` file, add it to the Creator project (see above).
3. On Windows, open `firmware.cydsn/firmware.cyprj` in Creator 4.x to build
   and flash (F2 wires the real boot sequence).
