#!/bin/sh
# tools/run.sh — the only launcher for the arlobot tools container
# (ADR-0027; design docs/design/tools-container.md).
#
# Runs "$@" inside the tools image with the repo bind-mounted at /work.
# POSIX sh on purpose (like ci.sh/bootstrap.sh): opencode-container has
# dash only — and no `id`/`stat`, so uid/gid fall back to python3.
#
# Contract (see ADR-0027 for the why):
#   * Host-path resolution: -v must receive the HOST path. Inside
#     opencode-container (OPENCODE=1) that is $OPENCODE_WORKSPACE_HOST_PATH
#     (set by socket mode); we refuse to guess. On a plain host the repo
#     path is already the host path.
#   * --user $(uid):$(gid) keeps artifacts writable on both sides.
#   * Named volume over /work/.venv isolates the container's uv venv from
#     the host .venv (different Python/glibc would clobber it).
#   * Named volumes for ccache + uv cache keep repeat runs warm.
#   * ARLBOT_MOUNT_LABEL (default ":z") covers podman+SELinux hosts; docker
#     on non-SELinux hosts accepts and ignores it. Set it empty to disable.
#   * ARLBOT_PTRACE=1 adds SYS_PTRACE (needed by gdb/strace on docker).
#   * If a volume was seeded with the wrong uid (image chowns 1000:1000),
#     recreate it: docker volume rm arlobot-tools-{venv,ccache,uv}.
#
# Environment overrides:
#   ARLBOT_TOOLS_IMAGE    image tag          (default arlobot-tools:dev)
#   ARLBOT_CONTAINER_CLI  docker|podman      (default: first found)
#   ARLBOT_MOUNT_LABEL    bind-mount label   (default ":z")
#   ARLBOT_PTRACE         1 → --cap-add SYS_PTRACE
#
# ARLBOT_BUILD_DIR and ARLBOT_TOOL_PREFERENCE (tools/ci.sh switches) are
# forwarded into the container when set in the environment.
#
# Known limitation (bead arlobot-n2x): under the opencode-container socket
# docker shim, commands that fork/vfork inside the container fail —
# `sh -c '...'` dies with `sh: 0: Cannot fork`, and compilers/valgrind that
# spawn children abort with `vfork: Resource temporarily unavailable`.
# Single-process commands (running a test binary directly, shellcheck, ...)
# work. Full gate runs therefore need a real docker/podman daemon; inside
# the sandbox, use direct single-process invocations for repro loops.
#
# Usage (from anywhere):
#   tools/run.sh                                  # interactive shell
#   tools/run.sh ./tools/ci.sh                    # a gate run (venv must exist)
#   tools/run.sh sh -c 'sh tools/bootstrap.sh && ./tools/ci.sh'
set -eu

repo_root=$(cd "$(dirname "$0")/.." && pwd)

image=${ARLBOT_TOOLS_IMAGE:-arlobot-tools:dev}
label=${ARLBOT_MOUNT_LABEL-:z}

# ---- container CLI -----------------------------------------------------------
cli=${ARLBOT_CONTAINER_CLI:-}
if [ -z "$cli" ]; then
  for c in docker podman; do
    if command -v "$c" >/dev/null 2>&1; then cli=$c; break; fi
  done
fi
[ -n "$cli" ] || { echo "ERROR: no docker/podman CLI found (set ARLBOT_CONTAINER_CLI)" >&2; exit 1; }
"$cli" info >/dev/null 2>&1 || {
  echo "ERROR: '$cli' found but no daemon is reachable." >&2
  echo "  Inside opencode-container this needs OPENCODE_CONTAINER_CONTAINERS=socket." >&2
  exit 1
}

# ---- host-visible repo path --------------------------------------------------
if [ -n "${OPENCODE_WORKSPACE_HOST_PATH:-}" ]; then
  host_path=$OPENCODE_WORKSPACE_HOST_PATH
elif [ -n "${OPENCODE:-}" ]; then
  echo "ERROR: inside opencode-container the host path is only known in socket" >&2
  echo "mode, where OPENCODE_WORKSPACE_HOST_PATH is exported. Set" >&2
  echo "OPENCODE_CONTAINER_CONTAINERS=socket in opencode-container.conf." >&2
  exit 1
else
  host_path=$repo_root
fi

# ---- uid/gid (no `id` in opencode-container) ---------------------------------
uid=$(id -u 2>/dev/null || python3 -c 'import os;print(os.getuid())')
gid=$(id -g 2>/dev/null || python3 -c 'import os;print(os.getgid())')

# ---- optional flags ----------------------------------------------------------
ttyopt=""
if [ -t 1 ]; then ttyopt="-t"; fi
ptraceopt=""
if [ "${ARLBOT_PTRACE:-}" = "1" ]; then ptraceopt="--cap-add=SYS_PTRACE"; fi

[ $# -gt 0 ] || set -- sh

# --pids-limit=-1: the socket-mode engine (podman docker-compat) inherits a
# cgroup pids.max=1 from the sandbox, which makes every fork in the container
# fail. Real docker hosts default to unlimited, so the override is a no-op there.
exec "$cli" run --rm \
  --pids-limit=-1 \
  -u "$uid:$gid" \
  -v "$host_path:/work$label" \
  -v arlobot-tools-venv:/work/.venv \
  -v arlobot-tools-ccache:/ccache \
  -v arlobot-tools-uv:/cache \
  -w /work \
  -e HOME=/tmp \
  -e ARLBOT_BUILD_DIR \
  -e ARLBOT_TOOL_PREFERENCE \
  $ttyopt $ptraceopt \
  "$image" "$@"
