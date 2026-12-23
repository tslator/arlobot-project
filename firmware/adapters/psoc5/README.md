# `firmware/adapters/psoc5/` — PSoC 5LP adapter directory

PSoC build topology per repo-plan-v0 §3.2 (D2). PSoC Creator is Windows-only
and is **not** part of the CI gate; everything in this directory is kept
checkable from Linux by the rules below.

## Layout

| Path                | Role                                                          |
| ------------------- | ------------------------------------------------------------- |
| `adapters/`         | Hand-written PSoC adapters (checked in, edited here). `psoc_main.c` is the F1 placeholder entry point; F2 adds CDC UART, EEPROM nvm, PWM/encoder/timer, WDT/LVD adapters. |
| `src/`              | **GENERATED** — vendored `core/`, `ports/`, `gen/` + `adapters/`, maintained only by the sync script. Never edit files here. |
| `firmware.cydsn/`   | PSoC Creator 4.x project (scaffolded in F1; Creator regenerates details when opened on Windows). |
| `sync-manifest.json`| source→dest copy manifest consumed by `tools/sync_psoc_sources.py`. |

## Source sync (D2)

```sh
tools/sync_psoc_sources.py           # vendor sources into src/
tools/sync_psoc_sources.py --check   # CI step 2: nonzero exit on any drift
```

`src/` is committed so a fresh clone builds in Creator without running the
script, and `--check` in CI guarantees the committed `src/` always matches
its sources (missing, extra, or modified files fail the gate). Hidden files
(`.gitkeep`) are ignored by the sync.

## Relative-path convention (the §3.2 hard rule)

The Creator project lives in `firmware.cydsn/`, a sibling of `src/`. Every
source or include path in the project files therefore uses the `..\src\`
prefix — e.g. the sources are pulled in as one recursive pattern folder
`..\src\*.c`, and include paths are `..\src\core`, `..\src\ports`,
`..\src\gen`, `..\src\adapters`. The project must **never** reference
`firmware/core`, `firmware/ports`, `firmware/gen`, or `adapters/` directly:
Creator only ever sees the synced neighborhood, so a path that resolves
outside `..\src\` is a bug.

This rule is machine-checked without Creator: `host/tests/test_sync_psoc_sources.py`
parses every path token in the `.cydsn` project
files and fails if any resolves outside `src/` (or escapes the psoc5
directory). It also runs `sync_psoc_sources.py --check` against the real
tree, so the committed `src/` is gated exactly like CI step 2.

## Workflow

1. Edit sources in `firmware/core|ports|gen` or `adapters/` (never in `src/`).
2. Run `tools/sync_psoc_sources.py` and commit `src/` with your change.
3. On Windows, open `firmware.cydsn/firmware.cyprj` in Creator 4.x to build
   and flash (F2 wires the real boot sequence).
