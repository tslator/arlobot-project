> **Provenance** — Kind: `context-brief` · Raw interview input behind the frozen specs and ADRs. Imported 2026-12-20 from `/app/.opencode/plan/open-item-1-protocol-brief.md`. Superseded by the spec it fed; kept for audit trail only.

# Context Brief — Open Item 1: Link Protocol Design (ArloBot Core)

**RECONSTRUCTED 2026-12-20 (C4)** — the original open-item-1 discussion brief was
not preserved; this stub was rebuilt from `arlobot-protocol-v0.md` itself and its
amendment history. Everything below is traceable to the frozen docs; where the
original discussion reasoning is unknown, that is stated explicitly.

**Status: RESOLVED 2026-12-19.** The discussion concluded across four review
rounds (per the protocol doc Status line); the frozen deliverable is
**`/app/.opencode/plan/arlobot-protocol-v0.md`**, later amended by v0.1
(2026-12-19), v0.2 and v0.3 (2026-12-20).

## Project context (locked decisions, as evidenced by the frozen docs)

- Clean-slate reimplementation of `arlobot_freesoc` (read-only reference); the
  protocol **supersedes the reference's I²C register-map interface** (protocol
  header "Supersedes" line).
- Ports-and-adapters pure-C core; PSoC5LP target + Linux sim binary speaking the
  identical protocol (protocol §1 transport row: USB CDC hardware / TCP sim).
- Host tools: ROS2 bridge + console/calibration CLI are the protocol's audience
  (protocol header Scope line); firmware update is out of scope (programmer only).

## What open item 1 had to decide (reconstructed from the frozen doc's sections)

1. **Transport & framing** (§1) → COBS-encoded payload with `0x00` delimiter,
   CRC16 integrity pre-COBS, max payload 160 B, little-endian / IEEE-754 f32,
   no flow control with a drop-oldest-telemetry TX policy; desync recovery by
   decoder flush + resync, no re-handshake (§1.3).
2. **Session & version negotiation** (§2, §2.1) → HELLO gate (only `HELLO`/`PING`
   pre-session), major-version incompatibility rule, `board_id` identity,
   host-side `flock` port ownership with the bridge relaying raw COBS frames.
3. **Flow control & reliability** (§3) → command window = 1 with idempotent
   commands, ACK timeout 100 ms, ≤3 retries, RAW-mode watchdog, ACK scope.
4. **Message map** (§4) → high-nibble class scheme 0x0 System / 0x1 Control /
   0x2 Telemetry / 0x3 Calibration / 0x4 Config, 0x5x reserved; unknown IDs
   NACK'd loudly (§3.3).
5. **STATUS, mode FSM, error codes** (§5) → 29-byte STATUS body, IDLE/PID/RAW
   mode state machine with two-step RAW arm, NACK error-code taxonomy.
6. **Calibration table format** (§6) → fixed 134-byte payload, ≤16 points per
   motor, PWM→CPS direction stored only, inverse derived at load, single-shot
   `CAL_WRITE_TABLE` validation.
7. **Config keys** (§7) → generic u16 key + f32 value, 19 keys, live-apply vs
   explicit `CFG_SAVE` persistence split.
8. **Codegen & conformance** (§8) → `protocol/spec.yaml` as single source of
   truth generating C codec, Python codec, docs, and golden hex↔message
   conformance vectors run in both test suites.

## What the amendments resolved (per the protocol header amendment history)

- **v0.1 (2026-12-19):** extended ACK timeout (500 ms) for `CFG_SAVE` /
  `CAL_WRITE_TABLE`, driven by the PSoC 5LP row-write budget
  (`nvram-blob-v0.md` §4); additive clarification only.
- **v0.2 (2026-12-20):** safety additive surface from `safety-v0.md` §5 (STATUS
  bit9 `fw_fault`, 0x50 `FAULT` / 0x51 `FAULT_GET`, error code 11), plus the
  `ESTOP`-accepted-in-all-modes semantic correction (§5.2) and MCU-side `HELLO`
  version-mismatch behavior (§2, §2.1).
- **v0.3 (2026-12-20):** pinned the previously unspecified "CRC16-CCITT" to
  CRC-16/CCITT-FALSE with a known-answer test (§1.4).

## Not preserved (explicit gaps)

The original brief text, the per-round question structure of the four review
rounds, and any rejected alternatives (e.g. why COBS+CRC16 over other framing,
why window = 1, why 160 B max payload) are **not recorded anywhere in the plan
dir**; only the frozen outcomes above are evidenced. Do not treat any
reconstructed rationale beyond this doc's text as original discussion history.

## Deliverable of the discussion

A frozen `arlobot-protocol-v0` design doc: wire layer, session/handshake, flow
control, message map, payload details, calibration table format, config keys,
codegen/conformance plan, timing summary, and explicit out-of-scope list —
delivered as `arlobot-protocol-v0.md` (frozen 2026-12-19, amended v0.1–v0.3).
