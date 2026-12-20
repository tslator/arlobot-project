# ADR-0015 — Frozen specs home: `docs/specs/` (revises D9 / ADR-0009)

**Status:** Accepted (2026-12-20) · **Supersedes:** [ADR-0009](0009-design-docs-home-plan-dir.md)
**Source:** repo-plan-v0 §1 D9 (as revised); owner decision 2026-12-20

## Context

ADR-0009 placed the frozen design docs in a top-level `plan/` directory. Before any
bead was cut, the owner directed that project documentation live under the existing
`docs/` folder, which already holds the current-state reference
(`docs/arlobot_freesoc/`), datasheets, and templates. A separate `plan/` root would
split documentation across two trees and duplicate the index.

## Decision

`docs/specs/` is the home of the frozen design documents and this repo plan.
`plan/` is never created. Where repo-plan-v0 says `plan/`, read `docs/specs/`:

- design stamps resolve to `docs/specs/<doc-id>` (e.g.
  `/* design: arlobot-protocol-v0.md §5.2 */`);
- bead P0's "copy docs to `plan/`" acceptance criterion is read as "present in
  `docs/specs/`";
- the derived guides ([getting-started](../getting-started.md),
  [contributing](../contributing.md), [glossary](../glossary.md)) and the ADR set
  live beside `specs/` under the single `docs/` root.

## Consequences

- One documentation root with lifecycle labels per document
  (`frozen-spec` / `frozen-plan` / `derived-guide` / `context-brief` / `current-state`).
- The repo-plan copy in `docs/specs/` carries a revision note at its head so the
  frozen text and the revision stay reconcilable without editing history.
- The repo-plan §2 directory tree is amended: `docs/` is no longer "never modified"
  as a whole — the reference sub-folders keep that status, while `docs/specs/`,
  `docs/adr/`, and the guides are maintained project documentation.
