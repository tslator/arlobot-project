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
| `adapters/`       | Hand-written PSoC adapters (checked in, edited here). F2 adds CDC UART, EEPROM nvm, PWM/encoder/timer, WDT/LVD adapters here. |
| `firmware.cydsn/` | PSoC Creator 4.x project. `main.c` here is the current entry-point stub; Creator regenerates project details when opened on Windows. |

## Source references (direct paths)

The `.cyprj` lists user sources individually, with paths relative to
`firmware.cydsn/`:

- Sources: `..\..\..\core\*.c` (all of `firmware/core`) and
  `..\..\..\gen\arlobot_codec.c`.
- Headers (Solution Explorer visibility only; the compiler uses the include
  paths below): `firmware/core`, `firmware/gen`, and `firmware/ports` headers.
- Include directories (C/C++ settings, GCC and ARM/RealView platforms, Debug
  and Release; IAR has no such key — its includes go through its command line):
  `..\..\..\core;..\..\..\gen;..\..\..\ports`.

`ports/` must stay on the include path: the core sources include
`encoder.h`, `fault.h`, `link.h`, `motor.h`, `nvm.h`, and `time.h` by bare
name.

Two consequences to know:

- **New source files need one Creator action.** A `.c` file added under
  `firmware/core` on Linux is *not* picked up automatically; add it in Creator
  via *Add Existing Item* (or extend the `.cyprj` entries) so it compiles.
  Source-root auto-scan may replace this once Creator 4.4 semantics are
  confirmed on Windows (`arlobot-9r6.1`).
- **Exactly one `main`.** `firmware.cydsn/main.c` is the only entry point
  in the project. F2 turns it into the real boot translation unit:
  include `app.h` (it is on the include path), bind the port adapters
  from `adapters/`, and drive `arlo_app_init`/`arlo_app_step` — the same
  pattern as the sim's `adapters/sim/main.c` reference shell. The former
  `adapters/psoc_main.c` placeholder (a sync-pipeline fossil) was
  deleted 2026-12-26 so no second `main()` can be wired in by accident.

## Path rules

Every source/include path in the project files must be relative and must
resolve inside `firmware/core`, `firmware/ports`, `firmware/gen`, or this
adapter directory — never an absolute or per-machine path. A CI gate that
parses the `.cyprj` and cross-checks its source set against CMake
`arlobot_core` is planned in `arlobot-9r6`; until it lands, keep the rule by
inspection.

## Workflow

1. Edit sources in `firmware/core|ports|gen` or `adapters/`.
2. If you added a new `.c` file, add it to the Creator project (see above).
3. On Windows, open `firmware.cydsn/firmware.cyprj` in Creator 4.x to build
   and flash (F2 wires the real boot sequence).
