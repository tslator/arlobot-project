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
#   * --user $(uid):$(gid) keeps artifacts writable on both sides — except
#     on a rootless engine (podman/docker rootless), where host uid 1000
#     maps to container uid 0 and container uid 1000 lands on a host
#     subuid; there we drop -u so the container runs as root, which maps
#     back to the host user (bead arlobot-413).
#   * Named volume over /work/.venv isolates the container's uv venv from
#     the host .venv (different Python/glibc would clobber it).
#   * Named volumes for ccache + uv cache keep repeat runs warm.
#   * ARLOBOT_MOUNT_LABEL (default ":z") covers podman+SELinux hosts; docker
#     on non-SELinux hosts accepts and ignores it. Set it empty to disable.
#   * ARLOBOT_PTRACE=1 adds SYS_PTRACE (needed by gdb/strace on docker).
#   * If a volume was seeded with the wrong uid/mode (pre-1777 image),
#     recreate it: docker volume rm arlobot-tools-{venv,ccache,uv}.
#     Fresh volumes inherit the image's 1777 cache dirs, so any host uid
#     (e.g. the GitHub runner's 1001) can write them.
#
# Environment overrides:
#   ARLOBOT_TOOLS_IMAGE    image tag          (default arlobot-tools:dev)
#   ARLOBOT_CONTAINER_CLI  docker|podman      (default: first found)
#   ARLOBOT_MOUNT_LABEL    bind-mount label   (default ":z")
#   ARLOBOT_PTRACE         1 → --cap-add SYS_PTRACE
#   ARLOBOT_NETWORK        (default unset) passes --network <value>; use
#                         `host` for the two-terminal sim/tui operator flow
#                         (make sim + make tui share the host loopback).
#                         A non-empty value is validated before the CLI runs:
#                         only [a-zA-Z0-9_.:/-], no leading '-' or '.', and
#                         a colon only in the documented `container:<name>`
#                         form (plain network names, host/bridge/none, and
#                         hex network ids pass). Invalid values fail with an
#                         ERROR instead of reaching the CLI, and a valid
#                         value is always passed as exactly ONE argument.
#   ARLOBOT_DEVICE         (default unset) passes --device <path>:<path> so a
#                         bench device node (e.g. /dev/ttyACM1) reaches the
#                         container for `make bench psoc5` runs (bead
#                         arlobot-vi1x).
#
# ARLOBOT_BUILD_DIR, ARLOBOT_TOOL_PREFERENCE, ARLOBOT_BUILD_JOBS,
# ARLOBOT_TEST_JOBS, and ARLOBOT_PYTEST_JOBS (tools/ci.sh switches) are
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

image=${ARLOBOT_TOOLS_IMAGE:-arlobot-tools:dev}
label=${ARLOBOT_MOUNT_LABEL-:z}

# ---- container CLI -----------------------------------------------------------
cli=${ARLOBOT_CONTAINER_CLI:-}
if [ -z "$cli" ]; then
  for c in docker podman; do
    if command -v "$c" >/dev/null 2>&1; then cli=$c; break; fi
  done
fi
[ -n "$cli" ] || { echo "ERROR: no docker/podman CLI found (set ARLOBOT_CONTAINER_CLI)" >&2; exit 1; }
engine_info=$("$cli" info 2>/dev/null) || {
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

# ---- rootless engine detection (bead arlobot-413) -----------------------------
# A rootless engine (podman or docker rootless) maps container uid 0 to the
# host user and container uid 1000 to a host *subuid*, so -u $uid:$gid makes
# writes into the bind mount fail (CMake: "Cannot open file for write").
# There, container root is the correct identity: it maps back to the host
# user, keeping artifacts writable on both sides. Rootful engines keep the
# -u path unchanged. Both report "rootless" in `info` Security Options.
useropt="-u $uid:$gid"
if printf '%s\n' "$engine_info" | grep -qi rootless; then
  useropt=""
fi

# ---- optional flags ----------------------------------------------------------
ttyopt=""
if [ -t 1 ]; then ttyopt="-it"; fi
ptraceopt=""
if [ "${ARLOBOT_PTRACE:-}" = "1" ]; then ptraceopt="--cap-add=SYS_PTRACE"; fi
# ARLOBOT_NETWORK (bead arlobot-igu): each run.sh call is its own container
# with its own loopback, so the two-terminal operator flow (make sim in one
# terminal, make tui in another) needs a shared network namespace: set
# ARLOBOT_NETWORK=host. Unset default → no --network flag: default behavior
# is byte-identical and CI is untouched.
#
# Validation (bead arlobot-4jd6.36): the value must be a single safe token —
# only [a-zA-Z0-9_.:/-], no leading '-' or '.', and a colon only in the
# documented `container:<name>` form — and it reaches the container CLI as
# exactly ONE argument (netopt1/netopt2, expanded quoted on the exec line),
# never a word-split option injection. Anything else fails here, before the
# CLI is invoked.
netopt1=""
netopt2=""
if [ -n "${ARLOBOT_NETWORK:-}" ]; then
  case $ARLOBOT_NETWORK in
    -* | .* | *[!a-zA-Z0-9_.:/-]*) net_invalid=1 ;;
    container:[a-zA-Z0-9][a-zA-Z0-9_.-]*) net_invalid=0 ;;
    *:*) net_invalid=1 ;;
    *) net_invalid=0 ;;
  esac
  if [ "$net_invalid" = 1 ]; then
    printf "ERROR: ARLOBOT_NETWORK: invalid value '%s' (expected a Docker network name, network id, host/bridge/none, or container:<name>)\n" "$ARLOBOT_NETWORK" >&2
    exit 1
  fi
  netopt1="--network"
  netopt2="$ARLOBOT_NETWORK"
fi

# ARLOBOT_DEVICE (bead arlobot-vi1x): pass one host device node (e.g.
# /dev/ttyACM1) into the container for hardware-in-the-loop bench runs
# (`make bench psoc5 <device>`). Unset default → no --device flag: every
# other run, CI included, is byte-identical. The host node must already
# be readable/writable by the invoking user (rootless podman maps
# container root back to it), so grant access host-side first (udev rule
# or a one-off chmod). Validated like ARLOBOT_NETWORK: a plain path token,
# passed as exactly ONE argument, never word-split option injection.
devopt1=""
devopt2=""
if [ -n "${ARLOBOT_DEVICE:-}" ]; then
  case $ARLOBOT_DEVICE in
    -* | *[!a-zA-Z0-9/._-]*)
      printf "ERROR: ARLOBOT_DEVICE: invalid value '%s' (expected a plain device path such as /dev/ttyACM1)\n" "$ARLOBOT_DEVICE" >&2
      exit 1 ;;
  esac
  devopt1="--device"
  devopt2="$ARLOBOT_DEVICE:$ARLOBOT_DEVICE"
fi

[ $# -gt 0 ] || set -- sh

# --pids-limit=-1: the socket-mode engine (podman docker-compat) inherits a
# cgroup pids.max=1 from the sandbox, which makes every fork in the container
# fail. Real docker hosts default to unlimited, so the override is a no-op there.
# shellcheck disable=SC2086  # intentional word-split: empty means no -u/-it/
# cap-add flag; the network pair below is quoted so its value stays one argument
exec "$cli" run --rm \
  --pids-limit=-1 \
  $useropt \
  -v "$host_path:/work$label" \
  -v arlobot-tools-venv:/work/.venv \
  -v arlobot-tools-ccache:/ccache \
  -v arlobot-tools-uv:/cache \
  -w /work \
  -e HOME=/tmp \
  -e ARLOBOT_BUILD_DIR \
  -e ARLOBOT_TOOL_PREFERENCE \
  -e ARLOBOT_BUILD_JOBS \
  -e ARLOBOT_TEST_JOBS \
  -e ARLOBOT_PYTEST_JOBS \
  $ttyopt $ptraceopt ${netopt1:+"$netopt1"} ${netopt2:+"$netopt2"} \
  ${devopt1:+"$devopt1"} ${devopt2:+"$devopt2"} \
  "$image" "$@"
