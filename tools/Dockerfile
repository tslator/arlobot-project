# syntax=docker/dockerfile:1
# tools/Dockerfile — the arlobot project tools container (ADR-0027;
# design docs/design/tools-container.md).
#
# Purpose: give toolchain-less environments (the pilot sandbox has no
# gcc/clang/cmake/make at all) the real §3.3 gcc+clang matrix plus the
# debug/analysis tools the gates will grow into. The repo is NOT copied in;
# it is bind-mounted at /work by tools/run.sh, which owns the uid/volume
# contract. Build context is tools/ (nothing is COPYed):
#
#     docker build -f tools/Dockerfile -t arlobot-tools:dev tools/
#
# Deliberately absent (see ADR-0027 — the pinned .venv owns policy-tool
# versions so gate results never depend on which container ran):
#   * clang-format, ruff, black, pytest  -> tools/bootstrap.sh (.venv)
#   * docker CLI                         -> step 8 runs where the socket is
#   * bd                                 -> opencode-container is the only
#                                           Dolt writer
#   * ROS 2                              -> docker/Dockerfile.bridge
#   * ziglang wheel                      -> retired sandbox workaround,
#                                           now removed (ADR-0042)

# Base pinned by digest (bead arlobot-ein): the digest is the manifest index
# of the ubuntu:24.04 image this gate was validated against (docker inspect
# RepoDigests[0]). The tag stays for readability; the digest is authoritative.
FROM ubuntu:24.04@sha256:78d4744ead1f5b19b04d0df558ab182a5300903900755e515b2ca4d10eb2044d

# Single layer so a dropped package rebuilds the whole apt step consistently.
# (BuildKit strips full-line comments inside the continuation.)
RUN apt-get update && apt-get install -y --no-install-recommends \
    # Tier 1 — what tools/ci.sh needs today
    build-essential \
    clang \
    cmake \
    ninja-build \
    git \
    python3 \
    doxygen \
    graphviz \
    ca-certificates \
    libasan8 libubsan1 liblsan0 libtsan2 \
    gdb \
    libc6-dbg \
    strace \
    file \
    shellcheck \
    cppcheck \
    clang-tidy \
    gcovr \
    valgrind \
    ccache \
    && rm -rf /var/lib/apt/lists/*
# Tier notes: build-essential = gcc/g++/make (matrix half 1); clang = matrix
# half 2; cmake >= 3.28 satisfies firmware/CMakeLists.txt; python3 is the
# interpreter only (uv builds every venv); doxygen serves docs/Doxyfile
# (HAVE_DOT=YES); shellcheck guards the POSIX-sh script contract; libc6-dbg
# ships glibc symbols under /usr/lib/debug/.build-id so gdb resolves faults
# inside libc locally (Ubuntu's debuginfod 404s for these build-ids —
# bead arlobot-n2x).

# uv pinned to the same version the sandbox ships (0.13.9). The image ships
# uv only — pytest/ruff/black/cmake-pins come from the project .venv.
COPY --from=ghcr.io/astral-sh/uv:0.13.9 /uv /uvx /usr/local/bin/

# Caches land on named volumes mounted by tools/run.sh; HOME must be
# writable for a --user (arbitrary uid) run. The mkdir/chown matters:
# Docker initializes an empty named volume's ownership *and mode* from the
# image directory, so the mount points must exist here. The chown seeds the
# common host (uid 1000); the chmod 1777 is what makes a freshly seeded
# volume writable on hosts whose uid differs — GitHub-hosted runners run
# as uid 1001, and a 755 volume owned by 1000 made uv fail with
# "Permission denied ... /cache/.tmpXXXX" in hosted CI. 1777 (sticky, like
# /tmp) is safe for per-machine scratch caches in a single-user container.
# The /work/.venv stub seeds the venv-isolation volume (ADR-0027
# decision 3). Volumes created before this change keep their old mode;
# recreate them if a non-1000 host hits stale-volume permissions (see
# tools/run.sh header).
RUN mkdir -p /ccache /cache /work/.venv \
    && chown -R 1000:1000 /ccache /cache /work \
    && chmod 1777 /ccache /cache /work/.venv

ENV CCACHE_DIR=/ccache \
    UV_CACHE_DIR=/cache \
    HOME=/tmp

WORKDIR /work

# No ENTRYPOINT: tools/run.sh passes the command through verbatim
# (e.g. `sh -c 'sh tools/bootstrap.sh && ./tools/ci.sh'`).
CMD ["sh"]
