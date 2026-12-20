# ADR-0008 — Bead granularity: leaf-level, ~34 beads with doc-cited acceptance criteria

**Status:** Accepted (2026-12-19)
**Source:** [repo-plan-v0 §1 D8, §7](../specs/repo-plan-v0.md)

## Context

The implementation is tracked in beads (`bd`). Milestone-sized issues would hide
partial progress and make dependencies invisible; per-function issues would explode
the tracker.

## Decision

Work is broken into leaf-level beads — 34 in repo-plan-v0 §7, one per deliverable
module, adapter, tool, or gate — each with acceptance criteria that **cite the frozen
docs** (doc id + section). Suggested `bd` prefix: `ARLO`. Bead creation itself is
deferred until explicit user go-ahead.

## Consequences

- Every bead is independently verifiable against a spec section, which keeps `bd`
  acceptance evidence machine-checkable and review-friendly.
- Dependency edges (`Dep` column) encode the critical path
  (P0 → P1 → P2 → P3 → C1 → E1 → E2 → E3 → S1 → H1 → Z1).
- Cross-document requirements are recorded inside the owning bead (e.g. mirror-reverse
  in E3, strict monotonicity in N3) rather than in a separate traceability matrix.
