# ADR-0004 — Protocol amendment v0.2/v0.3 lands before M1 (bead P0)

**Status:** Accepted (2026-12-19)
**Source:** [repo-plan-v0 §1 D4, §6](../specs/repo-plan-v0.md) ·
[arlobot-protocol-v0 header](../specs/arlobot-protocol-v0.md) ·
[safety-v0](../specs/safety-v0.md)

## Context

`safety-v0.md` requires a protocol surface that the frozen v0 protocol doc did not yet
carry in its body: STATUS flag bit9 (`fw_fault`), messages 0x50 `FAULT` / 0x51
`FAULT_GET` with an event-driven send policy, error code 11 (`FW_FAULT`), and the
semantic correction that `ESTOP` is accepted in every mode including IDLE. Separately,
the CRC variant needed pinning (v0.3: CRC-16/CCITT-FALSE with a known-answer test).
`protocol/spec.yaml` is derived from the protocol document — never the reverse.

## Decision

The protocol document is amended to **v0.2** (safety surface + `ESTOP` correction +
HELLO version-mismatch behavior) and **v0.3** (CRC parameter pinning) **before** any
M1 implementation work, as the first bead (P0). `spec.yaml` is then derived from the
amended document.

## Consequences

- P0 sits at the head of the critical path (P0 → P1 → P2 → …); no codec is written
  against a stale spec.
- The amendment workflow (stamped header + ADR) is established as the only way frozen
  specs change — see [ADR-0016](0016-spec-change-process.md).
- Bead P0 acceptance criteria enumerate each item as **[body]** (already in the doc)
  or **[stamp]** (must be stamped in), so nothing header-only stays header-only.
