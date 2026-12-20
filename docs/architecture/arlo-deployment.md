> **Provenance** — Kind: `derived-guide` · Follows the frozen specs in
> [`../specs/`](../specs/) and never overrides them. Set index:
> [arlo-index.md](arlo-index.md). Evidence IDs `[E##]` →
> [arlo-evidence.md](arlo-evidence.md).

# ArloBot Core — Deployment

**Viewpoint:** Deployment. **Question:** on which machine does each process
run, over which network, and who owns the MCU link — in the sim/dev loop and
on the physical robot?

![ArloBot Core deployment — frozen sim/dev loop, assumed off-board-host
robot, and open onboard-SBC target with rejected network-attached-MCU
note](arlo-deployment.svg)
Source: [`src/arlo-deployment.puml`](src/arlo-deployment.puml)

The frozen specs pin the **acceptance environment** (plan D11: no hardware, no
native ROS; M3 tested inside the `ros:humble` Docker image) and the ROS-side
contract (plan §7.1, C14), but deliberately leave the physical-robot topology
open. [ADR-0025](../adr/0025-robot-deployment-topology.md) records that gap as
an explicit decision: **B assumed, A open with named criteria, C rejected for
now**. Nothing on this page is a frozen requirement except the sim/dev loop.

## Topology summary

| | Sim / dev loop (**frozen**) | Robot B — off-board host (**assumed**) | Robot A — onboard SBC (**open**) |
|---|---|---|---|
| Evidence | [E124], [E16], plan D11 | [E141] (A) | [E142] (U) |
| MCU link transport | TCP socket, `TCP_NODELAY` (B7) | USB CDC, nominal 1 Mbps | USB CDC (local to SBC) |
| Link owner | sim accepts multiple TCP clients; control follows latest `HELLO` [E26] | bridge holds the `flock`; CLI via `--via-bridge` relay or direct USB when bridge is down | bridge on the SBC holds the `flock` |
| Bridge process | container from `docker/Dockerfile.bridge` (`compose.dev.yaml`) | on the host laptop | on the SBC (power/boot order open) |
| ROS graph | in/alongside the container | on the host laptop (wired) | SBC, joined over WiFi (control-path acceptability open) |
| CLI / calibration | host, ROS-free dist | host laptop | open (CLI against SBC or remote) |
| Radio in control path | no | no | **yes — the open question** |

## Sim / dev loop (frozen)

`docker/compose.dev.yaml` runs the sim board and the bridge on one Linux dev
host [E124]. The CLI connects to the sim over the same COBS framing on a TCP
socket with `TCP_NODELAY` on both ends (protocol §1, §1.3 B7) [E16]. The sim
allows multiple TCP clients; control transfers to the client that most
recently completed `HELLO`, others get `NACK(BUSY)` (protocol §2) [E26]. This
loop is the M1–M3 acceptance environment (plan D11) — its single-host,
single-ROS-graph shape is what Robot B generalizes.

## Robot B — off-board host (assumed for M1–M4 and the F4 rig)

One Linux host runs the bridge and the `arlo` CLI and connects to the PSoC
over USB CDC; the ROS graph stays on the host [E141]. Consequences adopted
from the frozen link rules (protocol §2, §3.2; ADR-0020):

- **Link ownership:** the bridge holds the `flock` on the serial device;
  `flock` acquisition failure is terminal for a second bridge (exit non-zero,
  "port busy — use --via-bridge"). The CLI reaches a busy port only through
  the bridge's local relay socket, or directly when no bridge runs.
- **Failure domains:** serial only — no radio in the control path; the frozen
  timers (100 ms ACK, 500 ms link-loss, 2 s PID command timeout) see USB
  behavior only.
- **Calibration:** `arlo cal capture` runs on the same machine that owns the
  port — the 20 Hz `RAW_MOTOR` heartbeat path (cal §B2) never crosses a
  network.
- **F4 rig:** on-target verification (safety §8.1/§8.2) is planned against a
  direct-USB bench host unless the A decision changes the rig.

## Robot A — onboard SBC (intended operational target, decision OPEN)

An onboard Linux SBC mounted on the robot runs the bridge and ROS graph; the
PSoC hangs off its USB port [E142]. Drawn dashed: nothing here is settled.
The A-vs-B choice is deferred to the F4 timeframe and must adjudicate the
criteria named in ADR-0025:

1. **Power budget** — SBC draw against the robot battery, with shared-rail sag
   considered alongside the safety §2 frozen DLVI window (PSoC rail).
2. **Control-path acceptability of WiFi** — measured `cmd_vel` latency/jitter
   against the frozen timers (PID 2 s command timeout, 500 ms host link-loss
   timer, 100 ms ACK budget), or a hybrid split (local safety supervisor on
   the SBC, no wireless in the innermost loop).
3. **Imaging/update ownership** — who builds and maintains the SBC image with
   the `arlobot` dist + ROS 2 Humble, given the frozen rule that the dist
   itself stays ROS-free (plan D5/D11, rclpy lazy).
4. **F4 evidence rig impact** — which on-target tests require the SBC present.

## Rejected for now — network-attached MCU (Option C)

Exposing the MCU link over TCP/WiFi so the bridge can run anywhere is
**rejected as a primary topology** (ADR-0025 decision 3): it puts a radio hop
inside the safety-relevant control path (ESTOP, command timeout, link-loss
detection), a failure domain the frozen safety case does not cover. The frozen
TCP transport is a **sim/dev transport** (protocol §1, B7) and is not
endorsement of a wireless MCU link. Revisit only with a safety amendment.

## Invariants across all topologies

- Exactly **one link owner** holds the `flock` on the MCU device (protocol §2).
- ADR-0020 session/link rules (HELLO gate, handover-forces-IDLE, reconnect
  backoff, no `cmd_vel` replay) apply unchanged wherever the bridge runs.
- The `arlobot` Python dist stays ROS-free; only the bridge imports `rclpy`
  (plan D5/D11).

## Open decisions

| Decision | Status | Gate |
|---|---|---|
| Robot A vs. B final choice | **open** — criteria named in ADR-0025 | F4 timeframe; follow-up ADR (ADR-0016 amendment if frozen content must change) |
| SBC imaging ownership | open | rides on the A-vs-B decision |
| WiFi control-path bounds (if A) | open | measured evidence required; simulated latency is not proof |
