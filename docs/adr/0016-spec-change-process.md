# ADR-0016 — Spec change process: stamped amendments + ADR; derived docs follow

**Status:** Accepted (2026-12-20)
**Source:** documentation-set plan of 2026-12-20; pattern established by protocol
amendments v0.1–v0.3 and nvram amendments A1/A2

## Context

The design docs are **frozen**: implementation and beads cite them by section. Silent
edits would invalidate acceptance criteria and design stamps. At the same time,
derived documentation (guides, glossary) must be able to follow spec changes without
becoming a second source of truth. The precedent already exists: each amendment to
`arlobot-protocol-v0.md` (v0.1 timeout clarification, v0.2 safety surface, v0.3 CRC
pinning) was recorded in the document header with date and scope.

## Decision

1. **Lifecycle labels.** Every document under `docs/` carries a kind:
   `frozen-spec` / `frozen-plan`, `derived-guide`, `context-brief`, `current-state`,
   `proposed`.
2. **One-way flow.** Derived docs cite spec sections and never contradict a frozen
   spec. If a derived doc disagrees with a spec, the derived doc is wrong.
3. **Amendment path.** A frozen spec changes only by a **stamped amendment**: a dated
   header entry (additive vs semantic corrections stated explicitly), a matching ADR
   in `docs/adr/` recording context and consequences, and a `plan:`-scoped commit.
   `protocol/spec.yaml` is then re-derived from the amended doc — never the reverse.
4. **Derived docs follow in the same change set** (or an immediate follow-up), with
   their citations updated.

## Consequences

- Bead acceptance criteria citing a spec section remain valid or are explicitly
  re-pointed by the amendment — no silent drift.
- The ADR set is the audit trail of *why*; spec headers are the audit trail of *what*.
- Raw interview inputs are preserved under `docs/adr/context/` for provenance but are
  marked superseded by the spec they fed.
