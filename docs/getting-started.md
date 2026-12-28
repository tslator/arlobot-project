# Getting Started

**Kind:** `derived-guide` · Derived from [specs/repo-plan-v0.md](specs/repo-plan-v0.md).
**Status note:** the implementation tree (`firmware/`, `protocol/`, `host/`, `tools/`,
`docker/`) lands milestone by milestone — M1–M3 (sim, cal/config, bridge + Docker) are
in-tree; the PSoC adapter arrives with M4. Commands below go live as milestones land.

## What this project is

A clean-slate reimplementation of the ArloBot robot core:

- **Firmware** — pure C11 core (`firmware/core/`) with port headers as the only
  hardware seam; two builds: a Linux **sim** (CMake) and a PSoC5LP image (PSoC
  Creator, Windows, referencing the canonical source roots in place).
- **Protocol** — `protocol/spec.yaml` is the single source of truth; C codec, Python
  codec, rendered reference, and conformance vectors are all generated from it.
- **Host tools** — Python dist `arlobot`: `arlo` console (status/mode/cmd/cal/tune) and
  `arlo-bridge` (ROS2 Humble, lazy `rclpy`).

Authoritative designs: [specs/](README.md#specs--specs-source-of-truth).

## Prerequisites

| Tool | Version | Used for |
|---|---|---|
| CMake, gcc, clang | distro-current | firmware + sim build, CTest (both compilers) |
| Python | ≥ 3.11 dev / ≥ 3.10 runtime | codegen (dev); `arlobot` dist floor per [ADR-0014](adr/0014-python-floor-3-10.md) |
| PyYAML | pinned via codegen deps | `spec.yaml` parsing ([ADR-0003](adr/0003-codegen-yaml-parser-pyyaml.md)) |
| Docker | any current | `ros:humble` bridge tests; `ci.sh` in-container runs ([ADR-0011](adr/0011-acceptance-environment-no-hw.md)) |
| `bd` (beads) | installed | task tracking ([contributing.md](contributing.md)) |
| PSoC Creator 4.x (Windows) | 4.x | firmware build only — human-gated, not in CI (bead F3) |

Unity + CMock are vendored at pinned versions under `firmware/vendor/` — no network
fetch at build time ([ADR-0007](adr/0007-vendored-unity-cmock.md)).

## Repository layout

See the annotated tree in [specs/repo-plan-v0.md §2](specs/repo-plan-v0.md). In brief:

```
arlobot_freesoc/   read-only legacy reference — never modified
docs/              this documentation set (specs, ADRs, guides, datasheets)
firmware/          C core + ports + sim/psoc5 adapters + vendored test deps + tests
protocol/          spec.yaml (source of truth) + codegen + generated outputs
host/              Python dist "arlobot" (CLI, cal, bridge)
docker/            bridge image + dev compose (sim + bridge loop)
tools/             make.sh (command definitions), run.sh (container launcher),
                   Dockerfile (tools image), ci.sh (the gate), toolchain.json,
                   check_codegen.py
```

## Daily commands (target state)

All commands run inside the tools container (ADR-0027/0028). From a host
terminal use `make`; from opencode-container (no make, docker via socket
mode) use `./tools/make.sh` with the same word:

```bash
make ci            # the ONLY authoritative gate (tools/ci.sh, fail-fast steps below)
make test          # build + CTest (except sim smoke) + host and codegen tests
make quick         # build + unit layer + format — fast inner loop for one change
make test-unit     # ctest -L unit + pytest -m unit (also test-integration / test-system)
make test-area AREA=cal  # one functional area across C + Python (ctest -L + pytest -m)
make test-changed  # tests mapped from the git diff via the selector table in
                   # tools/test_select.sh; unmapped paths fall back to the unit layer
make test-ctest TEST=test_pid   # ctest -R subset; test-pytest ARGS="path -k expr"
make codegen       # regenerate codec/vectors/reference from protocol/spec.yaml
make sim-smoke     # run sim smoke against the previously built Linux sim
```

Targeted runs (bead arlobot-rz4) tag every test with a layer — `unit`
(in-process), `integration` (loopback sockets / pty / Textual pilot),
`system` (launches `arlobot_sim` / CLIs / Docker) — via ctest `LABELS` and
markers applied by `host/tests/conftest.py`. A second, orthogonal axis tags
each test with one functional area — `protocol`, `control`, `nvm`, `cal`,
`tune`, `link`, `bridge`, `tui`, `cli` — so `make test-area AREA=<name>`
selects the same functional slice across both stacks (`ctest -L <name>` +
`pytest -m <name>`). `make test-changed` builds on both axes: it maps the
changed paths (`git diff --name-only HEAD` + untracked files) through the
selector table in `tools/test_select.sh` and runs only the mapped tests,
falling back to the unit layer whenever a path is unmapped or the diff is
empty. They are fast feedback, never a
substitute: "green" still means `make ci` green.

The full gate runs host unit and integration tests with four pytest workers,
then runs the remaining host tests serially. `test-unit`, `test-integration`,
and `quick` also use four workers. Set `ARLBOT_PYTEST_JOBS` to a different
worker count, or `0` for serial execution. Host system tests remain serial;
CTest uses its own parallel setting. Area and
explicit pytest selections retain their existing execution mode. The normal
`make test` CTest leg excludes sim smoke; `make ci` runs it in the separate
sim step, while `make test-system` and sanitizer runs include it via CTest.
Registered firmware CTest tests have a 60-second default timeout; sim smoke
retains its 120-second CTest timeout. The separate `make sim-smoke` step does not
run through CTest.

Host pytest runs shuffle module order and tests within each module. Each run
prints its `--random-order-seed`; reproduce a failure with the same selection,
worker count and `./tools/make.sh test-pytest host/ --random-order-seed=SEED`.
For a full-gate failure, include the reported phase's `-m` selection and `-n`
worker count. Parallel worker scheduling may still change the execution order.

The full host test gate combines statement coverage from both pytest phases
and normally exiting Python subprocesses. It reports missing lines across the
`arlobot` package and requires at least 91% overall; raise this floor as
coverage improves. The initial measured baseline was 91.76%. Coverage does not
include external Docker/ROS processes or Python subprocesses terminated
without saving their data, and an overall percentage does not guarantee
coverage of every safety-critical path.

`tools/ci.sh` steps, in order: codegen regen-diff → CMake build →
CTest + pytest (incl. the PSoC source-root gate,
`host/tests/test_psoc_source_roots.py`) + vector-corpus self-check → sim
smoke → cal-capture headless acceptance → format checks → bridge image build (SKIPPED without a daemon) →
valgrind memcheck → ASan+UBSan build + ctest; `plt-scan` is opt-in.
See [specs/repo-plan-v0.md §3.3](specs/repo-plan-v0.md).

## Editing the protocol

1. Amend the frozen doc first ([specs/arlobot-protocol-v0.md](specs/arlobot-protocol-v0.md))
   per the amendment process ([ADR-0016](adr/0016-spec-change-process.md)) — never
   edit generated files or derive `spec.yaml` backwards.
2. Edit `protocol/spec.yaml` to match the amended doc.
3. `make codegen` — outputs are **committed**; CI fails on any regen diff
   ([ADR-0010](adr/0010-committed-generated-files.md)).
4. Every message ID needs ≥ 1 golden vector in `protocol/vectors/`; C and Python test
   suites replay the same files (parity gate).

## Running the sim (once M1 lands)

```bash
arlobot_sim --tcp 127.0.0.1:PORT --nvm-file PATH   # missing file → 0x00-filled; wrong size → refuses to start
arlo hello --tcp 127.0.0.1:PORT                   # session open (flags follow the verb)
arlo status --tcp 127.0.0.1:PORT                  # STATUS stream
arlo mode pid --tcp 127.0.0.1:PORT && arlo cmd 0.1 0.0 --tcp 127.0.0.1:PORT
```

The sim is a superloop twin: TCP link port, file-backed NVRAM twin (2048 B), first-order
plant with encoder quantization, watchdog thread with the same gating rule as PSoC.

## PID tuning capture (M5 X1)

`arlo tune` identifies each wheel's speed loop from a step response and proposes
PI gains — no hardware needed, works against the sim:

```bash
arlo tune capture --tcp 127.0.0.1:PORT        # step → SAMPLE stream → FOPDT fit → ZN PI proposal
arlo tune report  RUN_DIR                     # offline: review the proposal (no link needed)
arlo tune apply   RUN_DIR --tcp 127.0.0.1:PORT --confirm [--save]
arlo tune apply   RUN_DIR --tcp 127.0.0.1:PORT --rollback --confirm
```

`capture` requires the board IDLE with no latched ESTOP/FW_FAULT, takes over
`telem.sample_hz` for the run (restored on every exit path), and writes a run
dir: `capture.jsonl` (header = full config snapshot — the rollback source —
plus raw samples), `proposal.json` (the only thing `apply` writes; it never
re-fits), and `apply.json` (audit of what was applied or rolled back).
Proposals outside the frozen `pid.*` bounds are refused with exit 4 before
anything touches the link; `--confirm` is always required to write gains.
Exit codes follow the cal conventions (0 ok, 3 link abort, 4 board
rejection/proposal refusal, 5 usage/precondition).

## ROS2 bridge (M3)

No native ROS needed: the bridge image and dev compose live in
[`docker/`](../docker/README.md) — `docker compose -f docker/compose.dev.yaml up --build`
runs sim + bridge together, and `... run --rm smoke` executes the B3 acceptance
smoke (ROS `cmd_vel` → sim odom moves). Bridge contract tests T1–T10 run in-image
(see `docker/README.md`). The base `arlobot` install never requires `rclpy`.

## Hard rules (learned the expensive way)

- `firmware/core/` is pure C11: no OS/libc beyond `<stdint.h>`/`<string.h>`, **no
  libm** ([ADR-0013](adr/0013-no-libm-core-arlo-sincos.md)), builds under `-Werror`.
- Port headers are the only seam: core never includes a header naming TCP, file, or
  PSoC APIs.
- `arlobot_freesoc/` and `docs/` reference material are read-only to all tooling.
- "Green" means `make ci` green — nothing else counts ([ADR-0006](adr/0006-ci-substrate-tools-ci-sh.md)).
