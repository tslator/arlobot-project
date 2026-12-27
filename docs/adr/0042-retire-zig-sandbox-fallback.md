# ADR-0042 — Retire the zig cc sandbox fallback

**Status:** Accepted (2026-12-27)
**Amends:** [ADR-0027](0027-tools-container.md) decision 2 (per-toolchain build dirs referenced the `build/` + zig cc sandbox flow)
**Related:** [ADR-0028](0028-tool-container-version-source-of-truth.md) · [tools-container design](../design/tools-container.md)

## Context

Before the tools container existed, the pilot sandbox had no C compiler at
all, so `tools/bootstrap.sh` pinned the `ziglang` PyPI wheel and
`tools/ci.sh` silently fell back to `zig cc` (via the `tools/zig-cc` /
`tools/zig-ar` shims) whenever no system `cc` was found. ADR-0027 made the
tools container the sanctioned toolchain, and ADR-0028 made the container
image + `uv.lock` the source of truth for toolchain versions — but the zig
fallback path stayed in the scripts as a "harmless" sandbox workaround.

The 2026-12-27 gate report
([docs/reports/pry-wdt-race-gate-2026-12-27/](../reports/pry-wdt-race-gate-2026-12-27/))
shows the zig legs are unreliable in practice:

- the zig compiler cache and temp files exhausted `/tmp` during gate runs;
- the zig TSan runtime is incompatible with the sandbox kernel
  ("FATAL: ThreadSanitizer: encountered an incompatible memory layout",
  and probabilistic startup — see the runner diagnosis in `tools/ci.sh`
  `step_tsan`).

Every gate command already runs inside the tools container via
`tools/make.sh` (socket mode or a real daemon), where real gcc and clang
are present, so the fallback is dead weight that can mask a misconfigured
environment behind a silently different compiler.

## Decision

1. **All zig paths are removed:** the `ziglang==0.17.1` dev dependency in
   `pyproject.toml` (with `uv lock` regenerated), the `tools/zig-cc` and
   `tools/zig-ar` shims, the silent zig cc fallback in `tools/ci.sh`
   `cmake_recipe()`, and the `zig cc` smoke check in
   `tools/bootstrap.sh`.
2. **Absence of a system C compiler is now a hard error.** `cmake_recipe()`
   exits non-zero with: "no system C compiler — run the gate in the tools
   container: ./tools/make.sh ci (ADR-0027)". There is no in-venv compiler
   substitute; the `.venv` owns policy tools only (cmake/ninja pins,
   pytest, ruff, black, clang-format).
3. **Historical evidence is retained, not rewritten.** Measurement notes
   under `docs/reports/**` and the zig-cc measurement comments in
   `firmware/test/test_odom.c` stay as recorded evidence of what was
   measured with which compiler; design/ADR text that described the
   fallback as live is marked historical/superseded.

## Consequences

- Compiling requires the tools container (socket mode inside
  opencode-container, or a real docker/podman daemon) or a host with a
  system C compiler; toolchain-less hosts can no longer build via
  `tools/ci.sh` directly.
- A misconfigured environment that previously compiled with a silently
  different compiler now fails loudly at the build step with an actionable
  pointer to the container flow.
- `uv sync --locked` no longer downloads the ~100 MB ziglang wheel, and no
  gate step can drift onto a non-gcc/clang compiler identity.
- Old zig cc measurements (e.g. the sincos reachability numbers in
  `firmware/test/test_odom.c` and the 2026-12-27 gate logs) remain valid
  historical evidence but are not reproducible without checking out the
  pre-retirement tree.
