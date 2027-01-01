> **Provenance** — Kind: `derived-guide` · Follows the frozen specs in [`../specs/`](../specs/) and never overrides them. Set index: [arlo-index.md](arlo-index.md). Evidence IDs `[E##]` → [arlo-evidence.md](arlo-evidence.md).

# Arlo v0 Acceptance Requirements Inventory

## Purpose and reading rules

This document is the survey deliverable for the acceptance-testing epic: it enumerates
every prioritized acceptance requirement or clause in the frozen specs and records, for
each one, the existing evidence that would satisfy it (automated test or manual
procedure), the precise source location of that evidence, the measurable pass
criterion, the environment the evidence runs in, the runner or gate that executes it,
and whether the requirement is currently automated, manual, or not yet verified.

It is an **inventory of evidence**, not a requirements database. [arlo-traceability.md](arlo-traceability.md)
owns requirement-to-code traceability and this document deliberately does not compete
with it. Requirements are **cited, never restated**: each row names the spec section and
clause identifier and leaves the normative wording where it lives. If this file and a
spec ever disagree, the spec is correct and this file is the bug.

Column meanings, used consistently in every table below:

| Column | Meaning |
| --- | --- |
| Requirement | Spec section plus the clause or scenario identifier the spec itself uses (`S5`, `T12`, `§7.1 T3`, `Z1`, …). No paraphrase of the normative text. |
| Evidence | `file::test` and line of the concrete test function, script, or manual recipe. `—` when nothing exists. |
| Pass criterion | The measurable check the evidence performs, as the evidence implements it. |
| Environment | `sim` (host-simulated firmware), `unit` (host unit test with mocks), `ROS container`, or `physical hardware` (F3/F4). |
| Runner / gate | The command or `tools/ci.sh` step that executes it. `none` means nothing runs it automatically. |
| Status | `automated`, `manual`, or `not verified`. |
| Notes / gaps | Known shortfalls, relaxations, or follow-ups. Empty means nothing notable was found during the survey. |

The `Environment` column enforces the F3/F4 hardware boundary: a `sim` or `unit` row is
**never** evidence of hardware verification. Requirements whose only honest environment
is physical hardware are listed with `not verified` and the F3/F4 bead that owns them,
even where a simulation exercises a similar code path.

The layer and area axes used by the test suite (`unit`/`integration`/`system`, and
`protocol`/`control`/`nvm`/`cal`/`tune`/`link`/`bridge`/`tui`/`cli`) are orthogonal to
this inventory; acceptance is a third axis. Rows are written so they can be mapped onto
those selectors later, but no existing test is renamed by this document.

## Runners and gates referenced below

All commands run through the sanctioned tools container (ADR-0027/0028): `./tools/make.sh <cmd>`
(or `make <cmd>` on a host with make). `tools/make.sh` exposes the whole gate plus a few
pre-defined subsets; **`ci` takes no step arguments** — it always runs every step.

`tools/ci.sh` is the push-time authority and is the layer that accepts individual
steps. Its `ALL_STEPS` (full gate) is:

`codegen · build · test · sim · cal · format · docker · valgrind · sanitize · beads-lint`

plus the opt-in extras `plt-scan` and `tsan`.

To run an arbitrary step subset — including `docker` and `beads-lint`, which have no
`tools/make.sh` alias — use the same container entry point `tools/make.sh` uses
internally (its `gate()` function):

```bash
./tools/run.sh sh -c 'sh tools/bootstrap.sh && ./tools/ci.sh <steps...>'
# e.g. ./tools/run.sh sh -c 'sh tools/bootstrap.sh && ./tools/ci.sh build plt-scan'
```

The `ci.sh <step>` shorthand in the table below denotes that step, not a distinct
command. Where a `tools/make.sh` alias exists it is not always the same word, and
some steps are run after an explicit build:

| `ci.sh` step | `tools/make.sh` alias |
| --- | --- |
| `codegen` | `codegen` |
| `build` | `build` |
| `test` | `test` (`gate build test`) |
| `sim` | `sim-smoke` (bare `make sim` is the operator foreground simulator, not this step) |
| `cal` | `cal` |
| `format` | `format` |
| `docker` | — no alias |
| `valgrind` | `valgrind` (`gate build valgrind`) |
| `sanitize` | `sanitize` (own ASan+UBSan tree) |
| `beads-lint` | — no alias |
| `plt-scan` (opt-in) | `plt-scan` (`gate build plt-scan`) |
| `tsan` (opt-in) | `tsan` (own TSan tree) |

| Runner | What it executes |
| --- | --- |
| `ci.sh codegen` | Deterministic double-run of the protocol codegen + `check_codegen.py` regen-diff check. |
| `ci.sh build` | CMake configure + build of core, firmware, host, tests. |
| `ci.sh test` | `ctest -E '^sim_smoke$'`; `pytest host/ -m 'unit or integration' -n4`; then the serial `-m 'not (unit or integration)'` set; `protocol/codegen/tests/`; `firmware/test/test_port_mocks.py`. |
| `ci.sh sim` | `firmware/test/sim_smoke.py` (the end-to-end simulated-firmware scenario suite). |
| `ci.sh cal` | `firmware/test/test_cal_ci_acceptance.py` (cal-capture §10 acceptance). |
| `ci.sh docker` | Builds the bridge image only; **SKIPs without a Docker daemon**. Does not run bridge tests. |
| `ci.sh valgrind` / `sanitize` | Memory and sanitizer runs over the unit layer. |
| `ci.sh format` | `clang-format --dry-run`, `black`/`ruff` on Python. |
| `ci.sh beads-lint` | Bead description gate (see gap G10). |
| `ctest -L <label>` | Label selection: `unit;protocol`, `unit;control`, `unit;nvm`, `unit;cal`, `unit;tune`, `unit;link`, `system;protocol`, `system;control`. |
| `pytest -m <layer>` / `-a <area>` | Layer and area markers assigned in [host/tests/conftest.py](../../host/tests/conftest.py). |
| `./tools/make.sh test-ros` | Daemon-host ROS acceptance gate ([tools/ros_acceptance.sh](../../tools/ros_acceptance.sh), bead `arlobot-ourl.4`): Leg A runs `host/tests/test_bridge_ros_docker.py` T1–T10 inside `arlobot-bridge:dev`; Leg B runs the B3 compose smoke. Timestamped report + raw logs under `reports/ros-acceptance/` (untracked evidence); exit 0 pass / 1 fail / 3 incomplete. **Not a `ci.sh` step** — it needs a reachable Docker/Podman daemon, so it runs only on a designated daemon host; the hosted CI acceptance step lists these legs `NOT VERIFIED` until such a run exists (`arlobot-ourl.6`, gap G4). |
| `docker/README.md` manual recipes | Fallback for debugging a single case: the in-image `ros:humble` pytest recipe and the standalone compose smoke. |

`host/tests/conftest.py` reports infrastructure skips (`not built`, `docker`, `ros`) in a
terminal summary, so a green run with skips is not a green run of that evidence.

## 1. Milestone acceptance clauses — [repo-plan-v0.md §7](../specs/repo-plan-v0.md)

Each row is one bead's acceptance clause from the frozen §7 tables. Clauses whose evidence
is a whole suite are cited at the suite level; the scenario-level detail lives in §2–§6 below.

| Req | Evidence | Pass criterion | Environment | Runner / gate | Status | Notes / gaps |
| --- | --- | --- | --- | --- | --- | --- |
| P0 (protocol v0.2 stamp) | — | Docs-only; spec-body stamp audit | n/a | none | not verified | Prose amendment; no executable check exists or is expected. |
| V0 (skeleton + toolchain) | [tools/ci.sh](../../tools/ci.sh), `tools/toolchain.json` | `ci.sh` runs green; toolchain version check | host/container | `ci.sh` (all steps) | automated | — |
| P1 (`spec.yaml` full v0.2) | [protocol/spec.yaml](../../protocol/spec.yaml), `protocol/codegen/tests/` | Schema self-review vs protocol §4–§7 + safety §5,§7 | unit | `ci.sh test` | automated | Self-review is a human checklist; only its downstream artifacts are machine-checked. |
| P2 (codegen + regen-diff) | `protocol/codegen/`, `check_codegen.py` | Double-run byte-identical; hand-edit of any output fails the checker | unit | `ci.sh codegen` | automated | — |
| P3 (golden + negative vectors) | `protocol/vectors/` replayed by C and Python | ≥1 vector per message ID; bad-CRC / truncated / unknown-ID / oversized negatives; seq-wrap and CRC placement | unit | `ci.sh test` (`test_vectors`) | automated | — |
| C1 (C codec vector replay) | `firmware/test/test_vectors.c` | All vector files pass in C | unit | `ci.sh test`, `-L unit;protocol` | automated | — |
| D1 (Python codec parity) | `host/tests/` codec replay tests | Same vector files pass in Python (parity with C1) | unit | `ci.sh test` | automated | — |
| E1 (framing, COBS+CRC16, desync) | `firmware/test/test_framing.c` | Delimiter flush, 50 ms byte-gap flush, `resync_count` increments, flood recovery | unit | `ci.sh test`, `-L unit;protocol` | automated | — |
| E2 (session: HELLO gate, window-1, ACK/NACK) | `firmware/test/test_session.c`, [test_session_conformance_sim.py](../../host/tests/test_session_conformance_sim.py) | Pre-HELLO `NACK(NOT_READY)`, major-version reject, window=1, unknown-ID `NACK(UNKNOWN_MSG)`, non-controlling client `NACK(BUSY)` | unit + sim | `ci.sh test`; `ci.sh sim` | automated | Protocol §2.2(a)–(e) conformance cases live in the Python file. |
| E3 (mode FSM, ESTOP, watchdogs, settle hold, mirror-reverse) | `firmware/test/test_modectl.c`, `test_safety.c`, `sim_smoke.py::smoke_estop_slice`, `smoke_control` | Sim cases S12, S13 pass; sub-1500 µs `CAL_WRITE_TABLE` point rejected `NACK(BAD_PAYLOAD)`; negative-CPS mirror lookup | unit + sim | `ci.sh test`, `ci.sh sim` | automated | See §3 for the per-scenario detail. |
| E4 (PID + odom + accel limiter, fixed per-tick dt) | `firmware/test/test_pid.c`, `test_odom.c`; `test_pid.c::test_stall_cfg_save_no_jump` | θ sweep max abs error ≤ 5e-7 vs libm; five odom case classes; `CFG_SAVE` during PID driving shows no PID/odom jump beyond one tick | unit + sim | `ci.sh test`, `-L unit;control` | automated | The B10 fixed-dt clause is proven by the stall-comparison test, not by a dedicated sim scenario. |
| E5 (config store + ROM bounds) | `firmware/test/test_config.c`; `sim_smoke.py::smoke_config` | S14 bound-edge in/out per safety §7; out-of-range `NACK(BAD_PAYLOAD)`, live config untouched | unit + sim | `ci.sh test`, `ci.sh sim` | automated | — |
| E6 (safety monitor + FAULT/FAULT_GET) | `test_safety.c`, `test_faultinj.c`; `sim_smoke.py::smoke_loop_near_miss`, `smoke_loop_overrun`, `smoke_enc_spike`, `smoke_enc_implausible_run`, `smoke_cmd_nan_timeout`, `smoke_boot_hard_fault`, `smoke_fault_query` | S3–S6, S9–S11 pass in sim; event-driven FAULT frames on mask change | unit + sim | `ci.sh test`, `ci.sh sim` | automated | S15 and S16 are **not** covered — see gaps G2, G3. |
| S1 (sim adapter) | [sim_smoke.py](../../firmware/test/sim_smoke.py) `smoke_control`, `smoke_wdt_reset`, `smoke_ping_watchdog` | S2 (RAW watchdog) and S5 (WDT expiry → boot table + `wdt_reset` report) observable; plant = first-order lag + quantization | sim | `ci.sh sim` | automated | — |
| H0 (`arlobot.link` client library) | `host/tests/` link/flock tests, `test_bridge_flock.py` | Framing/session/retry over TCP + pyserial; flock ownership + "port busy — use --via-bridge"; vector replay over loopback | unit | `ci.sh test`, `-L unit;link` | automated | — |
| H1 (`arlo` CLI v1) | [test_cli_e2e.py](../../host/tests/test_cli_e2e.py) | Scripted session against sim green; all verbs present | sim | `ci.sh test` (serial, non-unit layer) | automated | See §5 CLI rows. |
| Z1 (sim smoke E2E + full ci.sh) | `sim_smoke.py::smoke_cli_slice`; whole `ci.sh` | `make ci` green incl. smoke step and cal placeholder; README quickstart | sim | `ci.sh` (full) | automated | — |
| N1 (NVRAM blob core + sim file adapter) | `firmware/test/test_nvram.c`, `test_nvm_file.c`, `test_nvm_boot.c`, `test_nvm_eeprom.c` | nvram §12 T1–T13, T15, T17 pass; exhaustive torn-write injection T7 automated over the file backend | unit | `ci.sh test`, `-L unit;nvm` | automated | T14/T16 have no simulated half → F4 (gap G9). |
| N2 (`CFG_*` wiring + save-timeout) | `test_nvram.c` T10/T12 (incl. on-wire variants), `sim_smoke.py::smoke_cfg_persist` | T10 `BUSY`; T12 `CFG_LOAD` matrix; 500 ms ACK timeout for `CFG_SAVE`/`CAL_WRITE_TABLE` only | unit + sim | `ci.sh test`, `ci.sh sim` | automated | — |
| N3 (`CAL_*` + monotonicity validator + caps bit1) | `test_nvram.c` T11 + `test_caltab.c`; `sim_smoke.py::smoke_config` | Strict monotonicity per cal-capture §5.3; T11 fault clears on good save; caps bit1 per nvram §10 | unit + sim | `ci.sh test`, `-L unit;cal` | automated | — |
| C2 (`arlo cal capture`) | `host/tests/test_cal_e2e_sim.py`, cal unit tests | cal-capture §3–§9: ladder, timing table, 20 Hz heartbeat, deadband/plateau collapse, gates, merge, JSONL artifact, exit codes 0–5 | sim | `pytest` (unit layer) | automated | **Not wired into `ci.sh cal`** — gap G5. |
| Z2 (CI cal-capture acceptance) | [test_cal_ci_acceptance.py](../../firmware/test/test_cal_ci_acceptance.py) | Clean run exit 0; ground truth within max(2 %, 50 cps); 6 spins; seeded stall → exit 2 | sim | `ci.sh cal` | automated | — |
| B1 (bridge core) | `test_bridge_reconnect.py`, `test_bridge_flock.py`, `test_bridge_failsafe.py` | flock hold, session-blind raw relay, 500 ms link-loss zeroing + stale, non-zero exit on flock failure, backoff 0.5→1→2 s cap 5 s with re-flock/re-HELLO/re-apply and no replay | unit (ROS-free) | `ci.sh test`, `-L` bridge area | automated | ROS-free counterparts only; the ROS-side proof is B2. |
| B2 (ROS2 Humble node) | [test_bridge_ros_docker.py](../../host/tests/test_bridge_ros_docker.py) T1–T10 + `test_bridge_ros_contract.py` | §7.1 topic/QoS table, stale representation, overload rule, `/emergency_stop` rising edge; T1–T10 green inside `ros:humble` | ROS container + unit mirrors | `./tools/make.sh test-ros` Leg A (daemon-host gate); contract mirrors in `ci.sh test` | gated (daemon-host) | Gap G4 narrowed: the gate ran live on the bench host 2027-01-01 (`./tools/make.sh test-ros`, exit 0): Leg A **11/11 passed** (T1–T10 + T3 negative control, 0 skipped); report `reports/ros-acceptance/ros-acceptance-20270101T165818Z.md`. Hosted CI now publishes the acceptance runner summary with this leg listed `NOT VERIFIED` until a daemon-host `test-ros` run exists (`arlobot-ourl.6`). G1 (T3 timing relaxation) is fixed. |
| B3 (Docker image + dev compose) | `docker/compose.dev.yaml`, [smoke_compose.py](../../docker/smoke_compose.py) | Compose smoke: ROS `cmd_vel` → sim odom moves; image builds `ros/arlobot_msgs` | ROS container | `./tools/make.sh test-ros` Leg B (daemon-host gate); image build in `ci.sh docker` | gated (daemon-host) | `ci.sh docker` only builds the image. Gate ran live 2027-01-01: Leg B **PASS** (`cmd_vel 0.2 m/s → sim odom v=0.143 m/s, x=0.056 m`), same run/report as B2. |
| F1 (`.cydsn` scaffold + source-root gate) | `host/tests/test_psoc_source_roots.py` | Source-root gate green; `.cydsn` references only synced `src/` | unit | `ci.sh test` | automated | Sync-script clause superseded 2026-12-27 (C20/ADR-0043). |
| F2 (PSoC adapters) | `firmware/test/test_port_mocks.py`, `test_wdt.c`, `test_wdt_seam.c`, `test_motor_hw.c`, `test_encoder_hw.c` | Code review vs safety §2/§3 (init order, relay-open-until-mode-entry, LVD interrupt-not-reset at `LVI_D_SEL = 0101b`, WDT feed gating, `.noinit`, reset-cause read); adapter tests vs mocked Creator APIs | unit | `ci.sh test`, `ci.sh test` (port mocks) | automated + manual | The **code review** half is a human gate; only the mocked-API tests are automated. |
| F3 (cydsn build gate + Creator docs) | `docs/` Creator build procedure; `arlobot-xp2` | Documented Creator 4.x procedure present and complete; source-root gate green; `firmware.elf` build report attached | **physical hardware / Windows** | none | not verified | Human-gated (B9, D11). Bead stays open until the build session report is attached (C17). No CI step claims this build. |
| F4 (on-target verification) | `docs/templates/f4-hardware-session-report-template.md`; `arlobot-19u` | nvram T14/T16, safety S15 on-target, WDT prescaler math; §8.1 R1–R4 executable gate with `VERIFIED`/`DOCUMENTED GAP`/`UNSAFE` classification; §8.2 V1–V6 report content | **physical hardware** | none | not verified | Deferred, HW-gated. CI evidence never closes F4 (C17). See §6. |
| X1–X4 (deferred parity) | — | Placeholders only | n/a | none | not verified | Out of scope for v0 acceptance; no evidence expected. |

## 2. Sim fault-injection matrix — [safety-v0.md §9](../specs/safety-v0.md) (S1–S19)

The safety spec's own test matrix. This is the closest thing the project has to an
acceptance suite for safety behavior, and it is the primary input to the acceptance axis.

| Req | Evidence | Pass criterion | Environment | Runner / gate | Status | Notes / gaps |
| --- | --- | --- | --- | --- | --- | --- |
| S1 link drop mid-`CMD_VEL` (PID) | `sim_smoke.py::smoke_control` | Ramp to zero at 2 s; `cmd_timeout_active` set; `cmd_age_ms` grows | sim | `ci.sh sim` | automated | Also unit-mirrored by `test_modectl.c::test_e3c_pid_timeout_ramp_then_idle`. |
| S2 link drop in RAW | `sim_smoke.py::smoke_control` (RAW arm), `smoke_ping_watchdog` (PING half), `smoke_raw_clamp_liveness`, `smoke_ping_liveness_e2e`; `test_modectl.c::test_s2_raw_arm_then_energize`, `test_s2_raw_watchdog_expiry`, `test_s2_raw_watchdog_refresh`, `test_s2_raw_ping_malformed_no_refresh`, `test_s2_raw_late_motor_rejected` | 200 ms watchdog → zero motors → IDLE; late `RAW_MOTOR` rejected until RAW re-entry | unit + sim | `ci.sh test`, `ci.sh sim` | automated | — |
| S3 single late tick (near miss) | `sim_smoke.py::smoke_loop_near_miss`; `test_safety.c` (scenario ID at its S3 case) | Near-miss counter++ via `FAULT`; missed-tick streak 1; **no fault** | unit + sim | `ci.sh test`, `ci.sh sim` | automated | — |
| S4 sustained starvation (≥5 late ticks) | `sim_smoke.py::smoke_loop_overrun`; `test_safety.c` overrun cluster | `fw_fault(loop_overrun)`; forced IDLE; mode entry → `NACK(FW_FAULT)`; event-driven `FAULT` frame | unit + sim | `ci.sh test`, `ci.sh sim` | automated | Injected via `ARLO_SIM_LOOP_BLOCK_TICKS` (6 × 25 ms). |
| S5 sim watchdog expiry | `sim_smoke.py::smoke_wdt_reset`; `test_faultinj.c` (S5 sites); `test_wdt.c`, `test_wdt_seam.c` | Boot table restored; `fw_fault(wdt_reset)`; relay never closed at any point | unit + sim | `ci.sh test`, `ci.sh sim` | automated | — |
| S6 hard-fault marker | `sim_smoke.py::smoke_boot_hard_fault` | Boot reports `fw_fault(hard_fault)` | sim | `ci.sh sim` | automated | — |
| S7 torn NVRAM | `test_nvram.c::test_t7_torn_cal_writes` and the T7 config counterpart | Per frozen nvram-blob T7 — no corrupt acceptance | unit | `ci.sh test`, `-L unit;nvm` | automated | Delegated by the spec to nvram §12 T7. |
| S8 `VALID` slot with out-of-bounds `lim.v_max` | `test_nvram.c::test_t17_out_of_bounds_values_invalid` | Slot INVALID → defaults + `nvm_error`; `SET_MODE(PID)` → `NACK(NVM_ERROR)` | unit | `ci.sh test`, `-L unit;nvm` | automated | Proven through the nvram T17 mirror (load-time bounds violation), not as a distinct sim injection. |
| S9 encoder spike | `sim_smoke.py::smoke_enc_spike`; `test_safety.c` (S9 case) | Rate substituted; `enc_spike_count`++; motion unaffected | unit + sim | `ci.sh test`, `ci.sh sim` | automated | — |
| S10 encoder implausible ≥5 ticks | `sim_smoke.py::smoke_enc_implausible_run` | `fw_fault(encoder_implausible)` → IDLE + latch | sim | `ci.sh sim` | automated | — |
| S11 `CMD_VEL` NaN/inf | `sim_smoke.py::smoke_cmd_nan_timeout`; `test_modectl.c::test_c22_nonfinite_rejected_in_every_mode` | `NACK(BAD_PAYLOAD)`; `cmd_age_ms` keeps growing; 2 s timeout still fires; same in IDLE/RAW; counted in `cmd_reject_count` | unit + sim | `ci.sh test`, `ci.sh sim` | automated | — |
| S12 `ESTOP` in each mode | `sim_smoke.py::smoke_estop_slice`; `test_modectl.c::test_estop_from_active_modes`, `test_estop_in_idle_latches`, `test_estop_clear_magic`, `test_s12_estop_raw_pre_arm`; `test_tui_safety_journey_sim.py::test_operator_safety_journey_estop_latch_and_clear` | Latch everywhere; `ESTOP_CLEAR` releases; mode entry blocked while latched | unit + sim | `ci.sh test`, `ci.sh sim` | automated | ROS-side mirror is §7.1 T2. The TUI journey mirrors the latch on the operator surface over TCP (motion → ESTOP → latched banner + `NACK(ESTOP_ACTIVE)` re-entry block → two-press clear → recovery); it proves the firmware latch logic and the console above it, **not** the physical interlock (F4 R1 / gap G9). |
| S13 relay-on → immediate off-center `RAW_MOTOR` | `test_modectl.c::test_s13_settle_hold_blocks_then_releases` | Output held at 1500 µs for the 500 ms settle window, then applied | unit | `ci.sh test`, `-L unit;control` | automated | — |
| S14 `CFG_SET` at bound edges | `test_config.c`; `sim_smoke.py::smoke_config` | In-range applies + ACK; out-of-range `NACK(BAD_PAYLOAD)`, live config untouched | unit + sim | `ci.sh test`, `ci.sh sim` | automated | — |
| S15 `RESET` while PID driving at speed | — | ACK, immediate reboot, relay opens instantly, boot state table holds | **physical hardware** (on-target half); sim half missing | none | not verified | **Gap G2.** `sim_smoke.py::smoke_reset_magic` exercises the `RESET` session gate and C21 TX-drain but does **not** drive the PID at speed, so the "while driving" clause is unproven in sim. On-target S15 belongs to F4 (§8.2 V3). |
| S16 `FAULT_GET` against pre-bump firmware | — | `NACK(UNKNOWN_MSG)` probe behavior | sim | none | not verified | **Gap G3.** `test_session.c` probes unknown message IDs (unassigned 0x7F, incl. pre-`HELLO`) but no scenario performs a `FAULT_GET` against a pre-bump firmware model. |
| S17 `CAL_WRITE_TABLE` worst-case row timing | `sim_smoke.py::smoke_nvm_commit_latency`, `smoke_reset_mid_commit`; `test_safety.c` S17/S18 cluster | No `fw_fault(loop_overrun)` (monitor suspended during commit); ACK ≤ 500 ms; mid-commit `RESET` deferred (queued, ACKed after the commit's response, then reboot) — **not** `NACK(BUSY)` | unit + sim | `ci.sh test`, `ci.sh sim` | automated | — |
| S18 `NVM_ERASE` worst-case row timing | `sim_smoke.py::smoke_nvm_erase`, `smoke_nvm_erase_wdt_feed`, `smoke_nvm_erase_unfed_control`; `test_safety.c` | No WDT reset (fed between rows) and no `fw_fault(loop_overrun)`; FACTORY reboot ≈ 1.3 s; in PID, IDLE forced **before** erase | unit + sim | `ci.sh test`, `ci.sh sim` | automated | — |
| S19 `NVM_ERASE` with injected mid-erase failure | `sim_smoke.py::smoke_nvm_erase_fail` | ACK is the only response; reboot still happens; boot latches `fw_fault(nvm_erase_failed)` (code 6); torn-region classification; STATUS bit9 after re-`HELLO`; `RESET` clears the latch | sim | `ci.sh sim` | automated | Requires the fault-injection build (`fi_binary`). |

## 3. NVRAM blob test matrix — [nvram-blob-v0.md §12](../specs/nvram-blob-v0.md) (T1–T20)

Primary evidence is [firmware/test/test_nvram.c](../../firmware/test/test_nvram.c) over the
sim file backend, plus `test_nvm_file.c`, `test_nvm_boot.c`, `test_nvm_eeprom.c` for the
adapter layer. All rows run under `ci.sh test` with `-L unit;nvm` unless noted.

| Req | Evidence | Pass criterion | Environment | Runner / gate | Status | Notes / gaps |
| --- | --- | --- | --- | --- | --- | --- |
| T1 boot on FACTORY | `test_nvram.c` T1 | Defaults, no fault, PID/RAW allowed, caps bit1 clear, identity cal | unit | `ci.sh test` | automated | — |
| T2 save → reboot | `test_nvram.c` T2 | Blob VALID, values restored, seq preserved | unit | `ci.sh test` | automated | — |
| T3 CRC corrupt slot A | `test_nvram.c` T3 | Slot A INVALID; older slot B wins; no fault if B VALID | unit | `ci.sh test` | automated | — |
| T4 CRC corrupt both slots | `test_nvram.c` T4 | Blob INVALID → defaults + fault; `SET_MODE(PID/RAW)` → `NACK(NVM_ERROR)` | unit | `ci.sh test` | automated | — |
| T5 magic / fmt_version / payload_size mismatch | `test_nvram.c` T5 | INVALID, each field checked independently | unit | `ci.sh test` | automated | — |
| T6 seq tiebreak both directions | `test_nvram.c` T6 | Higher seq wins, A-newer and B-newer | unit | `ci.sh test` | automated | — |
| T7 exhaustive torn-write injection | `test_nvram.c::test_t7_torn_cal_writes` + config counterpart | Power loss at every byte offset; new blob iff commit completed, else old/FACTORY; never a corrupt acceptance; "≥1 intact copy" invariant at every tear point | unit | `ci.sh test` | automated | The spec calls this out as an explicitly automated requirement. |
| T8 / T8b torn `NVM_ERASE`, all-0xFF header alias | `test_nvram.c` T8, T8b | Slot ERASED per header-row rule, FACTORY if both, no fault | unit | `ci.sh test` | automated | — |
| T9 commit verify-failure injection | `test_nvram.c::test_t9_verify_window_corruption` | `NACK(NVM_ERROR)`, fault set, old blob authoritative | unit | `ci.sh test` | automated | — |
| T10 mid-save retry | `test_nvram.c::test_t10_reentrant_commit_busy`; on-wire variant | `NACK(BUSY)`; normal operation after completion | unit + sim | `ci.sh test`, `ci.sh sim` | automated | On-wire half exercised through the frame-level dispatcher. |
| T11 fault recovery via `CAL_WRITE_TABLE` | `test_nvram.c::test_t11_cal_fault_and_clear`, `test_t11_pid_gate_opens_on_good_save` | Fault cleared without reboot, PID allowed | unit | `ci.sh test` | automated | — |
| T12 `CFG_LOAD` matrix | `test_nvram.c::test_t12_cfg_load_matrix`, `test_t12_cfg_load_matrix_on_wire`; `sim_smoke.py::smoke_cfg_persist` | VALID reload+ACK / FACTORY defaults+ACK / INVALID `NACK(NVM_ERROR)` with RAM untouched | unit + sim | `ci.sh test`, `ci.sh sim` | automated | — |
| T13 `NVM_ERASE` → reboot | `test_nvram.c` T13 | FACTORY, no fault, both regions all 0x00 | unit | `ci.sh test` | automated | — |
| T14 sim↔PSoC golden-blob parity | — | Byte-identical blob images for the same command sequence | **physical hardware** | none | not verified | **Gap G9.** No simulated half; the PSoC side does not build in CI. Owned by F4, report content frozen as §8.2 V1. |
| T15 sim file policy (missing / wrong size) | `test_nvram.c` T15 | Missing file created 0x00; wrong size refuses start | unit | `ci.sh test` | automated | — |
| T16 reset-during-write guard (PSoC) | — | No torn row from any reset source; LVD → interrupt not reset; `RESET` deferred while commit in flight | **physical hardware** | none | not verified | **Gap G9.** Owned by F4 (§8.2 V2). The *deferral* logic is separately proven in sim by S17 (`smoke_reset_mid_commit`), but that is not parity evidence. |
| T17 out-of-bounds CRC-valid config slot | `test_nvram.c::test_t17_out_of_bounds_values_invalid` | Slot INVALID → defaults + config-blob fault → `nvm_error`; `SET_MODE(PID/RAW)` → `NACK(NVM_ERROR)` | unit | `ci.sh test` | automated | Also satisfies safety S8. |
| T18 `NVM_ERASE` injected mid-erase failure | `sim_smoke.py::smoke_nvm_erase_fail` | ACK only response; reboot happens; `fw_fault(nvm_erase_failed)` latched + torn-region classification; `RESET` clears, re-erase recovers | sim | `ci.sh sim` | automated | Same evidence as safety S19. |
| T19 magic mismatch / short body on `CFG_*`/`CAL_CLEAR` | `test_nvram.c::test_cfg_save_load_magic_gate` (magic half); truncated-frame vectors in `protocol/vectors/` | `NACK(BAD_PAYLOAD)` with NVRAM and RAM untouched; pre-`HELLO` `NACK(NOT_READY)` and non-controlling `NACK(BUSY)` take precedence | unit | `ci.sh test` | automated | **Partial.** Magic-mismatch half is explicit. The short-body half is covered only generically by truncated-frame vectors, and the precedence ordering (NOT_READY/BUSY ahead of the magic check) is not asserted for the short-body case. |
| T20 seq exhaustion | `test_nvram.c` T20 (six cases) | Boot VALID with no fault; save → `NACK(NVM_ERROR)` with zero write/erase ops and byte-identical medium; fault set; entry `NACK(NVM_ERROR)`; `NVM_ERASE` → FACTORY with seq restart at 1 | unit | `ci.sh test` | automated | — |

## 4. Bridge ROS contract — [repo-plan-v0.md §7.1](../specs/repo-plan-v0.md) (T1–T10) and safety §8

Two independent evidence families exist for this contract. The **ROS-free mirrors** run in
CI on fakes and prove the bridge logic; the **container tests** prove the real ROS surface
and are the only evidence that satisfies B2 as written. The container family is executed
by the daemon-host gate `./tools/make.sh test-ros` (Leg A); live run 2027-01-01, exit 0,
**11/11 cases passed, 0 skipped** (report `reports/ros-acceptance/ros-acceptance-20270101T165818Z.md`).

| Req | Evidence | Pass criterion | Environment | Runner / gate | Status | Notes / gaps |
| --- | --- | --- | --- | --- | --- | --- |
| §7.1 topic table (names/types/QoS) | `test_bridge_ros_docker.py::test_T1_topics_types_qos`; ROS-free `test_bridge_ros_contract.py::test_rows_match_seven_one_table`, `test_qos_profiles_match_seven_one_table` | Subscriber-observed topic names, message types, and QoS profiles match the frozen table | ROS container; unit mirror | `test-ros` Leg A; `ci.sh test` | automated (mirror) / gated (daemon-host) | — |
| §7.1 T2 `/emergency_stop` rising edge | `test_T2_estop_rising_edge_latches_and_clears`; safety §8 mirror `test_fault_bits_pass_through_verbatim`, `test_rising_edge_fires_once_held_true_is_silent` | `false→true` → `ESTOP` on the link (sim-observed latch); held `true` sends nothing further; `false` is a no-op; release only via `ESTOP_CLEAR` | ROS container; unit mirror | `test-ros` Leg A; `ci.sh test` | automated (mirror) / gated (daemon-host) | — |
| §7.1 T3 kill sim mid-session | `test_T3_kill_sim_zeroes_cmd_vel_and_goes_stale` + negative control `test_T3_negative_control_threshold_rejects_delayed_observation` | Observation events: start = monotonic timestamp of the sim kill, end = monotonic timestamp of the first zero `cmd_vel` received on the topic; the **measured elapsed time is asserted ≤ 0.500 s** — the frozen threshold itself (`codec.TIMING_HOST_LINK_LOSS_MS`, the same constant the supervisor enforces), not a poll timeout. `status.stale=true` and `odom` stops are separately bounded checks. The negative control proves a deliberately delayed (over-threshold) observation is rejected. | ROS container | `test-ros` Leg A | gated (daemon-host) | **Gap G1 fixed** (`arlobot-ourl.3`): the former 0.8 s relaxed poll timeout is gone. `ros:humble` run 2027-01-01 measured 12–20 ms kill→zero across five repetitions (25× margin under the bound). |
| §7.1 T4 B6 telemetry floor | `test_T4_b6_floor_and_teardown_restore` | All `telem.*`=0 → session raises `telem.status_hz ≥ 1` via live `CFG_SET`, never `CFG_SAVE`; teardown restores previous value | ROS container | `test-ros` Leg A | gated (daemon-host) | — |
| §7.1 T5 SIGKILL persistence | `test_T5_sigkill_persists_and_next_session_reapplies` | Raised value persists live; next session re-reads and re-applies | ROS container | `test-ros` Leg A | gated (daemon-host) | — |
| §7.1 T6 concurrent client | `test_T6_concurrent_client_value_survives_teardown` | Teardown does not clobber a concurrent change | ROS container | `test-ros` Leg A | gated (daemon-host) | — |
| §7.1 T7 second bridge instance | `test_T7_second_instance_port_busy`; ROS-free `test_bridge_flock.py` (4 cases, PTY-backed), `test_bridge_ros_contract.py::test_port_busy_is_terminal_with_frozen_diagnostic` | Non-zero exit with "port busy — use --via-bridge"; flock released cleanly on exit | ROS container; unit mirror | `test-ros` Leg A; `ci.sh test` | automated (mirror) / gated (daemon-host) | — |
| §7.1 T8 transport drop + reconnect | `test_T8_reconnect_no_replay`; ROS-free `test_bridge_reconnect.py` | Zero + stale, backoff retry; on return flock + `HELLO` + B6 re-applied, board IDLE per protocol §2.2, no stale `cmd_vel` replay | ROS container; unit mirror | `test-ros` Leg A; `ci.sh test` | automated (mirror) / gated (daemon-host) | Backoff 0.5→1→2 s cap 5 s is proven by the ROS-free reconnect tests (v0.6 §3.2). |
| §7.1 T9 200 ms loop deadline (C15) | `test_T9_loop_stall_fail_safe`; ROS-free `test_deadline_is_pinned_at_200ms`, `test_250ms_stall_fires_on_next_iteration`, `test_bridge_failsafe.py` (19 cases, fake clock) | Injected 250 ms stall → next iteration zeroes `cmd_vel` and sets `stale=true`; forwarding resumes only via the link-loss recovery path | ROS container; unit mirror | `test-ros` Leg A; `ci.sh test` | automated (mirror) / gated (daemon-host) | — |
| §7.1 T10 telemetry flood (C16) | `test_T10_flood_deadline_and_estop_responsiveness` | (a) control/ACK unaffected, commands ACK within 100 ms, `ESTOP` accepted immediately; (b) telemetry best-effort, serial RX never back-pressured; (c) every loop iteration under the 200 ms deadline — no self-zero, no stale flag | ROS container | `test-ros` Leg A | gated (daemon-host) | — |
| safety §8 STATUS flag passthrough | `test_bridge_ros_contract.py::test_fault_bits_pass_through_verbatim` | `estop_latched`, `nvm_error`, `fw_fault`, `cmd_timeout_active` map verbatim onto `Status.flags`; bridge never filters or reinterprets | unit | `ci.sh test` | automated | — |
| safety §8.1 R1–R4 relay/interlock gate | — | R1 independent ESTOP isolation; R2 measured overcurrent/thermal cutoff; R3 relay opening on POR / WDT reset / LVD / RESET / aborted init; R4 init-abort relay safety. Each result classified `VERIFIED` / `DOCUMENTED GAP` / `UNSAFE / CREWED USE PROHIBITED` with conditions, instrumentation, repetitions, traces, mitigations, approval | **physical hardware** | none | not verified | Owned by `arlobot-19u` (F4). R1/R3 failure is unsafe for crewed use and reopens C6. No CI step may substitute. |
| safety §8.2 V1–V6 report content | — | V1 T14 byte-identical images + hashes; V2 T16 per-disturbance-source results; V3 S15 on-target measured relay-open time; V4 measured WDT timeout within ±10 % of nominal and ≥ 10× worst-case row write; V5 real motor/encoder behavior; V6 measured LVD trip voltage in the frozen DLVI window with interrupt-not-reset classification and timestamped trip→ISR→IDLE→relay-command chain | **physical hardware** | none | not verified | Template: [f4-hardware-session-report-template.md](../templates/f4-hardware-session-report-template.md). F4 stays open until the report is attached (C17). |

## 5. Protocol conformance, calibration, CLI, and validation

### 5.1 Protocol conformance clauses — [arlobot-protocol-v0.md §8](../specs/arlobot-protocol-v0.md)

| Req | Evidence | Pass criterion | Environment | Runner / gate | Status | Notes / gaps |
| --- | --- | --- | --- | --- | --- | --- |
| §8 codegen single source of truth | `protocol/spec.yaml`, `protocol/codegen/` | Generated C codec, Python codec, docs, and golden vectors all derive from `spec.yaml` | unit | `ci.sh codegen` | automated | — |
| §8 codec parity (C ↔ Python) | `protocol/vectors/*.json` replayed by `test_vectors.c` and the Python vector tests | Same golden hex↔message vectors pass in both suites | unit | `ci.sh test` | automated | — |
| §8 session conformance (v0.2) version negotiation | `test_session.c`; `test_session_conformance_sim.py::test_major_mismatch_hello_has_no_effects` | `major + 1` → `NACK(VERSION_MISMATCH)` with session unestablished (next non-`HELLO`/`PING` still `NACK(NOT_READY)`); same major with higher host minor → `HELLO_ACK` | unit + sim | `ci.sh test` | automated | — |
| §8 session conformance (v0.4) repeated `HELLO` (a)–(e) | `test_session.c` handover cases (`test_handover_ack_then_act`, `test_handover_leaves_live_config_untouched`, `test_handover_queues_behind_inflight_cfg_save`, `test_rehello_transfers_control`, `test_non_controlling_client_busy`, `test_ping_client_blind_watchdog_feed`); `test_session_conformance_sim.py::test_rehello_from_pid_forces_idle` (a), `test_estop_latch_survives_rehello` (b), `test_live_config_unchanged_across_rehello` (c), `test_cfg_save_in_flight_acks_before_hello_ack` (d), `test_major_mismatch_hello_has_no_effects` (e) | (a) repeated `HELLO` in PID/RAW forces IDLE — zero PWM, relay off, `STATUS.mode`=IDLE; (b) `estop_latched`/latched `fw_fault` survives repeated `HELLO`; (c) live config unchanged; (d) in-flight `CFG_SAVE` completes with read-back verify and ACKs before `HELLO_ACK`; (e) major-mismatch `HELLO` produces none of the §2.2 effects | unit + sim | `ci.sh test` | automated | — |
| §8 bridge session conformance (v0.6) | `test_bridge_reconnect.py`, `test_bridge_failsafe.py`, `test_bridge_flock.py` | Abnormal teardown (raised value persists, next session re-applies), concurrent-modification restore guard, reconnect zero+stale / backoff / re-`flock` + re-`HELLO` → board IDLE, no `cmd_vel` replay | unit | `ci.sh test` | automated | Acceptance hook is §7.1 T4–T6, T8, whose container halves are manual (§4). |
| §8 RAW validation conformance (v0.7) | `test_modectl.c` S2 cluster; `sim_smoke.py::smoke_raw_clamp_liveness`, `smoke_ping_liveness_e2e`, `smoke_ping_watchdog` | Out-of-range `RAW_MOTOR` clamps to ±500 µs at ingest and the clamped frame feeds the watchdog and energizes; malformed `RAW_MOTOR` dropped silently (no reply, no feed, no energize); malformed `PING` never feeds the RAW watchdog while a decodable PING stream holds RAW alive; liveness counter decode-gated like the watchdog | unit + sim | `ci.sh test`, `ci.sh sim` | automated | — |
| §2 pre-`HELLO` gate and unknown-ID handling | `test_session.c` UNKNOWN_MSG probes (unassigned id 0x7F, incl. pre-`HELLO`) | `NACK(NOT_READY)` before `HELLO`; `NACK(UNKNOWN_MSG)` for unknown IDs | unit | `ci.sh test` | automated | Does **not** satisfy safety S16, which requires a `FAULT_GET`-specific probe (gap G3). |

### 5.2 Calibration — [cal-capture-v0.md §10](../specs/cal-capture-v0.md) and §3–§9

| Req | Evidence | Pass criterion | Environment | Runner / gate | Status | Notes / gaps |
| --- | --- | --- | --- | --- | --- | --- |
| §10 recovery tolerance | [test_cal_ci_acceptance.py::test_clean_capture_ground_truth_no_merges](../../firmware/test/test_cal_ci_acceptance.py) | Every stored point within max(2 %, 50 cps) of the sim ground-truth PWM→CPS curve | sim | `ci.sh cal` | automated | — |
| §10 gates with no PAVA merges on clean plant | `test_clean_capture_run_end_ok`, `test_clean_capture_ground_truth_no_merges` | Monotonicity/assembly gates pass; no PAVA merges; clean run exits 0 | sim | `ci.sh cal` | automated | — |
| §10 validation spin passes | `test_clean_capture_spins_pass` | 6 spins pass | sim | `ci.sh cal` | automated | — |
| §10 fault case (seeded stall) | `test_motion_triggered_stall_point_failure` | Run aborts with exit code 2 and the raw file records the failed point | sim | `ci.sh cal` | automated | — |
| §3–§9 procedure (ladder, timing, 20 Hz heartbeat, deadband/plateau collapse, gates, merge semantics, JSONL artifact, exit codes 0–5) | [test_cal_e2e_sim.py](../../host/tests/test_cal_e2e_sim.py)::`test_both_wheel_table_matches_sim_plant`, `test_artifact_records_full_run`, `test_single_wheel_capture_merges`; cal unit tests | Full CLI headless against the sim plant; artifact and merge semantics as specified | sim | `pytest` (unit layer) | automated | **Gap G5.** The file's own header states it is a bead-local test not yet wired into `tools/ci.sh cal`, so it is not part of the push-time gate. |
| §2 mirror-reverse convention; sub-1500 µs rejection | `test_modectl.c` / cal validator unit cases (plan E3 clause) | `CAL_WRITE_TABLE` validator rejects any `pwm` point < 1500 µs with `NACK(BAD_PAYLOAD)`; negative commanded CPS uses the mirrored absolute-deviation lookup (`abs(pwm−1500)` ↔ `abs(cps)`) | unit | `ci.sh test` | automated | — |

### 5.3 CLI and end-to-end slices

| Req | Evidence | Pass criterion | Environment | Runner / gate | Status | Notes / gaps |
| --- | --- | --- | --- | --- | --- | --- |
| H1 CLI verbs (`hello`, `status`, `mode`, `cmd`, `estop`, `estop-clear`, `ping`) | [test_cli_e2e.py::test_scripted_session_all_verbs_green](../../host/tests/test_cli_e2e.py) | Scripted session against sim exits green | sim | `ci.sh test` (non-unit layer, serial) | automated | — |
| H1 `--tcp`/`--port` connect + binary discovery | `test_find_sim_binary_uses_configured_build`, `test_find_sim_binary_rejects_missing_explicit_path` | Configured build dir used; explicit missing path rejected | unit | `ci.sh test` | automated | — |
| Motion/ESTOP via CLI | `test_estop_latch_blocks_and_clear_releases` | Latched ESTOP blocks mode entry → exit 4 on `NACK(ESTOP_ACTIVE)`; `estop-clear` releases | sim | `ci.sh test` | automated | — |
| `status` streaming, `--ping` forms | `test_status_duration_streams_and_exits_clean`, `test_ping_flag_forms_agree` | Duration-bounded stream exits clean; flag spellings agree | sim | `ci.sh test` | automated | — |
| Z1 CLI vertical slice | `sim_smoke.py::smoke_cli_slice` + CLI-contract assertions | End-to-end CLI session green inside the smoke run | sim | `ci.sh sim` | automated | — |
| Motion-validation profiles (X2 placeholder, implemented) | [test_validate_e2e_sim.py](../../host/tests/test_validate_e2e_sim.py)::`test_validate_run_all_passes`, `test_validate_run_single_profile`, `test_validate_report_matches_run`, `test_validate_report_missing_dir` | Six profiles (`straight-fwd`, `straight-bwd`, `rotate-cw`, `rotate-ccw`, `wheel-sweep-left`, `wheel-sweep-right`) run and pass; report matches run dir; missing dir handled; `schema == "arlo-validate-run-v0"` | sim | `ci.sh test` | automated | X2 is nominally deferred parity; the implemented profiles are covered here. |
| X1 PID tuning capture (placeholder, partially implemented) | [test_tune_e2e_sim.py](../../host/tests/test_tune_e2e_sim.py)::`test_sim_streams_sample`, `test_capture_apply_rollback_cycle`, `test_report_cli_on_sim_run_dir` | SAMPLE stream available; capture→apply→rollback cycle; `tune report` on a sim run dir | sim | `ci.sh test` | automated | **Gap F13/G6.** `test_report_cli_on_sim_run_dir` soft-skips when capture returns rc≠0, so a host that cannot complete capture silently reports green. |

### 5.4 Docker / deployment

| Req | Evidence | Pass criterion | Environment | Runner / gate | Status | Notes / gaps |
| --- | --- | --- | --- | --- | --- | --- |
| B3 image builds `ros/arlobot_msgs` | `docker/Dockerfile`, `ci.sh docker` | Image build succeeds including `ros/arlobot_msgs` | container build | `ci.sh docker` | automated | Step SKIPs without a Docker daemon; it builds only. |
| B3 compose smoke: ROS `cmd_vel` → sim odom moves | [docker/smoke_compose.py](../../docker/smoke_compose.py) (4 checks) | Compose brings up sim + bridge; `cmd_vel` produces odom motion | ROS container | `./tools/make.sh test-ros` Leg B (daemon-host gate) | gated (daemon-host) | Live run 2027-01-01: **PASS** (`cmd_vel 0.2 m/s → sim odom v=0.143 m/s, x=0.056 m`), exit 0; report `reports/ros-acceptance/ros-acceptance-20270101T165818Z.md`. Not a `ci.sh` step (gap G4 narrowed). |
| B2 bridge smoke under image Python 3.10 against the installed `arlobot` dist | `test-ros` Leg A (corrected recipe in [docker/README.md](../../docker/README.md): bind-mount the working tree, fresh `pip install ./repo/host`) | Tests run inside `ros:humble` against the **working-tree** dist (the image-baked copy is stale) | ROS container | `./tools/make.sh test-ros` Leg A (daemon-host gate) | gated (daemon-host) | Live run 2027-01-01: **11/11 passed, 0 skipped**, exit 0; same report as above. Gap G4 narrowed. |

## 6. Gaps register

These are the shortfalls the survey found. They are recorded here, not fixed here: closing
them is the job of the later children of the acceptance epic.

| ID | Gap | Impact on acceptance | Suggested owner |
| --- | --- | --- | --- |
| G1 | `test_bridge_ros_docker.py::test_T3` waits ~0.8 s (+ slack) before asserting, so it does not prove the frozen 500 ms link-loss zeroing bound. | §7.1 T3 is only *approximately* verified; the normative timing is unproven. | `arlobot-ourl.3` — **fixed**: T3 now defines the start/end observation events and asserts the measured kill→zero latency against the frozen 500 ms threshold itself, with a negative control that rejects a controlled over-threshold observation; stale-status and odom-stop remain separately bounded checks. Verified in `ros:humble` (12–20 ms measured). |
| G2 | Safety **S15** (`RESET` while PID driving at speed) has no sim scenario. `smoke_reset_magic` exercises the `RESET` session gate and C21 TX-drain but never drives the PID at speed. | A safety-matrix row is unverified in sim; its on-target half is F4 §8.2 V3. | `arlobot-ourl.3` (sim half); `arlobot-19u` (on-target) |
| G3 | Safety **S16** (`FAULT_GET` against a pre-bump firmware model → `NACK(UNKNOWN_MSG)`) has no dedicated probe. `test_session.c` probes a generic unassigned ID (0x7F) only. | A safety-matrix row is unverified. | `arlobot-ourl.3` |
| G4 | The ROS container tests (`test_bridge_ros_docker.py` T1–T10) and `docker/smoke_compose.py` are **not** wired into any `tools/ci.sh` step. | B2/B3 acceptance is not in the push-time hosted gate; only a daemon host can prove the ROS surface. | `arlobot-ourl.4` — **narrowed**: the daemon-host gate `./tools/make.sh test-ros` ([tools/ros_acceptance.sh](../../tools/ros_acceptance.sh)) now runs both legs reproducibly with a per-run report (prereq checks, executed/failed/skipped case lists, environment block; exit 3 = incomplete, never a false pass). Live-verified on the bench host 2027-01-01: exit 0, Leg A 11/11 passed (T1–T10 + T3 negative control, 0 skipped), Leg B compose smoke PASS (`v=0.143 m/s, x=0.056 m`); report `reports/ros-acceptance/ros-acceptance-20270101T165818Z.md`. Remaining: the ROS legs themselves in hosted CI — narrowed again by `arlobot-ourl.6`: hosted CI now runs the acceptance inventory runner as a dedicated step and publishes its per-scenario `acceptance-summary` artifact, in which these legs are listed `NOT VERIFIED` until a daemon host runs `test-ros`; the legs themselves stay daemon-host-only by design. |
| G5 | `host/tests/test_cal_e2e_sim.py` is not wired into `tools/ci.sh cal` (its own header says so). | cal-capture §3–§9 end-to-end coverage exists but is not gated. | `arlobot-ourl.3` |
| G6 | `test_tune_e2e_sim.py::test_report_cli_on_sim_run_dir` soft-skips when capture returns rc≠0. | A host that cannot complete capture reports green; the check can silently never run. | `arlobot-ourl.3` |
| G7 | nvram §12 is the canonical home of T1–T20, but other documents cite "§10 T14/T16". | Citation drift makes requirement lookups unreliable. | doc amendment (follow the amendment process; do not edit frozen specs casually) |
| G8 | `test_fault_wdt` is registered with `add_test` in [firmware/CMakeLists.txt](../../firmware/CMakeLists.txt) but appears in **no** `LABELS` block. | `ctest -L …` selection silently omits the test; label-based acceptance selection is incomplete. | `arlobot-ourl.2` — **fixed**: `test_fault_wdt` now carries the `unit;control` labels. |
| G9 | nvram **T14** (sim↔PSoC golden-blob parity) and **T16** (reset-during-write guard) have no simulated half. | Correctly F4-scoped, but they must never be reported as covered by the sim suite. | `arlobot-19u` (F4, deferred) |
| G10 | `tools/Dockerfile` does not install `bd`, so the `beads-lint` gate always SKIPs inside the sanctioned tools container (`arlobot-hlww`). | The bead-description gate is not actually enforced in the only sanctioned toolchain. | `arlobot-hlww` |
| G11 | [tools/ci.sh](../../tools/ci.sh) header comment still says "ten-step CI gate" and numbers the bead gate 11 / TSan 12, contradicting `ALL_STEPS` (twelve steps plus `plt-scan`/`tsan` extras). | Stale documentation of the gate itself; easy to miscount steps when reading acceptance evidence. | doc fix alongside `arlobot-ourl.2` — **fixed**: the header now states ten default steps plus two opt-in extras and numbers the steps in run order. |
| G12 | F3 (`arlobot-xp2`, open) and F4 (`arlobot-19u`, deferred) have **no simulated substitute** by design. | Until a Windows/Creator machine and hardware are available, the F3 build report and the F4 §8.1 R1–R4 / §8.2 V1–V6 report cannot be produced, so v0 acceptance cannot close. | `arlobot-xp2`, `arlobot-19u` |

## 7. The F3/F4 hardware boundary

The plan and the safety spec both make some acceptance criteria physically unverifiable in
this environment. This inventory keeps that boundary explicit:

- Rows with `Environment: sim` or `Environment: unit` are **never** evidence of hardware
  verification, even when they exercise the same core code path. The shared core and
  shared codec make sim parity *suggestive*; only T14/T16 on-target results make it parity.
- **F3** (`arlobot-xp2`) is human-gated: the Creator 4.x `firmware.elf` build happens on a
  Windows machine, with a build session report attached to the bead (C17). No CI step
  claims it. The automated part is the source-root gate only.
- **F4** (`arlobot-19u`) is deferred and hardware-gated. Its report content is frozen as
  safety §8.1 R1–R4 and §8.2 V1–V6, and the template is
  [f4-hardware-session-report-template.md](../templates/f4-hardware-session-report-template.md).
  Every result must be classified `VERIFIED`, `DOCUMENTED GAP`, or
  `UNSAFE / CREWED USE PROHIBITED`. An R1 or R3 failure, or a V6 trip that resets the
  device, is unsafe for crewed use. **CI evidence never closes F4** (ADR-0011).
- Consequently, no statement of "v0 acceptance complete" is honest while F3 and F4 remain
  open, regardless of how green `ci.sh` is.

## 8. Coverage summary

Counts are the requirement rows in §1–§5 above (105 rows).

| Environment | Rows | automated | manual | not verified |
| --- | --- | --- | --- | --- |
| unit (host, mocked; includes unit+sim pairs) | 59 | 58 | 0 | 0 (1 also needs a human code review — F2) |
| sim (simulated firmware only) | 22 | 21 | 0 | 1 (S15, gap G2) |
| ROS container | 14 | 0 | 0 | 0 (9 gated on the daemon-host `test-ros` gate, G4 narrowed; 5 automated on ROS-free mirrors, container halves also gated) |
| physical hardware (F3/F4) | 7 | 0 | 0 | 7 |
| n/a (docs-only, deferred placeholders) | 3 | 0 | 0 | 3 |

The simulated and unit layers cover essentially every requirement that *can* be proven
without hardware. The real weaknesses are not missing tests but **wiring and honesty**:
the ROS evidence is gated only on a designated daemon host, not in the hosted push-time
gate (G4 narrowed by `test-ros`; G5 open), two safety-matrix rows are unproven in sim
(G2, G3), and two label/gate bookkeeping defects (G8, G10) let selection silently miss
evidence. (The relaxed timing assertion G1 is fixed.)

## 9. The acceptance axis in the test suite

The suite classifies tests on three axes:

- **layer**: `unit` / `integration` / `system`
- **area**: `protocol` / `control` / `nvm` / `cal` / `tune` / `link` / `bridge` / `tui` / `cli`
- **acceptance** (implemented by `arlobot-ourl.2`): the scenarios this inventory cites as
  evidence for a numbered requirement. Orthogonal to the other two: a test can be
  `unit;control` *and* acceptance evidence for S12, or `system;protocol` and not
  acceptance evidence at all. Every row in §1–§5 names a concrete test file and function,
  so mappings reference inventory rows without renaming anything.

### Selectors

| Side | Selector | Source of truth |
| --- | --- | --- |
| pytest `host/` | `-m acceptance` | `ACCEPTANCE_BY_FILE` / `ACCEPTANCE_SCENARIOS` in [host/tests/conftest.py](../../host/tests/conftest.py) |
| pytest `host/` (external environments) | `-m acceptance_env` | `ACCEPTANCE_ENV_BY_FILE` (same file) |
| C (CTest) | `ctest -L acceptance` | `ARLO_ACCEPTANCE_TESTS` in [firmware/CMakeLists.txt](../../firmware/CMakeLists.txt) |
| cal / sim-smoke | direct invocations | the `acceptance` command in [tools/test_select.sh](../../tools/test_select.sh) |

Acceptance is opt-in: a file absent from the maps is simply not acceptance evidence
(unlike layer/area, where a missing entry fails collection). Files that mix acceptance
and non-acceptance tests are mapped per scenario via `ACCEPTANCE_SCENARIOS` — only the
listed test names carry the marker.

### Sanctioned runner

    make test-acceptance          # or: ./tools/make.sh test-acceptance

Prerequisite: `./tools/make.sh build` (the cal and sim-smoke legs need `arlobot_sim` /
`arlobot_sim_fi`; sim-dependent host acceptance tests skip without them, which the runner
reports as incomplete, not green). The runner executes five legs:

1. `ctest -L acceptance` (excluding `sim_smoke`, which has its own leg, mirroring `ci.sh`);
2. `pytest host/ -m acceptance -rs`;
3. `pytest firmware/test/test_cal_ci_acceptance.py` with `ARLOBOT_SIM` / `ARLO_FI_SIM_BIN`
   pointed at the configured build — cal-capture §10 evidence lives outside `host/`, so
   `-m` cannot reach it;
4. `python firmware/test/sim_smoke.py <build>/arlobot_sim`;
5. an external-environment listing: the collected `-m acceptance_env` node ids (the
   `ros:humble` container checks) plus static NOT VERIFIED lines for the
   `docker/smoke_compose.py` B3 smoke, the F3/F4 hardware reports (§7), and the USB-UART
   bridge soak. These are never executed by the runner and never counted as passes.
   The `ros:humble` and B3 entries have a reproducible execution path on a designated
   daemon host — `./tools/make.sh test-ros` (§"Runners and gates", gap G4) — but remain
   outside this runner and outside the hosted gate.

Verdict semantics (exit codes): `RESULT: PASS` (0) only when every runnable leg passed;
`RESULT: FAIL` (1) when any leg ran and failed; `RESULT: INCOMPLETE` (3) when a required
leg could not run (missing binary, zero tests selected) or skipped required cases. An
incomplete run is never represented as acceptance success. The full gate (`make ci`) is
unchanged: the axis adds selection, it does not replace or weaken the gate.

### Durable per-scenario summary and hosted CI publication (`arlobot-ourl.6`)

Every acceptance run — pass, fail, or incomplete — writes a per-scenario verdict
summary to `$ARLOBOT_BUILD_DIR/acceptance-summary.txt` (default
`build-tools/acceptance-summary.txt`) and echoes the same block to stdout: one
`PASS` / `FAIL` / `NOT VERIFIED` line per inventoried scenario group (the four
automated legs plus static `NOT VERIFIED` lines for the ROS B2 container cases, the
B3 compose smoke, the F3 Creator build, the F4 hardware reports, and the USB-UART
soak), followed by the aggregate `RESULT:` line. The hosted workflow
([.github/workflows/ci.yml](../../.github/workflows/ci.yml)) runs the same runner as
a dedicated step (`tools/run.sh sh -c 'sh tools/bootstrap.sh && ./tools/ci.sh build
&& sh tools/test_select.sh acceptance'` — the exact `make test-acceptance` entry
point) and uploads the file as the `acceptance-summary` artifact (`if: always()`, so
failed runs still publish their evidence; `if-no-files-found: error`, so a run that
reached the acceptance step without producing the summary is itself a gate failure).
Because the runner exits nonzero on FAIL and INCOMPLETE, missing mandatory evidence
can never be published as a passing acceptance result. The ROS container legs
(`test-ros`) still execute only on a designated daemon host — the hosted step lists
them as `NOT VERIFIED` and never implies they ran.

### Adding or changing a requirement-to-test mapping

1. Find the requirement row in §1–§5 and confirm the evidence it cites.
2. C evidence: add or remove the test name in `ARLO_ACCEPTANCE_TESTS`
   ([firmware/CMakeLists.txt](../../firmware/CMakeLists.txt)).
3. Python evidence: add or remove the file stem in `ACCEPTANCE_BY_FILE` (whole file) or
   the specific test names in `ACCEPTANCE_SCENARIOS` (mixed file) in
   [host/tests/conftest.py](../../host/tests/conftest.py); evidence that needs the ROS
   container goes in `ACCEPTANCE_ENV_BY_FILE` instead.
4. Evidence outside `pytest host/` (cal, sim-smoke): edit the corresponding leg of the
   `acceptance` command in [tools/test_select.sh](../../tools/test_select.sh).
5. Keep this inventory in sync so the requirement ids cited by the maps match the rows.
