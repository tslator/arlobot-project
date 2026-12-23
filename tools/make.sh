#!/bin/sh
# tools/make.sh — the single definition of the project's commands
# (ADR-0027 + ADR-0028). The tools container is the only sanctioned
# toolchain: every gate command runs inside it via tools/run.sh, so host and
# sandbox tool versions never matter. Identical commands from all call sites:
#
#   host terminal:        make <cmd>          (root Makefile wraps this script)
#   host terminal:        ./tools/make.sh <cmd>
#   opencode-container:   ./tools/make.sh <cmd>   (no make there; needs
#                        socket mode: OPENCODE_CONTAINER_CONTAINERS=socket)
#
# POSIX sh on purpose (same contract as run.sh / ci.sh).
#
# Commands:
#   ci                  full §3.3 gate in the tools container (default)
#   build               configure + compile in the tools container (no tests)
#   test                build + ctest + pytest only
#   valgrind            build + memcheck leg over the Unity test binaries
#   plt-scan            build + PLT over-read scan (T15 pattern) over the tests
#   sanitize            ASan+UBSan tree configure/build + ctest
#   codegen             codegen regen-diff check only
#   sim                 sim smoke (needs the build step's artifacts)
#   sync-check          psoc source sync check only
#   cal                 cal-capture headless acceptance
#   format              ruff + black + clang-format only
#   docs                doxygen API docs from docs/Doxyfile (output: build/doxygen)
#   build-clean         remove leftover build and build-* directories (host-side)
#   toolchain-manifest  regenerate tools/toolchain.json from the image
#   image               build the tools container image
#   bridge              build the ROS bridge image (daemon required here)
#   shell               interactive shell inside the tools container
#
# Environment: ARLBOT_BUILD_DIR (default build-tools — the container's CMake
# tree, separate from any host tree per ADR-0027 decision 2), plus the
# tools/run.sh knobs (ARLBOT_TOOLS_IMAGE, ARLBOT_CONTAINER_CLI, ...).
set -eu

repo_root=$(cd "$(dirname "$0")/.." && pwd)
cd "$repo_root"

ARLBOT_BUILD_DIR=${ARLBOT_BUILD_DIR:-build-tools}
export ARLBOT_BUILD_DIR

image=${ARLBOT_TOOLS_IMAGE:-arlobot-tools:dev}

# Same CLI detection as tools/run.sh (docker preferred, podman fallback).
cli=${ARLBOT_CONTAINER_CLI:-}
if [ -z "$cli" ]; then
  for c in docker podman; do
    if command -v "$c" >/dev/null 2>&1; then cli=$c; break; fi
  done
fi

usage() {
  printf 'usage: tools/make.sh [ci|build|test|valgrind|plt-scan|sanitize|codegen|sim|sync-check|cal|format|docs|build-clean|toolchain-manifest|image|bridge|shell]\n'
  printf 'All gate commands run inside the tools container via tools/run.sh.\n'
}

# Run gate steps in the tools container. bootstrap.sh is idempotent and keeps
# the container's .venv volume warm (ADR-0027 decision 3).
gate() {
  ./tools/run.sh sh -c "sh tools/bootstrap.sh && ./tools/ci.sh $*"
}

need_cli() {
  [ -n "$cli" ] || { echo "ERROR: no docker/podman CLI found (set ARLBOT_CONTAINER_CLI)" >&2; exit 1; }
}

cmd=${1:-ci}
[ $# -gt 0 ] && shift || :

case "$cmd" in
  ci|container-ci)     gate ;;
  build)               gate build ;;
  test)                gate build test ;;
  valgrind)            gate build valgrind ;;
  plt-scan)            gate build plt-scan ;;
  sanitize)            gate sanitize ;;
  codegen)             gate codegen ;;
  sim)                 gate sim ;;
  sync-check)          gate sync-check ;;
  cal)                 gate cal ;;
  format)              gate format ;;
  docs)
    # Doxygen runs straight from the image (no .venv needed); the Doxyfile's
    # OUTPUT_DIRECTORY (build/doxygen) is relative to /work, so output lands
    # on the host mount owned by the caller's uid.
    ./tools/run.sh doxygen docs/Doxyfile ;;
  build-clean)
    # Host-side cleanup (no container needed): removes the build/ tree and any
    # build-* variant (e.g. build-sanitize). Safe when none exist; only
    # directories matching the exact patterns are removed.
    for d in build build-*; do
      case "$d" in
        build|build-*)
          if [ -d "$d" ]; then
            rm -rf -- "$d"
          fi ;;
      esac
    done ;;
  toolchain-manifest)  ./tools/run.sh python3 tools/gen_toolchain_manifest.py ;;
  image)
    need_cli
    "$cli" build -f tools/Dockerfile -t "$image" tools/ ;;
  bridge)
    need_cli
    "$cli" build -f docker/Dockerfile.bridge -t arlobot-bridge:dev . ;;
  shell)               exec ./tools/run.sh ;;
  -h|--help|help)      usage ;;
  *) echo "ERROR: unknown command '$cmd'" >&2; usage >&2; exit 2 ;;
esac
