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
#   ci                  full §3.3 gate in the tools container (default). Takes
#                       no step arguments — it always runs every step. For one
#                       step or a subset, use the aliases below or call
#                       tools/ci.sh directly via tools/run.sh (see README.md).
#   build               configure + compile in the tools container (no tests)
#   test                build + ctest + pytest only
#   test-ctest [REGEX]  build + ctest -R REGEX (one test or a subset)
#   test-pytest [ARGS]  build + pytest with the given args (paths, -k, -m)
#   test-unit           build + unit layer only (ctest -L unit + pytest -m unit)
#   test-integration    build + integration layer only
#   test-system         build + system layer only (launches sim/CLI subprocesses)
#   test-area <AREA>    build + one functional area across both stacks
#                       (AREA: protocol|control|nvm|cal|tune|link|bridge|tui|cli)
#   test-acceptance     build + the inventoried acceptance evidence across all
#                       runners (ctest -L acceptance, pytest -m acceptance,
#                       cal + sim-smoke legs; exit 3 = incomplete, never a
#                       false pass — see docs/architecture/arlo-acceptance-inventory.md §9)
#   test-ros            daemon-host ROS acceptance gate (bead arlobot-ourl.4):
#                       runs tools/ros_acceptance.sh on the HOST (not in the
#                       tools container) — live T1–T10 in the bridge image +
#                       the compose smoke. Needs a reachable docker daemon and
#                       `bridge` built; exit 0 pass / 1 fail / 3 incomplete.
#                       Distinct from the hosted CI subset; see docker/README.md.
#   test-changed        build + tests mapped from the git diff (tracked edits
#                       vs HEAD + untracked files) via the selector table in
#                       tools/test_select.sh; unmapped paths fall back to the
#                       unit layer
#   quick               build + unit layer + format (subagent inner loop)
#   test-times          full ctest + pytest --durations (timing baseline)
#   coverage            build + test + C and Python HTML coverage reports
#   valgrind            build + memcheck leg over the Unity test binaries
#   plt-scan            build + PLT over-read scan (T15 pattern) over the tests
#   sanitize            ASan+UBSan tree configure/build + ctest
#   tsan                TSan tree configure/build + ctest (opt-in leg;
#                       hard-fails on runners whose kernel blocks TSan —
#                       see the runner diagnosis in tools/ci.sh step_tsan)
#   codegen             codegen regen-diff check only
#   sim-smoke           sim smoke leg (needs the build step's artifacts)
#   cal                 cal-capture headless acceptance
#   format              ruff + black + clang-format only
#   docs                doxygen API docs from docs/Doxyfile (output: build/doxygen)
#   build-clean         remove leftover build and build-* directories (host-side)
#   toolchain-manifest  regenerate tools/toolchain.json from the image
#   image               build the tools container image
#   bridge              build the ROS bridge image (daemon required here)
#   shell               interactive shell inside the tools container
#
# Operator targets (bead arlobot-igu): direct run.sh invocations, not gate
# steps. Each tools/run.sh call is its own container with its own loopback,
# so these set ARLOBOT_NETWORK=host (see tools/run.sh) to let two terminals'
# containers share the host loopback. Run `make build` first.
#   sim                 foreground simulator on 127.0.0.1:5760 (Ctrl+C stops)
#   tui                 arlo-tui against `make sim` (separate terminal)
#   validate            one-command sim validation (bootstraps + builds its
#                       container, runs `arlo validate run [PROFILE]`)
#   bench <platform> [dev]
#                       bench suite against a platform (not a gate step;
#                       for serial platforms the device node is passed
#                       into the container via ARLOBOT_DEVICE, see
#                       tools/run.sh). Platforms:
#                         psoc5 <dev>  PSoC 5LP bench: probe gate, port-
#                                      close fault re-query, link RX
#                                      timing (JSON evidence under build/)
#                         sim          same series against arlobot_sim over
#                                      TCP (runner starts/stops the sim;
#                                      proves host tool + core app, not
#                                      the USB path)
#                       e.g. make bench psoc5 /dev/ttyACM1; make bench sim
#
# Environment: ARLOBOT_BUILD_DIR (default build-tools — the container's CMake
# tree, separate from any host tree per ADR-0027 decision 2), plus the
# tools/run.sh knobs (ARLOBOT_TOOLS_IMAGE, ARLOBOT_CONTAINER_CLI, ...).
# Build/test commands hard-fail when the target tree's CMakeCache.txt was
# configured from a different environment root (bead arlobot-8bw).
set -eu

repo_root=$(cd "$(dirname "$0")/.." && pwd)
cd "$repo_root"

ARLOBOT_BUILD_DIR=${ARLOBOT_BUILD_DIR:-build-tools}
export ARLOBOT_BUILD_DIR

image=${ARLOBOT_TOOLS_IMAGE:-arlobot-tools:dev}

# Same CLI detection as tools/run.sh (docker preferred, podman fallback).
cli=${ARLOBOT_CONTAINER_CLI:-}
if [ -z "$cli" ]; then
  for c in docker podman; do
    if command -v "$c" >/dev/null 2>&1; then cli=$c; break; fi
  done
fi

usage() {
  printf 'usage: tools/make.sh [ci|build|test|test-ctest|test-pytest|test-unit|test-integration|test-system|test-area <AREA>|test-acceptance|test-ros|test-changed|quick|test-times|coverage|valgrind|plt-scan|sanitize|tsan|codegen|sim|sim-smoke|cal|validate|bench <platform> <device>|format|docs|build-clean|toolchain-manifest|image|bridge|shell|tui]\n'
  printf 'All gate commands run inside the tools container via tools/run.sh.\n'
  printf 'ci takes no step arguments (it runs every step). For a step subset, including the\n'
  printf 'docker and beads-lint steps which have no alias here:\n'
  printf "  ./tools/run.sh sh -c 'sh tools/bootstrap.sh && ./tools/ci.sh <steps...>'\n"
  printf 'Known steps: codegen build test sim cal format docker valgrind sanitize beads-lint\n'
  printf '             plt-scan tsan (opt-in)\n'
}

# Run gate steps in the tools container. bootstrap.sh is idempotent and keeps
# the container's .venv volume warm (ADR-0027 decision 3).
gate() {
  ./tools/run.sh sh -c "sh tools/bootstrap.sh && ./tools/ci.sh $*"
}

# Targeted test selection (bead arlobot-rz4.3/rz4.4): ONE container entry that
# bootstraps, runs the incremental build (cheap with the warm ccache volume),
# then executes tools/test_select.sh with the forwarded args. The "$@"
# forwarding pattern keeps args with spaces intact across the container
# boundary.
select() {
  ./tools/run.sh sh -c 'sh tools/bootstrap.sh && ./tools/ci.sh build && sh tools/test_select.sh "$@"' select "$@"
}

need_cli() {
  [ -n "$cli" ] || { echo "ERROR: no docker/podman CLI found (set ARLOBOT_CONTAINER_CLI)" >&2; exit 1; }
}

# ---- stale-cache guard (bead arlobot-8bw) ------------------------------------
# A CMakeCache.txt configured in a different environment (e.g. a host-side
# ci.sh run at /workspace vs the container's /work mount) lets the build and
# sim steps no-op against stale artifacts: step_sim/step_test only check that
# binaries and a cache exist, so the gate can print PASS without ever
# rebuilding current sources. Detect the mismatch up front — before any step
# runs — and fail loudly instead. cmake records a cache's origin in
# CMAKE_CACHEFILE_DIR (build tree) and CMAKE_HOME_DIRECTORY (source tree);
# every gate command runs in the tools container with the repo mounted at
# /work (tools/run.sh), so a valid cache may only carry /work-based paths.
container_path() {
  # Map a build dir as ci.sh sees it (repo-relative or absolute) to the path
  # it has inside the tools container.
  case "$1" in
    /*) printf '%s\n' "$1" ;;
    *)  printf '/work/%s\n' "$1" ;;
  esac
}

guard_stale_cache() {
  # $1: build dir to check (repo-relative or absolute). Silent pass when the
  # tree is not configured (nothing stale to trip on yet).
  dir=$1
  case "$dir" in
    /*) cache="$dir/CMakeCache.txt" ;;
    *)  cache="$repo_root/$dir/CMakeCache.txt" ;;
  esac
  [ -f "$cache" ] || return 0
  for entry in CMAKE_CACHEFILE_DIR CMAKE_HOME_DIRECTORY; do
    got=$(sed -n "s/^${entry}:INTERNAL=//p" "$cache")
    case "$entry" in
      CMAKE_CACHEFILE_DIR)  want=$(container_path "$dir") ;;
      CMAKE_HOME_DIRECTORY) want=/work/firmware ;;
    esac
    if [ -n "$got" ] && [ "$got" != "$want" ]; then
      printf 'ERROR: %s was configured from a different environment: %s="%s", but this run uses "%s".\n' \
        "$cache" "$entry" "$got" "$want" >&2
      printf 'ERROR: refusing to build or test against this stale cache (a PASS would only prove the old binaries work).\n' >&2
      printf 'Remove the tree and rerun, e.g.: rm -rf "%s" (or ./tools/make.sh build-clean)\n' "$dir" >&2
      exit 1
    fi
  done
}

cmd=${1:-ci}
[ $# -gt 0 ] && shift || :

# Guard every command that builds or tests against a CMake tree, before any
# step runs. The sanitize and tsan legs use their own trees (ci.sh derives
# "${ARLOBOT_BUILD_DIR}-sanitize" / "${ARLOBOT_BUILD_DIR}-tsan"; tools/run.sh
# does not forward ARLOBOT_SANITIZE_BUILD_DIR / ARLOBOT_TSAN_BUILD_DIR into the
# container).
case "$cmd" in
  ci|container-ci|build|test|coverage|valgrind|plt-scan|sim-smoke|cal|validate|test-ctest|test-pytest|test-unit|test-integration|test-system|test-area|test-acceptance|test-changed|quick|test-times)
    guard_stale_cache "$ARLOBOT_BUILD_DIR" ;;
  sanitize)
    guard_stale_cache "${ARLOBOT_BUILD_DIR}-sanitize" ;;
  tsan)
    guard_stale_cache "${ARLOBOT_BUILD_DIR}-tsan" ;;
esac

if [ "$cmd" = coverage ]; then
  guard_stale_cache "${ARLOBOT_BUILD_DIR}-coverage"
fi

case "$cmd" in
  ci|container-ci)     gate ;;
  build)               gate build ;;
  test)                gate build test ;;
  test-ctest)          select ctest "$@" ;;
  test-pytest)         select pytest "$@" ;;
  test-unit)           select unit ;;
  test-integration)    select integration ;;
  test-system)         select system ;;
  test-area)           select area "$@" ;;
  test-acceptance)     select acceptance ;;
  test-ros)
    # Host-side gate (bead arlobot-ourl.4): needs the docker daemon, which the
    # tools container does not get; the script talks to the daemon directly.
    exec sh tools/ros_acceptance.sh "$@" ;;
  test-changed)        select changed ;;
  quick)               select quick ;;
  test-times)          select times ;;
  coverage)
    ./tools/run.sh sh -c 'sh tools/bootstrap.sh && ./tools/ci.sh build test && sh tools/coverage.sh' ;;
  valgrind)            gate build valgrind ;;
  plt-scan)            gate build plt-scan ;;
  sanitize)            gate sanitize ;;
  tsan)                gate tsan ;;
  codegen)             gate codegen ;;
  sim-smoke)           gate sim ;;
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
  # Operator flow (bead arlobot-igu): direct run.sh invocations, not gate
  # steps. ARLOBOT_NETWORK=host makes the sim container and the tui container
  # (separate terminals) share the host loopback — without it each container
  # has its own loopback and the client gets "Connection refused". exec keeps
  # make.sh → run.sh → docker run one process so Ctrl+C (SIGINT) reaches the
  # container's main process and the sim shuts down cleanly.
  sim)
    exec env ARLOBOT_NETWORK=host ./tools/run.sh \
      build-tools/arlobot_sim --tcp 127.0.0.1:5760 --nvm-file /tmp/arlo-nvm.bin ;;
  # Bench suite runs (bead arlobot-vi1x, renamed to `bench` by bead
  # arlobot-ofpj): operator flow, not a gate step. `bench <platform>
  # [device]` dispatches to a per-platform runner script; for serial
  # platforms ARLOBOT_DEVICE makes tools/run.sh pass the device node into
  # the container (see its header). Porting to new hardware means adding a
  # tools/bench_<platform>.sh runner and a case here — the verb itself
  # stays generic.
  bench)
    platform="${1:-}"
    device="${2:-}"
    case "$platform" in
      psoc5)
        [ -n "$device" ] || {
          echo "ERROR: bench psoc5 needs a device node (e.g. bench psoc5 /dev/ttyACM1)" >&2
          exit 2
        }
        exec env ARLOBOT_DEVICE="$device" ./tools/run.sh \
          sh tools/bench_psoc5.sh "$device" ;;
      sim)
        # No device: the runner starts arlobot_sim itself on loopback
        # inside the container, so no ARLOBOT_DEVICE or host networking.
        exec ./tools/run.sh sh tools/bench_sim.sh ;;
      *)
        echo "ERROR: unknown bench platform '$platform' (known: psoc5, sim)" >&2
        usage >&2
        exit 2 ;;
    esac ;;
  tui)
    exec env ARLOBOT_NETWORK=host ./tools/run.sh .venv/bin/arlo-tui --port 5760 ;;
  # One-command motion validation (X2, bead arlobot-5b5.2.2): bootstrap +
  # build + sim + `arlo validate run` inside a single container, so the
  # operator never has to juggle container contexts. Extra args go to
  # `arlo validate run` (e.g. make validate PROFILE=straight-fwd, or
  # ./tools/make.sh validate straight-fwd --speed-scale 0.5).
  validate)
    exec ./tools/run.sh sh -c \
      'sh tools/bootstrap.sh && ./tools/ci.sh build && sh tools/validate_sim.sh "$@"' \
      validate "$@" ;;
  -h|--help|help)      usage ;;
  *) echo "ERROR: unknown command '$cmd'" >&2; usage >&2; exit 2 ;;
esac
