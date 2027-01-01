# ArloBot

Clean-slate reimplementation of the ArloBot robot core: a pure-C11 firmware
core with a Linux **sim** twin and a PSoC5LP target, a generated protocol
codec pair (C + Python) from `protocol/spec.yaml`, and a Python host dist
(`arlo` console, `arlo-bridge` for ROS 2).

Full documentation lives in [`docs/`](docs/README.md) — the authoritative
specs are under [`docs/specs/`](docs/specs/), and
[`docs/getting-started.md`](docs/getting-started.md) explains the layout and
the hard rules.

## Quickstart

The tools container is the only sanctioned toolchain ([ADR-0027](docs/adr/0027-tools-container.md),
[ADR-0028](docs/adr/0028-tool-container-version-source-of-truth.md)): every
build/test/format command runs inside it via `tools/run.sh`, so host and
sandbox tool versions never matter. The single definition of every command is
`tools/make.sh` — call it as `make <cmd>` from a host terminal (the root
Makefile wraps it) or `./tools/make.sh <cmd>` from anywhere (required inside
opencode-container, which has no `make` and reaches the daemon via socket
mode, `OPENCODE_CONTAINER_CONTAINERS=socket`).

### 0. Prerequisites

* A container engine: `docker` (preferred) or `podman`, with a reachable
  daemon. From opencode-container this means socket mode
  (`OPENCODE_CONTAINER_CONTAINERS=socket`).
* One-time image build:

  ```bash
  make image            # or ./tools/make.sh image → arlobot-tools:dev
  ```

  The image ships the canonical toolchain (gcc, clang, cmake, ninja, doxygen,
  valgrind, `uv`). Per ADR-0028 the image + `uv.lock` are the source of truth
  for tool versions; `tools/toolchain.json` is the committed manifest and any
  drift is a hard gate error.

* Nothing else. The container bootstraps its own pinned `.venv` (pytest,
  ruff, black, clang-format, the `arlo` CLI) on a named volume. A host-side
  `.venv` is **not** a supported entry point — the sanctioned entry points
  are `make`/`tools/make.sh` and `tools/run.sh`, and a host `.venv` (if one
  exists) can carry stale sandbox paths and fail with `bad interpreter`.

### 1. Build and test the sim (tools container)

```bash
make build   # configure + compile only
make test    # build + ctest (C unit tests) + pytest
```

**Targeted runs** (bead arlobot-rz4): the full gate is the push-time
authority, but iterating on one change rarely needs it. Tests carry a layer
tag — `unit` (in-process, no sockets/subprocesses), `integration` (loopback
sockets, pty, Textual pilot), `system` (launches `arlobot_sim`/CLIs/Docker) —
on the C side via ctest `LABELS` and on the Python side via markers applied
by `host/tests/conftest.py`:

```bash
make quick                 # build + unit layer + format — the fast inner loop
make test-unit             # ctest -L unit + pytest -m unit (~1 min after build)
make test-integration      # loopback/pty/Textual subset
make test-system           # the sim-subprocess e2e tests
make test-area AREA=cal    # one functional area across C + Python
                           # (protocol|control|nvm|cal|tune|link|bridge|tui|cli)
make test-changed          # tests mapped from the git diff (tracked edits vs
                           # HEAD + untracked files) via the selector table in
                           # tools/test_select.sh; unmapped paths fall back to
                           # the unit layer
make test-ctest TEST=test_pid                       # ctest -R regex
make test-pytest ARGS="host/tests/test_cal_ladder.py -k ladder"
make test-times            # per-test timing baseline (ctest + pytest --durations)
```

Artifacts land in `build-tools/` (the container's CMake tree,
`ARLOBOT_BUILD_DIR`): `arlobot_sim` plus the fault-injection twin
`arlobot_sim_fi`. Simulator-backed host tests use the selected build tree
rather than an older `build*` tree; a missing selected binary is an error.
Direct pytest runs can override the simulator with `ARLOBOT_SIM`. Never share
a CMake cache between the container tree and a host tree — one build dir per
toolchain (ADR-0027 decision 2); `make build-clean` removes stale `build*`
trees.

### 2. Run the sim and drive it

**Operator flow — two terminals.** Terminal 1 starts the simulator in the
foreground; terminal 2 drives it with the Textual operator console:

```bash
make sim             # Terminal 1: arlobot_sim on 127.0.0.1:5760 (Ctrl+C stops it cleanly)
make tui             # Terminal 2: arlo-tui against it (.venv/bin/arlo-tui --port 5760)
```

Both use host networking (`ARLOBOT_NETWORK=host` in `tools/run.sh`): each
`tools/run.sh` call is its own `docker run --rm` container with its own
loopback, so without `--network host` the two containers could not see each
other (the client gets "Connection refused"). `make sim` runs the already
built `build-tools/arlobot_sim` (run `make build` first); `--nvm-file
/tmp/arlo-nvm.bin` is the 2048 B file-backed NVRAM twin (a missing file is
created 0x00-filled). `make tui` needs the `[tui]` extra (textual) in the
container's `.venv` — the container venv already installs `arlobot[tui]`; a
minimal host install of the dist needs it added explicitly (without textual
the script fails at import with `ModuleNotFoundError: No module named
'textual'`).

**Fallback — one-container loop.** The same loop also works entirely inside
**one** tools-container shell (`make shell`), which needs no host
networking because sim and client share that container's loopback. Build
artifacts are under `build-tools/` and the `arlo` CLI lives in the
container's `.venv` (seeded by any `make build`/`make ci` run, which
bootstraps it on the named volume). Start the shell first and wait for its
`$` prompt — lines typed while the container is still starting are lost —
then start the sim in the background and drive it from the same shell; each
verb opens its own HELLO-gated session:

```bash
make shell                                  # wait for the container $ prompt, then:
build-tools/arlobot_sim --tcp 127.0.0.1:5760 --nvm-file /tmp/arlo-nvm.bin &
export PATH=$PWD/.venv/bin:$PATH
arlo hello --port 5760                      # handshake; prints board identity
arlo ping --port 5760                       # PING/PONG round-trip
arlo status --port 5760 --count 5           # 5 STATUS frames (5 Hz stream)
arlo mode pid --port 5760                   # SET_MODE(PID)
arlo cmd 0.2 0.0 --port 5760 --watch 1      # CMD_VEL 0.2 m/s, watch 1 s, back to IDLE
arlo estop --port 5760                      # latching e-stop (motors cut)
arlo mode pid --port 5760; echo "exit=$?"   # exit 4: NACK(ESTOP_ACTIVE) while latched
arlo estop-clear --port 5760                # release the latch (magic-gated)
kill %1                                     # stop the sim when done
```

The same shell can also drive the Textual console against the backgrounded
sim: `arlo-tui --port 5760`.

This must be a single container: each `tools/run.sh` / `make shell` call is
a separate `docker run --rm` container with its own loopback and network
namespace (which is exactly why the two-terminal flow above sets
`ARLOBOT_NETWORK=host`), so a sim listening in one plain container is
unreachable from another. The CI sim-smoke passes for the same reason in
reverse — `tools/ci.sh` runs the sim and the client inside one container.

**Motion validation — one command.** `make validate` (or
`./tools/make.sh validate [PROFILE]`) runs the full X2 motion-validation
profile set against the sim inside a single container — bootstrap, build,
sim, calibration seeding, and `arlo validate run` — and propagates the
validation exit code. See
[getting-started.md](docs/getting-started.md#motion-validation-m5-x2) for
the manual loop and knobs.

### 3. The gate

```bash
make ci            # the full §3.3 gate, entirely inside the tools container
./tools/make.sh ci # same thing without make — required inside opencode-container
```

`ci` runs **every** step and takes no step arguments — `make ci <step>` does not
select a step (make reads the extra word as a second goal). To run one step or a
subset, use the alias for it (`make build`, `make test`, `make codegen`,
`make format`, `make valgrind`, `make sanitize`, `make tsan`, `make plt-scan`,
`make sim-smoke`, `make cal`) or invoke `tools/ci.sh` directly through the same
container entry point `tools/make.sh` uses:

```bash
./tools/run.sh sh -c 'sh tools/bootstrap.sh && ./tools/ci.sh <steps...>'
```

`tools/ci.sh` accepts: `codegen build test sim cal format docker valgrind sanitize
beads-lint`, plus the opt-in `plt-scan` and `tsan`. The `docker` and `beads-lint`
steps have no `make` alias, so that direct form is the only way to run them.

Fail-fast steps (see `tools/ci.sh`): codegen audit + regen-diff → cmake
build → ctest + pytest + vector-corpus self-check → sim
smoke (the loopback session above, incl. the M1 vertical slice hello →
status → PID → cmd_vel → estop → estop-clear, driven end-to-end through the
`arlo` CLI) → cal-capture acceptance → format checks → bridge image build
(SKIPPED without a daemon) → valgrind memcheck → ASan+UBSan build + ctest;
`plt-scan` is opt-in (`make plt-scan`). "Green" means this gate is green —
see [docs/getting-started.md](docs/getting-started.md).

### Acceptance gate

The acceptance axis (inventory:
[arlo-acceptance-inventory.md](docs/architecture/arlo-acceptance-inventory.md)) answers a
different question than `make ci`: not "is the tree green" but "which required acceptance
scenarios actually ran". Two sanctioned runners, one exit-code contract
(0 PASS / 1 FAIL / 3 INCOMPLETE — an incomplete run is never green):

```bash
./tools/make.sh test-acceptance  # automated inventory legs: ctest -L acceptance,
                                 # pytest -m acceptance, cal-capture §10, sim smoke
./tools/make.sh test-ros         # ROS container legs (B2 T1–T10 + B3 compose smoke)
```

| Gate | Environment | Cadence | Durable result |
| --- | --- | --- | --- |
| `test-acceptance` | tools container (any build host) | hosted CI runs it on every push/PR to `main`, plus locally on demand | `build-tools/acceptance-summary.txt`; CI artifact `acceptance-summary` (14 days) |
| `test-ros` | designated Docker/Podman daemon host with the bridge image (`./tools/make.sh bridge`) | on demand / before ROS-touching merges — **cannot** run in the hosted gate | timestamped report + raw logs under `reports/ros-acceptance/` |
| F3 Creator build, F4 hardware checks (§8.1/§8.2) | physical CY8CKIT-062S2-43012 + Windows/Creator | **manual only** ([ADR-0011](docs/adr/0011-acceptance-environment-no-hw.md)) | session reports attached to beads `arlobot-xp2` / `arlobot-19u` |

Interpretation: `PASS` means every runnable leg passed; `FAIL` means a leg ran and
failed; `INCOMPLETE` means a required leg could not run or skipped required cases
(missing binaries, zero tests selected) — never a pass. Both runners always write a
per-scenario `PASS` / `FAIL` / `NOT VERIFIED` summary (the acceptance runner to
`build-tools/acceptance-summary.txt` and stdout; `test-ros` to its report). The
hosted CI step fails on any nonzero exit, so missing mandatory evidence cannot be
published as a passing acceptance result.

Honesty boundary: simulation and skipped ROS cases **never** imply physical-hardware
verification. The F3 Creator build and the F4 on-target hardware reports remain
separate manual requirements (ADR-0011,
[safety-v0.md §8.1/§8.2](docs/specs/safety-v0.md)); the acceptance summary lists
them — and the ROS legs, until a daemon-host `test-ros` run exists — as
`NOT VERIFIED`, and no CI run closes them.

### Coverage reports

Hosted CI uploads a `coverage-reports` artifact for each successful run,
retained for 14 days. Download and extract it from the Actions run, then open
`c/index.html` or `python/index.html`; linked source pages are included. The
artifact is not a browsable GitHub Pages site.

Run `./tools/make.sh coverage` (or `make coverage`) locally to generate the
same reports under `build-tools/coverage-html/`. C coverage uses a separate
instrumented build and the CTest unit layer, reporting lines and branches for
maintained core and adapter code; generated code, vendor code, and tests are
excluded. Python coverage comes from the existing host test suite.

All commands (`tools/make.sh` prints the same list):

```
ci  build  test  test-unit  test-integration  test-system  test-area  test-changed  quick  test-times coverage
test-ctest  test-pytest  test-acceptance  test-ros  valgrind  plt-scan  sanitize  tsan  codegen  sim  sim-smoke  tui
cal  validate  format  docs  build-clean  toolchain-manifest  image  bridge  shell
```

## Repository layout

```
firmware/    C core + ports + sim/psoc adapters + tests (incl. test/sim_smoke.py)
protocol/    spec.yaml (source of truth) + codegen + generated outputs + vectors
host/        Python dist "arlobot" (arlo CLI, link client, cal, bridge)
docs/        specs, ADRs, guides (start at docs/README.md)
tools/       make.sh (command definitions), run.sh (container launcher),
             Dockerfile (tools image), ci.sh (the gate), toolchain.json
             (version manifest), bootstrap.sh, codegen/format checkers
docker/      bridge image + dev compose
```
