# ADR-0043 — PSoC Creator in-place source references (supersedes ADR-0002)

**Status:** Accepted (2026-12-27)
**Supersedes:** [ADR-0002](0002-manifest-driven-psoc-sync.md)
**Source:** repo-plan-v0 amendment C20 (§1 D2, §3.2); Windows-confirmation
record on bead arlobot-9r6.1 (owner, Creator 4.4, 2026-12-27)

## Context

ADR-0002 (and repo-plan-v0 D2/§3.2) assumed PSoC Creator 4.x **requires** all
sources inside the `.cydsn` project neighborhood, and therefore mandated a
manifest-driven copy of `core/`, `ports/`, `gen/`, and the PSoC adapters into a
generated `firmware/adapters/psoc5/src/` tree, with a `--check` drift gate in CI.

That premise was found **false**. Evidence from the imported `firmware.cydsn`
project (Windows-confirmation record on bead arlobot-9r6.1, 2026-12-27):

- **Relative-path storage: YES.** The `.cyprj` stores relative per-file
  `persistent="..\..\..\core\*.c"`-style references and relative include dirs
  (`..\..\..\core;..\..\..\gen;..\..\..\ports`). Absolute per-machine paths
  (`P:\…`) appear only in the gitignored generated `elab_dependencies.txt`
  build cache, never in project configuration.
- **Source-root auto-scan: NO.** Creator 4.4 performs no per-build rescan of
  source folders; every file must be explicitly added via *Add Existing Item*.

Meanwhile the sync design was paying a real tax: five "re-sync psoc5" chores
(54n.8, ev2.6, e3z.8, hyy.9, my8.8) existed purely to re-copy the vendored
`src/` tree after core changes — the sync tax — and are already superseded.
Removal of the sync tooling and the vendored tree is partially landed under
bead arlobot-9r6.3.

## Decision

1. The Creator project references the canonical firmware trees **in place**:
   per-file relative references stored in the `.cyprj` into `firmware/core`,
   `firmware/gen`, and the hand-written psoc5 adapters, plus relative include
   directories `..\..\..\core;..\..\..\gen;..\..\..\ports`. No vendored `src/`
   tree; no symlinks or submodules.
2. **Sync tooling is removed** (`tools/sync_psoc_sources.py`,
   `sync-manifest.json`, and the synced `src/` tree; partially landed under
   arlobot-9r6.3). The §3.3 step-2 sync check is retired.
3. Because Creator 4.4 has **no source-root auto-scan** (confirmed on Windows,
   arlobot-9r6.1), each new source file requires exactly one explicit
   *Add Existing Item* action in Creator (or an equivalent `.cyprj` edit).
4. Missed additions are caught by a **stronger CI gate** than the old drift
   check: a `.cyprj` path-policy check (every source/include path relative and
   resolving inside `firmware/core`, `firmware/ports`, `firmware/gen`, or the
   psoc5 adapter directory) plus **source-set parity** between the `.cyprj`
   source set and the CMake `arlobot_core` source set.

## Consequences

- No `src/` tree exists or is generated; nothing can drift silently between the
  Linux tree and what Creator compiles, because they are the same files.
- The CI gate is **stronger** than ADR-0002's: the old `--check` gate only
  caught copy drift in a tree that was itself a copy; the new gate catches
  both path-policy violations (absolute or escaping paths in project config)
  and a `.cyprj` source set that no longer matches `arlobot_core` — i.e. a
  forgotten *Add Existing Item* fails CI instead of surfacing only in a
  Windows build.
- The **zip-hermetic workflow is dropped**: the `.cydsn` is no longer a
  self-contained source bundle reachable only inside its own neighborhood; it
  is meaningful only as part of the repository checkout, since its references
  resolve up into `firmware/core|gen|ports`.
- **Debugger source-mapping is not claimed here.** Whether the Cortex Debugger
  maps breakpoints correctly to the out-of-`.cydsn` sources was not confirmed
  on Windows; verification is explicitly deferred to the F3/F4 Creator session
  (see the arlobot-9r6.1 record). This ADR does not assert it.
- The per-file *Add Existing Item* chore is a small recurring cost, bounded and
  enforced by the CI parity gate rather than by memory.
- repo-plan-v0 carries the matching stamped amendment (C20, 2026-12-27)
  replacing D2 and rewriting §3.2, per the ADR-0016 amendment path.
