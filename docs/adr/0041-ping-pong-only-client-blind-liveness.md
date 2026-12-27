# ADR-0041 — PING is PONG-only; RAW-watchdog liveness is client-blind

**Status:** Accepted (2026-12-27)
**Related:** [ADR-0016](0016-spec-change-process.md) (stamped-amendment process) ·
arlobot-protocol-v0 **Amendment v0.9** (§3.1, §3.2, §3.4, §4, §5.2) ·
[ADR-0038](0038-raw-motor-clamp-policy.md) (v0.7: decode-gated watchdog feeding —
the precedent this ADR extends to the `PING` half of the liveness source) ·
beads: arlobot-hyy (parent epic), arlobot-hyy.1 (owner decision, verified
evidence record), arlobot-hyy.2 (this amendment), arlobot-hyy.3 (spec.yaml
re-derivation: `PING` `acked: false`), arlobot-my8.3 (PING payload validation,
closed), arlobot-my8.4 (sim liveness routing fix)

Numbering note: ADR-0030/0031 were reserved by arlobot-e3z/54n work and
honored. At execution time of this change, ADR files exist through **0040**;
this ADR takes the next free number, **0041**.

## Context

The spec chain implied `PING` was ACKed: §3.4 read "ACKed: all System (except
ACK/NACK/PONG)", which subsumes `PING` (0x03), and §3.1 stated flatly that
"the host must receive `ACK`/`NACK` before sending the next command" with no
carve-outs. But **every in-repo implementation has always answered `PING`
with `PONG` only** — the C session core (`firmware/core/session.c`) replies
`PONG` on a decodable body and `NACK(BAD_PAYLOAD)` on a malformed one, and
the host library and C simulator are PONG-only. No implementation ever
emitted an `ACK` for a `PING`.

The same amendment was forced by §3.2 making `PING` a RAW-watchdog liveness
source while leaving *whose* `PING` counts unspecified:

- `PING` is answered **before** the C7 controlling-client gate (the session
  handles it ahead of the pre-`HELLO` and controlling-client checks, since
  §2 requires `PING` to work pre-`HELLO` and as link liveness).
- The bridge relay is a hard session-blind byte pump
  (`host/src/arlobot/bridge/relay.py`): it never parses, filters, or
  re-frames in either direction (design §3 coupling rule), so the one
  component that could know which TCP client forwarded a frame is forbidden
  from looking.
- Frames carry no client identity on the wire (protocol §1.2 envelope is
  `msg_id | seq | body | crc16`); the board distinguishes clients only via
  end-to-end `HELLO` (C7).

The owner adjudicated **CLIENT-BLIND** on 2026-12-25 (bead arlobot-hyy.1,
evidence verified against current code 2026-12-26): any valid (decodable)
`PING` refreshes the RAW watchdog, regardless of which client sent it.

## Decision

### 1. §3.4: PING is never ACKed (PONG-only)

`PING` moves to the never-ACKed set: it is answered by `PONG` (§4), never by
`ACK`. The malformed-`PING` `NACK(BAD_PAYLOAD)` stays as an **error-rejection
exception**, not a command ACK — §3.3 already permits error NACKs for
never-ACKed classes (same pattern as `FAULT_GET`'s `NACK(UNKNOWN_MSG)` and
the v0.7 silent-drop note for `RAW_MOTOR`). `HELLO` **remains** in the ACKed
System set: its reliable-reply obligation is discharged by the dedicated
`HELLO_ACK` response frame — the reply is not an `ACK` frame, but the
command is reliably answered and the window slot is freed (§2.2).

### 2. §3.1: explicit window carve-outs

The flat window-1 sentence is qualified by carve-outs: `HELLO` is answered by
`HELLO_ACK` (frees the slot; a repeated `HELLO` frees any command in flight
per §2.2); `PING` is window-exempt and answered by `PONG`; `RAW_MOTOR` is
window-exempt (B2, already stamped 2026-12-20).

### 3. §3.2/§5.2: RAW-watchdog liveness is client-blind

Any decodable `PING` (or `RAW_MOTOR`) arriving while the session is **READY**
and RAW has **not expired** refreshes the watchdog, regardless of which
client sent it. Precisely scoped so it cannot be read as "PING refreshes in
any state":

- a malformed `PING` is `NACK(BAD_PAYLOAD)` by the session and **never**
  feeds the watchdog (my8.3: the modectl branch validates the payload);
- a pre-`HELLO` `PING` is `PONG`ed but **never** feeds the watchdog (RAW
  cannot exist pre-`HELLO`);
- feeding is synchronous at frame arrival (not tick-polled).

**Rationale (from the hyy.1 decision record):**

- Deployment reality: exactly one client is connected at a time (local
  TUI/console and calibration locally, then the ROS2 bridge). Multi-client
  contention is not a real operating mode.
- Per-frame client attribution is architecturally impossible on the wire:
  frames carry no client identity; the board distinguishes clients only via
  end-to-end `HELLO` (C7); the relay byte pump forbids the one component
  that could know from parsing (hard coupling rule).

**Timing granularity:** the MCU stamps liveness at frame arrival from the
last control-tick timestamp, so observable expiry granularity is the 20 ms
control tick — a 200 ms expiry is detected on the first tick at or after the
deadline. The 200 ms window is the frozen default of `tmo.raw_watchdog_ms`
(§7, ROM bounds [50, 500] ms); the shipped MCU watchdog applies the
compile-time constant 200 ms, and the config key is an integrator override
that the shipped watchdog tick does not read.

## Rejected alternatives

- **CONTROLLER-ONLY refresh** (only the controlling client's `PING`
  refreshes): safest reading of C7 intent, but unimplementable through the
  relay path — the board cannot tell whose `PING` it is; enforcing it in the
  bridge would duplicate the session layer and break the session-blind
  coupling rule. Rejected on architectural grounds.
- **Per-frame client identity on the wire**: makes controller-only gating
  possible but is a protocol-major change far beyond this fix. Deferred
  indefinitely.
- **Tick-polled session liveness counter** (`ping_liveness` getter, modectl
  reads the delta at tick): loses arrival ordering — `PING` → repeated-`HELLO`
  handover → RAW re-entry before the next tick misattributes the refresh; a
  199 ms `PING` processed at the 210 ms tick refreshes post-deadline. The
  mechanism must be synchronous at frame arrival (see arlobot-my8.4).
  Rejected.

## Consequences

- **Residual hazard (stated, not hidden).** A third party able to inject
  `PING`s onto the link can sustain the last RAW PWM past the 200 ms window
  without commanding anything. Accepted under the single-client deployment
  model. Mitigations that remain: (a) the L1 bridge link-loss detector
  (500 ms) zeroes `cmd_vel` host-side; (b) any client escalating to
  `HELLO`-for-control triggers the §2.2 forced-IDLE handover.
- **Compatibility is scoped to in-repo implementations only.** The host
  library and the C simulator are PONG-only, and this amendment codifies
  what they already do; `psoc_main.c` is a placeholder, so **no shipped-
  hardware claim is made**. No third-party implementations exist.
- **Version bump: explicitly not required.** §2.1 pins `major` to
  incompatible framing/semantics changes. This amendment changes no wire
  behavior of any existing implementation — it corrects the document to
  match the always-implemented PONG-only reply and pins previously
  unspecified liveness scope. It lands as a semantic correction within v0
  (precedent: v0.2/v0.4/v0.7/v0.8), not a major bump. `protocol/spec.yaml`
  is re-derived from the amended doc afterward (arlobot-hyy.3, `PING`
  `acked: false`) — never the reverse (ADR-0016).
- Derived docs updated in the same change set (ADR-0016 §4):
  `docs/architecture/arlo-protocols.md` (window bullet, ACK-scope bullet,
  RAW-watchdog row), `arlo-runtime.md` (RAW-watchdog row), `arlo-safety.md`
  (L3 row), `arlo-evidence.md` (E18, E19, E46, E93), and the ADR index in
  `docs/README.md`.
- Follow-up beads: arlobot-hyy.3 (spec.yaml re-derivation + regenerated
  DESIGN.md/codecs/vectors), arlobot-hyy.7 (relay-latency tool fake board →
  PONG-only), arlobot-hyy.8 (host stale-ACKed-PING commentary cleanup),
  arlobot-my8.4 (sim liveness routing at frame arrival).
