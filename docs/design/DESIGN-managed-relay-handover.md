# Proposed design: managed relay control handover

**Status:** shelved proposal and prototype; not implemented or approved for
hardware use. Revisit after TUI, host, and MCU integration progresses
(`arlobot-fla`; related feature `arlobot-a4u.11`).
**Scope:** bridge-managed control and `arlo-tui`; CLI migration is deferred.
This proposal changes the existing session-blind relay contract and requires
an explicit protocol/design decision before implementation.

## 1. What we are building

An operator can observe a bridge-connected robot in the TUI and deliberately
request control without assuming that a repeated `HELLO` alone excludes other
command sources. The bridge arbitrates control among ROS and managed clients,
and is the only component that sends commands to the MCU.

The current raw relay forwards each client's bytes to one link and broadcasts
the responses ([relay.py](../../host/src/arlobot/bridge/relay.py)).
The bridge also forwards ROS commands independently
([supervisor.py](../../host/src/arlobot/bridge/supervisor.py)).
The firmware's single-client entry point attributes frames to the current
client ([session.h](../../firmware/core/session.h)); the raw relay does not
provide a client identity to that entry point. Thus a repeated `HELLO`
forces IDLE but does not, by itself, prevent another relay or ROS source from
subsequently sending a command.

### MVP and boundaries

- Add a separate, loopback-only managed endpoint. Operators explicitly select
  either managed or legacy raw mode for a bridge instance; both endpoints
  must never be active against the same link. Keep legacy mode as the default.
- Support observation and explicit TUI control acquisition. Managed CLI
  support, remote access, and authentication are follow-up work.
- Keep the MCU wire protocol and direct simulator connection unchanged unless
  design validation proves a change necessary. Amend the host relay contract
  in [protocol §2](../specs/arlobot-protocol-v0.md) before shipping.
- The legacy mode remains session-blind and **does not provide exclusive
  control**. A managed client must reject a legacy endpoint, not silently
  downgrade.

## 2. User experience

1. Start the bridge in managed mode and open the TUI against its managed
   endpoint. The TUI starts as an observer and displays the owner, link state,
   and whether IDLE has been observed. Connecting does not send `HELLO`.
2. The operator chooses **Take control** and confirms that the current
   controller will be interrupted and the board commanded to IDLE. Cancelling
   has no effect. The bridge serializes the transfer; the UI shows pending,
   success, or a specific failure and never reports control prematurely.
3. Only after the bridge grants control may the TUI arm or drive. The TUI
   continues to require its existing arm and DRIVE actions. Loss of control
   clears arm, DRIVE, held keys, and queued motion.
4. An explicit release, client disconnect, bridge restart, or link loss
   leaves control unassigned. Neither ROS nor another client automatically
   regains it. A new acquisition is deliberate and confirmed; ROS needs an
   explicit operator-facing acquisition path even when no TUI is connected.
5. ESTOP remains available from ROS and managed clients regardless of ownership.
   ESTOP does not grant ownership or clear a latch. A lost link is displayed
   as unknown/stale; the UI must not claim that motors have stopped merely
   because it requested IDLE or ESTOP.

## 3. Technical design

### Control boundary

In managed mode, the bridge is the sole MCU session and sequence-number owner.
The managed endpoint uses a versioned, bounded message protocol, not a raw
frame tunnel. It exposes observation, acquisition/release, and explicitly
classified command requests; each response is correlated to its originating
request and connection. Telemetry may be broadcast independently. The final
message schema, transport framing, maximum sizes, error codes, and version
negotiation remain implementation-design work, not a frozen contract here.

The bridge gates **all** command sources, including ROS `cmd_vel`, against
the same authoritative owner state. An observer or former owner cannot send
motion, mode, configuration, calibration, or other ordinary commands.
Unrecognized commands fail closed. Emergency-stop requests are the explicit
ownership-independent exception. Outstanding requests and motion slots must
be invalidated on ownership changes; a stale queued request must never become
valid merely because its sender later reacquires control.

One bridge-owned execution path serializes MCU commands and routes their
results only to the requester. It must preserve the MCU's window-1,
ACK/retry, and slow-command requirements and the bridge's liveness,
telemetry-floor, and ROS contracts. A control transfer waits for an in-flight
operation to finish or fail; it must not interrupt an NVRAM commit. ESTOP
handling and the existing 200 ms loop deadline need explicit scheduling
analysis: no timing guarantee is assumed from this proposal.

### Transfer and failure invariants

- Atomically freeze ordinary commands from the previous owner, discard pending
  velocity, and reject new ordinary commands while a transfer is pending.
- A confirmed acquisition triggers the bridge-owned repeated `HELLO`. A
  successful handshake has the existing §2.2 effects: IDLE is forced and
  safety latches survive. A failed or uncertain handshake does not grant
  ownership.
- Grant only after observing fresh post-handover `STATUS` reporting IDLE. The
  implementation must establish that an old buffered status cannot satisfy
  this condition; if freshness or the result is uncertain, fail closed with
  no owner. No software observation establishes physical relay state.
- On loss, disconnect, release, transfer failure, or bridge restart, revoke
  ownership, invalidate pending work, and do not replay motion. When the link
  is available, attempt a bounded transition to IDLE; on failure or link loss
  report the state as unknown. Do not promise a physical stop.
- Reconnect follows the existing bridge `HELLO` and telemetry-floor rules but
  does not restore an owner or replay commands. A new acquisition is required.
- Bind the managed endpoint to loopback only. Loopback does not authenticate
  local users: this MVP assumes trusted local users and does not provide
  authorization against a hostile local process.

### Prototype

Before committing to the managed message schema, prototype a ROS-free bridge
broker with two simulated clients and a fake MCU transport. Exercise competing
acquisitions, an in-flight slow command, link loss, and ESTOP while checking
that only a current owner can dispatch ordinary commands. The prototype is
for discovering scheduling and interface constraints, not evidence of
hardware safety.

The isolated model in
[`host/tests/managed_relay_prototype.py`](../../host/tests/managed_relay_prototype.py)
and its [scenarios](../../host/tests/test_managed_relay_prototype.py) exercise
these transitions, including one HELLO/STATUS exchange using the existing
fake transport and `LinkClient`. It is not connected to the bridge or TUI.
It assumes ordered delivery of MCU events and has no timing, real sockets,
or physical-device model; it does not establish that a buffered STATUS is
fresh. The model also demonstrates that an ESTOP queued behind an in-flight
slow request must wait for that request: the current synchronous
`LinkClient` cannot be assumed to meet the bridge deadline while waiting.
Proving an appropriate preemption/scheduling design and STATUS freshness
against the real wire remains a prerequisite to implementation.

The prototype has no live endpoint and does not model real socket scheduling,
timeouts, a physical stop, or a full MCU protocol exchange. Its eight focused
scenarios passed with:

```bash
./tools/make.sh test-pytest host/tests/test_managed_relay_prototype.py
```

The full `./tools/make.sh ci` gate also passed; ten infrastructure-dependent
tests, the Docker gate, and Beads lint were skipped. These results validate
the isolated model and existing gate behavior, not managed relay safety.
Before resuming, resolve the ESTOP response requirement and scheduling,
demonstrate STATUS freshness over a faithful transport, and review the
timeout, disconnect, correlation, and no-replay cases in `arlobot-fla`.

## 4. Testing and security

- Unit tests: owner-state transitions, explicit confirmation/cancellation,
  request correlation, stale-generation rejection, command classification,
  bounded queues, and fail-closed invalid inputs.
- Integration tests: managed TUI, competing clients and ROS commands,
  transfer during motion, concurrent ESTOP, disconnect at each transfer
  stage, stale/buffered status, slow command completion, reconnect, and no
  motion replay. Exercise both simulator and fake-transport failure paths.
- Regression tests: legacy raw mode remains unchanged when selected, the
  managed and raw listeners cannot coexist, direct simulator TUI operation
  remains unchanged, and ROS bridge contracts and deadline tests still pass.
- Verify that managed client/endpoint version mismatches fail explicitly and
  cannot fall back to raw mode. Review local trust assumptions and malformed
  input handling before enabling managed mode. Security review and timing
  analysis are required before rollout; neither substitutes for hardware
  validation.
- Simulation proves neither real motor behavior nor independent stop
  mechanisms. Existing F4 hardware and crewed-use restrictions remain in force.

## 5. Work plan and definition of done

Risks first: MCU command/reply correlation and scheduling; transfer versus
slow commits and ESTOP; ROS ownership and operator recovery; accidental
legacy/managed coexistence; stale status mistaken for a post-transfer result.
If any invariant cannot be demonstrated, do not enable managed motion:
retain the existing legacy mode and report the limitation.

1. Prototype the broker and resolve timing and post-`HELLO` status freshness.
2. Approve an ADR and protocol/bridge design amendment for mutually exclusive
   raw and managed modes, including managed message and failure contracts.
3. Implement and test bridge arbitration and the explicit ROS acquisition
   path; retain legacy mode as the default.
4. Implement managed TUI observation, confirmation, ownership-loss handling,
   and documentation. Run the targeted suites, then the full project gate.

Done means the selected mode and ownership are visible; all command sources
obey the same arbitration; transfers and failures meet the invariants above;
the listed regressions pass; and the protocol change and operational
limitations are documented. Hardware claims remain separately gated.

**Estimate:** not yet reliable. Reserve explicit contingency for the
prototype, protocol review, and scheduling failures; estimate after the
prototype establishes whether existing bridge deadlines are achievable.

## 6. Ripple effects

Update the protocol specification, bridge and host-link designs, ADR index,
TUI and bridge usage documentation, configuration examples, and relevant
tests when the contract is approved and implemented. Communicate that managed
mode requires updated clients and that legacy mode remains non-exclusive.
No database migration or external commercial integration is identified.

## 7. Broader context and deferred work

Managed mode is opt-in and localhost-only, so it does not solve untrusted
local access or legacy raw-mode contention. Physical safety remains governed
by the existing hardware gates. Deferred: managed `arlo` CLI support, remote
authenticated access, richer observer permissions, and any change to the MCU
wire format. Budget and delivery date have not been specified.

Routing for implementation is deferred: domain modeling and pattern choices,
protocol and error handling, unit/integration testing, security review,
rollout, and detailed estimation must be addressed with their owner skills
when the corresponding work starts. No diagram or schema migration is
required by this proposal.
