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

**Execution-context convention.** Every command block in this guide states
where it runs. **On the host** means your own terminal: `make`/`tools/run.sh`
launch a tools container for each command. **Inside the tools container**
means a `make shell` session — enter those lines only *after* the container
prompt appears; lines typed while the container is still starting are lost.
Each `make shell` or `tools/run.sh` call is its own `docker run` container
with its own loopback, so a sim started in one plain container is unreachable
from another: sim-and-client flows either run both sides in **one** container
or set `ARLOBOT_NETWORK=host` on both (`make sim`/`make tui` set it
themselves; plain `make shell` does not).

The repo's host-side `.venv/` directory is **not** a supported entry point.
It may contain scripts generated in an agent sandbox whose shebangs point at
paths that do not exist on your machine (`bad interpreter` errors), and the
tools container never uses it — the container keeps its own `.venv` on a
named volume. The only sanctioned entry points are `make` /
`tools/make.sh` and `tools/run.sh`.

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
and `quick` also use four workers. Set `ARLOBOT_PYTEST_JOBS` to a different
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

The quick operator loop from the host is `make sim` (foreground sim on
127.0.0.1:5760) and `make tui` (operator console, second terminal) — see the
README. To drive the sim with the `arlo` CLI instead, run both sides inside
**one** tools-container shell (`make shell`, enter the lines after the
container prompt appears; `export PATH=$PWD/.venv/bin:$PATH` first):

```bash
build-tools/arlobot_sim --tcp 127.0.0.1:PORT --nvm-file PATH &   # missing file → 0x00-filled; wrong size → refuses to start
arlo hello --tcp 127.0.0.1:PORT                   # session open (flags follow the verb)
arlo status --tcp 127.0.0.1:PORT                  # STATUS stream
arlo mode pid --tcp 127.0.0.1:PORT && arlo cmd 0.1 0.0 --tcp 127.0.0.1:PORT
kill %1
```

The sim is a superloop twin: TCP link port, file-backed NVRAM twin (2048 B), first-order
plant with encoder quantization, watchdog thread with the same gating rule as PSoC.

## PID tuning capture (M5 X1)

`arlo tune` identifies each wheel's speed loop from a step response and proposes
PI gains — no hardware needed, works against the sim. Run these **inside the
tools container** against a sim in the same container (see
"Running the sim" above for the loop; `--tcp` may be replaced with
`--port` when the sim is on the default port):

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

## Motion validation (M5 X2)

`arlo validate` drives the robot through fixed motion profiles and checks what
the board reported about itself against a committed sim-derived threshold
baseline.

**On the host — one command (recommended):**

```bash
make validate                        # all six profiles against a fresh sim
make validate PROFILE=straight-fwd   # one profile
```

`make validate` does the whole loop inside a single tools container:
bootstrap → build → start the sim on a free port → seed the calibration
table once (the wheel-sweep profiles need a stored `CAL_TABLE`; the NVRAM
twin at `/tmp/arlobot-validate-nvm.bin` is reused, so seeding is a one-time
cost) → `arlo validate run` → shut the sim down. It propagates the CLI exit
class (0 pass, 3 link abort, 4 board NACK, 5 precondition, 6 a metric missed
its baseline gate), so it drops straight into scripts and gates. Run
artifacts land in `build-tools/validate-runs/` (gitignored). Knobs:
`FORCE_CAL=1` re-seeds calibration, `ARLOBOT_VALIDATE_NVM` /
`ARLOBOT_VALIDATE_OUT` relocate the NVRAM twin and artifact root. Extra
`arlo validate run` flags pass through the script directly:
`./tools/make.sh validate straight-fwd --speed-scale 0.5`.

**Inside the tools container** (`make shell`, enter the lines only after the
container prompt appears) — the manual loop, useful when iterating without
restarting a container per run:

```bash
make shell                                        # tools container shell; repo at /work
export PATH=$PWD/.venv/bin:$PATH                  # arlo + arlobot_sim live here
build-tools/arlobot_sim --tcp 127.0.0.1:5760 --nvm-file /tmp/arlo-nvm.bin &
arlo cal capture --port 5760 --yes                # sweeps need a calibration table
arlo validate run all --port 5760                 # all six profiles
arlo validate run straight-fwd --port 5760        # one profile
arlo validate report RUN_DIR                      # offline: re-render summary.json
kill %1
```

To drive a sim started by `make sim` in another terminal instead, give the
client container host networking too: `ARLOBOT_NETWORK=host make shell`
(`make sim`/`make tui` set this themselves; plain `make shell` does not).

Profiles: `straight-fwd`/`straight-bwd` (0.2 m/s, tracking RMS + heading drift),
`rotate-cw`/`rotate-ccw` (0.5 rad/s, tracking RMS + hold radius), and
`wheel-sweep-left`/`wheel-sweep-right` (a seven-step cps staircase across one
wheel's calibrated bounds, per-step RMS + a fixed stall gate). `--speed-scale`
only scales commands down, and every command is clamped to `lim.v_max`/`lim.w_max`.

Each run writes a run dir: `NN-<profile>.jsonl` (header with the plan and config
snapshot, then every STATUS/ODOM/SAMPLE frame) and `summary.json`, which is what
`report` renders. Metrics are measured in a steady window that skips the accel
ramp plus the plant's settle, so a profile started from a still-coasting robot
does not get charged the previous run's motion. Without a baseline the run is
`MEASURED` (exit 0, no gates); with a baseline, a metric whose key the baseline
lacks leaves the run `INCOMPLETE` (exit 6; the summary notes name the missing
keys) instead of silently passing. `run` requires the committed baseline in
`host/src/arlobot/validate/baseline/`, and `report` exits 6 if any metric FAILs
or the run is INCOMPLETE.
Regenerate the baseline after any change to the sim plant, PID defaults, or
metric definitions. **On the host** (the command launches its own tools
container; needs network access for the first bootstrap):

```bash
tools/run.sh sh -c 'sh tools/bootstrap.sh && .venv/bin/python tools/gen_validate_baseline.py'
```

Exit codes follow the cal conventions (0 ok, 3 link abort, 4 board rejection,
5 usage/precondition, 6 validation fail).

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
