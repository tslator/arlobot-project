# ADR-0001 — Repository root: top-level directories directly in /workspace

**Status:** Accepted (2026-12-19)
**Source:** [repo-plan-v0 §1 D1](../specs/repo-plan-v0.md) · [context brief 5](context/open-item-5-repo-brief.md)

## Context

The clean-slate ArloBot core reimplementation is being established in `/workspace`,
which already contains the read-only reference firmware (`arlobot_freesoc/`) and the
reference documentation (`docs/`). The plan had to decide whether new code lives in a
wrapper subdirectory (e.g. `/workspace/arlobot-core/…`) or directly at the top level.

## Decision

New top-level directories (`firmware/`, `protocol/`, `host/`, `docker/`, `tools/`) are
created directly in the repository root — no wrapper subdirectory.

## Consequences

- All paths in the frozen docs and design stamps are repository-root-relative and
  short.
- The read-only reference areas (`arlobot_freesoc/`, `docs/` reference material) sit
  as siblings of the buildable tree; the ownership rule in repo-plan-v0 §2 keeps them
  untouched by any build or codegen step.
- The repository is simultaneously a reference archive and the implementation repo;
  directory discipline (not repo separation) enforces the boundary.
