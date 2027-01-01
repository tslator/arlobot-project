> **Provenance** — Kind: `frozen-spec` · Imported 2026-12-20 from the planning workspace
> (`/app/.opencode/plan/arlobot-protocol-v0.md`) into this repository as the source of truth.
> Change rule: this document is edited only through a stamped amendment recorded here
> and as an ADR in [`../adr/`](../adr/) — see [ADR-0016](../adr/0016-spec-change-process.md).
> Set index: [docs/README.md](../README.md).

# ArloBot Link Protocol — v0 (Frozen)

**Status:** frozen design, agreed 2026-12-19 across four review rounds.
**Amendment v0.1 (2026-12-19):** additive timeout clarification only — extended ACK
timeout (500 ms) for `CFG_SAVE`/`CAL_WRITE_TABLE`, driven by the PSoC 5LP datasheet
row-write budget (see `nvram-blob-v0.md` §4). No framing, message, or semantics change.
**Amendment v0.2 (2026-12-20):** safety surface — STATUS flags bit9
(`fw_fault`), new 0x5x-class messages 0x50 `FAULT` / 0x51 `FAULT_GET` with event-driven
send policy, error code 11 (`FW_FAULT`), driven by `safety-v0.md` §5; plus one semantic
correction — `ESTOP` (0x12) is accepted in **all** modes including IDLE (§5.2;
`safety-v0.md` §8: `ESTOP` in IDLE latches), so `NACK(WRONG_MODE)` never applies to
`ESTOP`; plus MCU-side `HELLO` version-mismatch behavior — `NACK(VERSION_MISMATCH)`
(err 9) on major mismatch, minor mismatch never rejects (§2, §2.1). No framing or key
changes. **P0 body stamp (2026-12-20):** every v0.2 item above is now carried in the
doc body — §3.4 (ACK scope covers the 0x5 class), §4 (0x5 `FAULT` class assigned),
§5.1 (flags bit9), §5.2 (`NACK(FW_FAULT)` mode-entry block), §5.3 (err 11). No
header-only v0.2 items remain.
**Amendment v0.3 (2026-12-20):** additive parameter pinning only — the unspecified
"CRC16-CCITT" is pinned to **CRC-16/CCITT-FALSE** (poly 0x1021, init 0xFFFF, refin
false, refout false, xorout 0x0000) with a known-answer test in new §1.4; §6 and
`nvram-blob-v0.md` §3 reference it. No framing or semantics change for codecs already
using this variant.
**Amendment v0.4 (2026-12-20):** semantic clarification — pins the previously
unspecified session-state reset semantics of a repeated `HELLO` in new §2.2. Control
transfer was already spec'd (§2, C7); what a repeated `HELLO` *also* resets was not.
Ruled: a successful repeated `HELLO` forces IDLE (zero PWM, relay off), disarms the
RAW watchdog, frees the window-1 command slot, and flushes a partially received frame;
safety latches (`estop_latched`, latched `fw_fault`, `nvm_error`), live config
(including `telem.*`), NVRAM contents, and in-flight NVRAM commits are **not**
affected; a failed `HELLO` changes nothing. No framing, message, key, or error-code
changes. Driven by independent architecture review of 2026-12-20; see
[ADR-0018](../adr/0018-repeated-hello-reset-semantics.md).
**Amendment v0.5 (2026-12-20):** additive — new §4.1 *Odometry model (frozen)*:
encoder model and sign conventions, forward (cps → chassis) and inverse
(chassis → cps) differential-drive conversions, fixed-`dt` (20 ms) midpoint
integration, and float32 arithmetic/parity tolerance for the `ODOM`/`ENCODERS`
semantics. Formulas only — no golden numeric test vectors in the spec (explicit
decision; vectors live in the test suite). No framing, message, key, or
error-code changes. Driven by independent architecture review of 2026-12-20; see
[ADR-0019](../adr/0019-odom-model-frozen-midpoint.md).
**Amendment v0.6 (2026-12-20):** additive — bridge session/link rules on the
host side of the link, previously unspecified: `flock` acquisition failure at
bridge startup is terminal (§2); link-loss **reconnect policy** — zero + stale,
bounded backoff, re-`flock` + re-`HELLO` + B6 re-application, no replay (§3.2);
and B6 **teardown edge cases** — abnormal teardown persists the raised live
`telem.status_hz` until board reset (accepted; next session re-applies), and
restore-on-teardown carries a concurrent-modification guard (§3.2). No framing,
message, key, or error-code changes; MCU-side behavior is untouched — repeated-
`HELLO` semantics of §2.2 already make the reconnect landing safe. Driven by
independent architecture review of 2026-12-20; see
[ADR-0020](../adr/0020-bridge-session-link-rules.md).
**Amendment v0.7 (2026-12-26):** semantic clarification — pins the previously
unspecified MCU-side validation policy for `RAW_MOTOR` (0x34) and the payload
requirements for RAW-watchdog feeding (§3.2, §3.4, §4, §5.2). Ruled: **CLAMP** —
a `RAW_MOTOR` offset outside the ±500 µs RAW band saturates to the bound at
ingest, and the clamped frame is then applied like any valid frame: it refreshes
the RAW watchdog and energizes on nonzero clamped PWM (a saturated ±32767 µs
request still energizes — accepted, consistent with `CMD_VEL` clamping and PID
output saturation, §5.2). A malformed (undecodable) `RAW_MOTOR` body is dropped
silently — no reply of any kind (B2 keeps `RAW_MOTOR` ACK-exempt, §3.4), no
watchdog feed, no energize. A `PING` refreshes the RAW watchdog only when its
payload decodes (§3.2). The B2 exemption covers ACK scope and the §3.1 window
only — pre-`HELLO` `RAW_MOTOR` is still `NACK(NOT_READY)` per §2. No framing,
message, key, or error-code changes. Driven by the owner RAW_MOTOR
validation-policy decision of 2026-12-26 (beads arlobot-my8.1/my8.5);
implemented in `firmware/core/modectl.c` and `firmware/core/session.c`.
**Amendment v0.8 (2026-12-26):** semantic clarification — pins the previously
implicit `CMD_VEL` (0x10) NACK ordering: the MCU-side **non-finite payload
check (NaN/inf, `safety-v0.md` §7) runs before the PID mode gate**, so a
decodable non-finite `CMD_VEL` yields `NACK(BAD_PAYLOAD)` in **every** mode
(never `WRONG_MODE`), while an undecodable body outside PID keeps
`NACK(WRONG_MODE)` per the §5.2 mode rules (§4, §5.2; `safety-v0.md`
Amendment C22). Only non-finite rejections count in `cmd_reject_count` —
malformed bodies never do (§4, 0x50 `FAULT`). No framing, message, key, or
error-code changes. Driven by the `CMD_VEL` guard-precedence adjudication
(beads arlobot-ev2); the sim already implements this ordering
(`firmware/adapters/sim/main.c`), and moving the guard into the core command
path is tracked as follow-up work.
**Amendment v0.9 (2026-12-27):** semantic correction — the `PING` (0x03)
response scope and the RAW-watchdog liveness source were left ambiguous by
the spec chain and are now pinned (§3.1, §3.2, §3.4, §4, §5.2). No additive
items. Ruled: **(1)** `PING` is **never ACKed** — it is answered by `PONG`
(§4), never by `ACK`; a malformed `PING` body is still `NACK(BAD_PAYLOAD)` —
an error-rejection exception, not a command ACK (§3.3 already permits error
NACKs for never-ACKed classes). **(2)** The §3.1 window-1 rule gains explicit
carve-outs: `HELLO` is answered by the dedicated `HELLO_ACK` response frame
(not an `ACK` frame), which frees the window slot (§2.2); `PING` is
window-exempt and answered by `PONG`; the `RAW_MOTOR` exemption is already
stamped by B2. `HELLO` remains in the ACKed System set — its reliable-reply
obligation is discharged by `HELLO_ACK`. **(3)** The RAW-watchdog liveness
source is **client-blind**: any decodable `PING` arriving while the session
is READY and RAW has not expired refreshes the watchdog regardless of which
client sent it — frames carry no client identity (§1.2) and the bridge relay
is session-blind by design (§2); a malformed `PING` never feeds it, and a
pre-`HELLO` `PING` is `PONG`ed but never feeds it. Expiry is stamped at frame
arrival and observable at control-tick granularity (§3.2). No framing,
message, key, or error-code changes. Driven by the owner PING-liveness
adjudication of 2026-12-25 (beads arlobot-hyy.1/hyy.2); see
[ADR-0041](../adr/0041-ping-pong-only-client-blind-liveness.md).
**Amendment v0.10 (2026-12-31):** semantic correction — the §6 empty-table
(`n = 0`) identity-fallback **slope** is pinned. The previously stated "linear
identity mapping" was implemented as `pwm = 1500 + cps` (1 µs per cps), which
saturates at the 2000 µs full-throttle end at only 500 cps — ~12 % of nominal
full scale — so an uncalibrated robot presents a plant gain ~8–9× hotter than
the calibrated design and PID gains tuned against a captured table can
oscillate on it. Ruled: the fallback maps **nominal full-scale wheel cps** to
the ±500 µs band edges — `pwm = 1500 + round(500·|cps| / 4100)` with the
command sign applied on output, clamped to [1000, 2000] µs. 4100 cps is the
nominal full scale at the frozen §7 defaults (kin.cpr 2000, kin.wheel_radius
0.0775 m, lim.v_max 1.0 m/s → v_max·cpr / (2π·r) ≈ 4107, rounded to ~4100 per
cal-capture §3). Mirror symmetry `pwm(+m) + pwm(−m) = 3000` is preserved. No
framing, message, key, or error-code changes. Driven by the caltab
fallback-slope fix (beads arlobot-tfc4); see
[ADR-0046](../adr/0046-caltab-identity-fallback-slope.md).
**Amendment v0.11 (2026-12-31):** semantic clarification — pins the §6
`pwm(0)` meaning. The mirror-reverse lookup clamps magnitudes at or below
the first stored cps to the first stored pwm, so a commanded **0 cps**
outputs the stored anchor `pwm_us[0] = pwm_z` — the measured deadband knee
of `cal-capture-v0.md` §5.2, which may exceed 1500 µs — not a forced
1500 µs neutral. Ruled: **creep-at-knee** (the implementation already
behaves this way; no code or wire change). The mirror identity
`pwm(+m) + pwm(−m) = 3000` holds by construction for every magnitude
`m > 0` (command sign applied on output); at `m = 0` it reads `2·pwm_z`
and equals 3000 only when `pwm_z = 1500`. No framing, message, key, or
error-code changes. Driven by the caltab zero-cps anchor fix (beads
arlobot-tfc4.2); see [ADR-0047](../adr/0047-caltab-zero-cps-anchor-semantics.md).
**Amendment v0.12 (2027-01-01):** editorial alignment — the §6 CPS→PWM
inverse was stated to be "derived by interpolation at load"; the
implementation (`firmware/core/caltab.c`, `magnitude_pwm`) evaluates the
inverse **per lookup at query time** on the stored PWM→CPS points. The two
are mathematically equivalent for the piecewise-linear curve (modulo
rounding), and the ≤16-point scan is free at the 50 Hz control rate, so the
lookup-time implementation is kept and the wording is aligned to it. No
framing, message, key, error-code, or behavioral changes. Driven by the
caltab lookup-time-inversion alignment (beads arlobot-tfc4.5); see
[ADR-0048](../adr/0048-caltab-lookup-time-inverse.md).
**Provenance:** open-item-1 discussion brief reconstructed 2026-12-20 (C4) — see `open-item-1-protocol-brief.md`.
**Scope:** communication between the ArloBot MCU firmware core and host-side tools
(ROS2 bridge, console/calibration CLI). Firmware update is **out of scope**
(PSoC programmer only).
**Supersedes:** the I²C register-map interface of `arlobot_freesoc` (reference, read-only).

Implementation home: `protocol/spec.yaml` (codegen source of truth) will be generated
from this document during the implementation phase.

Companion frozen doc: `nvram-blob-v0.md` (NVRAM blob design, agreed 2026-12-19).
Its §10 records the agreed interpretations of `nvm_error`, `caps` bit1, `CFG_LOAD`,
save-ACK timing, and `NVM_ERASE` scope on the messages defined here. The only
protocol change it forced is the v0.1 save-ACK-timeout clarification above; the v0.2
safety additive surface above comes from `safety-v0.md`, not from this companion doc.

---

## 1. Transport & wire layer

| Property | Value |
|---|---|
| Physical transport | USB CDC virtual COM (hardware) or TCP socket (sim) |
| Nominal baud | 1 Mbps (CDC-ignored; framing is baud-independent) |
| Flow control | None. MCU TX policy: **drop-oldest telemetry, never block control replies** |
| Framing | COBS-encoded payload, terminated by `0x00` delimiter |
| Integrity | **CRC-16/CCITT-FALSE** over the payload (pre-COBS), appended to payload — exact parameters pinned in §1.4 |
| Max payload | **160 bytes** (post-CRC, pre-COBS) |
| Byte order | Little-endian integers; IEEE-754 float32 |

### 1.1 Frame layout

```
COBS( msg_id | seq | body… | crc16 ) 0x00
 └── crc16 = CRC-16/CCITT-FALSE over (msg_id | seq | body) — parameters §1.4
```

### 1.2 Envelope

| Offset | Field | Type | Notes |
|---|---|---|---|
| 0 | `msg_id` | u8 | see §4 |
| 1 | `seq` | u8 | host commands: free-running counter (wraps); telemetry: 0 (unused) |
| 2..N-3 | `body` | per-message | |
| N-2..N-1 | `crc16` | u16 LE | |

### 1.3 Desync recovery

Either side, on **CRC failure, delimiter flood, or byte gap > 50 ms**:
flush the COBS decoder, discard any partial frame, resync on the next `0x00`.
No re-handshake is required (telemetry is stateless; commands are idempotent).
MCU increments `resync_count` and sets `resynced` flag in STATUS (§5.1).

**TCP_NODELAY requirement (B7, 2026-12-20):** the sim `link_tcp` adapter and the
Python host TCP transport **must** set `TCP_NODELAY` on every link socket, both
ends, before any frame traffic. Rationale: Nagle batching (with delayed-ACK
interaction) can coalesce small COBS frames beyond the 50 ms byte-gap window,
producing spurious decoder flushes and `resync_count` noise on loopback — which
would make the gap rule and CI flaky. The 50 ms gap rule itself is unchanged and
applies to both CDC and TCP transports; `TCP_NODELAY` is what makes it safe over
TCP. **CI-smoke expectation (requirement on the sim/host implementation beads):**
sim smoke runs must show **zero spurious `resync_count` increments** — any
resync on loopback with healthy delivery is a defect in the transport setup.

### 1.4 CRC-16 definition (pinned — amendment v0.3, 2026-12-20)

All three CRC16 uses — the frame `crc16` (§1.1/§1.2), the cal-table
`table_crc` (§6), and the NVRAM slot `crc16` (`nvram-blob-v0.md` §3) — use
**one** variant, computed identically:

**CRC-16/CCITT-FALSE** (RevEng catalog name):

| Parameter | Value |
|---|---|
| width | 16 |
| poly | 0x1021 (x¹⁶+x¹²+x⁵+1; MSB-first, no reflection) |
| init | 0xFFFF |
| refin | false |
| refout | false |
| xorout | 0x0000 |

- **Known-answer test (conformance gate):** the CRC over the 9 ASCII bytes
  `123456789` (0x31…0x39) **must equal 0x29B1**. Every C, Python, and PSoC
  codec must pass this KAT before `protocol/vectors/` parity is trusted.
- On the wire the u16 result is stored **little-endian** (§1.2 `crc16`
  field); the CRC itself is computed MSB-first per the table above.
- This pins what earlier drafts called "CRC16-CCITT": explicitly **not** the
  XModem (init 0x0000) or Kermit (reflected) CCITT relatives, which are
  mutually incompatible with CCITT-FALSE.

---

## 2. Session & handshake

- MCU accepts only `HELLO` and `PING` until a successful `HELLO` exchange;
  all other commands → `NACK(NOT_READY)`.
- Host (bridge) **refuses to start** on protocol **major** version mismatch.
- MCU-side mirror (v0.2): a `HELLO` whose `major` ≠ firmware `major` →
  `NACK(VERSION_MISMATCH)` (err 9); the session stays unestablished, so the
  pre-`HELLO` rule above keeps applying (only `HELLO`/`PING` accepted). A `minor`
  mismatch never rejects — see §2.1.
- `board_id` = CRC32 of the PSoC 96-bit unique ID; sim reports fixed
  `0x51C7_0001` (C1, 2026-12-20: a valid u32 fixed sim constant chosen by this
  plan, not derived from a real PSoC ID; replaces the previously invalid literal).
- Host-side port ownership: the bridge holds an `flock` on the serial device;
  a direct-connect CLI fails with "port busy — use --via-bridge". **`flock`
  acquisition failure at bridge startup is terminal (v0.6):** the bridge exits
  immediately with a non-zero exit code and the same "port busy — use
  --via-bridge" diagnostic — no silent retry loop; restart is the operator's
  or supervisor's call. The bridge
  relays **raw COBS frames** to console clients over a local TCP socket; the
  MCU remains session-blind. Sim allows multiple TCP clients: control transfers
  atomically to the client that most recently completed `HELLO` (C7, 2026-12-20);
  the §3.1 command window applies to the controlling client only, and commands
  from non-controlling clients are `NACK(BUSY)` (err 7) until they re-send `HELLO`
  and become controlling.

### 2.1 Version policy

`major` changes only on incompatible framing/semantics; `minor` for additive
messages/keys (unknown IDs are NACK'd, §3.3). Reserved ID space (§4) allows
additive growth without a major bump. Minor policy (v0.2): the MCU accepts **any**
host `minor` — including `minor` > fw `minor` — because additive compatibility is
already bounded by the unknown-ID NACK (§3.3) and the host learns the firmware
versions from `HELLO_ACK`; only a `major` mismatch is rejected (§2).

### 2.2 Repeated `HELLO` — control handover and reset semantics (amendment v0.4)

A successful `HELLO` after the first is a **control handover**, not a safety reset.
The rules below apply identically on hardware and in sim, and identically whether the
sender is a new client or the current controlling client (one rule, no client-identity
comparison). A failed `HELLO` (major mismatch → `NACK(VERSION_MISMATCH)`, §2) changes
nothing.

- **Ordering (ACK-then-act).** The MCU sends `HELLO_ACK` first, then applies the
  effects below before executing any later command — the same ACK-then-act order as
  `RESET`/`NVM_ERASE` (§4). Handover never interrupts an in-flight NVRAM commit (last
  bullet).
- **Mode state.** If the mode is PID or RAW, the MCU **forces IDLE**: zero PWM
  (1500 µs center), relay off — identical to the RAW-watchdog forced-IDLE path
  (§3.2; `safety-v0.md` §4). Rationale: the new controlling client does not know the
  robot's state, and the board must not keep executing motion commanded by the
  previous controller. The forced IDLE is observable in `STATUS.mode`; no new
  protocol surface is added.
- **RAW watchdog.** Disarmed by the forced IDLE; RAW re-entry re-arms it. A late
  `RAW_MOTOR` from the previous controller is rejected until RAW is re-entered
  (§5.2; `safety-v0.md` S2).
- **Safety latches are never cleared.** `estop_latched`, latched `fw_fault`, and
  `nvm_error` survive a repeated `HELLO`. Their release paths are unchanged:
  `ESTOP_CLEAR` (magic), `RESET` (magic), power cycle. The new controller learns
  latch state from `STATUS.flags` / `FAULT_GET` after `HELLO_ACK`.
- **Telemetry and config.** Live config (all `CFG_*` keys, including `telem.*`) is
  board state, not session state: `HELLO` does not change it. The bridge B6 rule
  (§3.2) is unchanged — it raises `telem.status_hz ≥ 4` at HELLO time and restores
  the previous value on session teardown.
- **Command window and sequences.** On `HELLO_ACK` the window-1 slot is freed (no
  command is pending) and the decoder flushes any partially received frame (same
  flush as §1.3 resync). The host-side `seq` counter is free-running and is **not**
  reset. The MCU never re-sends or re-ACKs the previous controller's commands;
  commands received before the `HELLO` are processed and ACKed in order first (the
  MCU processes frames strictly in arrival order).
- **NVRAM commit state.** `HELLO` never aborts, rolls back, or alters NVRAM contents.
  An in-flight `CFG_SAVE`/`CAL_WRITE_TABLE` commit runs to completion with its
  read-back verify and its ACK is emitted normally (possibly near the 500 ms bound,
  §3.2); `HELLO` processing is queued behind it.
- **What `HELLO` never changes:** NVRAM contents, calibration tables, config values,
  safety latches, diagnostic counters (`resync_count`, `FAULT` event counters),
  `board_id`, firmware version fields.

---

## 3. Flow control & reliability

### 3.1 Command window

**Window = 1.** The host must receive `ACK`/`NACK` before sending the next
command. All commands are idempotent (absolute setpoints/writes), so retry is safe.

Carve-outs (v0.9, 2026-12-27) — the reply that frees the window slot is not
always an `ACK` frame, and some commands never occupy the slot:

- `HELLO` is answered by `HELLO_ACK` — a dedicated response frame, not an
  `ACK` frame (§4). A successful `HELLO` frees the window-1 slot (no command
  can be in flight after the first handshake); a repeated `HELLO` frees any
  command in flight as part of the §2.2 handover.
- `PING` is window-exempt and answered by `PONG` (§3.4, §4) — it never
  occupies the command slot and never receives `ACK`; its only `NACK` is the
  malformed-body error rejection (§3.4).
- `RAW_MOTOR` is window-exempt — fire-and-forget (B2, 2026-12-20, §3.4).

### 3.2 Timeouts & retries

| Parameter | Value | Owner |
|---|---|---|
| ACK timeout | 100 ms; **500 ms for `CFG_SAVE`/`CAL_WRITE_TABLE`** (v0.1: NVRAM commit ≤ 200 ms worst case, see `nvram-blob-v0.md` §4) | host |
| Command retries | ≤ 3, then report link fault | host |
| RAW-mode watchdog | 200 ms without `RAW_MOTOR`/`PING` → zero motors → IDLE | MCU. Feeding sources must **decode** (v0.7, 2026-12-26, §5.2): a malformed `RAW_MOTOR` or `PING` body never feeds the watchdog. Feeding is **client-blind** (v0.9, 2026-12-27 — see note below) |
| PID command timeout | 2.0 s (config key `tmo.cmd_s`) → ramp command to zero through accel limiter | MCU |
| Byte-gap decoder flush | 50 ms | both |
| Host link-loss detection | no telemetry for 500 ms → bridge zeroes `cmd_vel`, marks status stale | host |
| Transport reconnect backoff (v0.6) | 0.5 s → 1 s → 2 s, cap 5 s; re-`flock` + re-`HELLO` + B6 re-apply on return | host |

**RAW-watchdog liveness sources (v0.9).** Feeding is **client-blind**: any
decodable `PING` or `RAW_MOTOR` arriving while the session is READY and RAW
has not expired refreshes the watchdog, regardless of which client sent it.
Per-frame client attribution is impossible on this wire: frames carry no
client identity (§1.2), the board distinguishes clients only via end-to-end
`HELLO` (C7, §2), and the bridge relay is a session-blind byte pump that must
never parse or filter frames (§2). Scope limits: a malformed `PING` is
`NACK(BAD_PAYLOAD)` by the session and never feeds the watchdog (§3.4, §5.2);
a pre-`HELLO` `PING` is `PONG`ed but never feeds it (RAW cannot exist
pre-`HELLO`, §2). Timing granularity: the MCU stamps liveness at frame
arrival from the last control-tick timestamp, so observable expiry
granularity is the 20 ms control tick — a 200 ms expiry is detected on the
first tick at or after the deadline. The 200 ms window is the frozen default
of `tmo.raw_watchdog_ms` (§7, ROM bounds [50, 500] ms); the shipped MCU
watchdog applies the compile-time constant 200 ms, and the config key is an
integrator override that the shipped watchdog tick does not read.

**B6 (2026-12-20) — link-loss detection with telemetry disabled.** Every
`telem.*` key may legitimately be `0` (off), which would silence the 500 ms
telemetry-silence detector above. Rule: **the bridge forces
`telem.status_hz ≥ 4` for the entire duration of an active session.** At
HELLO time the bridge reads the live config (`CFG_GET`) and, if
`telem.status_hz = 0`, raises it to 4 Hz with `CFG_SET` (live only — the
bridge never sends `CFG_SAVE`); it restores the previous value on session
teardown. If the bridge observes STATUS silence > 500 ms while its own
commands are still ACKed (link alive, telemetry muted by another client),
it re-raises `telem.status_hz` to ≥ 4 **before** declaring link loss —
silent STATUS with live ACKs is a muted heartbeat, not a dead link.
Consequence: `STATUS` at ≥ 4 Hz guarantees a ≤ 250 ms gap, comfortably
inside the 500 ms detector (2x margin). The floor was originally 1 Hz, but
a 1 Hz heartbeat leaves a 1000 ms gap that the 500 ms detector can never
tolerate — a healthy STATUS-only session would oscillate stale between
consecutive messages — so the floor was raised to 4 Hz (2026-12-30) while
the 500 ms safe-stop deadline itself stayed unchanged. A `PING`/`PONG`
keepalive fallback was considered and rejected (host-side scheduler and
extra traffic for no detector change). *Test requirement (bridge beads,
repo-plan B1/B2):* with all `telem.*` keys set to 0, starting a bridge
session must raise `telem.status_hz` to ≥ 4, and killing the sim
mid-session must still trigger the 500 ms link-loss zeroing of `cmd_vel`.

**B6 teardown edge cases (v0.6).** Two cases the original B6 rule left open:

- **Abnormal teardown.** If the bridge dies before restoring (crash, `SIGKILL`),
  the raised live `telem.status_hz ≥ 4` persists until board reset. Ruled:
  **accepted** — a 4 Hz live telemetry rate is harmless, never persisted (B6
  never sends `CFG_SAVE`), and the next bridge session re-reads the live config
  at `HELLO` time and re-applies B6 as normal. No special recovery path exists.
- **Concurrent-modification guard.** Restore-on-teardown writes back the bridge's
  saved previous value **only if** the live value still equals the value the
  bridge set during the session. If another client changed `telem.status_hz`
  mid-session, the third-party value is left untouched and the bridge logs the
  divergence. A teardown must never clobber a value the bridge did not own.

**Link-loss and reconnect policy (v0.6).** Serial device loss (USB unplug) or
transport error is observed identically to link loss: the bridge zeroes
`cmd_vel` and marks status stale (row above). Afterwards the bridge retries the
transport with **bounded backoff: 0.5 s → 1 s → 2 s, capped at 5 s**, until the
port returns. On reconnect the bridge **must** re-acquire the `flock`, re-run
`HELLO`, and re-apply B6; the repeated-`HELLO` semantics of §2.2 apply, so the
board lands in IDLE — the safe landing state after a link drop. A pre-drop
session is never resumed and buffered `cmd_vel` is never replayed. While
disconnected the bridge publishes no fresh telemetry on the ROS side (see
repo-plan §7.1 for the stale representation).

### 3.3 Unknown message IDs

MCU replies `NACK(UNKNOWN_MSG)`. Deliberately loud during development.

### 3.4 ACK scope

ACKed: all System (except `ACK`/`NACK`/`PONG`/`PING`), Control, Calibration,
Config commands. `HELLO` remains in the ACKed set: its reliable-reply
obligation is discharged by the dedicated `HELLO_ACK` response frame (§4) —
the reply is not an `ACK` frame, but the command is reliably answered and the
window slot is freed (§2.2, §3.1).

Never ACKed: telemetry (0x2x), `PONG`, the whole 0x5 `FAULT` class (v0.2 —
`safety-v0.md` §5.1: "Never ACKed (telemetry class)"; `FAULT_GET` is answered by
the `FAULT` frame itself, never by `ACK`; error rejections such as
`NACK(UNKNOWN_MSG)` still apply, §3.3, `safety-v0.md` S16), `RAW_MOTOR` (0x34) — **B2 amendment,
2026-12-20**: `RAW_MOTOR` is exempt from ACK scope and from §3.1 window-1
serialization (fire-and-forget). Rationale: the cal-capture 20 Hz heartbeat
(cal-capture-v0 §4) would otherwise serialize on an ACK for every heartbeat
frame; liveness is already covered by the 200 ms RAW-mode watchdog (§3.2),
which `RAW_MOTOR` itself feeds. The MCU does not queue or track `RAW_MOTOR`;
the post-expiry rejection rule for late frames is unchanged. The exemption
covers ACK scope and the §3.1 window only (v0.7, 2026-12-26): pre-`HELLO`
`RAW_MOTOR` is still `NACK(NOT_READY)` per §2, and a malformed body is
dropped silently — the ACK exemption never turns into a reply (§5.2).
And `PING` (0x03) — **v0.9 amendment, 2026-12-27**: `PING` is answered by
`PONG` (§4), never by `ACK`. The malformed-`PING` `NACK(BAD_PAYLOAD)` is an
error-rejection exception, not a command ACK — §3.3 already permits error
NACKs for never-ACKed classes (same pattern as `FAULT_GET` above).
Rationale: every in-repo implementation has always answered `PING` with
`PONG` only (host library, C simulator); the earlier "all System" wording
subsuming `PING` was a spec-chain oversight, corrected here — see
[ADR-0041](../adr/0041-ping-pong-only-client-blind-liveness.md).

---

## 4. Message map

High nibble = class. `Dir`: H = host→MCU, M = MCU→host.

### 0x0 — System

| ID | Name | Dir | Body |
|---|---|---|---|
| 0x01 | `HELLO` | H | `u8 major, u8 minor, char host_id[16]` |
| 0x02 | `HELLO_ACK` | M | `u8 major, u8 minor, u8 fw_maj, u8 fw_min, u8 fw_patch, u32 board_id, u16 caps, u8 max_sample_hz, char git_hash[8], u32 build_date` |
| 0x03 | `PING` | both | `u32 t_ms` — answered by `PONG`, never `ACK` (v0.9, §3.4) |
| 0x04 | `PONG` | both | `u32 t_ms` (echo) |
| 0x06 | `ACK` | M | `u8 ref_id, u8 ref_seq` |
| 0x07 | `NACK` | M | `u8 ref_id, u8 ref_seq, u8 err_code` |
| 0x08 | `RESET` | H | `u32 magic = 0xDEADBEEF` — ACK, then reboot |
| 0x09 | `NVM_ERASE` | H | `u32 magic = 0xC0FFEE00` — ACK, erase cal + config blobs, reboot |

`caps` bits: bit0 `SIM`, bit1 `CAL_TABLES_PRESENT`, bit2 `HIGH_RATE_SAMPLE`.
`build_date` = YYYYMMDD, 0 for sim.

### 0x1 — Control

| ID | Name | Dir | Body |
|---|---|---|---|
| 0x10 | `CMD_VEL` | H | `f32 v_m_s, f32 w_rad_s` — PID mode only; refreshes cmd timeout. NACK ordering (v0.8): a decodable non-finite (NaN/inf) payload is `NACK(BAD_PAYLOAD)` in **every** mode — the finiteness check precedes the mode gate (`safety-v0.md` §7 C22); an undecodable body outside PID is `NACK(WRONG_MODE)` per §5.2 |
| 0x11 | `SET_MODE` | H | `u8 mode` (0 IDLE, 1 PID, 2 RAW) |
| 0x12 | `ESTOP` | H | — (empty) |
| 0x13 | `ESTOP_CLEAR` | H | `u32 magic = 0x53544F50` ("STOP") |
| 0x14 | `ODOM_CLEAR` | H | — (empty) |
| 0x15 | `ENC_CLEAR` | H | — (empty) |

### 0x2 — Telemetry (never ACKed; MCU→host)

| ID | Name | Body | Default rate | Cap |
|---|---|---|---|---|
| 0x20 | `STATUS` | §5.1 | 10 Hz | 50 Hz |
| 0x21 | `ODOM` | `f32 x, y, theta, v, w; i32 enc_l, enc_r; u32 t_ms` | 50 Hz | 50 Hz |
| 0x22 | `ENCODERS` | `i32 enc_l, enc_r, cps_l, cps_r; u32 t_ms` | off | 50 Hz |
| 0x23 | `SAMPLE` | `u32 t_ms; i16 pwm_l_us, pwm_r_us, cps_l, cps_r, tgt_cps_l, tgt_cps_r` | off | 50 Hz |

**Emission-ceiling note (2026-12-30):** the 50 Hz control tick (20 ms) is
the effective emission ceiling for every `telem.*` stream — the Cap column
states that ceiling, not the config validation bound. Rates above it emit
every tick; sub-tick rates average their configured rate (the MCU's rate
accumulator carries its remainder across ticks). The `telem.*` keys still
accept values up to their §7 ROM bounds (max 100 for `telem.odom_hz` /
`telem.enc_hz` / `telem.sample_hz`), and `NACK(RATE_LIMIT)` fires only on
a ROM-bound violation, not above 50 Hz.

`SAMPLE` is the single high-rate stream used for both PID tuning and
calibration capture (replaces the reference's debug-flag JSON lines / `atune.py`).
Chassis pose comes only from `ODOM`; the frozen frame, sign conventions, and
integration rules behind `ODOM` pose and `v`/`w` (and the `ENCODERS` counts)
are specified in §4.1.
Rates are set via `CFG_SET` on `telem.*` keys; over-cap requests → `NACK(RATE_LIMIT)`.
Worst-case traffic ≈ 10 kB/s (C9, 2026-12-20: recomputed with envelope +
COBS + delimiter — STATUS 50 Hz × 35 B + ODOM/ENCODERS/SAMPLE 100 Hz ×
(38 + 26 + 22) B ≈ 10.3 kB/s; the earlier ~9 kB/s omitted framing overhead) —
trivial for CDC; caps exist to bound MCU work. (2026-12-30: at the 50 Hz
emission ceiling above the worst case is ≈ 6 kB/s; the C9 figure is kept
as the historical computation at the old caps.)

### 4.1 Odometry model (frozen — amendment v0.5, 2026-12-20)

The kinematic model behind `ODOM` (0x21) pose and `v`/`w` and the `ENCODERS`
(0x22) counts is frozen here. Formulas use only the §7 kinematic keys,
abbreviated `r = kin.wheel_radius`, `L = kin.track_width`, `cpr = kin.cpr`.
This section is formulas only — no golden numeric test vectors are recorded in
the spec (explicit decision; they live in the test suite).

**1) Encoder model & sign conventions**

- `enc_l`/`enc_r`: signed i32 quadrature counts (×4); forward motion of either
  wheel = increasing count; left/right as seen from above the robot.
- Frame: origin at boot/`ODOM_CLEAR` pose; `x` forward, `y` left, `theta`
  CCW-positive (ROS `odom`-compatible); `v` m/s forward, `w` rad/s CCW.
- Per-tick deltas are wrap-safe two's-complement i32 subtraction:
  `dN = (int32_t)(now - last)`.
- `ENC_CLEAR` zeroes both counters (pose unaffected); `ODOM_CLEAR` zeroes
  `x, y, theta, v, w` (counters unaffected) — matches reference `Odom_Reset`
  (`arlobot_freesoc/source/odom.c:261`) and the separate commands already in §4.

**2) Forward conversion (cps → chassis; used for `ODOM.v`/`w` and `ENCODERS`)**

```
omega_l = 2*pi*cps_l/cpr
omega_r = 2*pi*cps_r/cpr
v = r*(omega_l + omega_r)/2
w = r*(omega_r - omega_l)/L
```

`ODOM.v`/`w` are instantaneous measured values from this conversion, not
integrated quantities.
(Evidence: `arlobot_freesoc/source/odom.c:186`, `utils.c:384` `DiffToUni`.)

**3) Inverse conversion (chassis → wheel cps targets; PID targets /
`SAMPLE.tgt_cps_*`)**

```
cps_l = (2v - w*L)*cpr/(4*pi*r)
cps_r = (2v + w*L)*cpr/(4*pi*r)
```

(Evidence: `arlobot_freesoc/source/utils.c:351` `UniToDiff` +
`control.c:186-190`.)

**4) Per-tick integration (fixed `dt` = 20 ms per repo-plan B10)**

The reference firmware's wall-clock `delta_time` is **explicitly superseded**:
the core integrates with a fixed `dt` of 20 ms per tick.

```
dd_l = 2*pi*r*dN_l/cpr
dd_r = 2*pi*r*dN_r/cpr
dd = (dd_l + dd_r)/2
dtheta = (dd_r - dd_l)/L
```

- **Midpoint rule** (deliberate deviation from the reference right-endpoint
  rule): `x += dd*cos(theta + dtheta/2)`; `y += dd*sin(theta + dtheta/2)`;
  then `theta = wrap(theta + dtheta)`.
- Trig via core-internal `arlo_sincos` ([ADR-0013](../adr/0013-no-libm-core-arlo-sincos.md)).
  `theta` reported normalized to (-pi, pi]; `x`, `y` unbounded.
- Biases = 1 (no bias keys in v0; the reference hard-codes 1.0 at
  `odom.c:136-137`).
- Skipped ticks (e.g. NVRAM commit stall) integrate zero-count ticks, never
  one giant `dt`.

**5) Arithmetic & parity tolerance**

- float32 throughout the core.
- Parity tests compare against libm double ground truth with an explicit
  per-component tolerance aligned with the 5e-7 `arlo_sincos` budget.
- Pose-error bound for the repo-plan E4 circular-trajectory test: max absolute
  error ≤ 1e-3 m per component (`x`, `y`) and ≤ 1e-3 rad for `theta` on the
  circular reference trajectory.

### 0x3 — Calibration

| ID | Name | Dir | Body |
|---|---|---|---|
| 0x30 | `CAL_GET_TABLE` | H | — → MCU replies `0x31` |
| 0x31 | `CAL_TABLE` | M | §6 layout |
| 0x32 | `CAL_WRITE_TABLE` | H | §6 layout (same as 0x31, embedded CRC) |
| 0x33 | `CAL_CLEAR` | H | `u32 magic = 0x43414C30` ("CAL0") → identity fallback tables |
| 0x34 | `RAW_MOTOR` | H | `i16 pwm_l_us, pwm_r_us` — RAW mode only; also feeds the RAW watchdog. Offsets outside the ±500 µs band clamp to the bound at ingest; malformed bodies are dropped silently (v0.7, 2026-12-26, §5.2) |
| 0x35–0x37 | **reserved** | | (future MCU-run calibration profiles) |

### 0x4 — Config

| ID | Name | Dir | Body |
|---|---|---|---|
| 0x40 | `CFG_GET` | H | `u16 key` (`0xFFFF` = full snapshot) |
| 0x41 | `CFG_SNAPSHOT` | M | `u16 key, f32 value` — one frame per key; snapshot ends with a frame with `key = 0xFFFF` |
| 0x42 | `CFG_SET` | H | `u16 key, f32 value` — applies live, does **not** persist |
| 0x43 | `CFG_SAVE` | H | `u32 magic = 0x43464753` ("CFGS") |
| 0x44 | `CFG_LOAD` | H | `u32 magic = 0x4346474C` ("CFGL") |
| 0x45 | `CFG_CLEAR` | H | `u32 magic = 0x43464743` ("CFGC") |

### 0x5 — Fault (assigned by amendment v0.2, from `safety-v0.md` §5.1)

| ID | Name | Dir | Body |
|---|---|---|---|
| 0x50 | `FAULT` | M | `u16 active_mask, u16 latched_mask, u16 event_count, u16 near_miss_count, u16 enc_spike_count, u16 cmd_reject_count, u32 t_ms` |
| 0x51 | `FAULT_GET` | H | — (MCU replies `FAULT`) |

- **Send policy (v0.2): event-driven + on-query.** The MCU pushes one `FAULT`
  frame whenever the active or latched mask changes (set or clear); the host may
  poll `FAULT_GET` anytime. No periodic stream. Neither message is ever ACKed
  (§3.4). Mask codes are the `safety-v0.md` §5 fault taxonomy (`loop_overrun`,
  `wdt_reset`, `hard_fault`, `encoder_implausible`; code 5 `config_out_of_range`
  unused in v0). Counters accumulate since boot. `cmd_reject_count` counts only
  non-finite-payload `CMD_VEL` rejections (`safety-v0.md` §7 C22) — malformed
  bodies never count, in any mode (v0.8).
- **Capability probe:** `caps` gains no new bit — hosts probe by sending
  `FAULT_GET`; `NACK(UNKNOWN_MSG)` on older firmware is the negative probe
  (`safety-v0.md` §5.1, S16).

Remaining IDs 0x52–0x5F and classes 0x6x–0xFx are **reserved** (unassigned).
Firmware update has no message class.

---

## 5. Payload details

### 5.1 STATUS (0x20)

```
u8  mode            0=IDLE 1=PID 2=RAW
u16 flags           bit0 estop_latched   bit1 cmd_timeout_active  bit2 cal_valid
                    bit3 nvm_error       bit4 motor_relay_on     bit5 pid_enabled
                    bit6 new_cmd_pending bit7 sim_active         bit8 resynced
                    bit9 fw_fault        (v0.2, safety-v0 §5: latched firmware-health
                    fault; fits the existing u16 — body size unchanged)
u16 cmd_age_ms      ms since last accepted CMD_VEL
f32 v_cmd, w_cmd    last accepted command
f32 v_meas, w_meas  current measured chassis velocity
u32 uptime_ms
u16 packet_number   free-running telemetry counter (freshness)
u16 resync_count    decoder resync events since boot
```
Total body: 29 bytes.

**STATUS resync fields note (2026-12-30):** `resynced` (bit8) means *at
least one decoder resync (§1.3) happened since the previous STATUS frame*:
the MCU sets it when `resync_count` has incremented since the last STATUS
emission and clears it by reporting it in that frame (so a host sees the
flag for exactly one frame per resync burst). `resync_count` is the u16
view of the MCU's u32 since-boot counter — past 65535 it wraps modulo
2^16, an accepted truncation for a diagnostic counter.

### 5.2 Mode state machine

```
            SET_MODE(PID) ◄──────────────┐
      ┌────►─────────────┐               │
      │                  ▼               │
   ┌──┴───┐          ┌───────┐    SET_MODE(IDLE)
   │ IDLE │          │  PID  │ ◄─── CMD_VEL; 2 s timeout → ramp to zero
   └──┬───┘          └───────┘
      │ SET_MODE(RAW)      both active modes: ESTOP → IDLE + latch
      └───────────►┌───────┐  RAW: two-step arm (see below); 200 ms watchdog
                   │  RAW  │       → zero motors → IDLE
                   └───────┘
```

- **IDLE**: relay off, PWM centered (1500 µs). Only System/Config/`SET_MODE`/
  `ESTOP_CLEAR` accepted, plus `ESTOP` (v0.2: accepted in every mode; in IDLE it
  latches — see `safety-v0.md` §8); other control messages → `NACK(WRONG_MODE)`.
  **v0.8 qualification:** the `WRONG_MODE` rule applies to bodies that decode (or
  carry no payload); a decodable `CMD_VEL` with a NaN/inf payload is
  `NACK(BAD_PAYLOAD)` even in IDLE/RAW — the finiteness check precedes the mode
  gate (`safety-v0.md` §7 C22).
- **PID**: relay on, closed-loop rate tracking (2 wheel PIDs). `CMD_VEL` clamped
  to `lim.v_max` / `lim.w_max`; timeout ramps the command to zero through the
  accel limiter.
- **RAW**: relay on, PID bypassed, PWM straight to motors (1500 µs center,
  ±500 µs). **Two-step arm**: `SET_MODE(RAW)` only arms; motors energize on the
  first `RAW_MOTOR` with nonzero PWM; any `RAW_MOTOR` after watchdog expiry is
  rejected until RAW is re-entered.
  **Validation policy (v0.7, 2026-12-26)** — MCU-side rule for `RAW_MOTOR`
  bodies, applied at ingest before any effect:
  - **Out-of-range offsets: CLAMP.** An `i16` offset outside the ±500 µs band
    saturates to the bound and the clamped frame is then applied like any
    valid frame — it refreshes the RAW watchdog and energizes on nonzero
    clamped PWM (a saturated ±32767 µs request still energizes). Accepted as
    consistent with `CMD_VEL` clamping and PID output saturation in this mode.
  - **Malformed bodies: silent drop.** A body that fails its length/field
    decode is consumed with no reply of any kind (B2 keeps `RAW_MOTOR`
    ACK-exempt, §3.4), no watchdog feed, and no energize.
  - **`PING` feeding (v0.9).** A `PING` refreshes the RAW watchdog only when its
    payload decodes; a malformed `PING` is rejected by the session (§2) and
    never feeds the watchdog. Feeding is **client-blind**: any decodable `PING`
    arriving while the session is READY and RAW has not expired refreshes the
    watchdog regardless of which client sent it (frames carry no client
    identity, §3.2); a pre-`HELLO` `PING` is `PONG`ed but never feeds it.
  - **Liveness accounting.** Any MCU-side RAW-liveness counter mirrors these
    gates exactly: one count per `RAW_MOTOR` that decodes, is accepted in
    READY from the controlling client, and therefore feeds the watchdog —
    clamped frames count, malformed frames never do.
- Mode entry into PID/RAW is `NACK(ESTOP_ACTIVE)` while latched, `NACK(NVM_ERROR)`
  on NVM fault, `NACK(FW_FAULT)` while a firmware-health fault is latched (v0.2,
  `safety-v0.md` §5, S4).
- **E-stop** (any mode): relay cut + PWM center + latch. Only `ESTOP_CLEAR`
  (magic) releases it. Bridge maps a ROS stop topic → `ESTOP`.

### 5.3 Error codes (`NACK.err_code`)

| Code | Name |
|---|---|
| 1 | `UNKNOWN_MSG` |
| 2 | `BAD_PAYLOAD` |
| 3 | `WRONG_MODE` |
| 4 | `ESTOP_ACTIVE` |
| 5 | `NOT_CALIBRATED` |
| 6 | `NVM_ERROR` |
| 7 | `BUSY` |
| 8 | `RATE_LIMIT` |
| 9 | `VERSION_MISMATCH` (`HELLO` major mismatch, §2) |
| 10 | `NOT_READY` (pre-HELLO) |
| 11 | `FW_FAULT` (v0.2: latched firmware-health fault, `safety-v0.md` §5; blocks PID/RAW mode entry, §5.2) |

---

## 6. Calibration table format

Fixed-layout payload (134 bytes body incl. header + CRC):

```
u8  n_left            0..16 (0 = identity fallback)
u8  n_right           0..16
u8  reserved ×2
i16 pwm_l_us[16]      strictly monotonic increasing, within [1000, 2000]
i16 cps_l[16]         within [0, 8000]
i16 pwm_r_us[16]
i16 cps_r[16]
u16 table_crc         CRC-16/CCITT-FALSE (§1.4) over the four point arrays
```

- Only the **PWM→CPS direction is stored**; the CPS→PWM inverse is evaluated
  per lookup at query time by interpolating the stored PWM→CPS points
  (v0.12), so the two directions can never disagree.
- `CAL_WRITE_TABLE` is **single-shot**: MCU validates (monotonicity, ranges,
  CRC), applies to RAM, persists to NVRAM, ACKs; any rejection leaves the old
  table active and returns `NACK(BAD_PAYLOAD)`. Validator range for the
  `pwm_*_us` points is **[1500, 2000]** (B4, 2026-12-20): the stored table is a
  magnitude curve mirrored about 1500 µs (cal-capture §2), so points below
  1500 µs are ambiguous under mirroring and are rejected `NACK(BAD_PAYLOAD)` —
  the [1000, 2000] layout bound above is the physical PWM range, not the
  accepted validator domain.
- A commanded **0 cps** outputs the stored anchor `pwm_us[0] = pwm_z`
  (v0.11): the capture's measured deadband knee (cal-capture §5.2), which
  may exceed 1500 µs. There is **no forced 1500 µs neutral at zero** — the
  robot creeps at the measured knee (creep-at-knee). The mirror identity
  `pwm(+m) + pwm(−m) = 3000` holds by construction for every magnitude
  `m > 0` (command sign applied on output); at `m = 0` it reads `2·pwm_z`
  and equals 3000 only when `pwm_z = 1500`.
- Empty/never-calibrated tables fall back to a linear identity mapping that
  maps **nominal full-scale wheel cps** to the ±500 µs band edges (v0.10):
  `pwm = 1500 + round(500·|cps| / 4100)`, command sign applied on output,
  clamped to [1000, 2000] µs. 4100 cps is the nominal full scale at the §7
  kinematics/limit defaults (kin.cpr 2000, kin.wheel_radius 0.0775 m,
  lim.v_max 1.0 m/s; cal-capture §3). The robot still drives, and the
  fallback slope stays consistent with the calibrated design's plant gain.
- Capture procedure is entirely host-side: `SET_MODE(RAW)` → enable `SAMPLE`
  at 100 Hz → step `RAW_MOTOR` setpoints → compute tables → `CAL_WRITE_TABLE`.

---

## 7. Config keys (19 × f32)

Generic `u16 key + f32 value`. `CFG_SET` applies live; `CFG_SAVE` persists the
whole config blob to NVRAM.

| Key | Name | Default | Meaning |
|---|---|---|---|
| 0x0100 | `pid.kp_l` | 2.950 | left wheel PID Kp |
| 0x0101 | `pid.ki_l` | 2.800 | left wheel PID Ki |
| 0x0102 | `pid.kd_l` | 0.525 | left wheel PID Kd |
| 0x0103 | `pid.kp_r` | 2.900 | right wheel PID Kp |
| 0x0104 | `pid.ki_r` | 2.720 | right wheel PID Ki |
| 0x0105 | `pid.kd_r` | 0.530 | right wheel PID Kd |
| 0x0200 | `kin.wheel_radius` | 0.0775 | m |
| 0x0201 | `kin.track_width` | 0.3968 | m |
| 0x0202 | `kin.cpr` | 2000 | encoder counts/rev (×4 quadrature) |
| 0x0300 | `lim.v_max` | 1.0 | m/s |
| 0x0301 | `lim.w_max` | 3.0 | rad/s |
| 0x0302 | `lim.accel` | 1.0 | m/s² per-sample accel limit |
| 0x0303 | `lim.accel_w` | 3.0 | rad/s² per-sample accel limit |
| 0x0400 | `tmo.cmd_s` | 2.0 | PID-mode command timeout, s |
| 0x0401 | `tmo.raw_watchdog_ms` | 200 | RAW watchdog, ms; ROM bounds [50, 500] per safety-v0 §7 (C5, 2026-12-20) |
| 0x0500 | `telem.status_hz` | 10 | 0 = off, cap 50; bridge forces ≥ 4 during an active session (B6, §3.2) |
| 0x0501 | `telem.odom_hz` | 50 | 0 = off; effective emission ceiling 50 Hz (§4 note, 2026-12-30), ROM bound max 100 |
| 0x0502 | `telem.enc_hz` | 0 | 0 = off; effective emission ceiling 50 Hz (§4 note, 2026-12-30), ROM bound max 100 |
| 0x0503 | `telem.sample_hz` | 0 | 0 = off; effective emission ceiling 50 Hz (§4 note, 2026-12-30), ROM bound max 100 |

**Default provenance (A3, 2026-12-20):** the eight previously-unpinned defaults are
pinned from the reference firmware (`arlobot_freesoc`, read-only). PID gains are
the legacy compiled-in wheel-PID constants: left `Kp=2.950, Ki=2.800, Kd=0.525`
(`source/pidleft.c:62-64`), right `Kp=2.900, Ki=2.720, Kd=0.530`
(`source/pidright.c:63-65`). Accel limits map the reference's 1 s velocity
response-time ramp (`source/control.c:58-59`, `LINEAR_RESPONSE_TIME =
ANGULAR_RESPONSE_TIME = 1.0` s, i.e. 0→max in 1 s) onto this protocol's
per-sample accel clamp: with `lim.v_max = 1.0 m/s` and `lim.w_max = 3.0 rad/s`,
1.0 s ramp ⇒ `lim.accel = 1.0 m/s²`, `lim.accel_w = 3.0 rad/s²`. All eight
values lie inside the safety-v0 §7 ROM bounds table (`pid.* [0, 100]`,
`lim.accel [0.05, 20]`, `lim.accel_w [0.05, 40]`). FACTORY boot (nvram-blob §6)
loads these as concrete in-code defaults.

Unknown key → `NACK(BAD_PAYLOAD)`. Out-of-range value (e.g. rate above cap) →
`NACK(RATE_LIMIT)` for `telem.*`, `NACK(BAD_PAYLOAD)` otherwise.

---

## 8. Codegen & conformance

- `protocol/spec.yaml` (YAML) is the single source of truth: messages
  `{id, name, dir, fields[{name, type, array?}]}` plus enums for keys,
  error codes, caps, flags.
- Generated artifacts: C codec (header + sources for core/adapters), Python
  codec (host package), documentation, and **golden hex↔message conformance
  vectors**.
- Conformance vectors run in both the C test suite (CMake/CTest/Unity) and the
  Python test suite, guaranteeing codec parity.
- Session conformance (v0.2): the session tests in both suites must cover `HELLO`
  version negotiation — `HELLO` with `major + 1` → `NACK(VERSION_MISMATCH)` and the
  session stays unestablished (the next non-`HELLO`/`PING` command still gets
  `NACK(NOT_READY)`); `HELLO` with the same major and host `minor` > fw `minor` →
  `HELLO_ACK` (§2, §2.1).
- Session conformance (v0.4): the session tests in both suites must also cover a
  repeated `HELLO` (§2.2): (a) repeated `HELLO` while in PID or RAW forces IDLE —
  zero PWM, relay off, `STATUS.mode` = IDLE; (b) an `estop_latched` (or latched
  `fw_fault`) survives a repeated `HELLO` — mode entry is still `NACK(ESTOP_ACTIVE)`
  (resp. `NACK(FW_FAULT)`) until the normal release; (c) live config (`telem.*` and
  other `CFG_*` keys) is unchanged across a repeated `HELLO`; (d) a `CFG_SAVE` in
  flight completes with read-back verify and its ACK before `HELLO_ACK` is emitted;
  (e) a `HELLO` rejected on major mismatch produces none of the §2.2 effects.
- Bridge session conformance (v0.6): the host test suite must cover the §3.2
  teardown edge cases and reconnect policy — abnormal teardown (raised value
  persists live, next session re-applies), the concurrent-modification restore
  guard, and reconnect (zero + stale, backoff, re-`flock` + re-`HELLO` → board
  IDLE per §2.2, no `cmd_vel` replay). Acceptance hook: repo-plan §7.1 bridge
  contract tests T4–T6, T8.
- RAW validation conformance (v0.7): the MCU test suites must cover the §5.2
  validation policy — out-of-range `RAW_MOTOR` offsets clamp to the ±500 µs
  bound at ingest and the clamped frame feeds the watchdog and energizes;
  malformed `RAW_MOTOR` bodies are dropped silently (no reply, no feed, no
  energize); a malformed `PING` never feeds the RAW watchdog while a decodable
  PING-only stream holds RAW alive; and the session liveness counter is
  decode-gated exactly like the watchdog. Acceptance hooks: `safety-v0.md` S2
  (RAW_MOTOR and PING halves) at the sim level; the clamp and silent-drop rules
  are proven in the unit suites.

## 9. Timing summary

| Event | Value |
|---|---|
| ACK expected | ≤ 100 ms (≤ 500 ms for `CFG_SAVE`/`CAL_WRITE_TABLE`, v0.1) |
| Command retries | 3 |
| RAW watchdog | 200 ms |
| PID cmd timeout | 2 s (configurable) |
| Decoder byte-gap flush | 50 ms |
| Host link-loss (bridge zeroes cmd_vel) | 500 ms |
| Transport reconnect backoff (v0.6) | 0.5 s → 1 s → 2 s, cap 5 s |
| Telemetry `t_ms` | u32 ms since boot, wrap-safe delta math |

## 10. Explicitly out of scope (v0)

- Firmware update over the link (programmer only)
- CAL mode / MCU-run calibration profiles (IDs 0x35–0x37 reserved)
- Sensor payloads (ultrasonic/IR)
- Multi-session MCU-side link arbitration (host-side flock instead)
