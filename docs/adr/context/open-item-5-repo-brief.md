> **Provenance** — Kind: `context-brief` · Raw interview input behind the frozen specs and ADRs. Imported 2026-12-20 from `/app/.opencode/plan/open-item-5-repo-brief.md`. Superseded by the spec it fed; kept for audit trail only.

# Context Brief — Open Item 5: Repo Layout, Tooling & Work Breakdown (ArloBot Core)

You are starting a fresh planning discussion. Read this brief, then skim the four
frozen design docs in `/app/.opencode/plan/` (`arlobot-protocol-v0.md`,
`nvram-blob-v0.md`, `cal-capture-v0.md`, `safety-v0.md`) — they are the inputs.
Also read `/workspace/AGENTS.md` (bd/beads usage) and skim
`/workspace/docs/arlobot_freesoc/README.md` for reference context.

Begin the discussion with the user: propose a concrete repo layout + work
breakdown, then grill them with focused questions, one round at a time (use the
question tool). Write a final consolidated design doc into
`/app/.opencode/plan/` only when asked.

## Project context (locked decisions)

- Clean-slate reimplementation of `arlobot_freesoc` (read-only reference at
  `/workspace/arlobot_freesoc`). New code lives alongside it in `/workspace`.
- Ports-and-adapters pure-C core; PSoC5LP target (source-vendored into a PSoC
  Creator .cydsn) + Linux sim binary; identical protocol both sides.
- Host tools: Python package (ROS2 Humble bridge + `arlo` console/cal CLI),
  Docker workflow, flock port ownership, bridge relays raw COBS frames.
- Protocol: COBS+CRC16, codegen from one YAML spec (`protocol/spec.yaml`) →
  C codec, Python codec, docs, golden hex↔message conformance vectors.
- Firmware host tests: CMake + CTest + Unity/CMock. Sim exposes protocol over TCP.
- Milestones from the overall plan: M1 sim end-to-end (protocol+core+sim+CLI),
  M2 calibration+config, M3 ROS2 bridge+Docker, M4 PSoC5LP bring-up,
  M5 deferred parity (PID tuning capture, validation profiles, sensors).
- This repo uses **bd (beads)** for issue tracking — the breakdown should land as
  beads issues with dependencies (but do not create them until the user agrees).

## What open item 5 must decide

1. **Top-level layout** of `/workspace`: directory names and ownership for
   `firmware/{ports,core,adapters/psoc5,adapters/sim}`, `protocol/` (spec,
   codegen tool, vectors), `host/` (python package: link, bridge, cli, docker),
   `docs/`, and how `arlobot_freesoc/` + `docs/arlobot_freesoc/` stay untouched.
2. **Build topology**: which CMakeLists exist (core lib, sim binary, tests),
   where the Creator project lives and how vendored sources are synced
   (symlink? copy script? submodule?), and what CI runs (host tests, codec
   conformance, sim smoke) given the environment may not have GitHub Actions.
3. **Python packaging**: package name, pyproject layout, entry points
   (`arlo`, bridge), where ROS2 imports are optional (CLI must work without ROS2),
   test layout (pytest), lint/format choices.
4. **Codegen tool**: language (Python, stdlib-only?), inputs/outputs, where
   generated files live and how staleness is detected (CI check: regenerate +
   git diff).
5. **Versioning/branching**: single branch vs trunk+release, commit conventions,
   how the frozen design docs are referenced from code (doc IDs in headers?).
6. **Beads breakdown**: decompose M1–M5 into issues with dependencies and
   acceptance criteria tied to the frozen docs' test matrices; identify the
   critical path (spec.yaml → codecs → core → sim → CLI).
7. **Bookkeeping**: the safety-v0 additive protocol minor bump (STATUS bit9,
   0x5x class, error code 11) needs a v0.2 amendment stamp on the protocol doc
   (v0.1 is already taken by the save-ACK timeout clarification) —
   decide whether that happens before M1 starts.

## Deliverable of the discussion

A frozen `repo-plan-v0` doc: directory tree, build graph, codegen pipeline,
packaging decisions, and a beads-ready milestone→issue breakdown (as a table in
the doc; actual `bd` creation only on explicit user go-ahead).
