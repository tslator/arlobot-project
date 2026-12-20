> **Provenance** — Kind: `derived-guide` · Follows the frozen specs in
> [`../specs/`](../specs/) and never overrides them. Set index:
> [arlo-index.md](arlo-index.md). Evidence IDs `[E##]` →
> [arlo-evidence.md](arlo-evidence.md).

# ArloBot Core — Mode and Fault State Machines

**Viewpoint:** Runtime / behavioral. **Question:** which modes and fault states
exist, and what moves the board between them?

![ArloBot Core mode and fault state machine — IDLE, PID, and RAW modes entered
via SET_MODE (0x11), the latched ESTOP condition reachable from every mode and
released only by ESTOP_CLEAR, and the latched fw_fault state that zeroes PWM and
forces IDLE until RESET or reboot](arlo-mode-fsm.svg)
Source: [`src/arlo-mode-fsm.puml`](src/arlo-mode-fsm.puml)

## Mode set

Three modes, entered only via `SET_MODE` (0x11) with modes IDLE(0) / PID(1) /
RAW(2) [E32]:

| Mode | Behavior | Evidence |
|---|---|---|
| `IDLE` | relay off, PWM centered (1500 µs); only System/Config/`SET_MODE`/`ESTOP_CLEAR` accepted, plus `ESTOP`; other control messages → `NACK(WRONG_MODE)` | [E32], protocol §5.2 |
| `PID` | relay on, closed-loop rate tracking (2 wheel PIDs) on the 50 Hz control tick; `CMD_VEL` clamped to `lim.v_max`/`lim.w_max` | [E32], [E48], protocol §5.2 |
| `RAW` | relay on, PID bypassed, PWM straight to motors (1500 µs center, ±500 µs) | [E32], [E34], protocol §5.2 |

Mode entry into PID/RAW is refused while a fault is latched:
`NACK(ESTOP_ACTIVE)` while ESTOP is latched [E45], `NACK(NVM_ERROR)` on an NVM
fault [E84], `NACK(FW_FAULT)` while `fw_fault` is latched [E50].

## Mode transitions

| From → To | Trigger | Evidence |
|---|---|---|
| boot / reset → `IDLE` | every boot lands in IDLE; an INVALID config blob loads defaults + config-blob fault → `nvm_error` (STATUS bit3) | [E83], [E97] |
| `IDLE` → `PID` / `RAW` | `SET_MODE` (0x11), subject to the latch refusals above | [E32] |
| `PID` → `IDLE` | `SET_MODE(IDLE)` | [E32] |
| `PID` → `PID` | no fresh `CMD_VEL` for 2 s (`tmo.cmd_s`) → command ramps to zero through the accel limiter; `cmd_timeout_active` (STATUS bit1) set | [E48] |
| `RAW` → `IDLE` | `SET_MODE(IDLE)`, or the RAW watchdog: no `RAW_MOTOR`/`PING` within 200 ms → zero motors → IDLE | [E32], [E46] |

**RAW two-step arm.** `SET_MODE(RAW)` only arms the mode; the motors energize
on the first `RAW_MOTOR` (0x34) with nonzero PWM, and any `RAW_MOTOR` after
watchdog expiry is rejected until RAW is re-entered [E32], [E34], protocol §5.2.
`RAW_MOTOR` is fire-and-forget (never ACKed) and feeds the RAW watchdog
[E19], [E34]. The watchdog window `tmo.raw_watchdog_ms` is ROM-bounded to
[50, 500] ms (default 200 ms) — a bounded safety envelope, not a free knob
[E103].

## Latched ESTOP condition

ESTOP is not a mode — it is a latched condition available in every state
[E42], [E43].

- `ESTOP` (0x12) is accepted in **all** modes including IDLE (amendment v0.2);
  in IDLE it latches too [E33].
- Entry effect: relay cut + PWM center + latch; `estop_latched` (STATUS bit0)
  set on entry, cleared only by `ESTOP_CLEAR` [E43], [E45].
- Release is `ESTOP_CLEAR` (0x13, magic `0x53544F50`) only — no auto-restart;
  `false` on the ROS stop topic never clears it [E44].
- Mode entry while latched → `NACK(ESTOP_ACTIVE)` [E45].

## Latched fw_fault state

A firmware-internal fault can fire from any mode and lands the board in the
latched `fw_fault` state, which forces IDLE [E50], [E98].

- Codes: `loop_overrun`, `wdt_reset`, `hard_fault`, `encoder_implausible`
  (a WDT-caused boot latches `fw_fault(wdt_reset)` and stays IDLE) [E97], [E98].
- Entry effect: zero PWM + relay off + latch; `fw_fault` = STATUS flags bit9,
  error code 11 [E29], [E50].
- `FAULT` (0x50) is pushed on active/latched mask change and is **never
  ACKed**; `FAULT_GET` (0x51) polls the latched fault [E27], [E28].
- Latched until `RESET` magic or reboot — no live clear; while latched, PID/RAW
  entry is `NACK(FW_FAULT)` [E50], [E98].
- `estop_latched` (bit0), `nvm_error` (bit3), and `fw_fault` (bit9) are three
  distinct STATUS faults [E98].

## Boot behavior with an INVALID blob

Every boot lands in IDLE [E97]. With no VALID config slot and ≥1 INVALID slot,
defaults load and a config-blob fault raises `nvm_error` (STATUS bit3) [E83];
an INVALID cal blob falls back to the identity table with the same `nvm_error`,
and `SET_MODE(PID/RAW)` is refused with `NACK(NVM_ERROR)` until the NVM state
is repaired [E84].

## Grading notes

Every state, transition, and guard drawn above is grade **F** in the
[ledger](arlo-evidence.md) (solid borders in the diagram). Two adjacent points
are **unknown** and deliberately not drawn: a physical e-stop button /
hardware interlock (deferred to bead F4) [E101], and fault-log persistence
across resets — the latch lives in RAM only and RESET clears it [E105].
