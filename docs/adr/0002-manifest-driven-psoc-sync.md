# ADR-0002 — PSoC source sync via manifest-driven copy script

**Status:** Superseded by [ADR-0043](0043-psoc-source-roots.md) (2026-12-27)
**Source:** [repo-plan-v0 §1 D2, §3.2](../specs/repo-plan-v0.md)

## Context

PSoC Creator 4.x (Windows-only) requires all sources inside the `.cydsn` project
neighborhood, but the single source of truth for `core/`, `ports/`, and `gen/` is the
Linux-side repository tree. Options considered: symlinks, git submodules, and a copy
script.

## Decision

A manifest-driven copy script (`tools/sync_psoc_sources.py`) copies `core/`, `ports/`,
`gen/`, and the hand-written PSoC adapters into `firmware/adapters/psoc5/src/`
according to `sync-manifest.json`. The script is idempotent and has a `--check` mode
that exits nonzero on any drift; `--check` runs in CI. No symlinks, no submodules.

## Consequences

- The synced `src/` tree is generated — never hand-edited; drift is a CI failure, not
  a silent divergence.
- Hand-written PSoC adapters are authored once (under `adapters/psoc5/adapters/`) and
  land in `src/` like everything else.
- The Creator project references only `src/`, so Creator never reaches outside the
  `.cydsn` neighborhood and the Windows build stays reproducible.
