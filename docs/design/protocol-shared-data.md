> **Provenance** — Kind: `derived-guide` · Component design derived from the
> frozen specs in [`../specs/`](../specs/) and never overriding them. Set
> index: [arlo-index.md](../architecture/arlo-index.md). Evidence IDs `[E##]`
> → [arlo-evidence.md](../architecture/arlo-evidence.md). Follows the Chief
> Architect component-design template (nine sections); unresolved decisions
> are listed separately from frozen requirements in §9.

# Component Design — Protocol Contract and Shared Generated Data

**Component:** `protocol/` (spec.yaml + codegen + vectors + generated
reference) and the codec/blob-format layer it feeds into both C and Python.
**Audience:** anyone editing the protocol surface, reviewing a spec.yaml
change, or debugging a C↔Python codec disagreement.

## 1. Purpose and scope

This component is the **single source of truth for every shared data
contract**: the wire protocol, the config-key table, the calibration table
format, and the NVRAM blob layout are defined once in `protocol/spec.yaml`
and *generated* into C and Python, so the MCU, host tools, bridge, and tests
cannot drift apart [E116]. It also owns the versioning rules that decide when
a change is additive versus breaking.

In scope:

- `protocol/spec.yaml` — the hand-edited contract (messages, enums, 19 config
  keys + ROM bounds, timing constants; [plan §4](../specs/repo-plan-v0.md)).
- `protocol/codegen/` — the generator (`python -m arlobot_codegen`,
  PyYAML-only, deterministic [E117]; [ADR-0003](../adr/0003-codegen-yaml-parser-pyyaml.md)).
- The four committed outputs: C codec, Python codec, `protocol/DESIGN.md`,
  `protocol/vectors/` ([ADR-0010](../adr/0010-committed-generated-files.md)).
- The regen-diff gate (`tools/check_codegen.py`, CI step 1) [E118].
- The **blob codec relationship**: the cal payload is the protocol §6 body
  verbatim, so wire and NVRAM share one codec (nvram §3.1); the config
  payload is the protocol §7 key order [E87].

Out of scope: how the codecs are *used* (see
[mcu-firmware.md](mcu-firmware.md), [host-link-cli-cal.md](host-link-cli-cal.md));
the frozen protocol semantics themselves — this design is about the pipeline
and invariants, not the message table.

## 2. Responsibilities

| # | Responsibility | Frozen source |
|---|---|---|
| R1 | Hold the one editable protocol source; every protocol fact lives there exactly once | plan §4, protocol §8 |
| R2 | Generate byte-exact C and Python codecs (encode/decode, enums, config-key table with defaults **and ROM bounds**) | plan §4 [E116] |
| R3 | Generate golden + negative conformance vectors — every message ID ≥ 1 golden vector; negatives for bad CRC, truncation, unknown ID, oversized payload | plan §4 |
| R4 | Guarantee C↔Python parity by replaying the identical vector files in both suites (`test_vectors.c` / `test_vectors.py`) | plan §4, protocol §8 |
| R5 | Keep generated artifacts never-stale: committed outputs + regenerate-and-`git diff --exit-code` gate [E118]; [ADR-0010](../adr/0010-committed-generated-files.md) | plan D10 |
| R6 | Keep codegen deterministic: byte-identical double run (P2 acceptance) | ADR-0003/0010 consequences |
| R7 | Render `protocol/DESIGN.md` from the spec so the human reference cannot drift from the machine contract | ADR-0010 |
| R8 | Enforce the version discipline on every edit: protocol major/minor policy (protocol §2.1) and NVRAM `fmt_version` strictness (nvram §7) | protocol §2.1, nvram §7 |

## 3. Internal decomposition

| Unit | Design role | Coupling rule |
|---|---|---|
| `spec.yaml` | the contract; schema per plan §4 (messages `{id,name,dir,acked,fields[]}`, enums incl. error codes/caps/STATUS flags, 19 keys + defaults + safety §7 bounds, timing constants) | never derived from outputs |
| `codegen/gen.py` + `templates/` | emit-only modules (plain f-string/emit, no template-engine deps, D3) | one emit module per output; no logic shared with runtime code |
| `vectors/` (generated) | the parity currency between C and Python test suites | consumed read-only by both suites |
| `DESIGN.md` (generated) | rendered reference for humans | same source, zero hand edits |
| `tools/check_codegen.py` | regen all four outputs + `git diff --exit-code` [E118] | CI step 1 — nothing may merge with stale artifacts |
| C codec consumers | `firmware/gen/` compiled into `arlobot_core` (both sim and PSoC builds) | never hand-edited |
| Python codec consumers | `host/src/arlobot/gen/` — runtime dependency-light (PyYAML is dev-time only [E117]) | never hand-edited |

**The shared-codec chain (why one spec covers storage too):** the cal NVRAM
payload is the protocol §6 table body verbatim and the config payload is the
protocol §7 key order (nvram §3.1) [E87] — so the *same generated codec*
round-trips a cal table on the wire and inside a flash slot, and the slot
header/CRC/state-machine layer (`nvmcore`, see
[mcu-firmware.md](mcu-firmware.md)) is the only storage-specific code. This
is deliberate: two codecs for one format is where reference implementations
diverged; this design forbids it.

## 4. Provided and required interfaces

### 4.1 Provided

- **Generated C codec API** — message structs/encoders/decoders, enums, and
  the config-key table (key ↔ index ↔ default ↔ ROM bound) consumed by
  `session.c`/`config.c`.
- **Generated Python codec API** — dataclass messages + encode/decode,
  consumed by `link/`, `cli/`, `cal/`, `bridge/`.
- **Vector files** — the conformance currency: `{message, fields,
  hex_payload (pre-COBS incl. crc16), hex_wire (COBS+delimiter)}` + negatives
  (plan §4).
- **`protocol/DESIGN.md`** — always-in-sync human reference.
- **A change procedure** — spec edits follow [ADR-0016](../adr/0016-spec-change-process.md):
  the frozen spec is amended first (stamped), *then* spec.yaml re-derives,
  then outputs regenerate in the same change.

### 4.2 Required

- The frozen documents as the upstream contract: protocol-v0 (incl.
  amendments), nvram-blob-v0, safety §7 bounds table. spec.yaml is a
  *re-expression* of them, not an independent source — a spec.yaml edit that
  isn't backed by a stamped amendment is a process violation.
- Python ≥ 3.11 + PyYAML at dev time only (D3 [E117]); nothing shipped.
- Git (the staleness gate is a `git diff`).

## 5. Behavior and concurrency

No runtime concurrency — this is a build-time component. Its "behavior" is
the pipeline contract:

1. Edit `spec.yaml` (only after the corresponding frozen-spec amendment).
2. `python -m arlobot_codegen` regenerates all four outputs deterministically
   (byte-identical double run — sort order, key order, and float formatting
   are pinned properties of the generator).
3. Both codec suites replay the regenerated vectors (parity gate).
4. `tools/check_codegen.py` proves committed outputs == fresh generation
   [E118]; CI step 1 [E120].

Version behavior on every edit (decision table, rules cited not restated):

| Change kind | Protocol version | NVRAM `fmt_version` |
|---|---|---|
| Additive message/key/field within reserved space | minor bump — old peers keep working via unknown-ID NACK (protocol §2.1) | unchanged |
| Framing/semantics break | **major** bump — mismatch refused both ways [E127] | unchanged |
| Config key order/width change | — | **bump** — old slots go INVALID, defaults + fault; no auto-migration in v0 (nvram §7) [E88] |
| Cal table body change | §6 amendment | bump (payload is §6 verbatim) |

## 6. Error and safety handling

- **Staleness is the primary failure mode** this component exists to prevent:
  hand-edited generated files or forgotten regeneration cannot survive CI
  (ADR-0010); reviewers see generated diffs in the PR itself.
- **Nondeterminism is treated as a defect**: the double-run byte-identity
  requirement makes "layout noise" impossible, so any regen diff is a real
  contract change.
- **Bounds travel with the keys**: the ROM bounds table (safety §7) is part
  of spec.yaml, so a bounds change is impossible to forget in the generated
  config table — the three-point enforcement (CFG_SET/SAVE/load) reads the
  generated table ([mcu-firmware.md](mcu-firmware.md) §6).
- **Negative vectors** make decoder hardening testable on both languages
  identically (bad CRC, truncation, unknown ID, oversized payload).
- **Evidence class:** all of this is CI-verifiable and closes M0/P-bead
  markers; it is contract-testing, not safety evidence — F3/F4 gates live in
  the component docs that *use* the codecs.

## 7. Resource constraints

| Constraint | Value / rule | Source |
|---|---|---|
| Codegen deps | Python ≥ 3.11 + PyYAML only; no template engines (D3 [E117]; ADR-0003) | plan §4 |
| Shipped deps | generated codecs carry no third-party deps; C codec obeys core rules (C11, no libm) | plan §2, D5 |
| Determinism | byte-identical double run (P2) | ADR-0003/0010 |
| Sizes | payload sizes frozen (76 B config / 134 B cal); `payload_size` exact-match rule (nvram §7) [E76] | nvram §3.1, §7 |
| Vector coverage | ≥ 1 golden vector per message ID + the four negative classes | plan §4 |

## 8. Verification

- **Parity gate:** `test_vectors.c` (CTest/Unity) and `test_vectors.py`
  (pytest) replay identical vector files — a codec disagreement fails CI
  with a named vector.
- **Staleness gate:** `tools/check_codegen.py` as CI step 1 [E118], [E120].
- **Session conformance** (protocol §8): both suites cover HELLO version
  negotiation (v0.2), repeated-`HELLO` handover effects (v0.4), and the host
  suite covers v0.6 teardown/reconnect rules via plan §7.1 T4–T6, T8.
- **Blob codec parity:** nvram T1–T13/T15/T17 run against the same generated
  cal/config codec in C; sim↔PSoC golden-blob parity (T14) is **F4-gated**
  [E139] — vectors prove codec agreement, not flash behavior.
- All executed under `tools/ci.sh` [E120].

## 9. Unresolved decisions

| # | Open point | Status / gate |
|---|---|---|
| D1 | spec.yaml ↔ frozen-spec drift checking: today the pairing is process (ADR-0016) + review; an automated spec.yaml-vs-specs checker does not exist | **A** — accepted for v0; candidate tool if drift ever bites |
| D2 | `fmt_version` migration code path (read old → convert → rewrite) | frozen deferred: fields exist precisely so a *future* firmware can do this (nvram §7); no v0 work |
| D3 | Vector corpus growth policy (fuzzing-derived vectors into `vectors/`?) | **U** — vectors are generated from spec.yaml by design; adding captured corpora would need an ADR |
| D4 | Config FACTORY-vs-VALID host visibility (C8) | frozen accepted limitation (nvram §10) — revisit only via protocol amendment, tracked in [host-link-cli-cal.md](host-link-cli-cal.md) §9 |

Everything not listed above is frozen: this document cites spec sections and
restates no table; conflicts resolve in favor of [`../specs/`](../specs/)
(ADR-0016).
