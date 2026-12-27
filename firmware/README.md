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

Everywhere else (no system C compiler), build and test in the tools
container — the sanctioned toolchain (ADR-0027; the old `tools/zig-cc` /
`tools/zig-ar` sandbox shims were retired by ADR-0042):

```sh
./tools/make.sh build
./tools/make.sh test
```

## Status

`arlobot_core` is built from the framing, session, mode control, calibration
table, odometry, PID, config, and safety modules, plus the generated protocol
codec. `ports/` is include-only; the core uses C11 with
`-Wall -Wextra -Werror` and does not link libm (decision A6). CTest includes
the sim smoke test when Python is available and Unity suites for the sim
adapters and core modules.
