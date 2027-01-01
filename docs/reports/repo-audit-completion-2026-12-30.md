# Non-C Repository Audit Completion Review — 2026-12-30

Bead: arlobot-4jd6.29 (review-only). This report completes the audit sweep
of the **non-C** repository surface: the Python host package, its test
corpus, the protocol spec/codegen/golden-vector family, and the `tools/`
scripts. The C surface (firmware, sim, adapters, C tests) is covered by the
companion report [`c-review-completion-2026-12-30.md`](c-review-completion-2026-12-30.md)
(bead arlobot-thlj.14) and is **excluded** here. No code, tests, specs, or
beads were changed by this sweep. Findings here are **for the pilot to file
as beads**; none were filed by the reviewer.

---

## 1. Scope & method

**What was reviewed and how:**

1. **Line-by-line static review** of all 53 files in `host/src/arlobot/`
   (12,350 lines) against the frozen specs
   (`docs/specs/arlobot-protocol-v0.md`, `cal-capture-v0.md`, `safety-v0.md`)
   and the design docs. The `link/`, `bridge/`, `cal/`, `tune/`,
   `validate/`, and `cli/` packages were read by the main reviewer; `tui/`,
   `console/`, and the remaining `cli/` files were read line-by-line by a
   read-only review agent, and every reported defect was re-verified by the
   main reviewer against the source before being recorded here (one agent
   claim was **refuted** in that check and is not recorded — see the note
   under F10).
2. **Test-corpus adequacy review** of all 50 files in `host/tests/`
   (14,788 lines) plus `protocol/codegen/tests/`: per-area happy path,
   real-collaborator seams, and failure-path evidence (§4).
3. **Protocol & codegen review**: `protocol/spec.yaml`, all 8
   `arlobot_codegen` modules, `audit_spec.py`, `tools/check_codegen.py`,
   and the golden-vector corpus, spot-checked against the frozen protocol
   doc (§1 frame constants, §1.4 CRC, §4 message map, §7 config-key table).
4. **`tools/` review**: all 16 shell/Python gate and helper scripts plus
   `Dockerfile`, `toolchain.json`, and `.github/workflows/ci.yml`.
5. **Fresh sanctioned gate runs** (§5) through `./tools/make.sh` inside the
   tools container (ADR-0027/0028) — the only permitted toolchain path.

**Method limits:** static reading plus recorded gate evidence. No hardware
was touched; §6 separates what is static, what is sim-verified, and what is
deferred to hardware. The recent hot-path fix commits (bead arlobot-47w9
series: `21b60ce`, `e5daf05`, `9c6e767`, `7701306`, `db86039`, `26c7452`,
`d36a37a`, `623dd22`, `2e4e907`, `17f54f0`, `05d7dc5`, `9a05c05`,
`0ff112a`, `ff86771`, `d11ca51`) were treated as prior-reviewed and skimmed
for regressions; the fixes verified by the review agent (47w9.1/.3/.4/.15)
are confirmed correct, with one sibling defect (F2).

---

## 2. Inventory

| Path | Files | Lines | Classification | Prior review |
|---|---:|---:|---|---|
| `host/src/arlobot/link/` | 4 | 840 | first-party | 47w9 hot-path fixes (regression skim only) |
| `host/src/arlobot/bridge/` | 8 | 1,495 | first-party | supervisor/b6/sink partially reviewed in 47w9 |
| `host/src/arlobot/cal/` | 5 | 1,101 | first-party | none (first full review) |
| `host/src/arlobot/tune/` | 5 | 1,249 | first-party | none (first full review) |
| `host/src/arlobot/validate/` | 6 | 1,633 | first-party | none (first full review) |
| `host/src/arlobot/tui/` | 8 | 2,244 | first-party | 47w9 fixes only (regression skim) |
| `host/src/arlobot/cli/` | 8 | 841 | first-party | none (first full review) |
| `host/src/arlobot/console/` | 6 | 1,160 | first-party | 47w9 fixes only (regression skim) |
| `host/src/arlobot/gen/` | 2 | 1,784 | **generated** from `protocol/spec.yaml` | pinned by golden vectors |
| `host/tests/` | 50 | 14,788 | test | adequacy review this sweep (§4) |
| `protocol/spec.yaml` | 1 | 478 | first-party (frozen-spec re-expression) | spot-checked §1/§4/§7 |
| `protocol/codegen/src/` | 8 | 3,666 | first-party | none (first full review) |
| `protocol/codegen/` (audit, tests, config) | 6 | ~700 | first-party + test | none (first full review) |
| `protocol/vectors/` | 34 | 1,368 | golden data (generated + hand-authored negatives) | replayed by 3 independent suites |
| `tools/` scripts (`*.sh`, `*.py`) | 16 | 3,688 | first-party (gate/tooling) | none (first full review) |
| `tools/Dockerfile`, `toolchain.json` | 2 | 103 | first-party (build env) | ADR-0028 gate exists |
| `.github/workflows/ci.yml` | 1 | 73 | first-party (CI) | none (first full review) |

Excluded by scope: all C material (see the thlj.14 report), `docs/` prose
(the frozen specs were used as authority, not audited as deliverables),
and `host/pyproject.toml` / packaging metadata (read as needed, not
line-audited).

---

## 3. Per-area review status

| Area | Status | Notes |
|---|---|---|
| `link/` (framing, session, TCP/serial transports) | **reviewed** | Frozen budgets (100/500 ms, ≤3 retries, seq wrap) match protocol §2/§9; flock discipline (ADR-0026) correct; EOF/connect-refused paths typed. No new findings. |
| `bridge/` (supervisor, b6, sink, node, relay, contract, `__main__`) | **reviewed** | B6 floor (≥4 Hz, restore-with-guard) matches §3.2 v0.6; §7.1 contract table pinned as data and mapped, not restated, by the rclpy node; relay is session-blind as required. Findings F4, F5. |
| `cal/` (run, ladder, assembly, artifacts) | **reviewed** | Ladder/timing constants verified identical to `cal-capture-v0` §3–§4; every §9 exit class reachable and returned (never `sys.exit`); artifact flushed per line; cleanup on all abort paths. Finding F5 (OSError class gap). |
| `tune/` (run, apply, fit, artifacts) | **reviewed** | Apply is two-gated and re-validates bounds on hand-edited proposals before any CFG_SET; partial-apply reporting names live gains; fit is deterministic stdlib with honest guards. Finding F5. |
| `validate/` (run, profiles, metrics, baseline, artifacts) | **reviewed** | Metrics compare board-reported vs commanded (no host model constants); baseline provenance documented; exit class 6 wired; telem-rate ownership restored on refusal paths. Finding F5. |
| `gen/codec.py` | **spot-checked** | Banner, frame constants, CRC params match spec §1/§1.4; full correctness is delegated to the codegen review + triple golden-vector replay (§4). |
| `cli/` | **reviewed** | Exit-class mapping correct for all link/NACK paths; findings F6 (UsageError escape), F5, and Info items (Ctrl-C, corrupt-proposal report). |
| `tui/` | **reviewed** | Textual app, REPL, teleop, topdown, status all read. Findings F1, F2. 47w9.1/.3/.4/.15 fixes verified correct. |
| `console/` (session, verbs, telemetry, pose, events) | **reviewed** | FIFO serialization, ESTOP priority slot, reader-thread shutdown all sound; only Info-level races (I7). B6 non-enforcement is documented as intentional (bridge-scoped). |
| `host/tests/` | **reviewed** (adequacy) | See §4. |
| `protocol/spec.yaml` + codegen | **reviewed** | Findings F3, F7, F8, F14; spec spot-check vs frozen doc matches except F8. |
| `protocol/vectors/` | **replay-verified** | Same corpus replayed in Python codec, C codec, and live-socket tests — triple redundancy on the wire contract. |
| `tools/` | **reviewed** except 3 bench tools (§8) | Findings F9, F10, F11, F12, F15; `check_codegen.py` obsolete-file fix (47w9.16) and thlj.11 zero-cap guard fix both verified present. |

---

## 4. Test adequacy matrix

Marker taxonomy is enforced structurally: `host/tests/conftest.py` assigns
layer/area per file and an untagged file **fails collection**, so the
taxonomy cannot drift. Counts by `def test_`: unit 344, integration 123,
system 60. A terminal hook reports infrastructure skips as a distinct
outcome so they cannot hide behind "all green."

| Area | Happy path (named) | Real-collaborator seam | Failure paths (named) | Verdict |
|---|---|---|---|---|
| bridge | `test_telemetry_refreshes_the_loss_detector`, `test_reconnect_redoes_hello_and_b6` | **real loopback sockets** (`test_bridge_relay`, with garbage bytes proving session-blindness), **real pty + flock + subprocess CLI** (`test_bridge_flock`), **real sim subprocess** (`test_bridge_sim`), live ROS graph (`test_bridge_ros_docker`, T1–T10, env-gated) | `test_500ms_silence_zeroes_once_and_marks_stale`, `test_no_frames_replayed_after_reconnect`, `test_port_busy_is_terminal`, T3 kill-sim failsafe, T9 250 ms loop stall | **adequate** |
| link | `test_roundtrip_single_frame`, `test_seq_increments_and_wraps` | **golden D1 corpus over live loopback TCP**, host-written bytes asserted **byte-identical to hex_wire**; real pty pairs + real flock | `test_bad_crc_flushes_and_resyncs`, `test_retries_exhaust_to_link_fault`, `test_eof_zero_read_is_link_lost`, version refusal | **adequate** |
| cal | `test_happy_both_wheels`, `test_both_wheel_table_matches_sim_plant` (real sim plant) | real sim subprocess + real CLI end-to-end (`test_cal_e2e_sim`); virtual-clock FakeBoard with fault hooks per §9 class | every §9 exit class: stall, ESTOP latch, RAW watchdog, link loss, NACK, readback mismatch, declined confirm | **adequate** |
| tune | `test_recovers_plant_and_flags_out_of_bounds`, `test_capture_apply_rollback_cycle` (fit vs plant truth, IAE gate) | real sim + real CLI subprocesses; TuneFakeBoard faithfully mirrors pid.c PI law | best cleanup coverage in the suite: mid-run ESTOP / KeyboardInterrupt / partial-write / restore-failure all assert rollback + exit class | **adequate** (one soft-skip: F13) |
| validate | `test_full_run_measured_mode`, `test_validate_run_all_passes` (real sim vs committed baseline) | real sim + real CLI; FakePidBoard documents the compiled-constants gap (DEP-005) | exit 6 on baseline fail, ESTOP mid-run, owned telem-rate restored on refusal, verdict precedence | **adequate** |
| tui | `test_snapshot_connected`, `test_held_key_sends_preset_then_zero_on_expiry`, `test_ack_wording_matches_cli_builders` | Textual pilot (real widget/event plumbing) over **scripted fake transports only** — no automated TUI test touches a real socket or sim (I1) | link-loss drops drive, ESTOP kills teleop stream, teardown races, two-press estop-clear gate | **adequate at its layer**, seam gap I1 |
| console | `test_connect_runs_hello_and_announces`, `test_arc_matches_analytic_circle` | real reader thread with deterministically parked gates; no real sockets (lives in tui/bridge layers) | version-mismatch terminal, ESTOP priority preemption, `test_run_cmd_idle_failure_does_not_mask_original`, no replay across reconnect | **adequate** |
| cli | `test_scripted_session_all_verbs_green` (real sim + real entry point) | `test_cli_e2e` spawns real sim + real CLI subprocesses with frozen exit-class assertions | class 5 on missing connection, ESTOP latch NACK class 4, flock-busy class 5 | **adequate** (thin units, e2e carries weight) |
| codegen | `test_golden_encode`/`test_golden_decode` (every vector), `test_clean_generated_set_passes` | regen-diff checker run against a fully generated fixture tree in tmp_path | obsolete extra file fails gate; byte-edited vector fails; every negative rejected with expected error code | **adequate** |
| infrastructure | `test_test_select` (real subprocesses), `test_make_sh_stale_cache` (real `make.sh` subprocess) | grep-style source gates ship **negative fixtures** so they cannot be silently weakened — good discipline | stale-cache guards fail loudly | **adequate for purpose** (grep gates verify text, not behavior) |
| protocol (cross-cutting) | `test_vectors` (~57 parametrized cases) | `test_session_conformance_sim` drives the **real sim** for all five §2.2 repeated-HELLO cases | negative vector corpus with expected error codes | **adequate** |

**Conditional skips (all environment gates, none hide logic bugs):** sim-not-built
skips the six e2e files (CI builds the sim first); `test_bridge_ros_docker`
needs Docker+ROS and runs only in a special invocation; `textual`
importorskip in the five TUI files. **Genuinely soft tests:** F13
(soft-skip on capture rc≠0), `test_sim_streams_sample` (capability gate,
`assert True`), `test_managed_relay_prototype` (isolated prototype, zero
shipped-code coverage — I3), `test_smoke` (trivial by design).

---

## 5. Gate evidence (sanctioned commands, recorded results)

Every command below ran through `./tools/make.sh` (tools container,
ADR-0027/0028) on this host on 2026-12-30. Logs retained at
`/tmp/opencode/gate-run.log`, `/tmp/opencode/pytest-run.log`,
`/tmp/opencode/maketest-run.log`, `/tmp/opencode/beadslint.out`.

| Command | Exit | Result |
|---|---:|---|
| `./tools/make.sh quick` | 0 | build OK; ctest unit layer 24/24; pytest unit layer 425 passed; format check pass |
| `./tools/make.sh test-ctest` | 0 | 27/27 (incl. `sim_smoke` 33.2 s, `fi_stall_pin` 5.6 s) |
| `./tools/make.sh test` | 0 | ctest 26/26 (`sim_smoke` excluded in `step_test`, covered by the dedicated sim step); pytest `host/ -m 'unit or integration' -n 4` → **617 passed** (31.25 s); serial `-m 'not (unit or integration)'` → **49 passed, 10 skipped** (174.30 s); `protocol/codegen/tests/` → 116 passed; `firmware/test/test_port_mocks.py` → 1 passed; coverage **92.49%** ≥ 91.0% gate |
| `python3 tools/beads_lint.py` | **1** | beads gate currently FAILS on open-bead data — see F10 |

**Environment limits of this host (recorded, not defects):**

- The 10 skips are all `test_bridge_ros_docker.py` (T1–T10): no Docker/ROS
  image available. These run only in the special `docker run ros:humble`
  invocation, outside the default gate; the ROS-free
  `test_bridge_ros_contract` pins the static/logic halves here.
- No physical serial device: pty pairs substitute for CDC-ACM everywhere.
- Socket-mode docker shim: commands that fork inside the container are
  limited (documented in `tools/run.sh` header); the recorded runs above
  completed regardless.
- Bare `./tools/make.sh test-pytest` without `ARGS=` is not a supported
  invocation (conftest layer guard aborts) — see F12.

A stray `cal-capture-*.jsonl` produced by the test run was removed; the
working tree contains only this report as an untracked file.

---

## 6. Static vs simulated vs deferred-hardware evidence

- **Static only** (no execution backs the claim): all §3 line-by-line
  findings and spec-conformance readings; the codegen findings F3/F7/F8/F14
  are static + one direct script run (F10).
- **Sim-verified** (the `arlobot_sim` firmware twin executed in the recorded
  runs): wire conformance (§2.2 repeated-HELLO, golden vectors over live
  sockets), cal/tune/validate/cli/bridge e2e suites, `sim_smoke`,
  session conformance. The sim is the reference plant the baselines and fit
  tolerances are pinned against.
- **Deferred to hardware** (not exercised anywhere in this sweep):
  real PSoC 5 target behavior; real USB CDC-ACM serial semantics; the
  encoder-sign hand-spin acceptance (C report F2, bead arlobot-w1i6);
  ROS Docker T1–T10 on this host (skipped, §5); the manual real-terminal
  TUI smoke (I1). No claim in this report should be read as covering these.

---

## 7. Findings

Severity classes: **Medium** = confirmed defect with user-visible or
gate-integrity impact; **Low** = confirmed defect or divergence with bounded
impact; **Info** = noted condition, asymmetry, or documented gap. Every
finding below was verified against source (or by direct execution) by the
main reviewer; none had a bead filed.

### Medium

**F1 — TUI: the ESTOP key crashes the app when the session is disconnected.**
`tui/app.py:562–580` — `action_estop` calls `session.send_estop()` with no
connected guard; `console/session.py:395` raises
`ConsoleNotConnectedError` when `_client is None`, and an exception in a
Textual action takes down the app. The state is reachable in normal
operation (Ctrl-E during reconnect, after a failed connect, or before the
initial auto-connect completes). The typed REPL path catches this
(`repl.py:310`); the app-level binding does not. Not a motion-safety escape
(the MCU CMD_VEL watchdog still stops the robot), but the operator loses
the console exactly when reaching for the panic key. Fix: a connected-guard
mirroring the other senders.

**F2 — TUI: the quit path sends the stop/IDLE pair on the UI thread while the reader thread is still live.**
`tui/app.py:273–327` — `_stop_motion_before_shutdown` calls
`client.command()` directly (the code comments call this "the one
documented exception to the link-isolation rule") *before*
`session.shutdown()`, while the session reader thread is still running and
issuing its own `poll()`/`command()` calls. `LinkClient` is documented
single-threaded (window-1 ACK matching against one framer), so the
concurrent use can steal the stop's ACK or interleave framer reads. The
MCU 2 s CMD_VEL watchdog backstops a lost zero, so this is a robustness
defect, not a safety escape; real-world frequency is unverified (timing
-dependent), but the race exists by construction. Correct shape: hand the
stop pair to the reader as a priority item and wait, rather than bypassing
the queue. Sibling issue introduced by the otherwise-verified 47w9.4 fix.

**F3 — Codegen: spec.yaml CRC/frame constants are never validated against the frozen KAT.**
`protocol/spec.yaml:56–60` (poly/init/xorout) is consumed directly by all
three renderers; `spec.py` checks key presence only and `audit_spec.py`
never audits §1/§1.4. The frozen doc mandates the KAT (CRC over ASCII
`123456789` = `0x29B1`); a typo such as `init: 0x0000` (the XModem variant
the doc explicitly forbids) would propagate self-consistently into both
codecs and all golden vectors — every gate stays green. Fix: run the KAT
against the spec parameters at generation or audit time.

### Low

**F4 — Bridge relay: unbounded `_held` buffer on the client→link direction while the link is down.**
`bridge/relay.py:97,137` — the per-client `MAX_CLIENT_BUFFER` cap only
bounds link→client outbound queues; bytes read from a console client while
the link is down accumulate in `_held` without a bound. A local process can
grow bridge memory without limit. Fix: cap `_held` and drop the offending
client, mirroring the outbound policy.

**F5 — OSError at startup/output paths escapes the frozen exit-class mapping.**
An unwritable `--out`/run-dir or a relay bind conflict raises a bare
`OSError` that no handler maps: `cal/run.py:512` (`art.open()` before the
try), `tune/run.py:513–516`, `validate/run.py:657`,
`bridge/__main__.py:90`, `bridge/node.py:345`; `cli/main.py`'s `main()`
catches only the typed link classes. Result: Python traceback and exit 1
instead of the documented class 4/5. Same family as F6; one shared fix
pattern.

**F6 — CLI: `UsageError` raised inside `dispatch` escapes the exit-code mapping.**
`cli/main.py:254–255,264` — `cal capture --dwell-ms N<100` and an unknown
cal subcommand raise `UsageError` after connect+HELLO, inside a try block
that catches only link/NACK classes → traceback, exit 1, violating the
module's own "5 usage/precondition — bad flags" table. Contrast
`cli/tune.py:28–33` / `cli/validate.py:40–45`, which return
`EXIT_PRECONDITION` correctly.

**F7 — Generated Python `frame_decode` never enforces the 160-byte payload cap that the C codec enforces.**
`render_codec_py.py` (~402–419): the Python codec accepts any payload
length; the C codec rejects >160 with `ARLO_ERR_NO_SPACE`. A host tool can
build or accept an over-cap frame the MCU will never accept — host/C
divergence in the generated pair.

**F8 — `spec.yaml` transcription error vs the frozen doc, propagated to generated DESIGN.md.**
`spec.yaml:448` says the bridge forces `telem.status_hz ≥ 1`; the frozen
doc says **≥ 4** in seven places (`arlobot-protocol-v0.md:258,327,329,333,344,350,745`)
and `bridge/b6.py` implements ≥ 4. The error traces to
`repo-plan-v0.md:503` and renders into `protocol/DESIGN.md:215`.
`audit_spec.py` compares key names/ids but not the free-text meaning
column, so it slipped through. Code behavior is correct; the generated
documentation is wrong.

**F9 — `tools/run.sh`: `ARLOBOT_NETWORK` word-splitting injects arbitrary docker flags.**
`run.sh:115` builds `netopt="--network $ARLOBOT_NETWORK"` and expands it
unquoted at line 137 (intentional word-split). A value like
`"host --privileged -v /:/x"` injects docker flags. Self-set env var, so
low exploitability, but an allowlist (`host|bridge|none|<name>`) would
close it. Same pattern, lower stakes, at `ARLOBOT_MOUNT_LABEL` (line 60/126).
Related open bead: arlobot-4jd6.36.

**F10 — The beads-lint gate currently fails on open-bead data: the full `make ci` gate fails at step 12.**
Direct run of `python3 tools/beads_lint.py` exits 1 with ~29 violations
(e.g. `arlobot-y531.*` bugs missing `## Steps to Reproduce`,
`arlobot-w1i6` missing `## Acceptance Criteria`). The recorded `quick` and
`test` runs do not include step 12, so this was invisible there. Note: a
review agent attributed the failure to a relative-`__file__` bug in
`beads_lint.py:19`; that claim was **refuted** — Python ≥3.9 makes
`__file__` absolute, and the script runs correctly. The failure is real
bead-data hygiene, not a script bug. (The brittle `rsplit("/tools/")` idiom
is still worth modernizing, but it is not currently broken.)

**F11 — Mutable build/CI dependency references.**
`tools/Dockerfile:30–52` installs ~20 apt packages with no version pins
(only the base image is digest-pinned, line 26 — good); line 1 uses the
floating `# syntax=docker/dockerfile:1`; line 63 pins `uv:0.13.9` by tag
but not digest; `.github/workflows/ci.yml:41,44,50,53` uses
`ubuntu-latest` and mutable `actions/*@vN` tags. A rebuilt image can
silently change canonical toolchain versions; `check_toolchain.py`
(ADR-0028) catches drift only after the manifest is regenerated. Matches
open bead arlobot-4jd6.35.

**F12 — Bare `./tools/make.sh test-pytest` (no `ARGS=`) is not a supported invocation but presents as one.**
It fails the `host/tests/conftest.py` layer guard with a collection error
rather than a usage message. `make test` is the full-suite path. Fix:
usage-check ARGS or document the requirement at the `make.sh` surface.

**F13 — `test_tune_e2e_sim.test_report_cli_on_sim_run_dir` soft-skips on capture failure.**
On nonzero capture rc it calls `pytest.skip("capture did not complete on
this host")`; a real capture regression on a loaded host would present as
a skip, not a failure. Distinguish expected environment limits from
capture-logic regressions (e.g., fail unless a documented skip predicate
matches).

**F14 — Codegen spec-validation gaps (three related).**
(a) `spec.py` does not validate `frame.delimiter == 0x00` or
`encoding == "COBS"` — a typo renders silently into both codecs; (b)
`_load_fields` (~line 183) does not range-check pinned `value:` against
the field type (a >32-bit magic on a `u32` renders an oversized C
literal); (c) no generator-time check that a message body fits
`ARLO_FRAME_MAX_BODY_BYTES` (156) — `render_vectors._build_case` checks
only golden payloads, and `__main__.py` writes the codec before the
vectors.

**F15 — `tools/test_select.sh` selector gap for spec changes.**
`protocol/*) add_ctest test_vectors` (line 180) selects only the C vector
test; a `spec.yaml` change also regenerates the Python codec and goldens
consumed by host protocol tests, which are not selected. Adding
`add_area protocol` closes it.

### Info

- **I1** — The TUI↔real-link seam is manual-only (documented): every
  automated TUI test stops at the scripted-transport boundary; the
  real-terminal sim smoke is a manual step.
- **I2** — No real-USB serial tests anywhere; pty pairs substitute for
  CDC-ACM (acknowledged in test docstrings; the right call for CI, but the
  real-USB path is untested).
- **I3** — `test_managed_relay_prototype` (8 tests) exercises an isolated
  prototype with zero shipped-code coverage; `test_smoke` is trivial by
  design; `test_tune_e2e_sim.test_sim_streams_sample` is a capability gate
  (`assert True`), not an assertion.
- **I4** — Ctrl-C during a blocking CLI `client.command()` ACK wait is not
  caught → traceback, exit 1 (not a frozen class). Motion safety is
  unaffected (firmware watchdogs).
- **I5** — `cli/tune.py report()` can raise `KeyError`/`ZeroDivisionError`
  on a corrupt `proposal.json` (lines 63, 68); `validate.report` handles
  the same failure class correctly — asymmetric robustness.
- **I6** — Codec host/C decode asymmetries: COBS decode accepts 0x00 in a
  data position in both codecs (CRC gates it; consistent); char-field
  decode raises `UnicodeDecodeError` in Python where C accepts any byte.
- **I7** — Narrow console races/edges: `shutdown()` pending-command purge
  vs an already-taken command; a PONG whose RTT exactly equals the stored
  baseline never resolves the pending check; `status --count 0` prints one
  frame before reporting complete.
- **I8** — `tools/ci.sh` header says "ten-step CI gate" with 12 steps;
  per-step comment numbering drifts from the header.
- **I9** — `step_plt_scan` writes fixed `/tmp/plt_<test>.s` names
  (`ci.sh:432`) — collision/symlink hazard on shared /tmp; benign in the
  single-user container.
- **I10** — Minor tooling fragility: `check_codegen.py` Check 3 reads
  `files_a` after its `TemporaryDirectory` context exits (safe today,
  key-membership only); `plt_scan.py` leaves file handles unclosed in
  `scan_file`.

**Related open beads** (already tracked; not re-filed here):
arlobot-4jd6.37 (harden shipped artifacts), .36 (ARLOBOT_NETWORK
validation → F9), .35 (mutable build/CI deps → F11), .34 (COBS
zero-capacity), .33 (sim NVRAM symlink safety), .2 (low-voltage shutdown
tests).

---

## 8. Explicitly not-reviewed

| Material | Files | Why |
|---|---:|---|
| All C surface (firmware, sim, adapters, C tests) | — | covered by the thlj.14 companion report |
| `tools/psoc_probe.py` | 1 | bench tool; hazard-scanned only (no shell/file-write hazards found), not line-reviewed |
| `tools/measure_relay_latency.py` | 1 | bench tool; hazard-scanned only (Popen list argv, user-named output) |
| `tools/measure_sincos_reachability.py` | 1 | bench tool; hazard-scanned only (pure computation) |
| `protocol/codegen/templates/` | few | reviewed indirectly through generated output |
| `docs/` prose (specs, designs, ADRs) | many | used as authority; not audited as deliverables (protocol doc spot-checked §1/§4/§7) |
| ROS Docker T1–T10 runtime behavior on this host | — | environment-gated skips (§5); contract halves pinned by `test_bridge_ros_contract` |
| Real-hardware paths (PSoC target, USB CDC-ACM, hand-spin encoder sign) | — | deferred target acceptance (§6) |
