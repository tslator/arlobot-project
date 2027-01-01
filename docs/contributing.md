# Contributing

**Kind:** `derived-guide` · Derived from [specs/repo-plan-v0.md §1, §6](specs/repo-plan-v0.md)
and [AGENTS.md](../AGENTS.md). All rules below trace to a locked decision (ADR cited).

## Work tracking — beads (`bd`)

- All work is tracked in beads; no markdown TODO lists. Prefix `ARLO` once the
  34-bead breakdown is cut (creation requires explicit owner go-ahead —
  [ADR-0008](adr/0008-bead-granularity.md)).
- Beads are leaf-level with **doc-cited acceptance criteria**; the source table is
  [specs/repo-plan-v0.md §7](specs/repo-plan-v0.md).
- Flow: `bd ready` → `bd update <id> --claim` → implement → close only when every
  acceptance clause passes under `make ci`.
- Critical path: P0 → P1 → P2 → P3 → C1 → E1 → E2 → E3 → S1 → H1 → Z1.

## Commits and branching

- Trunk `main` only; milestone tags are **waived** (owner decision 2026-12-23,
  plan C19) — the project works directly out of `main` and no tag is cut
  ([ADR-0012](adr/0012-trunk-milestone-tags-commits.md)).
- Conventional Commits with the fixed scope set:
  `firmware:` `protocol:` `host:` `tools:` `plan:`
  (`plan:` covers frozen docs, ADRs, and this documentation set).
- Generated-file changes are committed alongside their source change
  ([ADR-0010](adr/0010-committed-generated-files.md)).

## Definition of green

`make ci` (i.e. `tools/ci.sh`) is the sole authoritative gate, locally and in Docker
([ADR-0006](adr/0006-ci-substrate-tools-ci-sh.md)). It fails on: codegen regen-diff,
PSoC sync drift, any CTest failure (gcc **and** clang), any pytest failure, sim smoke
failure, cal-capture acceptance failure, or format violations. Never weaken a gate to
get green — fix the code or amend the spec via [ADR-0016](adr/0016-spec-change-process.md).

## Acceptance gate

`make ci` answers "is the tree green"; the acceptance gate answers "which required
acceptance scenarios actually ran" (inventory:
[arlo-acceptance-inventory.md](architecture/arlo-acceptance-inventory.md)). It is a
separate axis — never conflated with coverage percentages or the layer tests — with
two sanctioned runners and one exit-code contract: `0 PASS / 1 FAIL / 3 INCOMPLETE`.
An INCOMPLETE run (a required leg could not run or skipped required cases) is never
reported as acceptance success.

- `./tools/make.sh test-acceptance` — the automated inventory legs (ctest
  `-L acceptance`, pytest `-m acceptance`, cal-capture §10, sim smoke). Runs in the
  tools container on any build host, and hosted CI runs it on every push/PR; the
  per-scenario verdict summary lands in `build-tools/acceptance-summary.txt` and is
  uploaded as the CI `acceptance-summary` artifact (even on failed runs).
- `./tools/make.sh test-ros` — the ROS container legs (B2 T1–T10, B3 compose
  smoke). Runs **only on a designated Docker/Podman daemon host** with the bridge
  image; the durable report and raw logs go under `reports/ros-acceptance/`.
- **F3 (Creator build) and F4 (on-target hardware checks) stay manual** per
  [ADR-0011](adr/0011-acceptance-environment-no-hw.md) and
  [safety-v0.md §8.1/§8.2](specs/safety-v0.md). Simulation results and skipped ROS
  cases never imply physical-hardware verification, and no CI run — hosted or local
  — may claim an F3 or F4 result; the acceptance summary lists them `NOT VERIFIED`
  until a human session report exists.

Full command/cadence detail: [README.md](../README.md#acceptance-gate).

## Code conventions

**C (`firmware/`)**
- C11, `-Wall -Wextra -Werror`. `arlobot_core`: no OS/libc beyond
  `<stdint.h>`/`<string.h>`, **no libm** — trig via `arlo_sincos`
  ([ADR-0013](adr/0013-no-libm-core-arlo-sincos.md)).
- Port headers (`firmware/ports/`) are the only hardware seam; core never names TCP,
  file, or PSoC APIs. New ports get CMock mocks automatically.
- Fixed per-tick dt (20 ms nominal) in PID/odom integration — never wall-clock deltas.
- `clang-format` per `.clang-format`; `tools/format.sh` runs it plus Python formatters.
- Design stamp in every core module header: `/* design: <doc-id> §N */`, resolving to
  `docs/specs/` ([ADR-0015](adr/0015-frozen-specs-home-docs-specs.md)).

**Python (`host/`, `protocol/codegen/`)**
- `arlobot` dist: `requires-python = ">=3.10"`
  ([ADR-0014](adr/0014-python-floor-3-10.md)); no ROS dependency in the base install;
  `rclpy` imported lazily in `arlobot/bridge/` only.
- `ruff` + `black`, config pinned in `host/pyproject.toml`.
- Codec changes are made in `protocol/spec.yaml` + codegen, never by hand-editing
  `gen/` outputs.

**Generated files** — `firmware/gen/`, `host/src/arlobot/gen/`, `protocol/DESIGN.md`,
`protocol/vectors/` are generated. Hand-editing them is a CI
failure by design. (The Creator project files under `adapters/psoc5/` are
Creator-managed rather than generated, and are likewise never hand-edited;
the source-root gate checks their references — [ADR-0043](adr/0043-psoc-source-roots.md).)

## Documentation changes

- Frozen specs change only by stamped amendment + ADR
  ([ADR-0016](adr/0016-spec-change-process.md)); derived guides follow in the same
  change set.
- New decisions get a new ADR in `docs/adr/` (next number) and a row in
  [README.md](README.md#decisions--adr). Superseded ADRs stay, with status updated.
- Every doc carries a lifecycle label (`frozen-spec`, `derived-guide`, …) — see the
  index table in [README.md](README.md).
- Never edit `arlobot_freesoc/` or `datasheets/` content; they are read-only evidence.

## Hardware-gated work

No hardware, no Windows/Creator in the dev environment
([ADR-0011](adr/0011-acceptance-environment-no-hw.md)). The Creator build (F3) and
on-target verification (F4) are human-gated: perform them when a machine is available
and attach a session report to the bead. No CI step may claim an on-target result.
