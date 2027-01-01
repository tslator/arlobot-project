> **Provenance** — Kind: `component-design` (dev-infrastructure). Records the
> tools-container plan agreed on 2026-12-23; the binding decisions are in
> [ADR-0027](../adr/0027-tools-container.md). Set index:
> [arlo-index.md](../architecture/arlo-index.md). Evidence IDs `[E##]` →
> [arlo-evidence.md](../architecture/arlo-evidence.md).

# Component Design — Project Tools Container (`tools/`)

**Component:** `tools/Dockerfile`, `tools/run.sh`, and their contract with
opencode-container and `tools/ci.sh`. **Audience:** anyone running or
extending the build/test gates on a machine that has no native C toolchain.

## 1. Purpose and scope

Give every environment — including the toolchain-less pilot sandbox — one
reproducible way to run the §3.3 gate with the **real gcc *and* clang
matrix** [E114], [E121], without apt-installing into (or rebuilding)
opencode-container itself.

In scope:

- `tools/Dockerfile` — the pinned tools image.
- `tools/run.sh` — the only launcher; owns the mount/uid/volume contract.
- Coexistence rules with opencode-container under
  `OPENCODE_CONTAINER_CONTAINERS=socket` (shared host directory, two
  containers, one repo tree).

Out of scope: the ROS bridge image (`docker/Dockerfile.bridge` — ROS stays
there, plan D5/D11); CI hosting; the `ci.sh` tool-preference switch (tracked
as a follow-up bead).

## 2. Environment facts this design rests on

Verified in the pilot sandbox on 2026-12-23:

| Fact | Consequence |
|---|---|
| opencode-container `/usr/bin` has ~34 binaries: no `id`, `stat`, gcc, clang, cmake, ninja, make, gdb, doxygen | `run.sh` must be POSIX sh and must not assume coreutils beyond the present set; uid is read via `python3 -c 'import os;print(os.getuid())'` fallback |
| present: `python3` 3.13, `uv`, `git`, `docker` CLI (**no daemon**), `bd` | socket mode is what makes any container flow possible from inside the sandbox |
| runs as uid/gid 1000; repo tree owned by uid 1000 | `--user $(uid):$(gid)` keeps artifacts writable on both sides |
| `container=podman` | host daemon may be podman (uid-map/SELinux labels) — `run.sh` parameterizes the mount label |
| `OPENCODE_WORKSPACE_HOST_PATH` unset until socket mode is configured | `run.sh` must refuse to guess a host path inside opencode-container |
| `.venv` (uv-pinned: cmake 4.5.1, ninja, clang-format 23.1.8, pytest, ruff, black, ziglang→clang 22) was the sandbox toolchain at design time (the ziglang pin was later removed — ADR-0042) | the container supplements it (real compilers, gdb, doxygen); it does not replace the pinned policy tools |

## 3. Tool tiers

**Tier 1 — required by `tools/ci.sh` today:**

| Tool | Gate step | Note |
|---|---|---|
| gcc, clang | 3 (matrix) | the point of the image; replaces the zig cc stand-in (since retired — ADR-0042) |
| cmake ≥ 3.28, ninja, ctest | 3 | Ubuntu 24.04 apt cmake is 3.28.x, satisfies `firmware/CMakeLists.txt` |
| python3 + uv | 1, 4, 6, 7 | uv only — pytest/ruff/black come from the pinned `.venv` |
| git | 2 | |
| doxygen + graphviz | docs (`docs/Doxyfile`, `HAVE_DOT=YES`) | currently unrunnable in the sandbox |

**Tier 2 — included now (cheap, stable, next gates):** sanitizers
(`libasan8`, `libubsan1`, `liblsan0`, `libtsan2`; clang compiler-rt ships
with `clang`), gdb, `libc6-dbg` (glibc symbols under
`/usr/lib/debug/.build-id` so gdb resolves faults inside libc locally —
Ubuntu's debuginfod 404s for noble build-ids; bead arlobot-n2x), strace,
file, shellcheck (the POSIX-sh scripts are a contract), cppcheck,
clang-tidy, gcovr, valgrind, ccache.

**Excluded on purpose:** clang-format, ruff, black, pytest (decision: the
pinned `.venv` owns all policy-tool versions — gate results must not depend
on which container ran); docker CLI (ADR-0027 decision 6); `bd` (single
Dolt writer is opencode-container); ROS 2; the `ziglang` wheel (a retired
sandbox workaround — the image made it obsolete, and ADR-0042 removed it
outright).

## 4. Conflict policy for tools present in both places

`ci.sh` resolves tools via `prefer_system` (cmake, clang-format) or
`prefer_venv` (python tools). The image is shaped so every overlap lands on
the pinned copy:

| Tool | opencode-container | tools image | Resolution |
|---|---|---|---|
| clang-format | `.venv` pin 23.1.8 | **absent** | `prefer_system` falls through to `.venv` → identical gate output in both containers |
| ruff / black / pytest | `.venv` pins | absent | `prefer_venv` finds the volume-backed `.venv` |
| cmake / ninja | `.venv` pins 4.5.1 | apt 3.28.x | `ARLOBOT_TOOL_PREFERENCE=system` (default) picks the image copy on the container path (real-machine parity); `=venv` forces the pinned copies and hard-errors if absent. Compiler choice is independent of the cmake binary, so pinned cmake + real compilers is a valid combination (the old zig cc fallback for compiler-absent sandboxes was removed by ADR-0042 — no system cc is now a hard error) |
| python3 | 3.13.5 | 3.12 (noble) | never shared: each flow's `.venv` is built and used by its own container (§5) |
| git | yes | yes | git/bd operations run only in opencode-container; the tools container is build/test-only |
| docker CLI | yes (no daemon) | absent | step 8 runs where the socket is configured; inside the tools image it prints its existing `SKIPPED` line |

## 5. The shared-mount model

With socket mode, opencode-container and the tools container bind-mount the
same host directory. Rules (all implemented by `tools/run.sh`):

1. **Host-path resolution.** `-v` must receive the *host* path. `run.sh`
   uses `${OPENCODE_WORKSPACE_HOST_PATH:-$repo_root}` and hard-fails inside
   opencode-container (`OPENCODE=1`) when the variable is unset.
2. **Path identity.** The repo mounts at `/work` in the tools container
   while opencode-container sees `/workspace`. CMake caches embed absolute
   paths, so a cache built in one container is invalid in the other.
   `ARLOBOT_BUILD_DIR` (implemented in `ci.sh`, forwarded by `run.sh`) gives
   each flow its own tree — e.g. `ARLOBOT_BUILD_DIR=build-tools
   tools/run.sh ./tools/ci.sh` keeps the host `build/` untouched.
3. **`.venv` isolation by volume.** A named volume is mounted *over*
   `/work/.venv`, so the container's `uv sync` (python 3.12) can never
   clobber the host `.venv` (python 3.13), and `ci.sh`'s `.venv` fallbacks
   work unchanged. First run populates it via `tools/bootstrap.sh`.
4. **Ownership.** `--user $(uid):$(gid)` (1000:1000 in the sandbox) so
   artifacts are writable from both containers and the host. `HOME=/tmp`
   for tools that want a writable home.
5. **Caches on named volumes** (`ccache`, uv cache) so repeat runs don't
   re-download or re-compile cold. The ccache volume is *wired in* (bead
   arlobot-q4m): `ci.sh`'s cmake configure passes
   `-DCMAKE_C_COMPILER_LAUNCHER=ccache` whenever `command -v ccache`
   succeeds — the image ships ccache with `CCACHE_DIR=/ccache` on the
   `arlobot-tools-ccache` volume, and hosts without ccache configure
   unchanged. The launcher lives in `ci.sh` (the build harness), not
   `firmware/CMakeLists.txt`, so it stays an environment concern and direct
   cmake users of `firmware/` are unaffected. C only: the project declares
   `LANGUAGES C`, so no `CMAKE_CXX_COMPILER_LAUNCHER` is needed. The
   sanitizer tree gets the same launcher (ccache keys on the full command
   line, so ASan/UBSan objects are separate cache entries).
6. **SELinux/podman labels.** Bind mount carries `${ARLOBOT_MOUNT_LABEL}`
   (default `:z`, accepted-and-ignored by docker on non-SELinux hosts).
7. **`.beads/` is off-limits** to the tools container (ADR-0027 decision 5).
   Nothing in the gate reads it; nothing in the container should.
8. **ptrace tools** (gdb, strace) need `--cap-add SYS_PTRACE` on docker;
   opt in with `ARLOBOT_PTRACE=1 tools/run.sh …`.

## 6. Usage

```sh
# build the image (context is tools/ — the image COPYs nothing; the repo is
# mounted at run time). From inside opencode-container this needs socket mode.
docker build -f tools/Dockerfile -t arlobot-tools:dev tools/

# full gate with the real matrix (bootstrap is idempotent):
tools/run.sh sh -c 'sh tools/bootstrap.sh && ./tools/ci.sh'

# container build tree kept separate from the host's build/ (ADR-0027 d.2):
ARLOBOT_BUILD_DIR=build-tools tools/run.sh ./tools/ci.sh

# or via make:
make container-ci
```

### 6.1 Post-crash forensics legs (bead arlobot-n2x)

Two extra gate steps exist because the flaky `test_nvram` segfault (T15
`fwrite` overrun) was only diagnosable with ad-hoc tooling:

- **`make valgrind`** (`tools/ci.sh build valgrind`) — runs every Unity
  test binary under memcheck (`-q --error-exitcode=99 --leak-check=no
  --track-origins=yes`). This is the leg that catches overruns *inside*
  libc: ASan does not intercept `fwrite`/`fread`, so a size-mismatched
  copy is invisible to the sanitizer builds but a hard memcheck error.
  Skips with an explicit line where valgrind is not installed.
- **`make sanitize`** (`tools/ci.sh sanitize`) — configures/builds a
  dedicated ASan+UBSan tree (`${ARLOBOT_BUILD_DIR}-sanitize`, never a
  shared cache — ADR-0027 d.2) and runs ctest in it with
  `ASAN_OPTIONS=detect_leaks=0` and `UBSAN_OPTIONS=halt_on_error=1`.
  Leak gating belongs to the valgrind leg's scope split, not here.
- **`make plt-scan`** (`tools/ci.sh build plt-scan`) — opt-in (not part of
  the default `make ci` run): disassembles every Unity test binary and
  recovers the constant byte count of each
  `memcpy`/`memset`/`fread`/`fwrite` PLT call site (`tools/plt_scan.py`).
  A stack-slot source whose constant length exceeds the slot's distance
  below `%rbp` cannot fit — the T15 pattern (`buf[300]` handed to
  `fwrite(buf, 1, NVM_SIZE)`). This is the static complement to the
  valgrind leg: it flags definite over-reads at build time without
  running the binaries. Skips with an explicit line where objdump is
  absent.

Unity test mains call `setvbuf(stdout, NULL, _IONBF, 0)` so a segfault no
longer discards the whole buffered run log through the ctest pipe (the
failing T15 run produced an empty `LastTest.log`).

**Sandbox limitation:** under the opencode-container socket docker shim,
anything that forks inside the tools container fails (`sh -c` →
`sh: 0: Cannot fork`; compilers/valgrind → `vfork: Resource temporarily
unavailable`). Single-process commands run fine. The two legs above
therefore need a real daemon host for their first green run (bead
arlobot-ein covers live validation); inside the sandbox, repro loops use
direct single-process `tools/run.sh <binary>` invocations and the host
`.venv` zig/cc recipes (historical: the zig recipes were retired by
ADR-0042; the socket engine's fork limit was since lifted via
`--pids-limit=-1` in `tools/run.sh`).

### 6.2 Interactive shell pty smoke check (bead arlobot-9cj)

`make shell` (i.e. `tools/run.sh` with no args) needs `-it`, not `-t`:
`docker run -t` allocates a pty in the container but does **not** attach
the client's stdin, so the shell prints its prompt, echoes keystrokes,
and never executes anything. The launcher sets `ttyopt="-it"` when
stdout is a TTY; `host/tests/test_run_sh_tty.py` pins that statically.

Manual check on a real-daemon host (cannot run under the socket shim,
whose stdout is never a TTY, so the branch is unexercised in the sandbox):

1. `make shell` — expect a root prompt (`#`) inside the container.
2. Type `echo hi` and press Enter — expect `hi` printed and a fresh
   prompt (with `-t` alone the line echoes but never executes).
3. `exit` — expect the container to be removed (`--rm`) and the host
   prompt to return.

### 6.3 Operator flow manual checklist (bead arlobot-igu)

`make sim` (foreground simulator on `127.0.0.1:5760`) and `make tui`
(arlo-tui against it) are direct `tools/run.sh` invocations with
`ARLOBOT_NETWORK=host` — each `run.sh` call is its own container with its own
loopback, so the two terminals' containers only see each other through the
host network namespace. The smoke leg moved to `make sim-smoke` (same
`tools/ci.sh` step as before; the gate is unchanged). The static wiring is
pinned by `host/tests/test_make_sh_operator_targets.py`; the interactive
parts below need a real-daemon host — under the socket shim stdout is never
a TTY (no `-it`, no Textual rendering), so steps 1–2 cannot be exercised in
the sandbox.

1. `make sim` (after `make build`) — expect the sim's listening line
   (`tcp 127.0.0.1:5760`); press Ctrl+C — expect `shutdown signal received`
   and exit 0 (make.sh `exec`s run.sh which `exec`s `docker run`, so the
   signal reaches the container's main process), and `docker ps` shows no
   leftover tools container (`--rm` cleanup).
2. In a second terminal, `make sim` in terminal 1 and `make tui` in
   terminal 2 — expect arlo-tui to connect and render against the sim;
   the quit key exits and the terminal is restored without needing
   `reset`/`stty sane`.
3. `make sim-smoke` — runs the smoke leg (the former `make sim`);
   `make ci` behavior is unchanged.

Sandbox-runnable proxy for the cross-container mechanism (no TTY needed):
`ARLOBOT_NETWORK=host ./tools/run.sh build-tools/arlobot_sim --tcp
127.0.0.1:PORT ... &` in one invocation, then
`ARLOBOT_NETWORK=host ./tools/run.sh .venv/bin/arlo hello --port PORT` in a
second — the HELLO handshake across the two containers proves host-network
connectivity.

## 7. Open items

- First live validation on a socket-mode host: image build, `ci.sh` green
  with both compilers, compose smoke unchanged (bead arlobot-ein). The
  valgrind and sanitize legs (arlobot-n2x) also need their first real-daemon
  run here — they are unexercised in the sandbox (fork limitation above).
- Pin the image by digest once the base is chosen in practice.
