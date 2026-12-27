> **Provenance** — Kind: `derived-guide` · Follows the frozen specs in
> [`../specs/`](../specs/) and never overrides them. Set index:
> [arlo-index.md](arlo-index.md). Evidence IDs `[E##]` →
> [arlo-evidence.md](arlo-evidence.md).

# ArloBot Core — Development

**Viewpoint:** Development. **Question:** how is the system built, tested,
and gated — build topology, codegen, the CI gate, versioning and milestones?

![ArloBot Core build graph and CI gate — protocol YAML codegen emitting
committed generated C and Python, arlobot_core static lib built into the sim
executable and per-suite CTest binaries, PSoC Creator project with in-place
source refs checked (never built) by the gate, milestone tags waived (C19) with status
carried by green trunk plus bead state, docker compose dev loop driving sim + bridge](arlo-build.svg)
Source: [`src/arlo-build.puml`](src/arlo-build.puml)

## Build topology (host, CMake)

One CMake root at `firmware/CMakeLists.txt` [E114]:

| Target | Kind | Contents | Notes | Evidence |
|---|---|---|---|---|
| `arlobot_core` | STATIC | `core/*.c` + `gen/*.c`, `ports/` include-only | `-std=c11 -Wall -Wextra -Werror`; no libc beyond `<stdint.h>`/`<string.h>`; **no libm** — odometry trig via core-internal `arlo_sincos` (≤ 5e-7 abs error) | [E114], [E115] |
| `arlobot_sim` | EXE | `arlobot_core` + `adapters/sim/*` | links pthread; the Sim board is a superloop twin running the same core code | [E111], [E114] |
| test EXEs | one per `test_*.c` | `arlobot_core` + CMock mocks (sim-free) | registered with CTest via `add_test()` | [E114] |

Port headers are the only seam: the core never includes a header naming TCP,
file, or PSoC APIs; CMock generates mocks from `ports/*.h` [E114]. Fault
injection compiles only under `-DARLO_FAULT_INJECTION=1` (test/smoke builds)
(plan §3.1). `arlobot_freesoc/` and `docs/` are read-only — no build, codegen,
or generated artifact ever writes into them [E2].

## Codegen pipeline

`protocol/spec.yaml` is the single source of truth and emits four committed
outputs (plan D10, [ADR-0010]): `firmware/gen/arlobot_codec.{h,c}`,
`host/src/arlobot/gen/codec.py`, `protocol/DESIGN.md`, and
`protocol/vectors/*.json` [E116], [E117].

- **Deps:** Python ≥ 3.11 + PyYAML only — dev-time only, never shipped
  (plan D3, §5, [ADR-0003]) [E117]. The shipped `arlobot` dist keeps the
  ≥ 3.10 floor for the `ros:humble` runtime ([ADR-0014]).
- **Staleness gate:** `tools/check_codegen.py` regenerates all four outputs
  and runs `git diff --exit-code`; the generator is deterministic — a double
  run is byte-identical [E118].
- **C↔Python parity:** `firmware/test/test_vectors.c` and
  `host/tests/test_vectors.py` replay the identical `protocol/vectors/`
  files (plan §4).
- `spec.yaml` is derived from the amended protocol doc — never the reverse
  (plan §6).

## PSoC source roots and deferred on-target build

The Creator project references the canonical firmware trees **in place**:
`firmware.cyprj` stores per-file relative references into `firmware/core`,
`firmware/gen`, and the psoc5 `adapters/` directory, plus relative include
directories (plan §3.2 as amended by C20, [ADR-0043], superseding the
retired manifest-sync design) [E119]. The CI source-root gate
(`host/tests/test_psoc_source_roots.py`, run inside `pytest host/`) enforces
that every reference resolves inside a canonical root and that Creator's
core source set matches CMake `arlobot_core`.

On-target work is **deferred** [E126]: the Creator build (bead **F3**) is
explicitly **human-gated** — no Windows/Creator exists in the acceptance
environment (plan D11, B9) — and on-target verification (bead **F4**: nvram
T14/T16, safety S15, WDT prescaler math) is **hardware-gated**
([ADR-0011]). This is why the diagram draws the CI → PSoC Creator edge
dashed: the gate only checks source references and parity, it never builds on-target [E126]. The F4
report content is frozen in safety §8.2 V1–V6 (C17/C18) — including a *measured*
WDT timeout (±10% of nominal), real motor/encoder behavior, and (C18) measured
LVD trip behavior against the frozen §2 DLVI configuration — and the
F3/F4 beads stay open until their session reports are attached; CI evidence
alone never closes them [E139], [E140].

## The CI gate — `tools/ci.sh`

`tools/ci.sh` is the sole authoritative gate, identical on a dev machine and
in Docker, fail-fast; `make ci` is the only entry point (plan D6, §3.3,
[ADR-0006]) [E120]. Steps in order [E121]:

| # | Step | What it proves |
|---|---|---|
| 1 | `check_codegen.py` regen-diff | committed generated files match `spec.yaml` [E118] |
| 2 | cmake + build | core + sim + all CTest binaries compile (gcc **and** clang matrix on the §3.3 runner) [E114], [E121] |
| 3 | ctest + `pytest host/` | C suites; codec vectors, link, CLI, cal, and the PSoC source-root gate [E119]; bridge tests skip without rclpy [E121] |
| 4 | sim smoke | scripted `arlo` session over loopback TCP: hello → status stream → SET_MODE(PID) → cmd_vel → estop → clear [E121] |
| 5 | cal-capture headless acceptance | clean-plant run within max(2 %, 50 cps) of ground truth; seeded-stall run exits code 2 (cal §10) [E121] |
| 6 | ruff + black --check + clang-format | formatting/lint parity across Python and C [E121] |

Later beads appended steps 7–12 (bridge image build, valgrind memcheck,
ASan+UBSan, bead lint, TSan; opt-in PLT scan) — see the `tools/ci.sh` header
for the authoritative list.

Root Makefile entry points: `make test | codegen | sim | ci`
(plan §2, as amended by C20) [E125].

## Test substrate

Unity + CMock are **vendored at pinned versions** under `firmware/vendor/`
(plan D7, [ADR-0007]) [E122]; one Unity binary per suite, CTest-registered
[E114]. Host tests run under pytest in `host/tests/`, with codec parity
through the shared vectors (plan §4–§5).

## Dev loop, branching, milestones

- **Local dev loop:** `docker/compose.dev.yaml` runs the Sim board + Bridge;
  the compose smoke proves ROS `cmd_vel` → sim odom moves (plan §7 B3)
  [E124].
- **Branching:** single trunk `main`; milestone tags `m1-sim-e2e`,
  `m2-cal-config`, `m3-bridge`, `m4-psoc`, `m5-parity` are **waived**
  (plan C19, 2026-12-23) — the project works directly out of `main`;
  Conventional Commits with scopes `firmware:` `protocol:` `host:` `tools:`
  `plan:` (plan D12, §6, [ADR-0012]) [E123], [E143].
- **Milestone status rule (C17):** with tags waived, this survives as a
  bead-close and status-surface rule: F3/F4 stay open until their session
  reports exist, and no status surface may report PSoC parity or on-target
  behavior as complete from CI alone (plan §6 C19,
  [ADR-0023]) [E139].
- **Design stamps:** every generated file and core module header carries
  `/* design: <doc-id> §N */` resolving to the frozen specs (plan §6).

## Version and identity rules

| Rule | Behavior | Evidence |
|---|---|---|
| Protocol version negotiation | HELLO/HELLO_ACK **major** mismatch refused both ways — host refuses to start; MCU replies `NACK(VERSION_MISMATCH)` (err 9), session stays unestablished; **minor** mismatch never rejects | [E127] |
| NVRAM layout guard | `fmt_version` in the slot header; mismatch → slot INVALID, no auto-migration in v0 | [E128] |
| `board_id` | u32 = CRC32 of the PSoC 96-bit unique ID; the Sim board reports the fixed constant `0x51C7_0001` | [E129] |
| Firmware version report | HELLO_ACK carries `fw_maj`/`fw_min`/`fw_patch` plus `git_hash[8]` and `build_date` (0 for sim) | [E130] |

Every development-view row in the ledger is graded **F** (frozen-spec
requirement) [E114]–[E130]; the only dashed element in the diagram is the
deferred on-target build path, marked so because F3/F4 are human- and
hardware-gated respectively [E126].
