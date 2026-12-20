# ADR-0011 — Acceptance environment: no physical hardware, no native ROS; Docker for ROS

**Status:** Accepted (2026-12-19)
**Source:** [repo-plan-v0 §1 D11, §7 M3/M4](../specs/repo-plan-v0.md)

## Context

The implementation environment has no PSoC5LP hardware, no Windows/PSoC Creator, and
no native ROS installation. Acceptance criteria still had to be objectively checkable.

## Decision

- M1/M2 acceptance runs entirely against the Linux **sim** (`arlobot_sim` with TCP
  link and file-backed NVRAM twin).
- M3 (bridge) is tested inside the official `ros:humble` Docker image.
- M4 (PSoC bring-up) accepts at build/sync/unit level only; the Creator build (F3) and
  all on-target verification (F4: nvram T14/T16, safety S15, WDT prescaler math) are
  explicitly human/hardware-gated with a session report attached to the bead.
- No CI step claims the Windows/Creator build or any on-target result.

## Consequences

- Every automated acceptance criterion must be expressible in sim, Docker, or unit
  tests — hardware-dependent checks are quarantined in F4 rather than weakening the
  automated gates.
- "Done" for M4 means *code-complete and review-verified*, not *flashed and proven*;
  the deferred hardware evidence is visible in the tracker, not hidden.
