# ADR-0025 — Robot deployment topology: off-board host assumed, onboard-SBC target open, network-attached MCU rejected for now

**Status:** Accepted (2026-12-20); A-vs-B choice explicitly re-deferred to the
F4 timeframe (2026-12-22, see Addendum)
**Source:** independent Chief Architect review of the design set (2026-12-20):
"The ROS Docker image is specifically planned for the bridge and development/test
environment; that does not by itself establish the final robot deployment
topology. Capture that topology as an explicit decision." ·
[repo-plan-v0 D11, §7.1](../specs/repo-plan-v0.md) ·
[arlobot-protocol-v0 §2, §3.2](../specs/arlobot-protocol-v0.md) ·
[ADR-0020](0020-bridge-session-link-rules.md) · [ADR-0016](0016-spec-change-process.md)

## Context

The frozen documents pin the **acceptance/dev environment** — D11 (no hardware,
no native ROS; M3 tested inside the `ros:humble` Docker image; `docker/
Dockerfile.bridge`, `docker/compose.dev.yaml` runs sim + bridge) — and the
**ROS-side contract** (plan §7.1, amendment C14) and **link/session rules**
(protocol §2, §3.2, amendment v0.6 / ADR-0020). What nothing pins is where the
host-side software (bridge, CLI, calibration tool) **physically runs on the
physical robot**, and therefore who owns the MCU serial link in the final
deployment. The dev environment is compatible with several topologies and
selects none of them.

Three candidate topologies were considered:

| | Topology | Link path | ROS graph location |
|---|---|---|---|
| **A** | **Onboard SBC** — a Linux single-board computer mounted on the robot, powered from the robot battery | PSoC ──USB──▶ SBC (`/dev/ttyACM0`, `flock`) | SBC, joined to the fleet/lab network over WiFi |
| **B** | **Off-board host** — a laptop/desktop tethered to the PSoC over USB | PSoC ──USB──▶ host (`flock`) | the host (wired) |
| **C** | **Network-attached MCU** — a minimal link-owner exposes the serial link over TCP; the bridge runs anywhere | PSoC ──▶ link-owner ──TCP/WiFi──▶ bridge | anywhere |

The choice changes answers that component designs must state: where the
stale-data/reconnect rules (v0.6) bite (serial only vs. WiFi + serial), whether
radio jitter enters the control path (PID 2 s command timeout, 500 ms host
link-loss timer), power/boot-order and failure domains, calibration
ergonomics, packaging/install story, and what the F4 evidence rig needs.

This ADR needs **no amendment stamp**: the frozen specs deliberately leave this
space open (D11 scopes only the acceptance environment), so the decision
narrows an open area rather than changing frozen content. If the eventual
final decision later requires frozen-plan changes, those go through the
ADR-0016 amendment path.

## Decision

1. **Assumed deployment for M1–M4 work and the F4 rig: Option B (off-board
   host).** One Linux host runs the bridge and the `arlo` CLI and connects to
   the PSoC over USB CDC; the ROS graph stays on that host. This makes explicit
   what every M1–M4 acceptance criterion already implicitly assumes (the
   compose dev loop is its sim analog: same single-host, single-link-owner
   shape). Consequences adopted: link contention is host-local (CLI vs. bridge
   `flock`, protocol §2); no radio in the control path; calibration runs
   against the same machine that owns the port.

2. **Intended operational target: Option A (onboard SBC) — decision explicitly
   OPEN until hardware exists.** The robot is meant to be untethered, so the
   onboard SBC is the design target that derived documents describe — graded
   **A/U** (assumption/unknown), never as settled. The final A-vs-B choice is
   deferred to the F4 timeframe and must adjudicate these named criteria:
   - **Power budget:** SBC draw against the robot battery budget, including
     the safety §2 supply constraints (the DLVI window is about the PSoC
     rail, but shared-battery sag is an SBC-selection input to F4).
   - **Control-path acceptability of WiFi:** measured `cmd_vel` latency and
     jitter against the frozen timers (PID 2 s command timeout, 500 ms host
     link-loss timer, 100 ms ACK budget), or a hybrid split (local safety
     supervisor on the SBC, ROS bridge there too, no wireless in the
     innermost loop).
   - **Imaging and update ownership:** who builds and maintains the SBC image
     carrying the `arlobot` dist + ROS 2 Humble, given the frozen rule that
     the `arlobot` dist itself stays ROS-free (D5/D11, rclpy lazy).
   - **F4 evidence rig impact:** which on-target tests (safety §8.1/§8.2)
     require the SBC present vs. a direct-USB bench host.
   Until that decision lands, the onboard-SBC view is drawn dashed in the
   deployment view.

3. **Rejected for now: Option C (network-attached MCU) as a primary topology.**
   A network hop in the safety-relevant control path (ESTOP, command-timeout,
   link-loss detection) adds a radio failure domain the frozen safety case does
   not cover. The frozen TCP transport support (sim link, `TCP_NODELAY` per
   protocol B7) is a **sim/dev transport** and must not be read as endorsement
   of a wireless MCU link for hardware operation. Revisit only with a safety
   amendment that bounds the added failure domain.

4. **Invariant across all topologies:** exactly one link owner holds the
   `flock` on the MCU device; the CLI reaches a busy port only through the
   bridge's local relay socket ("port busy — use --via-bridge", protocol §2);
   ADR-0020 session/link rules apply unchanged wherever the bridge runs.

## Consequences

- Evidence ledger gains **E141** (A — off-board host assumed for M1–M4/F4 rig)
  and **E142** (U — onboard-SBC target open, criteria named here).
- New deployment view [arlo-deployment.md](../architecture/arlo-deployment.md)
  renders both live topologies: sim/dev loop (frozen, solid) and physical
  robot (B solid as assumed, A dashed pending the open decision).
- The component designs under `docs/design/` take Option B as the baseline;
  the bridge design's deployment section cites this ADR.
- No frozen-spec edits; no amendment stamp (see Context). `protocol/spec.yaml`
  unaffected.
- Open decision tracked in Beads alongside F4; when the A-vs-B choice is made
  it is recorded by a follow-up ADR (and an ADR-0016 amendment if any frozen
  content must change).

## Addendum — explicit re-deferral (2026-12-22, bead arlobot-7ms.1)

The A-vs-B adjudication gate (decision 2) was reviewed on 2026-12-22 and the
deferral is **explicitly reaffirmed**: the final choice is made **at the F4
timeframe**, when hardware exists. No off-board analysis is pulled forward;
the named criteria (power budget, WiFi control-path acceptability, imaging
and update ownership, F4 evidence-rig impact) stand unchanged, and Option B
remains the assumed baseline for M1–M4 work and the F4 rig. The dependent §9
rows (ros-bridge-deployment D1/D2, host-link-cli-cal D4) were updated in the
same change set.
