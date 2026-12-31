# ArloBot Core — Documentation Index

Documentation set for the clean-slate ArloBot core reimplementation (PSoC5LP firmware,
link protocol, host tooling). Every document carries a **lifecycle label**; the labels
define which documents are authoritative and which are derived.

| Label | Meaning | Authority |
|---|---|---|
| `frozen-spec` / `frozen-plan` | Agreed design, changed only by stamped amendment + ADR | **Source of truth** |
| `derived-guide` | Written from the specs; cites spec sections | Follows specs; never overrides |
| `context-brief` | Raw interview input, kept for provenance | Superseded by the spec it fed |
| `current-state` | Reverse-engineered description of the legacy reference | Evidence, not design |
| `proposed` | Not yet agreed | Non-binding |

Change rules: [ADR-0016](adr/0016-spec-change-process.md).

## Specs — `specs/` (source of truth)

| Document | Question it answers | Status |
|---|---|---|
| [arlobot-protocol-v0.md](specs/arlobot-protocol-v0.md) | Host ↔ MCU link: framing, session, messages, config keys, cal tables | Frozen 2026-12-19; amendments v0.1–v0.6 |
| [nvram-blob-v0.md](specs/nvram-blob-v0.md) | Persistent storage: blob format, slot state machines, torn-write safety | Frozen 2026-12-19; amendments A1–A7 + safety amendment |
| [cal-capture-v0.md](specs/cal-capture-v0.md) | Host-side `arlo cal capture` procedure and MCU interpretation conventions | Frozen 2026-12-19 |
| [safety-v0.md](specs/safety-v0.md) | Layered safety model: watchdogs, FAULT, init order, estop policy | Agreed 2026-12-19; amendments C12, C17, C18 |
| [repo-plan-v0.md](specs/repo-plan-v0.md) | Repo layout, build topology, codegen, CI gate, 34-bead breakdown | Frozen 2026-12-19/20; D9 revised by [ADR-0015](adr/0015-frozen-specs-home-docs-specs.md); amendments C12–C18 |

Design stamps in code (`/* design: <doc-id> §N */`) resolve to these files.

## Decisions — `adr/`

Architecture Decision Records, one per locked decision. Index:

| ADR | Decision | Status |
|---|---|---|
| [0001](adr/0001-repo-root-top-level.md) | Repo root: top-level dirs directly in `/workspace` (D1) | Accepted |
| [0002](adr/0002-manifest-driven-psoc-sync.md) | Manifest-driven PSoC source sync, `--check` in CI (D2) | **Superseded by 0043** |
| [0003](adr/0003-codegen-yaml-parser-pyyaml.md) | PyYAML as codegen parser (D3) | Accepted |
| [0004](adr/0004-protocol-v0-2-before-m1.md) | Protocol v0.2/v0.3 amendment before M1, bead P0 (D4) | Accepted |
| [0005](adr/0005-python-naming.md) | `arlobot` / `arlo` / `arlo-bridge` naming (D5) | Accepted |
| [0006](adr/0006-ci-substrate-tools-ci-sh.md) | `tools/ci.sh` sole authoritative gate (D6) | Accepted |
| [0007](adr/0007-vendored-unity-cmock.md) | Vendored pinned Unity + CMock (D7) | Accepted |
| [0008](adr/0008-bead-granularity.md) | Leaf-level ~34 beads, doc-cited acceptance (D8) | Accepted |
| [0009](adr/0009-design-docs-home-plan-dir.md) | Design docs home: `plan/` (D9) | **Superseded by 0015** |
| [0010](adr/0010-committed-generated-files.md) | Generated files committed; regen-diff gate (D10) | Accepted |
| [0011](adr/0011-acceptance-environment-no-hw.md) | No HW/ROS; Docker `ros:humble`; on-target deferred (D11) | Accepted |
| [0012](adr/0012-trunk-milestone-tags-commits.md) | Trunk + milestone tags; Conventional Commits scopes (D12) | Accepted |
| [0013](adr/0013-no-libm-core-arlo-sincos.md) | No libm in core; `arlo_sincos` ≤ 5e-7 (A6) | Accepted |
| [0014](adr/0014-python-floor-3-10.md) | `arlobot` dist requires Python ≥ 3.10 (A7) | Accepted |
| [0015](adr/0015-frozen-specs-home-docs-specs.md) | Frozen specs home: `docs/specs/` (revises D9) | Accepted 2026-12-20 |
| [0016](adr/0016-spec-change-process.md) | Spec change process: amendment + ADR; derived docs follow | Accepted 2026-12-20 |
| [0017](adr/0017-f4-hardware-safety-requirements.md) | F4 hardware safety requirements: ESTOP interlock, overcurrent cutoff, relay verification (C12) | Accepted 2026-12-20 |
| [0018](adr/0018-repeated-hello-reset-semantics.md) | Protocol amendment v0.4: repeated-HELLO reset semantics — forced IDLE, latches survive (new §2.2) | Accepted 2026-12-20 |
| [0019](adr/0019-odom-model-frozen-midpoint.md) | Protocol amendment v0.5: frozen odom model — conversions + midpoint integration (new §4.1) | Accepted 2026-12-20 |
| [0020](adr/0020-bridge-session-link-rules.md) | Protocol v0.6 + plan C14: bridge session/link rules and frozen ROS bridge contract (§7.1, tests T1–T8) | Accepted 2026-12-20 |
| [0021](adr/0021-bridge-loop-deadline.md) | Plan amendment C15: bridge loop deadline pinned to 200 ms, non-configurable (§7.1, test T9) | Accepted 2026-12-20 |
| [0022](adr/0022-telemetry-flood-test.md) | Plan amendment C16: telemetry-flood overload test T10 added to §7.1 (test-only) | Accepted 2026-12-20 |
| [0023](adr/0023-milestone-status-and-f4-report-requirements.md) | Plan/safety amendment C17: milestone tags are code-complete markers; F4 report content frozen as safety §8.2 V1–V5 | Accepted 2026-12-20 |
| [0024](adr/0024-lvd-on-target-report-item.md) | Safety §8.2 item V6 + frozen §2 DLVI configuration: measured trip behavior, interrupt-not-reset evidence, timestamped trip-to-IDLE/relay chain (stamped as C18; revised per independent review) | Accepted 2026-12-20 |
| [0025](adr/0025-robot-deployment-topology.md) | Robot deployment topology: off-board host assumed, onboard-SBC target open, network-attached MCU rejected for now | Accepted 2026-12-20 |
| [0026](adr/0026-serial-library-cdc-semantics.md) | Serial transport: pyserial over raw termios; CDC connect/disconnect and `flock` semantics | Accepted 2026-12-22 |
| [0027](adr/0027-tools-container.md) | Project tools container (tools/Dockerfile) with socket-mode coexistence | Accepted 2026-12-23 |
| [0028](adr/0028-tool-container-version-source-of-truth.md) | Tools container is the source of truth for toolchain versions | Accepted 2026-12-23 |
| [0029](adr/0029-textual-operator-console.md) | Textual for the operator console, contained in an optional extra | Accepted 2026-12-25 |
| [0030](adr/0030-loop-health-suspend-resume.md) | Loop-health monitor: per-tick missed-tick counting and the suspend/resume contract | Accepted 2026-12-25 |
| [0031](adr/0031-nvm-erase-wdt-feed-hook.md) | WDT feeding during NVM_ERASE: core-owned per-row feed hook; sim WDT window 200 ms | Accepted 2026-12-25 |
| [0032](adr/0032-dbc-header.md) | Design-by-contract header (`core/dbc.h`): stable numeric labels, kind-tagged fault handler, contracts stay on in production | Accepted 2026-12-25 |
| [0033](adr/0033-reset-nvm-erase-contracts.md) | RESET/NVM_ERASE contracts: mid-commit deferral, post-ACK erase failure, magic rejection, TX drain | Accepted 2026-12-25 |
| [0034](adr/0034-sync-dispatcher-mid-commit-deferral.md) | Synchronous dispatcher stands: mid-commit RESET/NVM_ERASE deferral is structural (option c) | Accepted 2026-12-25 |
| [0035](adr/0035-nvram-commit-verify-durability-scope.md) | NVRAM commit verify: byte-exact read-back; scoped durability contract (no fsync/O_DSYNC) | Accepted 2026-12-25 |
| [0036](adr/0036-nvram-commit-abort-on-read-failure.md) | NVRAM commit abort on slot classification read failure (header or payload) | Accepted 2026-12-25 |
| [0037](adr/0037-nvram-boot-classification-read-failure.md) | NVRAM boot classification read failure sets the blob fault | Accepted 2026-12-25 |
| [0038](adr/0038-raw-motor-clamp-policy.md) | RAW_MOTOR validation: CLAMP to ±500 µs at ingest, malformed silent drop, decode-gated watchdog liveness (protocol v0.7) | Accepted 2026-12-26 |
| [0039](adr/0039-cmd-vel-finiteness-precedence.md) | CMD_VEL finiteness check precedes the PID mode gate: non-finite payload is `NACK(BAD_PAYLOAD)` in every mode, only non-finite rejects count in `cmd_reject_count` (safety-v0 C22 / protocol v0.8) | Accepted 2026-12-26 |
| [0040](adr/0040-nvram-seq-exhaustion-pre-write-rejection.md) | NVRAM seq exhaustion: commit rejected before any write at `max(valid seq) == 0xFFFFFFFE` (fault + `NACK(NVM_ERROR)`, `NVM_ERASE` recovery); boot does not fault a VALID max-seq slot (nvram-blob-v0 A7) | Accepted 2026-12-26 |
| [0041](adr/0041-ping-pong-only-client-blind-liveness.md) | `PING` is PONG-only (never ACKed; malformed-`PING` `NACK` is an error-rejection exception); §3.1 window carve-outs; RAW-watchdog liveness is client-blind with frame-arrival stamping and tick-granular expiry (protocol v0.9) | Accepted 2026-12-27 |
| [0042](adr/0042-retire-zig-sandbox-fallback.md) | Retire the zig-cc sandbox compiler fallback; the tools container is the only sanctioned toolchain | Accepted 2026-12-27 |
| [0043](adr/0043-psoc-source-roots.md) | PSoC Creator in-place source references replace the manifest-sync design (replaces plan D2, §3.2) | Accepted 2026-12-27 |
| [0044](adr/0044-psoc5lp-wdt-window-and-dlvi-interim.md) | Amend frozen WDT timeout to the realizable PSoC5LP 256–384 ms window (safety C23); record the DLVI poll interim pending the vector-0 fix | Accepted 2026-12-29 |
| [0045](adr/0045-psoc5-dbc-fault-policy.md) | PSoC5LP DbC fault policy: relay-first halt, `.noinit` violation record, hard-fault marker reuse (no protocol change); reset-loop risk and no-assert rule during NVM row writes | Proposed 2026-12-31 |
| [0046](adr/0046-caltab-identity-fallback-slope.md) | Cal identity fallback maps nominal full-scale cps (~4100 at §7 defaults) to the ±500 µs band: `pwm = 1500 + round(500·|cps|/4100)` (protocol §6 v0.10); fixes the ~8–9x hotter uncalibrated plant gain | Accepted 2026-12-31 |
| [0047](adr/0047-caltab-zero-cps-anchor-semantics.md) | Cal zero-cps anchor semantics: `pwm(0)` = stored anchor `pwm_z` (measured deadband knee, may exceed 1500 µs) — creep-at-knee, no forced neutral; mirror identity exact for `m > 0`, reads `2·pwm_z` at `m = 0` (protocol §6 v0.11) | Accepted 2026-12-31 |

Raw interview inputs behind the specs: [`adr/context/`](adr/context/) (`context-brief`,
audit trail only).

## Templates

| Template | Purpose |
|---|---|
| [f4-hardware-session-report-template.md](templates/f4-hardware-session-report-template.md) | C12/C17/C18 hardware evidence report for F4 R1–R4, V1–V6, and C6 disposition |

## Guides — derived from the specs

| Document | Audience |
|---|---|
| [getting-started.md](getting-started.md) | New contributor: prerequisites, layout, build/test/codegen commands |
| [contributing.md](contributing.md) | Commit/bead/doc conventions, CI gate expectations |
| [glossary.md](glossary.md) | Ubiquitous language shared by specs, code, and beads |
| [design/psoc5-adapter-mapping.md](design/psoc5-adapter-mapping.md) | F2/F4 working analysis: legacy generated-code call sites → new port/adapter seam, open questions |
| [architecture/arlo-acceptance-inventory.md](architecture/arlo-acceptance-inventory.md) | Acceptance-testing owners: every prioritized spec requirement mapped to its evidence, environment, gate, and status, plus the gap register |

## Reference material (read-only)

| Path | Kind |
|---|---|
| [arlobot_freesoc/README.md](arlobot_freesoc/README.md) | `current-state` reverse-engineered reference of the legacy firmware, with PlantUML diagrams (`arlobot_freesoc/diagrams/`) |
| `datasheets/` | Component datasheets (PSoC 5LP CY8C58LP) |
| `templates/` | House templates (architecture index) |

## Ownership rules

- `arlobot_freesoc/` and the reference sub-folders here (`arlobot_freesoc/`,
  `datasheets/`) are read-only: no build, codegen, or generated artifact ever writes
  into them (repo-plan-v0 §2).
- `specs/` and `adr/` are maintained through the amendment process only.
- Guides are updated in the same change set as the amendment they follow.

## Start here

1. New to the project → [getting-started.md](getting-started.md), then
   `specs/repo-plan-v0.md`.
2. Implementing a bead → its acceptance criteria cite a spec section; open that spec.
3. Questioning a design choice → find the ADR; raw inputs in `adr/context/`.
4. Wondering what the legacy firmware did → `arlobot_freesoc/README.md`.
