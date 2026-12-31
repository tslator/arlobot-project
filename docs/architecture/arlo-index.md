# ArloBot Core Architecture — Index

Architecture documentation for the **new ArloBot Core reimplementation** —
PSoC 5LP firmware, host link protocol, and host tooling — in
[`firmware/`](../../firmware/), [`host/`](../../host/),
[`protocol/`](../../protocol/) (target tree per
[repo-plan-v0](../specs/repo-plan-v0.md); directories not yet created — the
set describes the frozen design ahead of the first commit).

- **Purpose:** support engineers implementing or reviewing the ArloBot Core
  beads (m1–m5) — they must be able to see what the frozen specs require of
  each subsystem, how the firmware, link, and host tools fit together, which
  behaviors are safety-critical, and which points are still assumption or
  unknown so nothing speculative is treated as settled.
- **Scope:** the **new implementation only**, as defined by the five frozen
  specs ([protocol](../specs/arlobot-protocol-v0.md),
  [nvram](../specs/nvram-blob-v0.md), [safety](../specs/safety-v0.md),
  [cal-capture](../specs/cal-capture-v0.md),
  [repo-plan](../specs/repo-plan-v0.md)) and the ADRs in
  [`../adr/`](../adr/). Explicitly out of scope: the legacy
  [`arlobot_freesoc/`](../../arlobot_freesoc/) tree (read-only bootstrap
  reference — no legacy implementation detail belongs in this set), physical
  hardware bring-up (deferred to bead F4, [ADR-0011](../adr/0011-acceptance-environment-no-hw.md)),
  and ROS 2 internals beyond the bridge boundary.
- **Evidence:** no implementation code exists yet, so claims cite **frozen-spec
  sections** (e.g. `protocol §5.2`) instead of `file:line` — a recorded
  deviation ([below](#deviations-from-the-template)). Every element and
  relationship in this set is graded **F** (frozen-spec requirement), **A**
  (**assumption**), or **U** (**unknown**) in
  [arlo-evidence.md](arlo-evidence.md); A/U rows appear **dashed** in the
  diagrams.
- **Diagrams:** PlantUML sources in [`src/`](src) (`arlo-*.puml`), rendered
  SVGs co-located beside the documents (rendered via the local PlantUML CLI,
  PlantUML = 1.2026.10, `!pragma layout smetana` — no Graphviz installed; see
  the [tooling record](#tooling-record)). GitHub/VS Code preview the `.puml`
  sources via extension; the committed SVGs are the canonical rendered view,
  embedded in each document with a source link.

## Document set

| Document | Viewpoint | Answers |
|---|---|---|
| [arlo-overview.md](arlo-overview.md) | Context (C4 L1) | What ArloBot Core is, who operates it, what external systems it talks to, over what links |
| [arlo-modules.md](arlo-modules.md) | Logical / container | How the firmware core, sim, host tools, bridge, and codegen decompose, and where each behavior lives |
| [arlo-deployment.md](arlo-deployment.md) | Deployment | On which machine each process runs, over which network, and who owns the MCU link — sim/dev loop vs. physical robot ([ADR-0025](../adr/0025-robot-deployment-topology.md)) |
| [arlo-runtime.md](arlo-runtime.md) | Runtime | What runs when: boot, session start, control ticks, watchdogs, timing budgets |
| [arlo-console.md](arlo-console.md) | Logical (host console) | How the console core, CLI verb adapters, and Textual TUI layer; shared wording; install/run and the `arlo-tui` extra; the DR pose-estimate caveat ([ADR-0029](../adr/0029-textual-operator-console.md)) |
| [arlo-state-machines.md](arlo-state-machines.md) | Runtime / behavioral | Which modes and fault states exist and what moves the board between them |
| [arlo-protocols.md](arlo-protocols.md) | Data / protocol | Framing, session handshake, message classes, ACK/timeout rules on the link |
| [arlo-nvram.md](arlo-nvram.md) | Data | How config and calibration persist: slots, headers, commit, recovery |
| [arlo-safety.md](arlo-safety.md) | Cross-cutting (safety) | Which six layers keep the motors safe and what each one does on failure |
| [arlo-development.md](arlo-development.md) | Development | Build topology, codegen, tests, the CI gate, versioning and milestones |
| [arlo-maintenance-notes.md](arlo-maintenance-notes.md) | — | Maintenance-critical findings, hazards, and open questions |
| [arlo-evidence.md](arlo-evidence.md) | — | Evidence ledger: facts, assumptions, unknowns with spec citations |
| [arlo-traceability.md](arlo-traceability.md) | — | Trace chains for the highest-risk behaviors: spec section → component design → plan bead → test → evidence class (sim / F3 / F4) |
| [arlo-acceptance-inventory.md](arlo-acceptance-inventory.md) | — | Acceptance evidence inventory: every prioritized spec requirement → its test/manual evidence, environment, runner/gate, and automated / manual / not-verified status, with the gap register |

### Component designs ([`docs/design/`](../design/))

Nine-section derived design docs (purpose/scope · responsibilities ·
decomposition · interfaces · behavior/concurrency · error/safety · resources ·
verification · unresolved decisions):

| Design | Component |
|---|---|
| [mcu-firmware.md](../design/mcu-firmware.md) | `arlobot_core` + port seam + sim/PSoC adapters |
| [host-link-cli-cal.md](../design/host-link-cli-cal.md) | link client, `arlo` console, `arlo cal capture` |
| [ros-bridge-deployment.md](../design/ros-bridge-deployment.md) | ROS 2 bridge node, `arlobot_msgs`, container/deployment runtime |
| [protocol-shared-data.md](../design/protocol-shared-data.md) | `protocol/spec.yaml` codegen pipeline, vectors parity, versioning, shared blob codec |

## Shared glossary (names used identically across all views)

- **ArloBot Core** — the new reimplementation: PSoC 5LP firmware core, host
  Python package, ROS 2 bridge, and codegen tooling, per
  [repo-plan-v0](../specs/repo-plan-v0.md) D1–D12.
- **`arlobot_freesoc/`** — the legacy firmware tree, **read-only reference
  material**; no new design element derives from it (plan §2 ownership rule).
- **Board / target** — the CY8C58LP (PSoC 5LP) robot controller; on-target
  work deferred to bead F4 ([ADR-0011](../adr/0011-acceptance-environment-no-hw.md)).
- **Sim board** — `firmware/adapters/sim/main.c`: host-compiled twin running the
  same core protocol state machine as firmware; board_id `0x51C7_0001` (protocol §2).
- **Core (`arlobot_core`)** — the static C library (`core/*.c` + `gen/*.c`)
  shared by firmware and sim; `-std=c11 -Wall -Wextra -Werror`, no libm, no
  libc beyond `<stdint.h>`/`<string.h>` (plan §2, §3.1 A6, [ADR-0013](../adr/0013-no-libm-core-arlo-sincos.md)).
- **Ports layer** — `firmware/ports/`: include-only hardware interface the core
  compiles against; real PSoC implementation lands with bead F4 (plan §3.1).
- **Host link** — USB CDC virtual COM (hardware) or TCP socket (sim), nominal
  1 Mbps, framing baud-independent; COBS-framed binary protocol (protocol §1);
  both ends of the sim TCP link set `TCP_NODELAY` (B7, protocol §1.3).
- **`arlo` (console CLI)** — the Python ≥3.10 host package: v1 verbs `hello`,
  `status` (stream), `mode`, `cmd`, `estop`, `estop-clear`, `ping` with
  `--tcp`/`--port` connect, plus `arlo cal capture` (plan D5, §7 H1, cal §8,
  [ADR-0014](../adr/0014-python-floor-3-10.md)).
- **Bridge** — `host/src/arlobot/bridge/`: ROS 2 Humble node translating the link to
  `cmd_vel`/`odom`/status topics; forces `telem.status_hz ≥ 1` (B6) and
  `TCP_NODELAY` (B7) (plan §7 B1–B2; protocol §1.3, §3.2).
- **Session** — HELLO-gated link session identified by `board_id`; the bridge
  holds the port `flock`; in sim, control transfers to the client that most
  recently completed `HELLO` (others get `NACK(BUSY)`); strict window-1
  sequencing, 100 ms ACK timeout (500 ms for `CFG_SAVE`/`CAL_WRITE_TABLE`),
  500 ms host link-loss timer (protocol §2–§3).
- **Modes** — firmware operating states: `IDLE`, `PID`, `RAW`, entered via
  `SET_MODE` (0x11); ESTOP is a latched condition available in every mode, and
  a latched `fw_fault` forces IDLE (protocol §5.2, safety §5, §8).
- **ESTOP** — emergency stop message (0x12), accepted in all modes including
  IDLE; relay cut + PWM center + latch (`estop_latched`, STATUS bit 0);
  released only by `ESTOP_CLEAR` (0x13, magic `0x53544F50`) (protocol §4, §5.2,
  safety §8).
- **ROM bounds** — the frozen safety range table for config values, enforced at
  set, save, and load (safety §7).
- **NVRAM slots** — four 256 B flash slots with 16 B headers: config A/B
  @0x0000/0x0100, cal A/B @0x0200/0x0300; commit = write the non-VALID slot,
  boot loads the highest-seq VALID copy (nvram §2–§5).
- **Cal table** — 14-point µs→cps motor calibration per motor (capture ladder;
  the table holds up to 16 points), linear
  interpolation, host-captured via `arlo cal capture` (protocol §6,
  cal-capture spec).
- **Codegen** — `protocol/spec.yaml` → `firmware/gen/arlobot_codec.{h,c}` +
  `host/src/arlobot/gen/codec.py` (+ `protocol/DESIGN.md`, `protocol/vectors/`);
  generated files committed; `tools/check_codegen.py` gates drift (plan D3,
  D10, [ADR-0003](../adr/0003-codegen-yaml-parser-pyyaml.md),
  [ADR-0010](../adr/0010-committed-generated-files.md)).
- **`tools/ci.sh`** — the single authoritative quality gate, 7 steps (plan D6,
  [ADR-0006](../adr/0006-ci-substrate-tools-ci-sh.md)).
- **Milestone tags** — `m1-sim-e2e` … `m5-parity` — **waived** (plan C19,
  2026-12-23): the project works directly out of `main` and no tag is cut. The
  C17 rule survives as a bead-close/status-surface rule — F3/F4 beads stay
  open until their session reports exist
  (plan D12, §6 C17/C19, [ADR-0012](../adr/0012-trunk-milestone-tags-commits.md),
  [ADR-0023](../adr/0023-milestone-status-and-f4-report-requirements.md)).
- **Beads** — project tasks tracked with `bd` per [`AGENTS.md`](../../AGENTS.md);
  F3 = human-gated PSoC Creator build, F4 = deferred on-target hardware work
  (report content frozen in safety §8.1 R1–R4 and §8.2 V1–V6).

## Cross-view identity table

Names reconciled across all views (`arch-validate-cross-view`). Any view using
a different spelling is a defect.

| Element | Canonical name | Appears in | Notes |
|---|---|---|---|
| Firmware logic | `arlobot_core` | modules, runtime, development | static lib shared by firmware + sim |
| Test double of board | Sim board | overview, runtime, development | "sim" alone is ambiguous — use "Sim board" |
| Physical link | Host link (USB CDC / TCP, nominal 1 Mbps) | overview, protocols | "serial" only as a prose synonym; the transport is USB CDC on target, TCP in sim |
| Session gate | HELLO / HELLO_ACK | overview, runtime, protocols | same frames in sim and on-target |
| Emergency stop | ESTOP (0x12) | state-machines, runtime, safety, protocols | never "e-stop" as a name; released only by `ESTOP_CLEAR` (0x13) |
| Firmware fault state | latched `fw_fault` (forces IDLE) | state-machines, safety, protocols | `FAULT` (0x50) is the wire message; distinct from the WDT reset class |
| Safety range table | ROM bounds | config in modules, safety, nvram | enforced at set/save/load |
| Persistence | NVRAM slots A/B | nvram, modules, safety | "EEPROM" only as datasheet synonym |
| Cal data | Cal table (14 pts) | nvram, protocols, modules | captured by `arlo cal capture` |
| Gate script | `tools/ci.sh` | development, maintenance | the only authoritative gate |

## Acceptance checklist

Done-criteria for this set (`arch-acceptance-criteria`):

- [x] One question per document; one abstraction level per diagram, stated in
      each diagram title.
- [x] Every diagram element traces to an F/A/U row in
      [arlo-evidence.md](arlo-evidence.md); A/U rows drawn dashed.
      *(Re-checked 2026-12-20 after the set-wide repair: the ledger was fully
      re-derived from the frozen specs and all nine `.puml` sources were
      reworked against it; pre-correction elements no longer appear. The
      deployment view added the tenth source, derived against the same
      ledger.)*
- [x] Legend in every diagram: solid = frozen-spec requirement, dashed =
      assumption/unknown; color paired with stereotype, never color-only.
- [x] Parse gate passes: `plantuml -checkonly src/arlo-*.puml` (via
      [`render.sh`](render.sh)).
- [x] Every render exists and is nonempty (`render.sh` enforces).
- [x] Every embed has alt text and a link to its `.puml` source.
- [x] Cross-view identity table reconciled; glossary terms used identically.
      *(Re-checked 2026-12-20: the `.puml` sources now use the corrected
      names; markdown documents, diagrams, and this table are reconciled.)*
- [x] No `arlobot_freesoc` implementation detail leaked into the set
      (verified by grep; references are pointers only).

## Tooling record

- **Renderer:** PlantUML **1.2026.10**, local CLI (`plantuml`), Java runtime
  supplied by the CLI wrapper. No Graphviz installed → every diagram uses
  `!pragma layout smetana` (set in the shared style).
- **Vendored style:** [`src/style.puml`](src/style.puml) — shared skinparams +
  `<<A>>`/`<<U>>` dashed-border stereotypes; included by relative path
  `!include style.puml`. No remote `!include` URLs anywhere
  (`arch-plantuml`).
- **C4 macro library:** not vendored — the context view uses plain rectangles
  with shape/color conventions declared in its legend
  (`arch-c4-plantuml` deviation).
- **Reproduce:** `sh docs/architecture/render.sh` — runs `-checkonly`, then
  `-tsvg`, moves SVGs beside the documents, and fails if any render is
  missing or empty (`arch-validate-syntax-rendering`).
- **Version control:** `.puml` sources and rendered `.svg` are both committed;
  SVGs are build products, never hand-edited (`arch-diagram-source-control`).

## Deviations from the template

1. **Evidence citations are spec-section references, not `file:line`.** The
   template assumes a source tree to cite; this set documents a frozen design
   whose implementation does not exist yet. Citations use the shorthand keys
   below. When beads m1+ land, the ledger should gain `file:line` columns.
2. **Legend semantics.** The template's default is solid = current state /
   dashed = proposed. This set documents a single not-yet-built design, so
   there is no "current state" to contrast. Adopted instead (approved for this
   set): **solid border = frozen-spec requirement (grade F)**; **dashed border
   = assumption (A) or unknown (U)**. Nothing speculative is drawn solid —
   the template's core rule is preserved.

## Citation keys

| Key | Source |
|---|---|
| `protocol §n` | [arlobot-protocol-v0.md](../specs/arlobot-protocol-v0.md) |
| `nvram §n` | [nvram-blob-v0.md](../specs/nvram-blob-v0.md) |
| `safety §n` | [safety-v0.md](../specs/safety-v0.md) |
| `cal §n` | [cal-capture-v0.md](../specs/cal-capture-v0.md) |
| `plan §n` / `plan Dn` / `plan Bn` | [repo-plan-v0.md](../specs/repo-plan-v0.md) (sections, decisions, bridge constraints) |
| `ADR-nnnn` | [`../adr/`](../adr/) |
