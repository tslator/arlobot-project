# ADR-0010 — Generated files are committed; CI gate = regenerate + `git diff --exit-code`

**Status:** Accepted (2026-12-19)
**Source:** [repo-plan-v0 §1 D10, §4](../specs/repo-plan-v0.md)

## Context

The codegen pipeline derives four outputs from `protocol/spec.yaml`: the C codec
(`firmware/gen/`), the Python codec (`host/src/arlobot/gen/`), the rendered protocol
reference (`protocol/DESIGN.md`), and the conformance vectors
(`protocol/vectors/`). The alternative — generating at build time — hides staleness
and makes reviewed content differ from built content.

## Decision

All generated files are committed to the repository. CI step 1 regenerates every
output and fails on any diff (`tools/check_codegen.py` → `git diff --exit-code`).
`spec.yaml` is the only hand-edited source; it is never derived from its outputs.

## Consequences

- Reviewers see generated changes in the diff; a stale artifact cannot exist on `main`.
- Codegen must be deterministic (byte-identical double run) — a bead P2 acceptance
  criterion.
- Editing any generated file by hand is self-inflicted CI failure by design.
- `protocol/DESIGN.md` being generated means the human-readable protocol reference can
  never drift from the spec.
