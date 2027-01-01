# Docker — bridge image + dev compose

Bead [arlobot-mb9.3] (plan §7 B3, D11): the `ros:humble` bridge image and the
local dev loop. No native ROS install is ever required — everything ROS lives
in the image, and the `arlobot` Python dist stays ROS-free (plan D5/D11).

## Files

| File | Role |
|---|---|
| `Dockerfile.bridge` | `ros:humble`-based image: builds `arlobot_sim` (CMake), pip-installs the `arlobot` dist on Humble's Python 3.10 (A7), and colcon-builds `ros/arlobot_msgs` into the `/opt/arlobot/install` overlay (§7.1, C14). Build context is the **repo root**. |
| `Dockerfile.gui` | Throwaway **overlay** on `arlobot-bridge:dev` adding `ros-humble-rviz2` + `xauth` for manual evaluation. Never shipped; the bridge image stays headless (D11). See the GUI section below. |
| `Dockerfile.dev` | Throwaway **overlay** on `arlobot-bridge:dev` adding the interactive dev tooling (colcon test verbs, rosdep, gdb, less, vim-tiny) and swapping in `dev-entrypoint.sh`. Own tag `arlobot-bridge:dev-img` so it never clobbers the shared bridge tag. Never shipped. See the ROS 2 dev section below. |
| `dev-entrypoint.sh` | `dev` container entrypoint: colcon-builds the *bind-mounted* `ros/` tree at container start, fully out-of-tree (all artifacts under `/opt/arlobot/ros2_ws`, never in the host checkout). |
| `compose.dev.yaml` | `sim` (the committed `arlobot_sim` over TCP) + `bridge` (the ROS 2 node) + profile-gated `smoke`, `gui` and `dev` services. |
| `compose.arm64.yaml` | Overlay for `compose.dev.yaml`: pins the stack to a `linux/arm64` bridge image and (on hosts without binfmt) runs each service through the in-image qemu emulator. See "Building and smoke-testing for arm64". |
| `smoke_compose.py` | B3 acceptance smoke: ROS `cmd_vel` → sim `odom` moves, across the two containers. |

## Dev loop

```bash
docker build -f docker/Dockerfile.bridge -t arlobot-bridge:dev .   # or let compose build
docker compose -f docker/compose.dev.yaml up --build               # sim + bridge
docker compose -f docker/compose.dev.yaml down                     # tear down
```

With the stack up, the `arlo` console shares the busy link through the
bridge relay (protocol §2 [E110]) from the host:

```bash
.venv/bin/arlo --tcp 127.0.0.1:7777 status --count 5
```

The relay binds `0.0.0.0` **inside** the bridge container (so the smoke
service can reach it) but the host publish is pinned to `127.0.0.1:7777`,
preserving the "relay never leaves the host" rule.

## B3 acceptance smoke (compose smoke)

Primary path: the daemon-host ROS acceptance gate runs this leg together with
the T1–T10 contract tests and writes a per-run report (see "ROS acceptance
gate" below). To run the smoke on its own:

```bash
docker compose -f docker/compose.dev.yaml run --rm smoke
```

(On Compose versions that require the profile explicitly:
`docker compose -f docker/compose.dev.yaml --profile smoke run --rm smoke`.)

PASS line: `PASS: compose smoke — cmd_vel 0.2 m/s → sim odom v=… x=…`.
The smoke opens a console session over the bridge relay, sets PID mode,
publishes `cmd_vel`, and requires the sim's ODOM telemetry to come back as
real motion (`v ≥ 0.05 m/s`, `x > 0`) before handing the board back to IDLE.

## Building and smoke-testing for arm64 (Pi-class)

`ros:humble` (the digest-pinned base) publishes `linux/arm64/v8`, and neither
`Dockerfile.bridge` layer adds an amd64-only base, so the bridge image builds
for `linux/arm64`. On an arm64 host — or an amd64 host with qemu binfmt_misc
registered (`docker run --privileged tonistiigi/binfmt --install arm64`) —
this is all it takes:

```bash
docker build --platform linux/arm64 -f docker/Dockerfile.bridge -t arlobot-bridge:arm64 .
docker compose -f docker/compose.dev.yaml -f docker/compose.arm64.yaml up -d --build sim bridge
docker compose -f docker/compose.dev.yaml -f docker/compose.arm64.yaml run --rm smoke
```

**Hosts without binfmt registration** (e.g. a rootless podman socket: every
container gets its own empty `binfmt_misc` namespace, so registration cannot
reach the daemon's namespace): the runtime cannot exec the arm64 `/bin/sh`
that each RUN step needs (`exec /bin/sh: exec format error`). Stage a
qemu-user binary that intercepts guest `execve()` itself and build through
the `QEMU_GATE` (see the `Dockerfile.bridge` header). Plain upstream
qemu-user does **not** intercept guest `execve()` without binfmt (dpkg and
colcon subprocesses die with ENOEXEC), and the `tonistiigi/binfmt` image's
binaries expect binfmt's preserve-argv0 layout — neither works when invoked
directly. BuildKit vendors a patched qemu that does:

```bash
docker pull --platform linux/amd64 moby/buildkit:latest
docker save moby/buildkit:latest | tar x --wildcards '*usr/bin/buildkit-qemu-aarch64' -O \
  > docker/qemu-aarch64-static && chmod +x docker/qemu-aarch64-static   # gitignored
docker build --platform linux/arm64 --build-arg QEMU_GATE=arm64 \
  -f docker/Dockerfile.bridge -t arlobot-bridge:arm64 .
```

The gate COPYs the emulator to `/qemu/qemu-aarch64-static` and sets the RUN
`SHELL` to `qemu-aarch64-static -L / /bin/sh -c`; the image itself stays a
plain arm64 image (the `/qemu` copy is inert on a real Pi). The
`compose.arm64.yaml` overlay then runs the stack: it pins `platform:
linux/arm64`, overrides each service's entrypoint with the in-image qemu
(the base image's `/ros_entrypoint.sh` is execed by the host runtime, which
still has no arm64 binfmt; qemu loads the shebang script and follows every
guest child exec), and sets `pids_limit: -1` (this rootless daemon kills
multi-threaded containers without it). Expect the build and smoke to run
**much** slower under TCG emulation (tens of minutes); the smoke script's
timeouts are deliberately untouched — if emulation cannot meet them, that is
a finding about the emulation host, not the image.

## GUI overlay (rviz2, manual evaluation)

The shipped bridge image is headless by design (D11): `ros:humble` is the
ros-core variant and carries no GUI stack. For a visual check of the bridge
(sim odom moving while `cmd_vel` is published), build the throwaway overlay
and run the profile-gated `gui` service:

```bash
xhost +local:            # once per host session (or use an xauth cookie)
docker compose -f docker/compose.dev.yaml --profile gui up gui
```

The `gui` build layers on the bridge build result via a named build
context (`additional_contexts: basectx: service:bridge`), so one command
builds bridge → gui in order and BuildKit never resolves
`arlobot-bridge:dev` against the registry. This needs Compose >= 2.24; on
older versions build the base once up front:
`docker compose -f docker/compose.dev.yaml build bridge` (or
`docker build -f docker/Dockerfile.bridge -t arlobot-bridge:dev .`).

The container joins the compose network, so FastDDS discovery finds the
bridge node and the preconfigured view (`docker/rviz_odom.rviz`: Grid +
`/odom` trail, fixed frame `odom`) shows the robot moving. Drive it from
another shell:

```bash
docker compose -f docker/compose.dev.yaml exec bridge bash -lc \
  '. /opt/arlobot/install/setup.bash && ros2 topic pub --rate 10 cmd_vel \
   geometry_msgs/msg/Twist "{linear: {x: 0.2}, angular: {z: 0.3}}"'
```

Display plumbing is **X11-over-XWayland**: the `gui` service mounts
`/tmp/.X11-unix` and passes `$DISPLAY` (default `:0`). This works from
Wayland desktops too — GNOME/KDE serve X11 clients via XWayland, and the
Qt5 in the image ships the `xcb` platform plugin. Native Wayland instead
would need `qtwayland5`, a `$XDG_RUNTIME_DIR` socket mount, matching the
host uid (`--user`), and `/dev/dri` for GL — deliberately not taken on here.

If rviz opens but shows nothing, check DDS first: from the gui container,
`ros2 topic hz /odom` must report the bridge's rate (same compose network,
default `ROS_DOMAIN_ID`).

Expected startup noise on a host with a direct-rendering GPU: `libGL error:
... failed to load driver: radeonsi/amdgpu` lines — the container has no
`/dev/dri`, so libGL's direct-render attempt fails and falls back to GLX
through the X server (hardware-accelerated on XWayland; rviz then reports
its OpenGL version normally). For direct rendering instead, add
`devices: ["/dev/dri"]` and `group_add: ["render"]` to the `gui` service
and run with a matching `--user` so render-group permissions apply.
`QStandardPaths: XDG_RUNTIME_DIR not set` is likewise harmless for a
single-user root container.

## Developing ROS 2 components

ROS 2 packages live under `ros/` in the repo (currently `ros/arlobot_msgs`).
Add a new package as `ros/<pkg>/` with a standard `package.xml` and build
file, then work in the profile-gated `dev` container (bead [arlobot-6vn]):
a shell with the repo bind-mounted at `/workspace` and the dev tooling
layered on the bridge image (`Dockerfile.dev`):

```bash
docker compose -f docker/compose.dev.yaml --profile dev run --rm dev
```

At container start, `dev-entrypoint.sh` colcon-builds the *mounted* `ros/`
tree and sources the resulting overlay before dropping you into bash. Every
colcon artifact (`build/`, `install/`, `log/`) stays **out of tree** under
`/opt/arlobot/ros2_ws`, so the host checkout stays clean even though the
mounts are read-write.

`arlobot_msgs` requires CMake 3.16 or newer. On CMake 3.27 and newer, it
selects CMP0148's `OLD` behavior because Humble's message generator still uses
the deprecated Python discovery modules. This suppresses that policy's
warnings without hiding other CMake warnings; the bridge image pins CMake
below 4.

The `dev` build layers on the bridge build result via a named build context
(same pattern as `gui`), so it likewise requires **Compose >= 2.24**; on
older versions build the base first:
`docker compose -f docker/compose.dev.yaml build bridge`.

### Iterate loop

Edit on the host (the bind mount is live), then rebuild only the package you
touched, inside the shell, with the same out-of-tree flags the entrypoint
uses:

```bash
colcon --log-base /opt/arlobot/ros2_ws/log build \
  --base-paths /workspace/ros \
  --build-base /opt/arlobot/ros2_ws/build \
  --install-base /opt/arlobot/ros2_ws/install \
  --packages-select <pkg>
. /opt/arlobot/ros2_ws/install/setup.bash
```

(`--log-base` is a colcon *general* option, so it must precede the `build`
verb.) Alternatively, exit and re-run the `run --rm dev` command — the
entrypoint rebuilds the whole tree on every start.

Entrypoint flags, passed with `-e`:

```bash
docker compose -f docker/compose.dev.yaml --profile dev run --rm \
  -e ARLOBOT_SKIP_BUILD=1 -e ARLOBOT_EDITABLE_HOST=1 dev
```

- `ARLOBOT_SKIP_BUILD=1` — skip the start-up colcon build for a quick shell
  (e.g. editing Python only, with no new or changed msgs packages).
- `ARLOBOT_EDITABLE_HOST=1` — `pip install -e /workspace/host`, so edits
  under `host/` take effect without rebuilding the image.

For a one-off command without the startup colcon build, for example (with
`sim` and `bridge` already running for topic discovery):

```bash
docker compose -f docker/compose.dev.yaml --profile dev run --rm --no-deps \
  -e ARLOBOT_SKIP_BUILD=1 dev -c 'ros2 topic list'
```

Compose may still build images. The entrypoint sources an existing
`/opt/arlobot/ros2_ws/install` overlay if present, but a fresh `run --rm`
container normally has none. In that case only the base ROS environment is
sourced and the entrypoint warns; build normally when the command needs the
mounted ROS packages or their changes.

### DDS

The `dev` container joins the compose network, so FastDDS discovery finds
the bridge node: with `sim` + `bridge` up, `ros2 topic list` inside `dev`
shows the bridge's topics. For runs **outside** the compose network (a
plain `docker run`, like the example in `dev-entrypoint.sh`'s header), pin
`ROS_DOMAIN_ID` to keep the session on the domain you intend to talk to —
the compose file sets no domain id, so the stack runs on Humble's default
`0`. This is documented guidance only; domain-id pinning for out-of-compose
runs is not built into the compose file.

## ROS acceptance gate (`./tools/make.sh test-ros`)

`tools/ros_acceptance.sh` is the reproducible, designated **daemon-host** gate
for the two ROS acceptance legs the hosted tools-container gate cannot run
(inventory gap G4, bead [arlobot-ourl.4]):

- **Leg A** — the live T1–T10 contract cases below, inside `arlobot-bridge:dev`
  with a fresh pip install of the working-tree host dist (the copy baked into
  the image is stale).
- **Leg B** — the B3 compose deployment smoke above.

```bash
./tools/make.sh bridge        # prerequisite: the ros:humble image
./tools/make.sh test-ros      # prereq checks + both legs + report
```

Exit codes match the acceptance axis (inventory §9): `0` PASS (every case
executed and passed), `1` FAIL, `3` INCOMPLETE (missing prerequisite, a leg
that did not run, or any required case skipped — never a false pass). Each run
writes a timestamped Markdown report (verdict, executed/failed/skipped case
lists, environment block, diagnostics) plus raw per-leg logs under
`reports/ros-acceptance/` (generated evidence, not committed; the durable
record lives in the acceptance inventory). One automatic retry of a failed leg
covers the known T1 DDS-discovery flake (bead [arlobot-13ip]); the report
notes it. Knobs: `ARLOBOT_ROS_IMAGE`, `ARLOBOT_ROS_HOST_REPO` (set when the
daemon runs outside this checkout's mount namespace), `ARLOBOT_ROS_REPORT_DIR`.

This gate is **not** part of the hosted CI subset (`.github/workflows/ci.yml`):
it needs a reachable Docker/Podman daemon and the bridge image, so it runs on
an explicitly designated daemon host, triggered manually or by a self-hosted
runner.

## Live bridge contract tests (T1–T10) in-image

The B2 live tests (bead [arlobot-47e]) run in the same image; the gate above
is the primary path. The manual recipe below is the fallback (e.g. for
debugging a single case). The tests
expect the sim at `<repo>/build/arlobot_sim`, so point that path at the
image's build tree before running. Two environment notes: `-U` is needed
because Humble's apt `python3-pytest` (6.2.x) predates APIs the suite's
`conftest.py` uses, and `PYTEST_DISABLE_PLUGIN_AUTOLOAD` is needed because
Humble's `launch_testing` pytest entry points are incompatible with modern
pytest (they abort collection with a `PluginValidationError`); the suite's
`--random-order` addopt then has to be enabled explicitly with
`-p random_order`. Bind-mount the **current** checkout and install its host
dist fresh — the `arlobot` copy baked into the image is stale:

```bash
docker run --rm --pids-limit -1 -v "$PWD":/opt/arlobot/repo arlobot-bridge:dev bash -lc '
  mkdir -p /opt/arlobot/repo/build
  ln -sf /opt/arlobot/firmware-build/arlobot_sim /opt/arlobot/repo/build/arlobot_sim
  . $ARLOBOT_SETUP
  python3 -m pip --no-cache-dir -q install -U pytest pytest-random-order ./repo/host
  export PYTEST_DISABLE_PLUGIN_AUTOLOAD=1
  python3 -m pytest repo/host/tests/test_bridge_ros_docker.py -p random_order'
```

## CI

`tools/ci.sh` step 8 builds the image when a Docker daemon is reachable and
prints an explicit `SKIPPED: docker` otherwise (the pilot sandbox has the
CLI only, D11). The hosted gate does **not** execute the ROS legs: those run
on a designated daemon host via `./tools/make.sh test-ros` (see the ROS
acceptance gate above), with results under `reports/ros-acceptance/` and the
durable record in the acceptance inventory.

## Pinned references and how to update them

Mutable build inputs are pinned to immutable versions (bead
[arlobot-4jd6.35]) so builds are reproducible and supply-chain changes are
visible as diffs:

| Reference | Where | Pin |
|---|---|---|
| `ros:humble` base image | `Dockerfile.bridge` | manifest-index digest (`FROM ros:humble@sha256:…`, tag kept for readability, digest authoritative) |
| CMake | `Dockerfile.bridge` pip layer | `cmake==3.31.10` wheel (latest 3.x at pin time, satisfies the `>=3.28,<4` need) |
| CI actions | `.github/workflows/ci.yml` | v-tag HEAD commit SHAs with the version as a trailing comment (Dependabot-compatible) |

**Residuals that cannot be immutably pinned:** `runs-on: ubuntu-latest` is a
supported moving label — GitHub retires old pinned runner images, so
following the label *is* the security-update path. Apt package versions
inside the digest-pinned `ros:humble` base are likewise fixed by the digest
itself, not individually pinned.

**Update process.** [`.github/dependabot.yml`](../.github/dependabot.yml)
runs weekly `github-actions` and `docker` ecosystems: Dependabot bumps the
action SHA pins (keeping the version comments) and proposes digest updates
for the Dockerfiles. Merge **one bump at a time** and run the full gate
(`./tools/make.sh ci`) before merge. To refresh a pin manually instead:

- `ros:humble` digest: `docker buildx imagetools inspect ros:humble` (or
  `GET https://hub.docker.com/v2/repositories/library/ros/tags/humble` and
  take the top-level `digest` field).
- CMake wheel: check PyPI (`https://pypi.org/pypi/cmake/json`) for the
  latest 3.x release.
- Action SHAs: `GET https://api.github.com/repos/<owner>/<action>/commits/<v-tag>`
  and take `.sha` (or the action's releases page).

Every refresh — Dependabot or manual — is followed by a full-gate run
(`./tools/make.sh ci`) before committing the bump.
