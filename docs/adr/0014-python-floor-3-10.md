# ADR-0014 — Python floor: `arlobot` dist requires ≥ 3.10 (decision A7)

**Status:** Accepted (2026-12-20)
**Source:** [repo-plan-v0 §5, §7 V0](../specs/repo-plan-v0.md)

## Context

The `arlobot` host distribution's target runtime is ROS2 Humble: the `ros:humble`
image is Ubuntu 22.04, which ships Python 3.10. A higher floor would make the bridge
uninstallable on its own runtime. Codegen, by contrast, is dev-time only.

## Decision

- The `arlobot` dist **must** set `requires-python = ">=3.10"` in
  `host/pyproject.toml`.
- Codegen keeps Python ≥ 3.11 (dev-time only, not shipped).

## Consequences

- Bridge smoke tests run under the `ros:humble` image's Python 3.10 against the
  installed dist (bead B2), so the floor is verified, not aspirational.
- Host code must avoid 3.11+ syntax/stdlib features; CI on the Humble image catches
  violations.
