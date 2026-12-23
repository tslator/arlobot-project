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

### 0. Prerequisites

* [uv](https://docs.astral.sh/uv/) for the pinned Python toolchain
  (cmake, ninja, pytest, ruff, black, zig cc).
* On a real machine: system `cmake`, `gcc`/`clang` (the CI matrix uses both).
  In the pilot sandbox there is no system C toolchain — the build falls back
  to the pinned `zig cc` shims in `tools/` (see step 2b).

### 1. Bootstrap the dev toolchain

```bash
sh tools/bootstrap.sh          # idempotent: creates/refreshes .venv from uv.lock
export PATH=$PWD/.venv/bin:$PATH
```

### 2. Build the sim (CMake, from the repo root)

2a. Real machine (system cmake/gcc):

```bash
cmake -B build -S firmware
cmake --build build
ctest --test-dir build --output-on-failure   # C unit tests + loopback sim smoke
```

2b. Sandbox (no system C toolchain — venv cmake + zig cc shims):

```bash
.venv/bin/cmake -B build -G Ninja -S firmware \
  -DCMAKE_C_COMPILER=$PWD/tools/zig-cc -DCMAKE_AR=$PWD/tools/zig-ar
.venv/bin/cmake --build build
.venv/bin/ctest --test-dir build --output-on-failure
```

This produces `build/arlobot_sim` (plus the fault-injection twin
`build/arlobot_sim_fi`).

### 3. Run the sim and drive it with the `arlo` CLI

Terminal 1 — start the sim on loopback (the `--nvm-file` is the 2048 B
file-backed NVRAM twin; a missing file is created 0x00-filled):

```bash
build/arlobot_sim --tcp 127.0.0.1:5760 --nvm-file /tmp/arlo-nvm.bin
```

Terminal 2 — drive it (each verb opens its own HELLO-gated session):

```bash
arlo hello --port 5760                      # handshake; prints board identity
arlo ping --port 5760                       # PING/PONG round-trip
arlo status --port 5760 --count 5           # 5 STATUS frames (5 Hz stream)
arlo mode pid --port 5760                   # SET_MODE(PID)
arlo cmd 0.2 0.0 --port 5760 --watch 1      # CMD_VEL 0.2 m/s, watch 1 s, back to IDLE
arlo estop --port 5760                      # latching e-stop (motors cut)
arlo mode pid --port 5760; echo "exit=$?"   # exit 4: NACK(ESTOP_ACTIVE) while latched
arlo estop-clear --port 5760                # release the latch (magic-gated)
```

### 4. The gate

```bash
make ci            # runs entirely inside the tools container (ADR-0027/0028)
./tools/make.sh ci # same thing without make — required inside opencode-container
```

The tools container is the only sanctioned toolchain, so host/sandbox
tool versions never matter; from opencode-container this needs socket mode
(`OPENCODE_CONTAINER_CONTAINERS=socket`). `tools/make.sh` lists all commands
(`test`, `codegen`, `sim`, `sync-check`, `cal`, `format`, `image`, `bridge`,
`shell`, ...).

Seven fail-fast steps: codegen regen-diff → psoc sync-check → cmake build +
ctest → pytest → sim smoke (the loopback session above, incl. the M1
vertical slice hello → status → PID → cmd_vel → estop → estop-clear, driven
end-to-end through the `arlo` CLI) → cal-capture acceptance (placeholder
until Z2) → format checks. "Green" means this gate is green — see
[docs/getting-started.md](docs/getting-started.md).

## Repository layout

```
firmware/    C core + ports + sim/psoc adapters + tests (incl. test/sim_smoke.py)
protocol/    spec.yaml (source of truth) + codegen + generated outputs + vectors
host/        Python dist "arlobot" (arlo CLI, link client, cal, bridge)
docs/        specs, ADRs, guides (start at docs/README.md)
tools/       ci.sh (the gate), bootstrap.sh, check_codegen.py, zig cc shims
docker/      bridge image + dev compose
```
