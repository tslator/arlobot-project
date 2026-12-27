> **Provenance** — Kind: `derived-guide` · Follows the frozen specs in
> [`../specs/`](../specs/) and never overrides them. Set index:
> [arlo-index.md](arlo-index.md). Evidence IDs `[E##]` →
> [arlo-evidence.md](arlo-evidence.md).

# ArloBot Core — Runtime

**Viewpoint:** Runtime. **Question:** what runs when — boot, session start,
periodic work, and the timing budgets everything must fit in?

![ArloBot Core runtime sequence — boot with reset-cause and slot load, HELLO
session gate, steady-state telemetry and control loops, failure timing](arlo-runtime.svg)
Source: [`src/arlo-runtime.puml`](src/arlo-runtime.puml)

## Boot sequence (board or sim)

1. Reset / power-on; boot code reads the reset cause — a WDT-caused boot
   latches `fw_fault(wdt_reset)` and the board stays IDLE (no `watchdog_fault`
   STATUS bit exists; bit1 is `cmd_timeout_active`) [E97].
2. Load newest **valid** config slot — header CRC plus ROM range-checks; no
   VALID slot → defaults loaded + config-blob fault → `nvm_error` (STATUS
   bit3) [E77], [E79], [E83].
3. Load newest valid cal slot; cal blob INVALID → identity fallback defaults +
   `nvm_error`, and `SET_MODE(PID/RAW)` is refused with `NACK(NVM_ERROR)` [E84].
4. Start the hardware watchdog feed loop (reset mode, 200 ms timeout, fed once
   per superloop gated on control-task liveness) [E95].

## Session start

The board accepts **only HELLO and PING** until a successful HELLO exchange;
any other command gets `NACK(NOT_READY)` [E13]. HELLO_ACK carries `board_id`
(session identity; sim reports the fixed constant `0x51C7_0001`), `caps`, and
firmware version fields [E15], [E129], [E130]. A protocol **major**-version
mismatch refuses the session [E127]. In sim, control transfers to the client
that most recently completed `HELLO`; commands from non-controlling clients
are `NACK(BUSY)` until they re-send `HELLO` [E26]. A repeated `HELLO` is a
control handover: the MCU forces IDLE (zero PWM, relay off), disarms the RAW
watchdog, and frees the command window; safety latches, live config, and NVRAM
state survive it (protocol §2.2, amendment v0.4) [E26].

## Periodic behavior and timing budgets

| Activity | Rate / budget | Evidence |
|---|---|---|
| PID control tick | 50 Hz (fixed per-tick `dt` = 20 ms; odometry integrated per protocol §4.1) | [E48] |
| `STATUS` (0x20) | `telem.status_hz` (bridge forces ≥ 1 Hz) | [E30], [E36] |
| `ODOM` | `telem.odom_hz`; `v`/`w` are instantaneous measured chassis velocities per the protocol §4.1 forward conversion, pose integrated per the §4.1 midpoint rule | [E36] |
| `RAW_MOTOR` inbound heartbeat | 20 Hz from `arlo cal capture`, fire-and-forget | [E47] |
| RAW watchdog | 200 ms without `RAW_MOTOR`/`PING` → zero motors → IDLE; liveness is client-blind (any decodable `PING` from any client feeds while READY; pre-`HELLO` `PING` never feeds — protocol v0.9) | [E46] |
| PID command timeout | 2 s without fresh `CMD_VEL` → ramp command to zero through the accel limiter (STATUS bit1) | [E48] |
| ACK timeout (default) | 100 ms, ≤ 3 retries, then report link fault | [E22] |
| ACK timeout (`CFG_SAVE`, `CAL_WRITE_TABLE`) | 500 ms (row-write budget) | [E23], [E73] |
| Host link-loss timer | 500 ms telemetry silence | [E24] |
| Hardware WDT feed window | 200 ms | [E95] |

## Concurrency model

The core is a single-threaded superloop on the board: control tick, link RX,
watchdog feeding, and NVRAM writes are sequential steps — there is no
preemption inside the core (**assumption** [E131]: implied by the frozen
specs' single-loop timing budgets; not stated as a requirement). NVRAM row writes
(10 ms typ / 20 ms max) block the loop, which is exactly why the two save
commands got the 500 ms ACK timeout [E23], [E73]. A reset must never occur
during a row write [E80].

## Failure timing

- Link silent: RAW mode zeros the motors and returns to IDLE at 200 ms; PID
  keeps tracking until the 2 s command timeout ramps the command to zero
  through the accel limiter [E46], [E48], [E92].
- The bridge detects link loss at 500 ms of telemetry silence, zeroes
  `cmd_vel`, and marks status stale; board-side safety is the MCU's own
  watchdogs, not the host [E24], [E25].
- On transport loss the bridge retries with bounded backoff (0.5 s → 1 s → 2 s,
  cap 5 s); on return it re-acquires `flock`, re-runs `HELLO` (§2.2 handover
  lands the board in IDLE), and re-applies B6 — no session resumption, no
  `cmd_vel` replay [E134].
- A bridge loop iteration exceeding the pinned 200 ms deadline (non-configurable,
  checked at the start of the next iteration) zeroes `cmd_vel` and marks stale;
  forwarding resumes only via the link-loss recovery path [E137].
- Latched `fw_fault` forces IDLE (zero PWM, relay off) and blocks mode entry
  with `NACK(FW_FAULT)`; `FAULT` (0x50) is pushed on mask change [E27], [E29],
  [E50].
- Firmware wedged → hardware WDT resets the device at 200 ms; the boot then
  reports `fw_fault(wdt_reset)` and stays IDLE [E95], [E97].
