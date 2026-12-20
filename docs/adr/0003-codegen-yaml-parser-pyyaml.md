# ADR-0003 — Codegen YAML parser: PyYAML

**Status:** Accepted (2026-12-19)
**Source:** [repo-plan-v0 §1 D3, §4](../specs/repo-plan-v0.md)

## Context

`protocol/spec.yaml` is the single source of truth for the protocol codec and must be
parsed by the codegen tool (`python -m arlobot_codegen`). The project keeps a minimal
dependency policy: no template-engine dependencies, plain f-string/emit modules.

## Decision

PyYAML is the YAML parser, declared as a codegen-only dependency. Codegen requires
Python ≥ 3.11 (dev-time only, never shipped).

## Consequences

- One third-party dependency in the codegen tool; no hand-written YAML parser to
  maintain.
- The dependency is dev-time only, so the shipped `arlobot` host distribution stays
  dependency-light (see [ADR-0014](0014-python-floor-3-10.md)).
- Codegen must stay deterministic (double-run byte-identical) — enforced by bead P2,
  independent of parser choice.
