# ADR-0027 — Project tools container (tools/Dockerfile) with socket-mode coexistence

**Status:** Accepted (2026-12-23) — decision 1 (version ownership) amended by [ADR-0028](0028-tool-container-version-source-of-truth.md); decision 2's zig cc sandbox flow is superseded by [ADR-0042](0042-retire-zig-sandbox-fallback.md)
**Source:** tools-container design note ([tools-container.md](../design/tools-container.md)) ·
repo-plan-v0 §3.3 compiler-matrix requirement [E114], [E121]

## Context

The pilot sandbox (opencode-container) has no C/C++ toolchain at all — no gcc,
clang, cmake, ninja, make, gdb, or doxygen — so `tools/bootstrap.sh` pins a
`.venv` substitute (uv: cmake, ninja, clang-format, zig cc). The §3.3 gate
additionally wants a real **gcc *and* clang matrix**, which no `.venv` wheel
provides. The agreed shape is a committed `tools/Dockerfile` + `tools/run.sh`
that runs the gate in a project-owned container, coexisting with
opencode-container via `OPENCODE_CONTAINER_CONTAINERS=socket` (docker CLI is
present in opencode-container but has no daemon).

Both containers bind-mount the same host directory through different paths and
users, so naive sharing corrupts state: CMake caches embed absolute paths and
compiler identities; `.venv` is glibc/python-specific and gets clobbered when
two different Pythons `uv sync` into it; concurrent `bd` writers race on the
same Dolt DB.

## Decision

1. **The tools container is a compiler/runner, not a policy-tool owner.**
   The image ships gcc, clang, cmake, ninja, doxygen, debug/analysis tools,
   and `uv` only. It deliberately omits clang-format, ruff, black, pytest
   (the pinned `.venv` owns those versions so gate results never depend on
   which container ran), the docker CLI (decision 6), `bd`, ROS 2 (lives in
   `docker/Dockerfile.bridge`), and the `ziglang` wheel.
2. **One build dir per toolchain.** Never share a CMake cache between the
   host/sandbox flow (`build/`, zig cc) and the container flow. Until the
   `ARLOBOT_BUILD_DIR` switch lands (bead follow-up), do not interleave host
   and container builds without removing `build/` first.
3. **The container's `.venv` lives on a named volume mounted at
   `/work/.venv`**, shadowing (never touching) the host `.venv`. The shared
   tree stays clean and `ci.sh`'s `.venv` fallbacks work unchanged.
4. **`tools/run.sh` is the only launcher.** It resolves the host-visible repo
   path as `${OPENCODE_WORKSPACE_HOST_PATH:-$repo_root}` and refuses to run
   inside opencode-container (`OPENCODE=1`) without that variable set —
   sending a container path to the host daemon would mount garbage. It runs
   `--user $(uid):$(gid)` (the sandbox uid 1000 matches the repo owner) so
   artifacts stay writable on both sides.
5. **`bd` and git operations stay in opencode-container.** The tools
   container never touches `.beads/` (single Dolt writer) and is used only
   for build/test/format gates.
6. **The docker socket lives in exactly one container.** Gate step 8 (bridge
   image build) runs wherever the socket is configured — today
   opencode-container via socket mode — and the tools image ships no docker
   CLI, so step 8 prints its existing `SKIPPED` line inside the tools
   container.

## Consequences

- The §3.3 gcc+clang matrix becomes runnable on toolchain-less sandboxes
  without apt-installing into the agent container.
- Gate parity: formatting/lint results are identical in both containers
  because both resolve to the pinned `.venv` copies (the tools image omits
  system clang-format, so `ci.sh`'s `prefer_system` falls through).
  `ARLOBOT_TOOL_PREFERENCE=venv` makes the pinned-copy requirement explicit
  (hard error instead of silent fallback); `ARLOBOT_BUILD_DIR` gives each
  flow its own CMake tree (bead arlobot-vlh).
- Socket mode grants host-root to whichever container holds the socket — an
  accepted dev-box trade-off, stated here so it is a decision, not an
  accident.
- `ARLOBOT_BUILD_DIR` (default `build`) and `ARLOBOT_TOOL_PREFERENCE`
  (default `system` = the historical silent-fallback behavior) are the
  supported switches; container flows should set a dedicated build dir
  rather than share `build/` with the host toolchain.
- `tools/run.sh` must stay POSIX sh and must not assume `id`/`stat` exist
  (opencode-container lacks them; it falls back to `python3 -c os.getuid`).
