# ADR-0007 — Vendor Unity + CMock at pinned versions under `firmware/vendor/`

**Status:** Accepted (2026-12-19)
**Source:** [repo-plan-v0 §1 D7, §2](../specs/repo-plan-v0.md)

## Context

The C test suite needs Unity (assertions) and CMock (port mocks generated from
`ports/*.h`). Fetching them at build time would make builds depend on network access
and moving upstream state.

## Decision

Unity and CMock are vendored into `firmware/vendor/unity/` and `firmware/vendor/cmock/`
at pinned versions.

## Consequences

- Builds and CI are hermetic: clone-and-build works offline.
- Upgrades are explicit, reviewable commits (a vendor-directory diff), and must keep
  the `-Werror` builds warning-free.
- CMock-generated mocks live under `firmware/test/mocks/` and are treated as
  generated files per [ADR-0010](0010-committed-generated-files.md).
