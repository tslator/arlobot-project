# ADR-0009 — Design docs home: repo `plan/` directory

**Status:** Superseded by [ADR-0015](0015-frozen-specs-home-docs-specs.md) (2026-12-20)
**Source:** [repo-plan-v0 §1 D9](../specs/repo-plan-v0.md)

## Context

The frozen design documents were authored in an agent planning workspace outside the
repository. Code design stamps (`design: <doc-id> §N`) must resolve to files inside
the repo, so the docs had to be copied in-repo.

## Decision

*(Original decision, 2026-12-19:)* the frozen design docs are copied into a repo-level
`plan/` directory; code stamps resolve to `plan/<doc-id>`.

## Consequences

See [ADR-0015](0015-frozen-specs-home-docs-specs.md) for the revision made the next
day: the frozen docs were given a home under the single `docs/` root instead
(`docs/specs/`), so a separate top-level `plan/` directory was never created. This
ADR is retained as the decision record of what was originally agreed and why it
changed.
