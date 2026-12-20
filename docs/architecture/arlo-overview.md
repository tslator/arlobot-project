> **Provenance** — Kind: `derived-guide` · Follows the frozen specs in
> [`../specs/`](../specs/) and never overrides them. Set index:
> [arlo-index.md](arlo-index.md). Evidence IDs `[E##]` →
> [arlo-evidence.md](arlo-evidence.md).

# ArloBot Core — System Context

**Viewpoint:** Context (C4 L1). **Question:** what is ArloBot Core, who
operates it, and what external systems does it talk to, over what links?

![ArloBot Core system context diagram — board firmware, sim board, arlo CLI,
and ROS 2 bridge interacting with operator, ROS subscriber, PSoC Creator, and
hardware](arlo-context.svg)
Source: [`src/arlo-context.puml`](src/arlo-context.puml)

## What the system is

ArloBot Core is a from-scratch reimplementation of an educational differential-
drive robot controller: a **CY8C58LP (PSoC 5LP) firmware core**, a **binary
serial link protocol**, and **host tooling** (Python CLI + ROS 2 bridge), all
defined by the five frozen specs [E1]. The legacy `arlobot_freesoc/` tree is
read-only reference material and contributes no design element to this view
[E2].

## Containers in scope

| Container | Role | Evidence |
|---|---|---|
| Board firmware | `arlobot_core` running on CY8C58LP; modes, control, safety, NVRAM | [E1], [E72] |
| Sim board | host-compiled binary of the same core; board_id `0x51C7_0001`; the acceptance environment | [E3], [E15], [E111] |
| `arlo` console CLI | Python ≥ 3.10 operator tool: hello, status, mode, cmd, estop, estop-clear, ping, cal capture | [E106], [E107] |
| ROS 2 bridge | Humble node: link ↔ `cmd_vel`/`odom`/status topics | [E108] |

## External actors and systems

- **Operator** — drives the CLI and holds the ESTOP authority [E4]
  (**assumption**: audience derived from the plan's educational framing).
- **ROS 2 Humble subscriber** — external consumer of bridge topics [E5].
- **PSoC Creator** — Cypress IDE needed only for on-target builds; entirely
  out of the acceptance loop (on-target work deferred to bead F4) [E6], [E126].
- **CY8C58LP hardware + motor rig** — out of scope for milestones m1–m5;
  every gate runs on the sim board [E3], [E8].
- **docker compose dev loop** — sim + bridge local development loop [E124].

## Links

| Link | Parameters | Evidence |
|---|---|---|
| Host link (host ↔ board) | USB CDC virtual COM (hardware) or TCP socket (sim), nominal 1 Mbps, COBS-framed binary protocol | [E9], [E12] |
| Sim link (dev) | same framing over a TCP socket endpoint, `TCP_NODELAY` both ends | [E16] |
| Bridge → ROS | `cmd_vel` in, `odom`/status out; `telem.status_hz ≥ 1` forced; topic/type/QoS contract frozen in plan §7.1 (C14) | [E5], [E30], [E113], [E136] |

The HELLO/HELLO_ACK gate on the host link is detailed in
[arlo-protocols.md](arlo-protocols.md); the internal decomposition in
[arlo-modules.md](arlo-modules.md).
