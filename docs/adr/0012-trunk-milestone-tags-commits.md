# ADR-0012 — Trunk `main` + milestone tags; Conventional Commits with fixed scopes

**Status:** Accepted (2026-12-19)
**Source:** [repo-plan-v0 §1 D12, §6](../specs/repo-plan-v0.md)

## Context

A small, milestone-driven reimplementation needs release points and a machine-readable
commit history without long-lived branch sprawl.

## Decision

- Single trunk `main`; milestones are marked by tags `m1-sim-e2e`, `m2-cal-config`,
  `m3-bridge`, `m4-psoc`, `m5-parity`.
- Conventional Commits with the fixed scope set: `firmware:` `protocol:` `host:`
  `tools:` `plan:`.

## Consequences

- History is linear and bisectable; a milestone tag is the only release marker until
  packaging demands more.
- The scope vocabulary is stable and maps 1:1 to top-level directories; adding a scope
  (e.g. `docs:`) should be recorded by amending this ADR.
- `plan:` scope covers changes to the frozen docs and this ADR set, keeping spec
  amendments first-class in the history.
