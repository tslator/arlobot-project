> **Provenance** — Kind: `derived-guide` · Component design derived from the
> frozen specs in [`../specs/`](../specs/) and never overriding them. Set
> index: [arlo-index.md](../architecture/arlo-index.md). Evidence IDs `[E##]`
> → [arlo-evidence.md](../architecture/arlo-evidence.md). Follows the Chief
> Architect component-design template (nine sections); unresolved decisions
> are listed separately from frozen requirements in §9.

# Component Design — ROS 2 Bridge and Deployment Runtime

**Component:** `host/src/arlobot/bridge/` (the ROS 2 Humble node), the
`ros/arlobot_msgs` package, and the Docker deployment artifacts
(`Dockerfile.bridge`, `compose.dev.yaml`). **Audience:** implementers of M3
beads B1–B3 and reviewers of failure-mode behavior on the ROS side of the
link.

## 1. Purpose and scope

The bridge is the **translation and fail-safe layer** between the frozen link
protocol and the frozen ROS contract: it owns the MCU serial link on behalf of
the ROS graph, maps telemetry onto ROS topics, maps ROS commands onto link
commands, and guarantees that *any* failure on either side lands the robot in
an observable safe state — never a silently stale one.

In scope:

- The bridge node: session ownership, topic contract, stale representation,
  overload/liveness rules, reconnect behavior (protocol §2/§3.2 v0.6,
  [plan §7.1](../specs/repo-plan-v0.md) C14–C16,
  [ADR-0020](../adr/0020-bridge-session-link-rules.md)).
- `ros/arlobot_msgs/` — the minimal `Status` message package (plan §7.1).
- Container lifecycle: bridge image + `compose.dev.yaml` dev loop (plan D11).
- Deployment placement per [ADR-0025](../adr/0025-robot-deployment-topology.md)
  (off-board host **assumed**, onboard SBC **open** [E141], [E142]).

Out of scope: the link client internals (reused from
[host-link-cli-cal.md](host-link-cli-cal.md)); MCU behavior
([mcu-firmware.md](mcu-firmware.md)); the ROS graph's own consumers.

## 2. Responsibilities

| # | Responsibility | Frozen source |
|---|---|---|
| R1 | Own the serial link: hold `flock`; startup contention is **terminal** (exit non-zero, "port busy — use --via-bridge") [E133] | protocol §2 |
| R2 | Run the session: `HELLO` (major-mismatch refusal), B6 telemetry floor + teardown restore with ownership check [E109], [E135] | protocol §2, §3.2 |
| R3 | Relay raw COBS frames to console clients over a local TCP socket (session-blind) so the CLI can share a busy port [E110] | protocol §2 |
| R4 | ROS topic contract exactly as frozen (names/types/QoS per direction) [E113] | plan §7.1 |
| R5 | Stale representation: link loss → stop `odom`, `status.stale=true` at ≥ 1 Hz, zero `cmd_vel` once, ignore input until recovery [E136] | plan §7.1 |
| R6 | `/emergency_stop` rising-edge → `ESTOP`; held `true` silent; `false` never clears [E108] | safety §8, plan §7.1 T2 |
| R7 | Liveness: 200 ms non-configurable loop deadline, checked at iteration start; violation = same fail-safe as link loss [E137] | plan §7.1 (C15) |
| R8 | Reconnect: bounded backoff 0.5→1→2 s cap 5 s; re-`flock` + re-`HELLO` + B6 re-apply; no session resumption, no `cmd_vel` replay [E134] | protocol §3.2 v0.6 |
| R9 | Overload discipline: MCU telemetry caps are the flow control; control/ACK outranks telemetry relay [E138] | plan §7.1 |

## 3. Internal decomposition

Design intent behind `host/src/arlobot/bridge/` (layout per plan §2):

| Unit | Design role | Coupling rule |
|---|---|---|
| node entry (`rclpy` import point) | the **only** module importing `rclpy`, lazily, so the dist stays ROS-free (D5/D11) | everything else is ROS-agnostic |
| link supervisor | owns `LinkClient` lifecycle: flock → HELLO → B6 → supervise → reconnect backoff [E134] | uses the shared client from `link/` unchanged |
| telemetry mapper | decoded STATUS/ODOM → ROS publishers per §7.1 QoS; verbatim `Status.flags` mapping — never filters or reinterprets fault bits [E136] | one-way, no feedback into link logic |
| command infeed | `cmd_vel` → `CMD_VEL` (clamped by MCU, bridge does not clamp); `/emergency_stop` edge detector → `ESTOP` | gated by the stale-state flag (ignored while stale) |
| relay server | local TCP socket relaying raw COBS frames, session-blind [E110] | never parses frames |
| liveness watchdog | records loop-iteration wall time; next iteration checks the 200 ms deadline and fires the fail-safe [E137] | the fail-safe is the *same code path* as link loss — one stale state, not two |

**Single-loop design:** the bridge is one ROS-servicing loop (default
executor) plus the link client; the 200 ms deadline (C15) is the design's
backbone — everything (telemetry relay, command forwarding, relay socket
service) must fit inside it, and telemetry relay is explicitly droppable so
control/ACK never queues behind it (R9). This mirrors the MCU's superloop
philosophy: bounded work, fail-safe on overrun, no hidden threads racing for
the link.

**State model (bridge-local):** `LINK_UP` / `STALE` (link loss, deadline
violation, or zero-pending-recovery) — deliberately *one* stale state so T3,
T8, and T9 all observe identical representation [E136], [E137].

## 4. Provided and required interfaces

### 4.1 Provided

- **ROS topics** — the frozen §7.1 table (cited, not restated): `cmd_vel`
  sub, `odom`/`status` pub with pinned QoS, `/emergency_stop` sub [E113].
  `arlobot_msgs/Status` built into the image from `ros/arlobot_msgs/`.
- **Relay socket** for CLI console clients on a busy port [E110].
- **Operator-visible failure semantics**: after any link drop the board is
  guaranteed IDLE on reconnect (§2.2 handover) — motion never auto-resumes
  (ADR-0020 consequence, called out for operators).

### 4.2 Required

- The shared `LinkClient` + `flock` ownership from
  [host-link-cli-cal.md](host-link-cli-cal.md) — the bridge must not
  re-implement window-1/retry logic.
- The MCU session rules it exploits: repeated-`HELLO` handover semantics
  (protocol §2.2), live `CFG_SET` (B6), telemetry caps as flow control.
- `ros/arlobot_msgs` at build time (image only); ROS 2 Humble runtime
  (Python 3.10 floor, [E107], A7).
- Deployment placement: **Option B assumed** — one host, USB CDC, ROS graph
  local [E141]; the design must not *require* anything Option A cannot
  provide, and must not assume WiFi (that question is open, [E142]).

## 5. Behavior and concurrency

**Startup:** import rclpy lazily → open link + `flock` (failure = terminal
exit [E133]) → `HELLO` (major mismatch = refuse to start [E127]) → read live
config, apply B6 raise if needed → publish loop. **Teardown (normal):**
restore B6-saved value under the ownership check [E135] → `SET_MODE` untouched
(no mode policy: the bridge never commands motion on its own) → release.

**Steady state:** telemetry mapper publishes at MCU-reported rates (never
requests above caps); `cmd_vel` forwarded while `LINK_UP`; relay socket
serves console frames.

**Failure paths (all converge on the one stale state):**

| Trigger | Immediate action | Recovery |
|---|---|---|
| 500 ms telemetry silence | zero `cmd_vel` once, stop `odom`, `status.stale=true` ≥ 1 Hz, ignore `cmd_vel` [E136] | backoff reconnect; re-`flock`/`HELLO`/B6; board lands IDLE; no replay [E134] |
| Silent STATUS with live ACKs | re-raise `telem.status_hz ≥ 1` **before** declaring loss (muted heartbeat ≠ dead link, B6) | — |
| Loop deadline violation (200 ms) | same fail-safe as link loss; resume only via recovery path [E137] | as above |
| `/emergency_stop` rising edge | `ESTOP` on the link immediately (control outranks telemetry, R9); never auto-clears [E108] | operator `ESTOP_CLEAR` via CLI |
| Bridge SIGKILL | raised live telemetry rate persists (accepted, [E135]); MCU watchdogs land the board safe independently | next bridge session re-applies B6 |

**Concurrency:** one executor thread services ROS callbacks and the link
client; the deadline check rides the next iteration (a stalled loop cannot
time itself — C15 design). No `cmd_vel` buffering exists anywhere in the
bridge, structurally enforcing the no-replay rule [E134].

## 6. Error and safety handling

- The bridge is safety layer **L1** and nothing below it is its concern:
  board-side L2–L6 are the MCU's ([mcu-firmware.md](mcu-firmware.md) §6).
  The bridge's duty is honest reporting, not compensation: verbatim fault-bit
  mapping, stale flag on any doubt, zero-once then ignore [E136].
- **Never filters**: `estop_latched`, `nvm_error`, `fw_fault`,
  `cmd_timeout_active` pass through to `Status.flags` unchanged — a subscriber
  sees exactly what the board believes (plan §7.1).
- **No replay, ever**: no buffered `cmd_vel` exists; reconnect lands the board
  in IDLE via §2.2 handover [E134].
- **Terminal flock failure** prevents split-brain link ownership [E133].
- **Evidence class:** all bridge behavior above is verified in sim inside the
  `ros:humble` image (contract tests T1–T10, plan §7.1) — that is
  **simulated evidence**; it closes M3 markers only. On-target link behavior
  (USB CDC timing, real disconnects) is **F4-gated** [E126], [E139].

## 7. Resource constraints

| Constraint | Value / rule | Source |
|---|---|---|
| Runtime | ROS 2 Humble, Python ≥ 3.10 (image Python, A7 [E107]); `rclpy` lazy — CLI works ROS-free (D5/D11) | plan D5, D11 |
| Loop budget | 200 ms non-configurable deadline (C15 [E137]); telemetry relay droppable, control/ACK never | plan §7.1 |
| Flow control | MCU caps (STATUS ≤ 50 Hz, ODOM ≤ 100 Hz) are the serial flow control; bridge never requests more | plan §7.1 |
| QoS | exactly the frozen table [E113]; `odom`/`status` keep-last(1) bounds queue latency to one sample | plan §7.1 |
| Artifacts | `arlobot_msgs` built into the bridge image only; dist stays ROS-free | plan §7.1 |
| Deployment | Option B baseline: single host, USB, wired ROS [E141]; nothing may assume WiFi until the A decision (criteria in [ADR-0025](../adr/0025-robot-deployment-topology.md)) | ADR-0025 |

## 8. Verification

**Simulated / CI (closes M3 code-complete markers only):**
- Bridge contract tests **T1–T10** (plan §7.1, C14–C16) run inside the
  `ros:humble` Docker image against the sim (D11): QoS conformance, ESTOP
  edge rules, kill-sim stale path, B6 raise/restore/SIGKILL/concurrent-change,
  second-bridge terminal exit, reconnect no-replay, 250 ms stall self-zero,
  telemetry-flood conformance [E138].
- Compose smoke: ROS `cmd_vel` → sim odom moves (B3).
- pytest bridge tests skip cleanly without rclpy (plan §2) so the ROS-free
  dist stays testable anywhere.
- All under `tools/ci.sh` [E120]; bridge image build is part of the gate.

**Hardware-gated (F4):** real USB CDC link behavior (unplug/replug timing,
CDC buffering under load), and — if Option A is chosen — WiFi control-path
measurements against the frozen timers. No simulated evidence closes these
[E139]; the F4 rig follows ADR-0025 (off-board host assumed [E141]).

## 9. Unresolved decisions

| # | Open point | Status / gate |
|---|---|---|
| D1 | Onboard-SBC deployment (where the bridge runs on the robot): power/boot order, WiFi control-path acceptability, imaging ownership | **U** — explicitly re-deferred to the F4 timeframe (2026-12-22, ADR-0025 addendum) with named criteria unchanged [E142] |
| D2 | ROS-side discovery/QoS behavior across WiFi (if Option A): DDS discovery storms, `status` ≥ 1 Hz liveness over lossy radio | **U** — rides D1 (re-deferred to F4 per ADR-0025 addendum); frozen QoS assumed wired |
| D3 | `arlobot_msgs` release/versioning story outside the Docker image (e.g. users building their own ROS workspace) | **A** — image-only build is the frozen v0 scope; revisit if external consumers appear |
| D4 | Bridge-side rate limiting of `cmd_vel` inbound (currently: forward everything, MCU clamps) | design choice, not frozen — keep as-is unless T10-class evidence shows inbound flooding matters |
| D5 | Multi-robot namespacing (one bridge per robot on a shared ROS graph) | **U** — out of v0 scope; revisit at fleet scale |

Everything not listed above is frozen: this document cites spec sections and
restates no table; conflicts resolve in favor of [`../specs/`](../specs/)
(ADR-0016).
