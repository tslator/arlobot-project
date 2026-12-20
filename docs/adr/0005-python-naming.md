# ADR-0005 — Python naming: dist `arlobot`, import `arlobot`, console `arlo`, bridge `arlo-bridge`

**Status:** Accepted (2026-12-19)
**Source:** [repo-plan-v0 §1 D5, §5](../specs/repo-plan-v0.md)

## Context

The host-side Python package needed stable names for the distribution, the import
namespace, and the two console entry points (operator CLI and ROS2 bridge).

## Decision

- Distribution name: `arlobot` (src layout, `host/pyproject.toml`)
- Import package: `arlobot`
- Console script: `arlo` (`arlobot.cli:main`)
- Bridge script: `arlo-bridge` (`arlobot.bridge:main`)

## Consequences

- `rclpy` is never a base dependency: it is imported lazily inside `arlobot/bridge/`,
  so `arlo` and the codec/link/cal modules work ROS-free.
- Docs, shell examples, and beads use these exact names; renaming later would be a
  user-visible breaking change and needs a new ADR.
