# ADR-0006 — CI substrate: `tools/ci.sh` is the sole authoritative gate

**Status:** Accepted (2026-12-19)
**Source:** [repo-plan-v0 §1 D6, §3.3](../specs/repo-plan-v0.md)

## Context

No git host has been chosen yet, so hosted CI configuration (GitHub Actions or
similar) would be speculative. The gate must nevertheless be identical for every
developer and every environment.

## Decision

`tools/ci.sh` is the single authoritative gate, run identically on a dev machine and
in Docker (`make ci` is the only entry point). Its seven fail-fast steps: codegen
regen-diff, `sync_psoc_sources.py --check`, CMake build + CTest (gcc **and** clang),
pytest, sim smoke session, cal-capture headless acceptance, and format checks
(`ruff` + `black --check` + `clang-format --dry-run -Werror`). No hosted-CI yaml is
added until a git host is chosen.

## Consequences

- "Green" has exactly one definition, reproducible offline.
- Adding hosted CI later is a wrapper around `tools/ci.sh`, not a second gate.
- Anything a reviewer must trust has to be expressible as a `ci.sh` step; manual
  steps (e.g. the Creator build, F3) are explicitly labeled human-gated.
