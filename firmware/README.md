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

## Status (V0b)

`arlobot_core` is a stub: one placeholder TU (`core/core_stub.c`, deleted in
bead C1+), `ports/` is include-only, C11 with `-Wall -Wextra -Werror`, and no
libm link (decision A6). CTest is enabled with one placeholder smoke test and
zero real suites until bead C1.
