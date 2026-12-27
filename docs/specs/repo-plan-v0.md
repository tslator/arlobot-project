> **Provenance** — Kind: `frozen-plan` · Imported 2026-12-20 from the planning workspace
> (`/app/.opencode/plan/repo-plan-v0.md`) into this repository as the source of truth.
> **D9 revision (ADR-0015, 2026-12-20):** frozen design docs live in `docs/specs/`, not `plan/`. Where this document says `plan/`, read `docs/specs/`; design stamps resolve to `docs/specs/<doc-id>`. See [ADR-0015](../adr/0015-frozen-specs-home-docs-specs.md).
> Change rule: this document is edited only through a stamped amendment recorded here
> and as an ADR in [`../adr/`](../adr/) — see [ADR-0016](../adr/0016-spec-change-process.md).
> Set index: [docs/README.md](../README.md).

# ArloBot Core — Repo Plan v0 (Frozen)

**Status:** frozen plan, agreed 2026-12-19/20 across three grilling rounds.
**Amendment C12 (2026-12-20):** F4 acceptance extended with the safety-v0 §8.1
hardware requirements R1–R4 — physical ESTOP interlock and motor-driver
overcurrent cutoff verified (or gap documented) and relay backstop measured on
every reset class ([ADR-0017](../adr/0017-f4-hardware-safety-requirements.md)).
The C12 hardware test conditions, thresholds, repetitions, instrumentation,
and report classifications are frozen in safety-v0 §8.1.
**Amendment C13 (2026-12-20):** E4's odometry criteria re-pointed to protocol §4.1
([arlobot-protocol-v0.md](arlobot-protocol-v0.md) amendment v0.5,
[ADR-0019](../adr/0019-odom-model-frozen-midpoint.md)) — the wrap-safe delta math
and circular-trajectory criteria now cite protocol §4.1, and the midpoint
integration rule (x, y integrated at theta + dtheta/2) replaces the reference
firmware's right-endpoint behavior. The B10 fixed-per-tick-dt wording is unchanged.
**Amendment C14 (2026-12-20):** frozen ROS bridge contract — new §7.1 pins the
bridge's ROS-side topic contract (names, message types, QoS per direction,
incl. the new `ros/arlobot_msgs/Status` message), the stale/invalid-status
representation, the overload/liveness rule, and the bridge contract test T1–T8
folded into B2 acceptance. Pairs with protocol amendment v0.6 (bridge
session/link rules: `flock`-failure policy, B6 teardown edge cases, reconnect
policy — [arlobot-protocol-v0.md](arlobot-protocol-v0.md) §2, §3.2). Driven by
independent architecture review of 2026-12-20; see
[ADR-0020](../adr/0020-bridge-session-link-rules.md).
**Amendment C15 (2026-12-20):** numeric pinning — the §7.1 overload/liveness
rule's unquantified "own loop deadline" is pinned to **200 ms, non-configurable**
(matching the frozen RAW-watchdog design value, inside the [50, 500] ms safe-stop
envelope), with a stall-safe check rule and contract test T9 added. No other
§7.1 content changes. Driven by independent architecture review follow-up of
2026-12-20; see [ADR-0021](../adr/0021-bridge-loop-deadline.md).
**Amendment C16 (2026-12-20):** test-only addition — the §7.1 contract test
table gains **T10**, a telemetry-flood overload test (control/ACK path
unaffected, telemetry relay best-effort, every bridge loop iteration under the
C15 200 ms deadline). No semantic change; the C15 decision is unchanged.
**Amendment C17 (2026-12-20):** independent-review follow-up
([ADR-0023](../adr/0023-milestone-status-and-f4-report-requirements.md)) —
milestone tags are explicitly **code-complete markers** (§6): F3/F4 beads stay
open until their session reports exist, and no status surface may report PSoC
parity or on-target completion from CI alone. F4 acceptance now requires the
safety-v0 §8.2 report items V1–V5 (frozen report content for T14/T16/S15, a
**measured** WDT timeout within ±10% of nominal, and real motor/encoder
behavior). Additive; no build, gate, or firmware-behavior change.
**Amendment C18 (2026-12-20):** independent-review follow-up
([ADR-0024](../adr/0024-lvd-on-target-report-item.md)) — safety §2 now freezes
the LVD configuration (DLVI on VDDD, `LVI_D_SEL = 0101b`, trip window
2.87/2.95/3.04 V, interrupt-not-reset) and safety §8.2 gains item **V6**
(measured LVD trip behavior, interrupt-not-reset evidence, timestamped
trip→IDLE→relay chain); all "V1–V5" references become "V1–V6" and the F2
adapter review checks the frozen DLVI code. Additive; no build, gate, or
firmware-behavior change.
Driven by independent architecture review follow-up of 2026-12-20; see
[ADR-0022](../adr/0022-telemetry-flood-test.md).
**Amendment C19 (2026-12-23):** milestone tags **waived** by owner decision —
the project works directly out of `main` and no milestone tag is cut (§6,
[ADR-0012 addendum](../adr/0012-trunk-milestone-tags-commits.md)). The C17
milestone status rule survives unchanged as a **bead-close and status-surface
rule**: F3/F4 stay open until their session reports are attached, and no
status surface may present PSoC parity or on-target behavior as complete on
CI evidence alone. Recurring gates that keyed off tag cuts (the §9 design-doc
review) now fire at natural gates instead: F3/F4 session reports landing, the
ADR-0025 A-vs-B adjudication, and M5 promotion decisions. Additive; no build,
gate, or firmware-behavior change.
**Amendment C20 (2026-12-27):** semantic correction — **D2 replaced** and §3.2
rewritten. The original D2 premise (PSoC Creator requires all sources inside the
`.cydsn` neighborhood) was found **false**: evidence from the imported
`firmware.cydsn` project shows the `.cyprj` stores relative per-file references
(`..\..\..\core\*.c`-style `persistent=` paths) and relative include dirs
(`..\..\..\core;..\..\..\gen;..\..\..\ports`); absolute per-machine paths appear
only in the gitignored generated `elab_dependencies.txt` build cache. The Creator
project now references the canonical `firmware/core`, `firmware/ports`,
`firmware/gen`, and adapter trees **in place** via those per-file relative
references and include paths — there is **no vendored `src/` tree** and no sync
tooling (the `src/` and `sync-manifest.json`/`sync_psoc_sources.py` entries in §2
and the §3.3 step-2 sync check are superseded by this amendment; step 2 was
already retired in the §3.3 hosted-CI amendment). Creator 4.4 performs **no
source-root auto-scan** (owner-confirmed on the Windows dev machine, 2026-12-27,
record on bead arlobot-9r6.1), so each new source file requires one explicit
*Add Existing Item* action; missed additions are caught by the replacement CI
gate: `.cyprj` path-policy check + source-set parity with `arlobot_core`. See
[ADR-0043](../adr/0043-psoc-source-roots.md), which supersedes ADR-0002.
**Scope:** repository layout, build topology, codegen pipeline, Python packaging,
versioning/branching, CI gate, and the beads-ready milestone→issue breakdown for the
clean-slate ArloBot core reimplementation in `/workspace`.
**Depends on (frozen inputs):** `arlobot-protocol-v0.md` (incl. v0.1 save-ACK
clarification), `nvram-blob-v0.md` (incl. A1 + safety amendment), `cal-capture-v0.md`,
`safety-v0.md`.
**Supersedes:** nothing — this is the first repo plan.
**Bead creation:** deferred; the table in §7 is the source for `bd` issues only on
explicit user go-ahead.

---

## 1. Locked decisions (round-by-round record)

| # | Decision | Choice |
|---|---|---|
| D1 | Repo root | Top-level dirs directly in `/workspace` (no wrapper subdir) |
| D2 | PSoC source sync | *(replaced by C20, ADR-0043)* Creator project references `firmware/core`, `firmware/ports`, `firmware/gen` + adapters in place via per-file relative `.cyprj` references and include paths; no sync tooling, no vendored `src/` tree |
| D3 | Codegen YAML parser | PyYAML as a declared codegen dependency |
| D4 | Protocol amendment timing | Protocol doc amended to v0.2 (STATUS bit9, 0x50/0x51, err 11, FAULT policy) **before** M1 — first bead P0 |
| D5 | Python naming | Dist `arlobot`, import `arlobot`, console `arlo`, bridge `arlo-bridge` |
| D6 | CI substrate | `tools/ci.sh` is the sole authoritative gate (local + Docker); no GHA yaml until a git host is chosen |
| D7 | C test deps | Unity + CMock vendored at pinned versions under `firmware/vendor/` |
| D8 | Bead granularity | Leaf-level, ~34 beads, each with doc-cited acceptance criteria |
| D9 | Design docs home | Copied into repo `plan/`; code stamps resolve inside the repo |
| D10 | Generated files | Committed; CI gate = regenerate + `git diff --exit-code` |
| D11 | Environment for acceptance | No physical hardware, no native ROS: M3 tested against `ros:humble` Docker image; M4 accepts at build/sync/unit level; on-target checks deferred to bead F4 |
| D12 | Branching/commits | Trunk `main` + milestone tags (C19: tags waived); Conventional Commits with scopes `firmware: protocol: host: tools: plan:` |

---

## 2. Directory tree

```
/workspace/
├── arlobot_freesoc/                  # read-only reference — never modified
├── docs/                             # reference docs + datasheets — never modified
├── plan/                             # frozen design docs, copied in-repo (D9)
│   ├── arlobot-protocol-v0.md        # incl. v0.2 amendment (bead P0)
│   ├── nvram-blob-v0.md
│   ├── cal-capture-v0.md
│   ├── safety-v0.md
│   └── repo-plan-v0.md               # this document
│
├── firmware/
│   ├── CMakeLists.txt                # single CMake root
│   ├── ports/                        # port headers only (no implementations):
│   │   ├── link.h                    #   byte-stream TX/RX
│   │   ├── nvm.h                     #   nvm_read / nvm_write_rows / nvm_erase_rows (nvram §9)
│   │   ├── motor.h                   #   PWM µs set + relay enable
│   │   ├── encoder.h                 #   raw counter read
│   │   ├── time.h                    #   monotonic ms clock
│   │   └── fault.h                   #   wdt feed, reset-cause query, hard-fault marker
│   ├── core/                         # pure C11, no OS/libc deps beyond <stdint.h>/<string.h>
│   │   ├── framing.c/.h              # COBS + CRC16-CCITT, desync flush (protocol §1)
│   │   ├── session.c/.h              # HELLO gate, window-1 dispatch, ACK/NACK (§2, §3)
│   │   ├── modectl.c/.h              # mode FSM, RAW arm/watchdog, estop, settle hold (§5.2, safety §3)
│   │   ├── pid.c/.h                  # 2-wheel PID + accel limiter
│   │   ├── odom.c/.h                 # differential-drive odometry, wrap-safe deltas
│   │   ├── config.c/.h               # RAM config store + ROM bounds table (safety §7)
│   │   ├── nvmcore.c/.h              # blob header, slot state machines, commit algo (nvram §3–§5)
│   │   ├── safety.c/.h               # loop-health monitor, encoder sanity, FAULT (§4–§6)
│   │   └── app.c/.h                  # superloop: poll link → dispatch → 50 Hz control → telemetry sched
│   ├── gen/                          # GENERATED: C codec from spec.yaml (committed, D10)
│   ├── adapters/
│   │   ├── sim/                      # Linux sim binary
│   │   │   ├── main.c                #   superloop twin, TCP server, CLI args (--nvm-file, --port)
│   │   │   ├── link_tcp.c            #   link port over TCP socket
│   │   │   ├── nvm_file.c            #   nvm port over 2048 B file (nvram §9 policy)
│   │   │   ├── plant.c               #   first-order motor lag + encoder quantization
│   │   │   ├── wdt_thread.c          #   watchdog thread, same gating rule as PSoC
│   │   │   └── faultinj.c            #   S1–S17 injection hooks (test builds)
│   │   └── psoc5/
│   │       ├── firmware.cydsn/       # PSoC Creator project (Windows-only); Creator-managed files only
│   │       └── adapters/             # hand-written PSoC adapters (checked in here, referenced in place, C20)
│   │           ├── psoc_main.c       #   boot translation unit (entry point)
│   │           ├── link_cdc.c  ├── nvm_eeprom.c  ├── motor_hw.c  ├── encoder_hw.c
│   │           ├── time_hw.c   └── fault_hw.c    # WDT/LVD/reset-cause/.noinit marker
│   ├── vendor/
│   │   ├── unity/                    # pinned (D7)
│   │   └── cmock/                    # pinned (D7)
│   └── test/                         # one Unity binary per suite, CTest-registered
│       ├── test_vectors.c            # replays protocol/vectors/ (C↔Python parity gate)
│       ├── test_framing.c  test_session.c  test_modectl.c  test_pid.c
│       ├── test_odom.c     test_config.c   test_safety.c
│       ├── test_nvmcore.c                # nvram T1–T13, T15, T17 (T14/T16 → F4)
│       └── mocks/                        # CMock-generated port mocks
│
├── protocol/
│   ├── spec.yaml                     # single source of truth (full v0.2)
│   ├── codegen/                      # Python generator (PyYAML dep, D3)
│   │   ├── pyproject.toml
│   │   ├── gen.py                    # entry: python -m arlobot_codegen
│   │   └── templates/                # c_codec.py.j2-free: plain f-string/emit modules (no extra deps)
│   ├── vectors/                      # GENERATED: golden hex↔message vectors + negatives (committed)
│   ├── DESIGN.md                     # GENERATED: human-readable protocol reference
│   └── README.md                     # how to edit spec.yaml + regenerate
│
├── host/
│   ├── pyproject.toml                # dist "arlobot" (D5)
│   ├── src/arlobot/
│   │   ├── gen/                      # GENERATED: Python codec (committed)
│   │   ├── link/                     # framing, session client, retries, flock ownership, transports
│   │   ├── cli/                      # `arlo` console (cal-capture §6 exit-code conventions)
│   │   ├── cal/                      # capture procedure (cal-capture-v0)
│   │   └── bridge/                   # ROS2 Humble node; rclpy imported lazily (CLI works ROS-free)
│   └── tests/                        # pytest; bridge tests skip cleanly without rclpy
│
├── ros/
│   └── arlobot_msgs/                 # minimal ament_cmake msg pkg (C14): msg/Status.msg;
│                                     # built into the bridge image only; host dist stays ROS-free
│
├── docker/
│   ├── Dockerfile.bridge             # ros:humble-based bridge image
│   └── compose.dev.yaml              # sim + bridge local dev loop
│
├── tools/
│   ├── ci.sh                         # THE authoritative gate (D6)
│   ├── check_codegen.py              # regenerate + git diff --exit-code (D10)
│   └── format.sh                     # clang-format + ruff + black
│
├── Makefile                          # make test | codegen | sim | ci (sync-check retired by C20)
├── .clang-format
├── .gitignore
└── AGENTS.md                         # existing bd instructions (unchanged)
```

Ownership rule: `arlobot_freesoc/` and `docs/` are read-only reference material; no
build, codegen, or generated artifact ever writes into them.

---

## 3. Build topology

### 3.1 CMake graph (host)

```
firmware/CMakeLists.txt
├── arlobot_core      STATIC  ← core/*.c + gen/*.c ; ports/ as include-only
│                               -std=c11 -Wall -Wextra -Werror ; no libc beyond stdint/string
├── arlobot_sim       EXE     ← arlobot_core + adapters/sim/* ; links pthread
└── arlobot_tests     EXEs    ← one per test_*.c ; arlobot_core + CMock mocks (sim-free)
                                registered with add_test() (CTest)
```

- Port headers are the only seam: core never includes a header that names TCP, file,
  or PSoC APIs. CMock generates mocks from `ports/*.h`.
- **No-libc trig decision (A6):** `arlobot_core` does **not** link libm — the
  stdint/string-only rule above stands. Odometry heading integration uses a
  core-internal `arlo_sincos(float theta, float *s, float *c)` (in `odom.c`):
  wrap θ to [−π, π] with explicit arithmetic (no `fmod`), fold to [0, π/2] by
  symmetry, and evaluate a **7th-order odd minimax polynomial** for sin in
  `float` (cos via `sin(π/2 − x)`). **Specified error bound: max absolute
  error ≤ 5e-7 per component over the full domain** — at 1 m/s that is ≤ 2e-8 m
  position error per 20 ms tick, negligible against encoder quantization.
  Rationale: keeps the no-libc rule intact across both build topologies (the
  Creator build's soft-float libm link/code-size stays a non-question) and
  keeps the approximation host-testable. libm may be linked **only in host
  test binaries** to verify the bound. The `-Werror` build above applies
  unchanged: the approximation must compile warning-free under it.
- Fault-injection hooks (`adapters/sim/faultinj.c`) compile only under
  `-DARLO_FAULT_INJECTION=1` used by the test/smoke builds.
- Sim binary contract: `arlobot_sim --tcp 127.0.0.1:PORT --nvm-file PATH`
  (missing file → create 0x00-filled; wrong size → refuse start, nvram §9).

### 3.2 PSoC build (not CMake)

*(Rewritten by amendment C20, 2026-12-27 — [ADR-0043](../adr/0043-psoc-source-roots.md)
supersedes ADR-0002; the original D2 premise that Creator requires sources inside
the `.cydsn` neighborhood was found false.)*

- `firmware/adapters/psoc5/firmware.cydsn` is a PSoC Creator 4.x project (Windows).
- The Creator project references the canonical firmware trees **in place**: the
  `.cyprj` stores per-file relative references (`persistent="..\..\..\core\*.c"`-
  style paths into `firmware/core`, `firmware/gen`, and the hand-written adapters)
  plus relative include directories `..\..\..\core;..\..\..\gen;..\..\..\ports;..\adapters`.
  Absolute per-machine paths appear only in the gitignored generated
  `elab_dependencies.txt` build cache, never in project configuration.
- **No vendored `src/` tree and no sync tooling.** The manifest copy script and
  `sync-manifest.json` of the original D2 design were never needed; the synced
  tree and tooling were removed (bead arlobot-9r6.3).
- **No source-root auto-scan.** Creator 4.4 performs no per-build rescan of
  source folders (owner-confirmed on Windows, 2026-12-27, record on bead
  arlobot-9r6.1): every new source file requires one explicit *Add Existing
  Item* action in Creator (or an equivalent `.cyprj` edit).
- **CI gate:** a `.cyprj` path-policy check (every source/include path must be
  relative and resolve inside `firmware/core`, `firmware/ports`, `firmware/gen`,
  or the psoc5 adapter directory) plus **source-set parity** — the `.cyprj`
  source set must match the `arlobot_core` source set, so a missed *Add Existing
  Item* is a CI failure rather than a silent Creator-only build divergence.

### 3.3 CI gate — `tools/ci.sh` (D6)

Runs identically on a dev machine and in Docker; steps in order, fail-fast:

1. `check_codegen.py` — regenerate all four outputs, `git diff --exit-code`.
2. `sync_psoc_sources.py --check`. *(Retired 2026-12-26 by the hosted-CI
   amendment below; tooling removed 2026-12-27 per C20/ADR-0043 — the
   source-root gate `host/tests/test_psoc_source_roots.py` now runs inside
   step 4's `pytest host/`.)*
3. `cmake -B build && cmake --build build && ctest --test-dir build` (gcc **and** clang matrix).
4. `pytest host/` (codec vectors, link, cli, cal; bridge tests skip without rclpy).
5. Sim smoke: launch `arlobot_sim` on loopback TCP → scripted `arlo` session
   (hello → status stream → SET_MODE(PID) → cmd_vel → estop → clear).
6. Cal-capture headless acceptance (cal-capture §10): clean-plant run within
   max(2 %, 50 cps) of ground truth, no PAVA merges, spin passes; seeded-stall
   run exits code 2 with the failed point recorded.
7. `ruff` + `black --check` + `clang-format --dry-run -Werror`.

`make ci` is the only entry point anyone needs.

**Hosted CI amendment (bead arlobot-d8a, 2026-12-26):** D6's "no GHA yaml
until a git host is chosen" is superseded — `.github/workflows/ci.yml` now
runs the gate on every PR and every push to `main`, making the steps above a
merge requirement instead of honor-system. The hosted job builds
`tools/Dockerfile` on the runner and invokes the same container entry point
as `tools/make.sh` (`tools/run.sh sh -c 'sh tools/bootstrap.sh &&
./tools/ci.sh …'`), so the ADR-0028 toolchain check is enforced on the
runner with no version drift and no escape hatch.

- **Enforced hosted** (`tools/ci.sh codegen build test sim cal format`):
  step 1 codegen audit + regen-diff, step 3 cmake configure + build,
  step 3/4 ctest + `pytest host/` + vector-corpus self-check, step 5 sim
  smoke, step 6 cal-capture headless acceptance, step 7 format
  (ruff + black + clang-format). Any of these fails the merge gate.
- **Step 2 (`sync_psoc_sources.py --check`) is retired**, not skipped: the
  vendored `adapters/psoc5/src/` tree and the sync tooling were removed in
  bead arlobot-9r6.3, so the enforced generated-tree drift gate is now the
  step-1 regen-diff (a hand-edited `firmware/gen/**` or `protocol/vectors/`
  file fails it exactly as a desynced `src/` copy used to).
- **Local/full-gate only** (unchanged, run `make ci`): valgrind memcheck,
  ASan+UBSan tree, opt-in plt-scan, the bridge image build (needs a Docker
  daemon reachable *from inside* the tools container, which the runner job
  does not mount), and the beads-lint step (no `bd` on the runner). These
  are deliberately kept out of the PR gate for speed; the residual gap is
  that a PR can merge with a valgrind/sanitize-only regression until the
  next local `make ci` catches it.

---

## 4. Codegen pipeline

```
protocol/spec.yaml ──(python -m arlobot_codegen)──►
  ├── firmware/gen/arlobot_codec.{h,c}      C encode/decode, enums, config-key table
  ├── host/src/arlobot/gen/codec.py         Python codec (dataclass messages, encode/decode)
  ├── protocol/DESIGN.md                    rendered message/key/error reference
  └── protocol/vectors/*.json               golden + negative conformance vectors
```

- `spec.yaml` content: messages `{id, name, dir, acked, fields[{name,type,array?}]}`,
  enums (error codes incl. 11 `FW_FAULT`, caps, STATUS flags incl. bit9), the 19
  config keys with defaults **and the safety-v0 ROM bounds table**, timing constants.
- Vector format per case: `{message, fields, hex_payload (pre-COBS, incl. crc16),
  hex_wire (COBS+delimiter)}` plus negative cases (bad CRC, truncated, unknown ID,
  oversized payload). Every message ID in the spec has ≥ 1 golden vector.
- Parity gate: `firmware/test/test_vectors.c` and `host/tests/test_vectors.py`
  replay the identical vector files.
- Staleness: outputs are committed (D10); CI step 1 regenerates and diffs.
- Generator deps: Python ≥ 3.11 + PyYAML only (D3). No template-engine deps.

---

## 5. Python packaging

- Distribution `arlobot` (src layout), version `0.1.0` at M1.
- Python floor (A7, 2026-12-20): the `arlobot` dist **must** set
  `requires-python = ">=3.10"` in `host/pyproject.toml` — its target runtime is
  ROS2 Humble (`ros:humble` = Ubuntu 22.04, which ships Python 3.10; D11), so a
  higher floor would make the bridge uninstallable on its own runtime.
  Codegen keeps Python ≥ 3.11 (§4): dev-time only, not shipped.
- Entry points: `arlo = arlobot.cli:main`, `arlo-bridge = arlobot.bridge:main`.
- Base install: codec + link + CLI + cal — **no ROS dependency ever**; `rclpy` is
  imported lazily inside `arlobot/bridge/` and bridge tests `pytest.skip` without it.
- Optional extras: `[dev]` = pytest, ruff, black, PyYAML (codegen).
- Lint/format: `ruff` + `black`, config pinned in `pyproject.toml`.
- Tests: `host/tests/`, pytest; codec parity via shared `protocol/vectors/`.

---

## 6. Versioning, branching, doc references

- Single trunk `main`; milestone tags `m1-sim-e2e`, `m2-cal-config`, `m3-bridge`,
  `m4-psoc`, `m5-parity`. **C19 (2026-12-23):** tags **waived** by owner
  decision — the project works directly out of `main` and no milestone tag is
  cut; the tag vocabulary is retained only so historical rulings (C17) remain
  readable.
- **Milestone status rule (C17):** a milestone tag marks **code-complete** work
  on green trunk only — it is not a hardware-verification claim. The `m4-psoc`
  and `m5-parity` tags may be cut while beads F3/F4 remain open, and F3/F4 stay
  open until their session reports are attached (F3: Creator build session
  report; F4: hardware session report covering safety §8.1 R1–R4 and §8.2
  V1–V6). No status surface (tag message, tracker status, release note, or
  report) may present PSoC parity or on-target behavior as complete on CI
  evidence alone (ADR-0011, ADR-0023). **C19 (2026-12-23):** with tags waived
  this rule applies in full as a bead-close and status-surface rule — the
  F3/F4 session-report close requirements and the CI-evidence prohibition are
  unchanged.
- Conventional Commits with scopes: `firmware:` `protocol:` `host:` `tools:` `plan:`.
- Design stamps: every generated file and every core module header carries
  `/* design: <doc-id> §N */` (e.g. `design: arlobot-protocol-v0.md §5.2`),
  resolving to the copies in repo `plan/`.
- Protocol doc amendment (D4): bead P0 stamps the safety-v0 additive surface into
  `plan/arlobot-protocol-v0.md` as amendment **v0.2** (STATUS bit9 `fw_fault`,
  messages 0x50 `FAULT` / 0x51 `FAULT_GET` with event-driven send policy, error
  code 11 `FW_FAULT`; plus the semantic correction that `ESTOP` is accepted in
  every mode including IDLE, §5.2) and amendment **v0.3** (CRC-16/CCITT-FALSE
  parameter pinning with known-answer test, §1.4). `spec.yaml` is then derived
  from the amended doc — never the reverse.
- Cross-document requirements from cal-capture-v0 (mirror-reverse convention;
  strict monotonicity agreement) are recorded as requirements inside beads E3 and
  N3 respectively.

---

## 7. Beads-ready breakdown (34 issues)

Acceptance criteria cite the frozen docs. `Dep` = bead that must close first.
Suggested `bd` prefix: `ARLO`.

### M0 — bookkeeping

| ID | Title | Dep | Acceptance criteria |
|---|---|---|---|
| P0 | Protocol v0.2 amendment + copy docs to `plan/` | — | `plan/arlobot-protocol-v0.md` carries the full v0.2 stamp, each item tagged **[body]** = already in doc body or **[stamp]** = P0 must stamp into body (header-only or absent so far): STATUS bit9 `fw_fault` [stamp — header-only; §5.1 flags still bit0–bit8]; 0x50 `FAULT`/0x51 `FAULT_GET` + event-driven send policy [stamp — header-only; §4 still "Class 0x5x reserved (unassigned)"]; err 11 `FW_FAULT` [stamp — header-only; §5.3 table ends at 10]; `ESTOP` accepted in every mode incl. IDLE [body — §5.2]; FW_FAULT blocks PID/RAW entry via `NACK(FW_FAULT)` [stamp — §5.2 entry line lists only `ESTOP_ACTIVE`/`NVM_ERROR`; required by safety-v0 S4/§10]; §3.4 ACK-scope wording covering the 0x5x class [stamp — §3.4 omits FAULT class]; v0.2 numbering per A2 [stamp — §4 "Class 0x5x reserved (unassigned)" line must be replaced by the assigned FAULT-class entries]; carries v0.3 stamp: CRC-16/CCITT-FALSE pinned with known-answer test [body — §1.4]; all four docs + this plan present in `plan/` |
| V0 | Repo skeleton + toolchain bootstrap | — | dirs per §2; CMake stub builds empty core; pyproject installs, with the `arlobot` dist setting `requires-python = ">=3.10"` (A7, 2026-12-20: ros:humble/Ubuntu 22.04 ships Python 3.10 — see §5); Unity/CMock vendored at pinned versions; `tools/ci.sh` + Makefile run green with empty suites |

### M1 — sim end-to-end (protocol + core + sim + CLI)

| ID | Title | Dep | Acceptance criteria |
|---|---|---|---|
| P1 | `protocol/spec.yaml` full v0.2 | P0 | all messages/enums/flags/keys/bounds/timings from frozen docs; schema self-review checklist vs protocol §4–§7 + safety §5,§7 |
| P2 | Codegen tool + regen-diff checker | P1 | deterministic double-run byte-identical; `check_codegen.py` fails on hand-edit of any output |
| P3 | Golden + negative vectors | P2 | ≥1 vector per message ID; negatives: bad CRC, truncated, unknown ID, oversized; vectors cover envelope seq wrap and CRC placement |
| C1 | C codec + CTest vector replay | P2,P3,V0 | all vectors pass in C; codec exposes encode/decode per message + enums |
| D1 | Python codec + pytest vector replay | P2,P3 | same vector files pass in Python (parity with C1) |
| E1 | Core framing: COBS+CRC16, desync rules | C1 | protocol §1.1–§1.3: delimiter flush, byte-gap 50 ms flush, `resync_count` increments; unit tests incl. flood recovery |
| E2 | Core session: HELLO gate, window-1, ACK/NACK | E1 | §2/§3: pre-HELLO NACK(NOT_READY), major-version reject, window=1 enforcement, ≤3 retries semantics host-side stubbed, unknown-ID NACK(UNKNOWN_MSG); sim multi-client control-transfer rule per §2 (C7): non-controlling clients NACK(BUSY) until re-HELLO |
| E3 | Mode FSM + estop + watchdogs + settle hold | E2 | §5.2 + safety §3: two-step RAW arm, RAW 200 ms watchdog, PID 2 s ramp-to-zero, ESTOP uniform in all states incl. IDLE-latch, 500 ms compile-time settle hold blocks off-center PWM; mirror-reverse (cal-capture §2, B4): MCU mirrors stored table as \|pwm−1500\| ↔ \|cps\| for negative commanded CPS, and `CAL_WRITE_TABLE` validator rejects any `pwm` point < 1500 µs with `NACK(BAD_PAYLOAD)` (protocol §6) — unit tests cover sub-1500 rejection and the negative-CPS mirror lookup; sim cases S12, S13 pass |
| E4 | PID + odometry + accel limiter | E3 | config-driven gains/limits (§7 keys); wrap-safe delta math per protocol §4.1; odometry conversion and integration per protocol §4.1 with the midpoint rule (x, y integrated at theta + dtheta/2, replacing the reference firmware's right-endpoint behavior); accel limiter bounds ramp incl. timeout ramp; heading trig via core-internal `arlo_sincos()` per the §3.1 A6 decision (no libm in core, `-Werror` build unchanged): `test_odom` sweeps θ over [−π, π] (fixed step ≤ 0.001 rad plus seeded random angles) asserting max abs error ≤ 5e-7 per component vs libm (libm linked in the test binary only), and integrates a circular reference trajectory compared against libm-computed ground truth per the protocol §4.1 pose-error bound; `test_odom` covers five case classes: straight-line, pure rotation, arc, theta-wrap-at-π, and negative-count cases (protocol §4.1 is formulas-only — numeric vectors authored in the test); **fixed per-tick dt (B10):** PID and odom integration MUST use a fixed per-tick dt (nominal 20 ms), never a wall-clock-derived step, so a 120–200 ms NVRAM commit stall degrades to skipped ticks rather than one giant integration step; sim test: `CFG_SAVE` during PID driving shows no PID/odom jump beyond one tick's worth |
| E5 | Config store + ROM bounds at CFG_SET | E2 | S14: bound-edge in/out per safety §7 table; out-of-range NACK(BAD_PAYLOAD), live config untouched |
| E6 | Safety monitor + FAULT/FAULT_GET | E3 | S3–S6, S9–S11 pass in sim: near-miss counters, loop_overrun→IDLE+latch, encoder substitute/5-tick fault, NaN/inf reject without cmd_age refresh, event-driven FAULT frames on mask change |
| S1 | Sim adapter: TCP link, clock, file-nvm stub, plant, WDT thread | E1 | S2 (RAW watchdog), S5 (sim WDT expiry → boot table + wdt_reset report) observable; plant = first-order lag + quantization per cal-capture §10 |
| H0 | `arlobot.link` client library | D1 | framing/session/retry over TCP + pyserial transports; flock port ownership + "port busy — use --via-bridge" error; vector replay over live loopback socket |
| H1 | `arlo` CLI v1 | H0,E3,S1 | verbs: hello, status (stream), mode, cmd, estop, estop-clear, ping; `--tcp`/`--port` connect; scripted session against sim green |
| Z1 | Sim smoke E2E + full ci.sh | H1,E4,E5 | `make ci` green incl. smoke step 5 and cal-capture placeholder skip; README quickstart |

### M2 — calibration + config persistence

| ID | Title | Dep | Acceptance criteria |
|---|---|---|---|
| N1 | NVRAM blob core + sim file adapter | E5 | nvram T1–T13, T15, T17 pass (T14/T16 hardware halves → F4); exhaustive torn-write injection T7 automated over sim file backend |
| N2 | CFG_* message wiring + save-timeout host support | N1,H0 | T10 (BUSY), T12 (CFG_LOAD matrix), 500 ms ACK timeout for CFG_SAVE/CAL_WRITE_TABLE only (v0.1) |
| N3 | CAL_* messages + strict-monotonicity validator + caps bit1 | N1,E3 | protocol §6 validation (strict monotonicity per cal-capture §5.3 requirement); T11 fault-clears-on-good-save; caps bit1 per nvram §10 |
| C2 | `arlo cal capture` procedure | N3,H1 | cal-capture §3–§9: ladder, timing table, watchdog heartbeat 20 Hz, deadband collapse, PAVA + plateau collapse, gates, merge semantics, JSONL artifact, exit codes 0–5 |
| Z2 | CI cal-capture acceptance | C2,S1 | cal-capture §10 fully green in ci.sh step 6 (clean plant + seeded-stall fault case) |

### M3 — ROS2 bridge + Docker

| ID | Title | Dep | Acceptance criteria |
|---|---|---|---|
| B1 | Bridge core: flock, raw-COBS relay, link-loss zeroing, reconnect | H0 | protocol §2: bridge holds flock, relays raw COBS frames over local TCP, session-blind relay; 500 ms link-loss → zero cmd_vel + status stale; flock-acquisition failure → immediate non-zero exit (v0.6 §2); transport-loss reconnect per v0.6 §3.2 (backoff 0.5→1→2 s cap 5 s, re-flock + re-HELLO + B6 re-apply, no replay) |
| B2 | ROS2 Humble node | B1 | ROS contract §7.1 (topic names/types/QoS, stale representation, overload rule) + `/emergency_stop` std_msgs/Bool rising-edge→ESTOP (safety §8); bridge contract test T1–T10 (§7.1) green; rclpy lazy; tests run inside `ros:humble` Docker image (D11); bridge smoke test runs under the image's Python 3.10 against the installed `arlobot` dist (A7, 2026-12-20) |
| B3 | Docker image + dev compose | B2 | `docker/compose.dev.yaml` runs sim + bridge; compose smoke: ROS cmd_vel → sim odom moves; image builds `ros/arlobot_msgs` (§7.1, C14) |

#### 7.1 Bridge ROS contract (frozen — amendment C14, 2026-12-20)

The bridge's ROS side of the link, previously name-only. Pairs with protocol
v0.6 (§2 flock-failure policy, §3.2 B6 teardown edge cases + reconnect policy).

**Topic contract:**

| Topic | Dir (bridge view) | Type | QoS (Humble) | Notes |
|---|---|---|---|---|
| `cmd_vel` | subscribe | `geometry_msgs/Twist` | reliable, keep-last(10) (default profile) | interops with nav2/cmd_vel_mux out of the box |
| `odom` | publish | `nav_msgs/Odometry` | reliable, keep-last(1) | 50 Hz cap (protocol §4 telem rates); keep-last(1) bounds subscriber queue latency to one sample (overload rule) |
| `status` | publish | `arlobot_msgs/Status` (`u16 flags, u16 packet_number, u32 t_ms, bool stale`) | reliable, keep-last(1) | ≥ 1 Hz while a session is active (B6 floor); `flags` = STATUS flag bits verbatim |
| `/emergency_stop` | subscribe | `std_msgs/Bool` | reliable, keep-last(1) | rising edge → `ESTOP`; held `true` sends nothing further; `false` never auto-clears (safety §8) |

`arlobot_msgs` lives in `ros/arlobot_msgs/` (minimal ament_cmake package,
`msg/Status.msg`), built into the bridge Docker image only; the `arlobot`
Python dist stays ROS-free (rclpy lazy, D5/D11 unchanged).

**Stale/invalid status representation:** on link loss (500 ms silence, protocol
§3.2) the bridge **stops publishing `odom`**, continues publishing `status` at
≥ 1 Hz with `stale=true` (bridge liveness stays observable), zeroes `cmd_vel`
once, and ignores `cmd_vel` input until the link returns. STATUS fault bits
(`estop_latched`, `nvm_error`, `fw_fault`, `cmd_timeout_active`) map verbatim
onto `Status.flags` — the bridge never filters or reinterprets them (board-side
behavior frozen in safety §5). Undecodable frames are not a ROS-side concern:
decoder resync is pinned (protocol §1.2/§1.3, `resync_count`); the bridge
surfaces only decoded STATUS.

**Overload/liveness rule:** MCU-side telemetry caps (STATUS ≤ 50 Hz, ODOM ≤
100 Hz) are the serial flow control — the bridge never requests more. Control/
ACK traffic always outranks telemetry relay inside the bridge loop. **Bridge
loop deadline (C15): 200 ms, non-configurable** — the same design value as the
frozen RAW watchdog (safety §2), inside the [50, 500] ms safe-stop envelope used
across the plan family. The deadline is checked at the **start of each loop
iteration** against the previous iteration's wall time (a stalled loop cannot
run its own timer, so the check rides the recovery path): on violation the
bridge zeroes `cmd_vel` once, marks status stale, and does not resume
forwarding until the link-loss recovery path has run (protocol §3.2 reconnect
rules — no replay of buffered `cmd_vel`). Fail-safe: same observable state as
link loss.

**Bridge contract test (B2 acceptance; runs inside `ros:humble` against the
sim; consolidates the protocol §3.2 B6 test requirement, the B2/B3 smokes, and
the ROS-side mirror of safety §9 S12):**

| # | Assertion |
|---|---|
| T1 | Subscriber-observed topic names/types/QoS match the table above |
| T2 | `/emergency_stop` `false→true` → `ESTOP` on the link (sim-observed latch); held `true` sends nothing further; `false` is a no-op; release only via `ESTOP_CLEAR` (CLI) |
| T3 | Kill sim mid-session → `cmd_vel` zeroed within 500 ms, `status.stale=true`, `odom` stops (protocol §3.2 B6 test req) |
| T4 | All `telem.*`=0 → session raises `telem.status_hz ≥ 1` via live `CFG_SET`, never `CFG_SAVE`; normal teardown restores previous value |
| T5 | SIGKILL the bridge → raised value persists live; next session re-reads and re-applies (v0.6 §3.2) |
| T6 | Concurrent client changes `telem.status_hz` mid-session → teardown does not clobber it (v0.6 §3.2) |
| T7 | Second bridge instance exits non-zero with "port busy — use --via-bridge"; flock released cleanly on exit (v0.6 §2) |
| T8 | Drop sim transport → zero + stale, backoff retry; on return: flock + `HELLO` + B6 re-applied, board in IDLE per protocol §2.2, no stale `cmd_vel` replay (v0.6 §3.2) |
| T9 | Inject a 250 ms stall into the bridge loop → next iteration zeroes `cmd_vel` and sets `status.stale=true`; forwarding resumes only via the link-loss recovery path (C15) |
| T10 | Telemetry flood — all `telem.*` keys at their ROM caps (STATUS 50 Hz, ODOM 100 Hz, ENCODERS + SAMPLE at cap): (a) control/ACK path unaffected — commands keep ACKing within the 100 ms budget and `ESTOP` is accepted immediately; (b) telemetry relay is best-effort — ROS-side drops are permitted, the serial RX path is never back-pressured (MCU-side caps are the flow control); (c) every bridge loop iteration stays under the 200 ms deadline (C15) — no self-zero, no stale flag (C16) |

### M4 — PSoC5LP bring-up (no hardware; D11)

| ID | Title | Dep | Acceptance criteria |
|---|---|---|---|
| F1 | `.cydsn` scaffold + sync script + CI check | Z1 | `sync_psoc_sources.py --check` green in ci.sh; `.cydsn` references only synced `src/` *(superseded 2026-12-27 by C20/ADR-0043: the sync script and `src/` tree were never needed and were removed in bead arlobot-9r6.3; F1's surviving acceptance is the `.cydsn` scaffold plus the source-root gate `host/tests/test_psoc_source_roots.py`)* |
| F2 | PSoC adapters: CDC UART, EEPROM nvm, PWM/enc/timer, WDT/LVD, boot table | F1,N1 | code review vs safety §2/§3 (init order, relay-open-until-mode-entry, LVD→interrupt-not-reset **at the frozen §2 DLVI configuration `LVI_D_SEL = 0101b`, C18**, WDT feed gating, `.noinit` marker, reset-cause read); unit-level adapter tests against mocked Creator APIs where possible |
| F3 | cydsn build gate + Creator build docs | F2 | *(manual-gated build step — B9, 2026-12-20; D11: no Windows/Creator in this environment; same pattern as F4)* Automated-checkable: the documented Creator build procedure is present and complete (Creator 4.x, Windows-only per §3.2) and sync-check stays green *(the sync-check clause was superseded 2026-12-27 by C20/ADR-0043: the source-root gate `host/tests/test_psoc_source_roots.py` is the automated check now)*. The actual `firmware.elf` build on a Windows/Creator machine is an explicitly human-gated step: performed when a Windows machine is available, with a build session report recorded in the issue; no CI step (§3.3) claims this build. **C17 (2026-12-20): the F3 bead stays open until that build session report is attached — the `m4-psoc` tag does not close F3** |
| F4 | *(deferred, HW-gated)* on-target verification | F3 + hardware | nvram T14 (golden-blob parity), T16 (reset-during-write guard), safety S15 on-target, WDT prescaler math verified; **C12 (2026-12-20): discharge safety §8.1 R1–R4 as an executable hardware gate — R1 independent ESTOP isolation, R2 measured overcurrent/thermal cutoff, R3 relay opening on POR / WDT reset / LVD / RESET / aborted init, and R4 init-abort relay safety. Every result must be classified `VERIFIED`, `DOCUMENTED GAP`, or `UNSAFE / CREWED USE PROHIBITED`, with test conditions, supply/load, instrumentation, repetitions, raw traces, mitigations, and approval recorded. R1/R3 failure is unsafe for crewed use and reopens C6; R2/R4 gaps require a named operational disposition and approved mitigation before crewed use.**; hardware session report attached. **C17 (2026-12-20): the report must also discharge safety-v0 §8.2 V1–V6 — frozen report content for T14 (byte-identical blob images + hashes), T16 (per-disturbance-source results), S15 on-target (measured relay-open time), a *measured* WDT timeout within ±10% of nominal and ≥ 10× worst-case row write, real motor/encoder behavior (V5), and **C18 (2026-12-20, ADR-0024): V6 — measured LVD trip voltage against the frozen §2 DLVI window, interrupt-not-reset classification, and a timestamped trip→ISR→IDLE→relay-command chain**. The F4 bead stays open until the report covering §8.1 R1–R4 and §8.2 V1–V6 is attached; CI evidence alone never closes F4** |

### M5 — deferred parity (coarse placeholders)

| ID | Title | Notes |
|---|---|---|
| X1 | PID tuning capture workflow | SAMPLE-stream based (replaces reference `atune.py`) |
| X2 | Motion-validation profiles | reference validation-profile parity |
| X3 | Sensor payloads (ultrasonic/IR) | protocol §10 out-of-scope item |
| X4 | MCU-run calibration profiles | reserved IDs 0x35–0x37 |

### Critical path

```
P0 → P1 → P2 → P3 → C1 → E1 → E2 → E3 → S1 → H1 → Z1
```

Parallelizable off the path after C1/E1: D1/H0 (host side), E5, and (after E3) E4/E6.
M2–M4 are strictly sequential per milestone except N2∥N3 and B2→B3.

---

## 8. Explicitly out of scope for repo-plan-v0

- ~~GitHub Actions or any hosted CI config (D6: revisit when a git remote is
  chosen).~~ **Done post-freeze:** `.github/workflows/ci.yml` (bead
  arlobot-d8a) — see §3.3 hosted CI amendment.
- Firmware-update tooling (protocol §10: programmer only).
- On-hardware acceptance as a gating item (D11; isolated in F4).
- Publishing `arlobot` to PyPI.
- Creating the actual beads (awaiting explicit user go-ahead).

---

*Frozen decisions of record: D1–D12 (§1); directory tree (§2); CMake graph +
in-place PSoC source references (C20) + ci.sh gate (§3); committed-generated
codegen with vector parity gate (§4); arlobot/arlo packaging with lazy rclpy
(§5); trunk + conventional commits + design stamps + P0-first amendment (§6);
34-bead breakdown with doc-cited acceptance and critical path (§7).*
