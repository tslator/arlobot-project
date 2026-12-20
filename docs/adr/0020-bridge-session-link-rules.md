# ADR-0020 — Protocol amendment v0.6 + plan amendment C14: bridge session/link rules and the frozen ROS bridge contract

**Status:** Accepted (2026-12-20)
**Source:** independent architecture review of 2026-12-20 ("Bridge integration
details are not fully pinned") · [arlobot-protocol-v0 §2, §3.2](../specs/arlobot-protocol-v0.md)
· [repo-plan-v0 §7.1](../specs/repo-plan-v0.md) · evidence rows
[E113], [E133]–[E136](../architecture/arlo-evidence.md) · change process
[ADR-0016](0016-spec-change-process.md)

## Context

The review found five bridge-side gaps: (1) ROS topic types and QoS profiles not
pinned; (2) bridge behavior when the MCU reports stale/invalid status;
(3) restoration of configuration after session teardown; (4) port-ownership
failures and reconnect behavior; (5) QoS/liveness behavior under overload.

Adjudication against the frozen docs: item 3 is already pinned for **normal**
teardown by B6 (protocol §3.2: live `CFG_SET` raise, restore on teardown,
never `CFG_SAVE`) — only abnormal teardown and concurrent modification were
open. Item 1's QoS half was already tracked as assumption **E113** with a
resolution path; its types half was real — only topic *names* were spec'd
(plan §7 B2), and the `status` topic's message type was never stated at all.
Items 2, 4, and 5 were genuine unspecified areas.

Left open, each gap invites bridge implementations that disagree about
failures — the exact area where a wrong guess is a safety or interoperability
bug (a bridge that replays buffered `cmd_vel` after reconnect, or clobbers
another client's telemetry config on teardown).

## Decision

Two amendments, split by which side of the link each rule belongs to.

**Protocol amendment v0.6** (host-side session rules with MCU-visible
consequences; no framing, message, key, or error-code change):

1. **`flock` acquisition failure is terminal** (§2): the bridge exits
   immediately, non-zero exit code, "port busy — use --via-bridge" diagnostic.
   No silent retry loop.
2. **B6 teardown edge cases** (§3.2): abnormal teardown leaves the raised live
   `telem.status_hz ≥ 1` until board reset — accepted (harmless, never
   persisted; the next session re-reads and re-applies B6). Restore-on-teardown
   writes back the saved previous value **only if** the live value still equals
   what the bridge set; a third-party change is left untouched and logged.
3. **Reconnect policy** (§3.2): transport loss is observed identically to link
   loss (zero `cmd_vel` + status stale), then bounded backoff 0.5 s → 1 s → 2 s,
   cap 5 s. On return: re-`flock`, re-`HELLO` (§2.2 forces IDLE — the safe
   landing state), re-apply B6. No session resumption, no `cmd_vel` replay.
4. **§8 conformance hook**: host suite must cover the teardown edge cases and
   reconnect policy via plan §7.1 tests T4–T6, T8.

**Repo-plan amendment C14** (host-only ROS contract; new §7.1, B2 acceptance):

5. **Frozen ROS topic contract table** — names, message types, and QoS per
   direction: `cmd_vel` (`geometry_msgs/Twist`, subscribe, reliable
   keep-last(10)); `odom` (`nav_msgs/Odometry`, publish, reliable
   keep-last(1)); `status` (new minimal `ros/arlobot_msgs/Status`: `u16 flags,
   u16 packet_number, u32 t_ms, bool stale`, publish, reliable keep-last(1),
   ≥1 Hz); `/emergency_stop` (`std_msgs/Bool`, subscribe, reliable
   keep-last(1), rising edge only).
6. **Stale/invalid status representation**: on link loss the bridge stops
   publishing `odom`, keeps publishing `status` at ≥1 Hz with `stale=true`,
   zeroes `cmd_vel` once and ignores input until the link returns; STATUS
   fault bits (`estop_latched`, `nvm_error`, `fw_fault`, `cmd_timeout_active`)
   map verbatim onto `Status.flags` — the bridge never filters or reinterprets
   them.
7. **Overload/liveness rule**: MCU-side telemetry caps are the serial flow
   control; control/ACK traffic outranks telemetry relay; `odom` keep-last(1)
   bounds ROS queue latency to one sample; if the bridge's own loop misses its
   deadline it zeroes `cmd_vel` and marks stale (fail-safe, same observable
   state as link loss).
8. **Bridge contract test T1–T8** folded into B2 acceptance (runs inside
   `ros:humble` against the sim), consolidating the existing B6 test
   requirement, B2/B3 smokes, and the ROS-side mirror of safety §9 S12.

## Consequences

- [E113] is promoted from assumption (A) to spec fact (F) — with its wording
  corrected (types were **not** previously spec'd, only names); new rows
  [E133]–[E136] record the pinned rules. The architecture views are updated in
  this change set per ADR-0016 rule 4.
- New build artifact: `ros/arlobot_msgs/` (minimal ament_cmake message
  package, built into the bridge Docker image). The Python `arlobot` dist
  stays ROS-free (rclpy remains lazy in `arlobot/bridge/`); the message
  package is only imported by the bridge node.
- Behavior to flag for operators: after a link drop the board is guaranteed to
  be in IDLE when the bridge reconnects (§2.2 handover) — motion never resumes
  automatically. This was already implied by link-loss zeroing; v0.6 makes the
  full reconnect path explicit and testable.
- No MCU-side code change: every v0.6 rule is host-side and rides on already
  frozen semantics (repeated `HELLO`, live `CFG_SET`, the 500 ms detector).
  `protocol/spec.yaml` re-derives with only the §3.2 notes and the §8
  conformance item; codecs are unaffected.
