#!/usr/bin/env bash
# docker/dev-entrypoint.sh — dev-container entrypoint for the bind-mounted
# repo (bead arlobot-6vn.2; design ros-bridge-deployment §7).
#
# The dev compose loop bind-mounts this repo at /workspace, so the image
# cannot pre-build the ros/ tree the way Dockerfile.bridge does (that image
# copies the repo in at build time). This script builds the mounted tree at
# container start instead, and keeps the host checkout clean by writing all
# build artifacts *out of tree*: build/, install/, and log/ all live under
# /opt/arlobot/ros2_ws, never inside the mounted /workspace. (colcon
# defaults log/ to the current directory, so the log location must be set
# explicitly — via `colcon --log-base`, a general option that must precede
# the `build` verb on colcon-core >= 0.21; there is no --log-path there.)
#
# Environment flags:
#   ARLOBOT_SKIP_BUILD=1     skip the colcon build for a quick shell (e.g.
#                           editing Python with no new msgs packages)
#   ARLOBOT_EDITABLE_HOST=1  pip-install /workspace/host editable, so host/
#                           edits take effect without rebuilding the image
#
# Usage: the container command runs after the ROS overlay is sourced
# (default: bash). Example:
#
#   docker run --rm -v "$PWD":/workspace \
#     --entrypoint /workspace/docker/dev-entrypoint.sh arlobot-bridge:dev \
#     -c 'ros2 pkg list | grep arlobot'

set -eu

# ROS setup scripts reference variables that may be unset (COLCON_PREFIX_PATH,
# AMENT_*), so relax `set -u` only around sourcing them.
source_ros() {
    set +u
    # shellcheck disable=SC1091,SC1090
    source "$1"
    set -u
}

source_ros /opt/ros/humble/setup.bash

if [ "${ARLOBOT_SKIP_BUILD:-0}" = "1" ]; then
    echo "dev-entrypoint: ARLOBOT_SKIP_BUILD=1 — skipping colcon build" >&2
else
    # cd to a neutral directory as a second guard against stray artifacts in
    # the mounted tree; --log-base below is the primary one (a colcon general
    # option, so it goes before the `build` verb).
    cd /opt/arlobot
    colcon --log-base /opt/arlobot/ros2_ws/log build \
        --base-paths /workspace/ros \
        --build-base /opt/arlobot/ros2_ws/build \
        --install-base /opt/arlobot/ros2_ws/install
fi

# Source the fresh overlay so the just-built packages (e.g. arlobot_msgs)
# resolve for the command. With ARLOBOT_SKIP_BUILD=1 and no prior build the
# overlay may not exist yet; the base ROS install still works, so warn
# instead of failing the container.
if [ -f /opt/arlobot/ros2_ws/install/setup.bash ]; then
    source_ros /opt/arlobot/ros2_ws/install/setup.bash
else
    echo "dev-entrypoint: no overlay at /opt/arlobot/ros2_ws/install/setup.bash (build skipped?)" >&2
fi

if [ "${ARLOBOT_EDITABLE_HOST:-0}" = "1" ]; then
    python3 -m pip --no-cache-dir install -e /workspace/host
fi

# exec the container command with the overlay in place. If the first
# argument is a flag (e.g. `dev-entrypoint.sh -c 'ros2 pkg list'`), the
# caller means it for the shell, so hand the whole argument list to bash;
# exec-ing it directly would consume "-c" and try to run the command string
# as a single binary name (rc=127). Any other first argument is treated as a
# program to exec as-is.
if [ "$#" -gt 0 ]; then
    case "$1" in
        -*) exec bash "$@" ;;
        *)  exec "$@" ;;
    esac
else
    exec bash
fi
