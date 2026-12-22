# firmware/

C firmware tree (repo-plan-v0 §3.1). `CMakeLists.txt` is the single CMake root.

## Build & test

**Real machines** (system gcc/clang — the §3.3 CI matrix builds with both):

```sh
cmake -B build -S firmware
cmake --build build
ctest --test-dir build --output-on-failure
```

Use `CC=clang cmake -B build-clang -S firmware` for the clang leg.

**Pilot sandbox** (no system compiler; zig cc from the pinned ziglang wheel,
see `tools/bootstrap.sh`):

```sh
.venv/bin/cmake -B build -G Ninja -S firmware \
  -DCMAKE_C_COMPILER=$PWD/tools/zig-cc -DCMAKE_AR=$PWD/tools/zig-ar
.venv/bin/cmake --build build
.venv/bin/ctest --test-dir build --output-on-failure
```

`tools/zig-cc` and `tools/zig-ar` are sandbox-only shims (they exec
`.venv/bin/python-zig cc` / `... ar`); do not use them on real machines.

## Status

`arlobot_core` is built from the framing, session, mode control, calibration
table, odometry, PID, config, and safety modules, plus the generated protocol
codec. `ports/` is include-only; the core uses C11 with
`-Wall -Wextra -Werror` and does not link libm (decision A6). CTest includes
the sim smoke test when Python is available and Unity suites for the sim
adapters and core modules.
