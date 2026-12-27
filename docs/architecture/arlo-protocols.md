> **Provenance** — Kind: `derived-guide` · Follows the frozen specs in
> [`../specs/`](../specs/) and never overrides them. Set index:
> [arlo-index.md](arlo-index.md). Evidence IDs `[E##]` →
> [arlo-evidence.md](arlo-evidence.md).

# ArloBot Core — Host Link Protocols

**Viewpoint:** Data / protocol. **Question:** how are frames framed on the
Host link, how is a Session established and kept reliable — message classes,
ACK and timeout rules?

![ArloBot Core link session and reliability sequence — the HELLO gate with
HELLO_ACK carrying board_id, firmware version and caps; a window-1 reliable
exchange with ACK/NACK echoing ref_id and ref_seq; CFG_SAVE under the
extended 500 ms timeout for its NVRAM row write; fire-and-forget RAW_MOTOR
and FAULT traffic; link-loss behavior on both ends; and the repeated-`HELLO`
control handover (force IDLE; latches, config, and NVRAM survive, protocol
§2.2)](arlo-session.svg)
Source: [`src/arlo-session.puml`](src/arlo-session.puml)

## Transport and framing

- **Host link**: USB CDC virtual COM on the board, TCP socket in the sim;
  nominal 1 Mbps, framing is baud-independent [E12]. Both ends of the sim TCP
  link set `TCP_NODELAY` before any frame traffic (B7) [E16].
- **Frame**: `COBS( msg_id ‖ seq ‖ body ‖ crc16 )` terminated by a `0x00`
  delimiter; max payload 160 B (post-CRC, pre-COBS); little-endian integers
  [E9], [E11].
- **Integrity**: CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF, no reflection,
  xorout 0) over the pre-COBS payload — pinned by amendment v0.3 (2026-12-20)
  with the known-answer test `"123456789"` → 0x29B1, which every C, Python,
  and PSoC codec must pass [E10].
- **Desync recovery**: CRC failure, delimiter flood, or byte gap > 50 ms
  flushes the COBS decoder; resync on the next `0x00`, no re-handshake
  (telemetry is stateless, commands idempotent); the MCU counts events in
  `resync_count` (STATUS) [E112] (protocol §1.3).
- **Flow control**: none; the MCU TX policy is drop-oldest telemetry, never
  block control replies (protocol §1).

## Session handshake (HELLO gate)

- Before a successful `HELLO` exchange the board accepts **only `HELLO` and
  `PING`**; every other command is `NACK(NOT_READY)` [E13].
- `HELLO_ACK` carries the session identity: `board_id` (u32, CRC32 of the
  PSoC 96-bit unique ID; the Sim board reports the fixed constant
  `0x51C7_0001`, C1), firmware version `fw_maj/fw_min/fw_patch`, and `caps`
  [E15], [E129], [E130].
- Version policy: a protocol **major** mismatch is refused both ways — the
  host refuses to start; the MCU replies `NACK(VERSION_MISMATCH)` (err 9) and
  the session stays unestablished. A **minor** mismatch never rejects
  (additive compatibility is bounded by the unknown-ID NACK) [E127].
- Port ownership: the Bridge holds the serial `flock`; a direct-connect CLI
  fails with "port busy — use --via-bridge" [E110]. In sim, control transfers
  to the client that most recently completed `HELLO` (C7); commands from
  non-controlling clients are `NACK(BUSY)` until they re-send `HELLO` [E26].
- **Repeated `HELLO` = control handover, not safety reset** (amendment v0.4,
  protocol §2.2): the MCU forces IDLE (zero PWM, relay off — same path as the
  RAW watchdog), disarms the RAW watchdog, frees the window-1 slot, and flushes
  a partially received frame. Safety latches (`estop_latched`, `fw_fault`,
  `nvm_error`), live config (incl. `telem.*`), NVRAM contents, and in-flight
  NVRAM commits are **not** affected; a failed `HELLO` changes nothing [E26].

## Sequencing and ACK rules

- Envelope `seq` is u8: host commands use a free-running counter (wraps);
  telemetry sends 0 (unused) [E17].
- **Window = 1**: the host must receive `ACK`/`NACK` before sending the next
  command; all commands are idempotent (absolute setpoints), so retry is
  safe. Carve-outs (protocol v0.9): `HELLO` is answered by the dedicated
  `HELLO_ACK` frame (frees the slot, §2.2); `PING` and `RAW_MOTOR` are
  window-exempt [E18], [E19].
- `ACK` (0x06) and `NACK` (0x07) echo `ref_id` + `ref_seq`; `NACK` adds
  `err_code` [E20], [E21].
- **ACK scope** (B2 amendment, v0.9): System (except ACK/NACK/PONG/PING),
  Control, Calibration, and Config commands are ACKed — `HELLO`'s obligation
  is discharged by `HELLO_ACK`; telemetry (0x2x), `PONG`, `PING` (answered by
  `PONG`, never `ACK`; malformed body → `NACK(BAD_PAYLOAD)` error-rejection
  exception), and `RAW_MOTOR` (0x34) are **never** ACKed [E19]. `RAW_MOTOR` is also exempt
  from window-1 serialization — fire-and-forget, liveness covered by the
  200 ms RAW watchdog it feeds [E19], [E46]. `FAULT` (0x50) is event-driven
  (pushed on fault-mask change) and never ACKed [E27].

## Timeouts and retries

| Timer | Value | Owner | Evidence |
|---|---|---|---|
| ACK timeout (default) | 100 ms | host | [E22] |
| ACK timeout (`CFG_SAVE`, `CAL_WRITE_TABLE`) | 500 ms — NVRAM row write is 10 ms typ / 20 ms max; `CFG_SAVE` ACKs only after commit + read-back verify | host | [E23], [E56], [E73] |
| Command retries | ≤ 3, then report link fault | host | [E22] |
| RAW watchdog | 200 ms without `RAW_MOTOR`/`PING` → zero motors → IDLE; liveness is client-blind (any decodable `PING`/`RAW_MOTOR` in READY feeds, protocol v0.9) | MCU | [E46] |
| PID command timeout | 2 s (`tmo.cmd_s`) → ramp command to zero through the accel limiter | MCU | [E48] |
| Decoder byte-gap flush | 50 ms | both | protocol §1.3 |
| Link loss | 500 ms telemetry silence → Bridge zeroes `cmd_vel`, marks status stale; the Bridge forces `telem.status_hz ≥ 1` for the session so the heartbeat always exists (B6) | host | [E24], [E25], [E30] |
| Reconnect (v0.6) | Transport loss → zero + stale, backoff 0.5 s → 1 s → 2 s cap 5 s; on return re-`flock` + re-`HELLO` (§2.2 → IDLE) + B6 re-apply; no replay | host | [E134] |

Board-side safety on link loss is the MCU's own watchdogs, not the host [E25].

## Message classes

High nibble = class; the full opcode catalog and payload layouts are in
protocol §4–§7, and the codecs are generated from `protocol/spec.yaml`
[E116].

| Class | Representative messages | Notes | Evidence |
|---|---|---|---|
| 0x0 System | `HELLO`/`HELLO_ACK`, `PING`/`PONG`, `ACK`/`NACK`, `RESET`, `NVM_ERASE` | session gate + reliability | [E31], [E20], [E21] |
| 0x1 Control | `CMD_VEL` 0x10, `SET_MODE` 0x11 (IDLE/PID/RAW), `ESTOP` 0x12, `ESTOP_CLEAR` 0x13 | `ESTOP` accepted in **all** modes incl. IDLE (v0.2); release only via `ESTOP_CLEAR` magic | [E32], [E33], [E44] |
| 0x2 Telemetry | `STATUS` 0x20, `ODOM` 0x21, `ENCODERS` 0x22, `SAMPLE` 0x23 | never ACKed; rates via `telem.*` keys (STATUS default 10 Hz cap 50, ODOM 50 Hz cap 100); `ODOM` `v`/`w` are instantaneous measured chassis velocities per the protocol §4.1 forward conversion | [E35], [E36], [E19] |
| 0x3 Calibration | `CAL_GET_TABLE` 0x30, `CAL_WRITE_TABLE` 0x32, `CAL_CLEAR` 0x33, `RAW_MOTOR` 0x34 | `CAL_WRITE_TABLE` single-shot carries the full 134 B table; `RAW_MOTOR` (2×i16 PWM µs) is RAW-mode-only fire-and-forget | [E34], [E37], [E41] |
| 0x4 Config | `CFG_GET` 0x40, `CFG_SET` 0x42, `CFG_SAVE` 0x43 | 19 × f32 keys; `CFG_SET` applies live, `CFG_SAVE` persists | [E37], [E53] |
| 0x5x | `FAULT` 0x50, `FAULT_GET` 0x51 | added by amendment v0.2, stamped into the protocol §4 body (2026-12-20) [E31] | [E27], [E28] |

## NACK error codes (summary)

Codes 1–10 (`UNKNOWN_MSG` … `NOT_READY`) are tabulated in protocol §5.3; code
11 `FW_FAULT` was added by amendment v0.2 [E38]. The ones this view depends
on: `NOT_READY` (10) pre-`HELLO` [E13]; `WRONG_MODE` (3) — e.g. `CMD_VEL`
sent in IDLE [protocol §5.2]; `ESTOP_ACTIVE` (4) — mode entry while the
ESTOP latch is set [E45]; `BUSY` (7) — non-controlling sim client [E26];
`VERSION_MISMATCH` (9) [E127]; `FW_FAULT` (11) — mode entry blocked while
`fw_fault` is latched [E50]. `ESTOP` itself is never `NACK(WRONG_MODE)` —
it is accepted in every mode (v0.2) [E33].

## Assumptions and unknowns on this view

- None on the bridge side: the ROS contract (names/types/QoS, stale
  representation, overload rule) is frozen by plan §7.1 (amendment C14)
  [E113], [E136], and the bridge session rules (`flock`-failure policy
  [E133], B6 teardown edge cases [E135], reconnect policy [E134]) by protocol
  v0.6 — see [ADR-0020](../adr/0020-bridge-session-link-rules.md).
- No **U** rows apply to the link protocol itself; hardware-side unknowns
  (physical e-stop, overcurrent) live in the safety view [E101], [E102].
