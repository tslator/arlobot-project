# Docker — bridge image + dev compose

Bead [arlobot-mb9.3] (plan §7 B3, D11): the `ros:humble` bridge image and the
local dev loop. No native ROS install is ever required — everything ROS lives
in the image, and the `arlobot` Python dist stays ROS-free (plan D5/D11).

## Files

| File | Role |
|---|---|
| `Dockerfile.bridge` | `ros:humble`-based image: builds `arlobot_sim` (CMake), pip-installs the `arlobot` dist on Humble's Python 3.10 (A7), and colcon-builds `ros/arlobot_msgs` into the `/opt/arlobot/install` overlay (§7.1, C14). Build context is the **repo root**. |
| `compose.dev.yaml` | `sim` (the committed `arlobot_sim` over TCP) + `bridge` (the ROS 2 node) + a profile-gated `smoke` service. |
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

```bash
docker compose -f docker/compose.dev.yaml run --rm smoke
```

(On Compose versions that require the profile explicitly:
`docker compose -f docker/compose.dev.yaml --profile smoke run --rm smoke`.)

PASS line: `PASS: compose smoke — cmd_vel 0.2 m/s → sim odom v=… x=…`.
The smoke opens a console session over the bridge relay, sets PID mode,
publishes `cmd_vel`, and requires the sim's ODOM telemetry to come back as
real motion (`v ≥ 0.05 m/s`, `x > 0`) before handing the board back to IDLE.

## Live bridge contract tests (T1–T10) in-image

The B2 live tests (bead [arlobot-47e]) run in the same image. The tests
expect the sim at `<repo>/build/arlobot_sim`, so point that path at the
image's build tree before running:

```bash
docker run --rm arlobot-bridge:dev bash -lc '
  mkdir -p /opt/arlobot/repo/build
  ln -sf /opt/arlobot/firmware-build/arlobot_sim /opt/arlobot/repo/build/arlobot_sim
  . $ARLBOT_SETUP
  python3 -m pip --no-cache-dir install pytest
  pytest /opt/arlobot/repo/host/tests/test_bridge_ros_docker.py'
```

## CI

`tools/ci.sh` step 8 builds the image when a Docker daemon is reachable and
prints an explicit `SKIPPED: docker` otherwise (the pilot sandbox has the
CLI only, D11). The compose smoke is the manual/daemon-host acceptance run
above; it is not a `ci.sh` step.
