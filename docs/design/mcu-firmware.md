> **Provenance** — Kind: `derived-guide` · Component design derived from the
> frozen specs in [`../specs/`](../specs/) and never overriding them. Set
> index: [arlo-index.md](../architecture/arlo-index.md). Evidence IDs `[E##]`
> → [arlo-evidence.md](../architecture/arlo-evidence.md). Follows the Chief
> Architect component-design template (nine sections); unresolved decisions
> are listed separately from frozen requirements in §9.

# Component Design — MCU Firmware (`arlobot_core` + adapters)

**Component:** the C11 firmware — shared core library, port seam, sim adapter,
and (deferred) PSoC 5LP adapter. **Audience:** implementers of beads M1/M2/M4
and reviewers checking firmware behavior against the frozen specs.

## 1. Purpose and scope

The firmware is the safety-relevant controller of the robot: it owns the mode
state machine, the motor outputs, the on-board watchdogs, and the persistent
config/cal blobs, and it speaks the frozen link protocol to exactly one host
at a time. It exists so that **every safety-critical behavior runs on the MCU
without host cooperation** — the host layers are convenience, the MCU layers
are the guarantee ([safety §1](../specs/safety-v0.md)).

In scope:

- `firmware/core/` — the pure-C11 `arlobot_core` static library
  ([plan §2](../specs/repo-plan-v0.md), [arlo-modules.md](../architecture/arlo-modules.md)).
- `firmware/ports/` — the include-only hardware interface (§4 below).
- `firmware/adapters/sim/` — the host-compiled sim twin (the M1–M3 test vehicle).
- `firmware/gen/` — generated codec consumed by the core (authored by the
  codegen pipeline, designed in
  [protocol-shared-data.md](protocol-shared-data.md)).
- `firmware/adapters/psoc5/` — the PSoC Creator project + hand-written
  adapters: **designed here, implemented at bead F4** [E126].

Out of scope (frozen): firmware update over the link, CAL mode, sensor
payloads, MCU-side multi-session arbitration
([protocol §10](../specs/arlobot-protocol-v0.md)); the ROS bridge and CLI
([host-link-cli-cal.md](host-link-cli-cal.md),
[ros-bridge-deployment.md](ros-bridge-deployment.md)).

## 2. Responsibilities

| # | Responsibility | Frozen source |
|---|---|---|
| R1 | Frame codec: COBS + CRC-16/CCITT-FALSE framing, envelope, desync flush | protocol §1 [E9], [E17] |
| R2 | Session gate: HELLO/version negotiation, window-1 command dispatch, ACK/NACK rules | protocol §2, §3 [E13], [E127] |
| R3 | Mode FSM: IDLE/PID/RAW with latched ESTOP and `fw_fault` conditions | protocol §5.2, safety §3 [E42], [E32] |
| R4 | Control: 2-wheel PID + accel limiter on the 50 Hz tick; RAW direct PWM | protocol §5.2, safety §1 [E48] |
| R5 | Odometry: wrap-safe encoder deltas, midpoint integration, `arlo_sincos` | protocol §4.1 [E70], [E51] |
| R6 | Config store: 19-key RAM config with ROM bounds enforced at every boundary | safety §7, protocol §7 [E54], [E55] |
| R7 | NVRAM: A/B slot state machines, commit algorithm, boot validation | nvram §2–§7 [E74], [E77] |
| R8 | On-board safety layers L2–L5 (PID timeout, RAW watchdog, loop-health monitor, WDT feed) + FAULT reporting | safety §1–§6 [E90], [E50] |
| R9 | Telemetry scheduling: STATUS/ODOM at configured rates, `t_ms` timestamps | protocol §2 map, §4 [E36] |

Responsibility boundaries that matter for review: the core never touches
hardware directly (R1–R9 go through ports, §4), never writes flash except via
the R7 commit path, and never trusts host input without the R6 bounds table.

## 3. Internal decomposition

Layout is frozen in [plan §2](../specs/repo-plan-v0.md); this section records
the *design intent* of each unit, not the file list (see
[arlo-modules.md](../architecture/arlo-modules.md) for the container view).

| Unit | Design role | Key coupling rule |
|---|---|---|
| `framing.c` | byte-stream ↔ frame queue; owns the 50 ms byte-gap flush | depends only on `link.h` port |
| `session.c` | HELLO gate, seq/window-1 bookkeeping, ACK scheduling, dispatch table (generated enums) | calls into `modectl`/`config`/`nvmcore`; never touches motor/encoder ports |
| `modectl.c` | mode FSM, RAW two-step arm, RAW watchdog, ESTOP latch, settle hold, PWM/relay requests | sole writer of motor port outputs in normal operation |
| `pid.c` | 2-wheel PID + accel limiter; pure computation on the tick | no port access; unit-testable standalone |
| `odom.c` | differential-drive model per protocol §4.1 (midpoint, wrap-safe i32 deltas, fixed `dt` = 20 ms) | no port access beyond encoder delta input |
| `config.c` | RAM config store + ROM bounds table; validation entry points for CFG_SET/SAVE/load | bounds table is the single source of the safety §7 values |
| `nvmcore.c` | slot headers, blob state machines, commit algorithm, boot load | only module allowed to call `nvm.h` write/erase |
| `safety.c` | loop-health monitor (L4), encoder sanity, FAULT mask push, reset-cause classification at boot | reads `fault.h` port; forces IDLE via `modectl` |
| `app.c` | superloop: poll link → dispatch → 50 Hz control → telemetry sched → WDT feed | the only place execution order is defined (§5) |
| `gen/arlobot_codec.c` | generated message encode/decode + config-key table | regenerated from `protocol/spec.yaml`; never hand-edited [E116] |

**One core, two builds.** `arlobot_core` (core + gen) compiles identically into
the sim binary and the PSoC image — the sim is a twin, not a mock-up [E111],
[E114]. Any behavior difference between sim and hardware is therefore a port
adapter difference, which is the reviewable seam.

## 4. Provided and required interfaces

### 4.1 Required — the port seam (`firmware/ports/`)

The core compiles against include-only headers; implementations bind at link
time per target [E114], [E126]. This is the component's only external
dependency surface:

| Port | Contract (design intent) | Sim binding | PSoC binding (F4) |
|---|---|---|---|
| `link.h` | byte-stream TX/RX, nonblocking read into core buffer | TCP server, `TCP_NODELAY` [E16] | USB CDC (protocol §2) |
| `nvm.h` | `nvm_read` / `nvm_write_rows` / `nvm_erase_rows` | 2048 B file, nvram §9 policy | emulated EEPROM rows |
| `motor.h` | PWM µs set (1500 µs center) + relay enable | plant model in `plant.c` | TCPWM PWM + GPIO |
| `encoder.h` | raw counter read (quadrature decode is adapter-side) | simulated plant counters | GPIO/ISR counters |
| `time.h` | monotonic ms clock (`t_ms` basis) | host clock | SysTick/ms tick |
| `fault.h` | WDT feed, reset-cause query, `.noinit` hard-fault marker | `wdt_thread.c`, same gating rule [E95] | WDT/LVD/reset-cause registers [E104] |

Design rules for the seam: ports carry **no policy** (no watchdog *logic* in
`fault.h`, no slot logic in `nvm.h`); adapters may block only where the frozen
specs already sanction blocking (row writes, §6); the sim adapter must obey
the same gating rule as hardware (WDT feed gated on control-task liveness) so
sim evidence is meaningful [E95], [E111].

### 4.2 Provided — the wire contract

The firmware provides exactly the frozen protocol: message map (protocol §4),
payload formats (§5–§7), ACK scope (§3.4), timing summary (§9). Nothing is
designed here; the interface *is* the spec, implemented via the generated
codec. Consumers: the CLI, calibration tool, and bridge (see
[host-link-cli-cal.md](host-link-cli-cal.md),
[ros-bridge-deployment.md](ros-bridge-deployment.md)).

### 4.3 Provided — internal API to adapters

`app.h` exposes `app_init()` / `app_step()` (one superloop iteration) so each
adapter owns its own main loop/threading around the core; the sim adds fault-
injection hooks (`faultinj.c`) only in test builds (safety §9).

## 5. Behavior and concurrency

**Model:** single-threaded superloop — control tick, link RX, watchdog feed,
and NVRAM writes are sequential steps with no preemption inside the core.
This is an **assumption** [E131] (implied by the frozen timing budgets, not
stated); the design commits to it because every frozen timeout analysis
(500 ms save ACKs, ≈120/200 ms commit stalls) assumes no interleaving.
**Hardware-confirmed 2026-12-29** on the CY8C5888LTI-LP097 board: every
frozen budget held with link RX polled in the superloop, including across
the NVRAM commit stall ([f4-link-rx-timing](../reports/f4-link-rx-timing.md)).

Ordering inside one iteration (design choice within the frozen budget):
drain link RX → dispatch window-1 command → run 50 Hz control if due →
schedule telemetry → feed WDT (gated on control-task liveness, [E95]).
Consequences:

- A frame received mid-iteration is handled at the next dispatch point; the
  100 ms ACK budget bounds worst-case dispatch latency [E22].
- NVRAM commits block the loop for up to ≈120 ms (config) / ≈200 ms (cal)
  [E73]; during a commit the loop-health monitor (L4) is **suspended** and the
  WDT is fed between rows (safety §4) — this is the sanctioned blocker.
- ESTOP arriving mid-commit is deferred to commit completion (accepted risk
  C6, safety §8); the L6 relay backstop covers the gap physically.

Timing budgets the loop must fit (all frozen; see
[arlo-runtime.md](../architecture/arlo-runtime.md) for the full table):
50 Hz control tick (`dt` = 20 ms fixed), RAW watchdog 200 ms (ROM-bounded
[50, 500] [E103]), PID command timeout 2 s, WDT reset-mode 256–384 ms fixed
window (safety §2 C23, ADR-0044) [E95].

Mode/FSM behavior is specified in [arlo-state-machines.md](../architecture/arlo-state-machines.md)
and the frozen protocol §5.2 / safety §3; this design adds nothing to it.

## 6. Error and safety handling

The six-layer model is frozen ([safety §1](../specs/safety-v0.md),
[arlo-safety.md](../architecture/arlo-safety.md)); the firmware owns L2–L5
and cooperates with L6 by defaulting the relay de-energized. Design points
beyond the layer table:

- **Fault classification at boot** [E97]: reset cause is read first; a
  WDT-caused boot latches `fw_fault(wdt_reset)` before anything else runs;
  a `.noinit` magic marker upgrades the classification to `hard_fault` [E104].
  The board stays IDLE in all fault cases.
- **Three distinct STATUS latches** — `estop_latched` (bit0), `nvm_error`
  (bit3), `fw_fault` (bit9) — never conflated [E98]; `FAULT` (0x50) pushes on
  mask change and is never ACKed [E27].
- **Untrusted-input discipline on the command path**: NaN/inf `CMD_VEL` →
  `NACK(BAD_PAYLOAD)` without refreshing `cmd_age_ms`; finite absurd values
  clamped; ROM bounds at CFG_SET/SAVE/load (safety §7). The bounds table in
  `config.c` is the single enforcement point for all three call sites.
- **NVRAM torn-write defense**: commit writes only the non-VALID slot,
  read-back verify before ACK, no reset may fire mid-row-write — WDT margin
  ≫ 20 ms row time, and the frozen DLVI configuration interrupts instead of
  resetting [E80], [E140] (safety §2, nvram §4).
- **Sim↔hardware parity of error paths**: the sim fault-injection matrix S1–S18
  (safety §9) exercises L2–L5 in simulation; that is **simulated evidence
  only** — the hardware halves (T14/T16, safety §8.1 R1–R4, §8.2 V1–V6) are
  **F4-gated** and no CI result closes them [E139], [E126].

## 7. Resource constraints

| Constraint | Value / rule | Source |
|---|---|---|
| Language / libc | C11, `-Wall -Wextra -Werror`; no libc beyond `<stdint.h>`/`<string.h>`; no libm (core-internal `arlo_sincos`, ≤ 5e-7 abs error) | plan §2 [E51], [E115] |
| NVRAM | 2048 B, 16 B rows, erased 0x00; 4 slots (2×76 B config, 2×134 B cal) + headers; endurance ≥ 10k saves/slot even at hot derating — no wear leveling by design | nvram §1–§2, §8 [E72], [E82] |
| Blocking budgets | row write 10 ms typ / 20 ms max; commit stall ≈120/200 ms; save-ACK budget 500 ms | nvram §4, protocol §3.2 [E73], [E23] |
| Timing envelope | all frozen timers of §5; byte-gap flush 50 ms | protocol §9 |
| Build | `arlobot_core` STATIC via CMake; PSoC image built only by PSoC Creator 4.x from the canonical source roots referenced in place (`core`/`gen`/psoc `adapters`, [ADR-0043](../adr/0043-psoc-source-roots.md)); the `.cyprj` is Creator-maintained, never hand-edited | plan §3.1–§3.2 (as amended by C20) [E114], [E119] |
| Size | no cap below the silicon ceilings (CY8C5888LTI-LP097: 256 KB flash / 64 KB RAM); Release baseline measured 2026-12-29 — **27,424 B flash / 5,544 B RAM** (10.5 % / 8.5 %), re-measure each release; boot-stub floor 1,328 B / 2,512 B (2026-12-27) kept as historical baseline; nvram §13 covers NVRAM sizing only | [f3-flash-ram-measurement](../reports/f3-flash-ram-measurement.md) §7 |

## 8. Verification

Evidence classes are strictly separated (ledger grading; [E139]):

**Simulated / CI (closes M1/M2 code-complete markers only):**
- Unity suites per module (`test_framing`, `test_session`, `test_modectl`,
  `test_pid`, `test_odom`, `test_config`, `test_safety`, `test_nvmcore`)
  against CMock port mocks; `test_vectors` replays the shared vectors for
  C↔Python codec parity [E116].
- nvram T1–T13, T15, T17 in `test_nvmcore`; protocol conformance via the
  sim twin; safety S1–S18 fault-injection matrix (safety §9).
- All run under `tools/ci.sh` (the only entry point; authoritative step list
  in its header) [E120].

**Human-gated (F3):** the PSoC Creator build of the source-root project —
cannot run
in the acceptance environment (no Windows/Creator); stays open until a human
attaches the build report [E126], [E139].

**Hardware-gated (F4):** on-target items only — safety §8.1 R1–R4 (relay
backstop, overcurrent, physical interlocks), §8.2 V1–V6 (incl. V6 LVD trip
evidence [E140]), nvram T14/T16 (golden-blob parity, torn-write on real
flash), WDT/LVD behavior on silicon. **No simulated or CI evidence closes any
F4 item**; the deployment rig for these tests follows
[ADR-0025](../adr/0025-robot-deployment-topology.md) (off-board host assumed).

## 9. Unresolved decisions

Listed separately from frozen requirements per the template. None of these
block M1–M3; each names its gate.

| # | Open point | Status / gate |
|---|---|---|
| D1 | PSoC adapter implementations (CDC buffering, PWM/encoder ISR layout, LVD wiring) | **In progress** [E126] — bead arlobot-v1o.2 (F2, host-buildable) un-parked 2026-12-27; adapters landed under `firmware/adapters/psoc5/adapters/` and confirmed linked in the 2026-12-29 Creator build ([f3-flash-ram-measurement §7](../reports/f3-flash-ram-measurement.md)); WDT-integration follow-up arlobot-j8og open; on-target confirmation at F4; design here fixes only the port contracts |
| D2 | Flash/RAM byte budget for the PSoC image | **Resolved 2026-12-29** — frozen rule: no cap below the silicon ceilings (256 KB flash / 64 KB RAM), measured Release baseline **27,424 B flash / 5,544 B RAM** (10.5 % / 8.5 %), re-measure each release; floor figures of 2026-12-27 superseded — [f3-flash-ram-measurement §7](../reports/f3-flash-ram-measurement.md) |
| D3 | Superloop-vs-interrupt placement of link RX on hardware (the [E131] single-thread assumption at the adapter level) | **Resolved 2026-12-29** — superloop link RX confirmed on hardware: worst commit-stall ACK 97.6 ms, load PING max 7.9 ms, zero lost frames; no ADR-0016 interrupt redesign opened — [f4-link-rx-timing](../reports/f4-link-rx-timing.md) |
| D4 | Physical e-stop interlock and motor-driver overcurrent cutoff | **U** — frozen as F4 hardware requirements R1/R2 (safety §8.1), not firmware scope [E101], [E102] |
| D5 | Fault-log persistence across resets | **U** — latch is RAM-only today [E105]; parked with reason: no frozen requirement and no v0 consumer of cross-reset fault history; revisit at M5 scoping or if field debugging demands it |
| D6 | Onboard-SBC deployment effects on the F4 rig | **U** — rides the open A-vs-B decision in [ADR-0025](../adr/0025-robot-deployment-topology.md) [E142] |

Everything not listed in this section is frozen: this document restates no
table from the specs, and any conflict between this page and
[`../specs/`](../specs/) is resolved in favor of the specs (ADR-0016).
