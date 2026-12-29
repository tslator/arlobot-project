> **Provenance** — Kind: `derived-guide` · Component design derived from the
> frozen specs in [`../specs/`](../specs/) and never overriding them. Set
> index: [arlo-index.md](../architecture/arlo-index.md). Evidence IDs `[E##]`
> → [arlo-evidence.md](../architecture/arlo-evidence.md). Follows the Chief
> Architect component-design template (nine sections); unresolved decisions
> are listed separately from frozen requirements in §9.

# Component Design — Host Link Client, Console CLI, and Calibration Capture

**Component:** the ROS-free Python `arlobot` dist's non-bridge half —
`host/src/arlobot/link/`, `cli/`, `cal/` [E106]. **Audience:** implementers of
M1/M2 host beads and reviewers of operator-facing behavior.

## 1. Purpose and scope

This component is the **operator's hands on the link**: a reusable session
client (framing, window-1 reliability, port ownership), the `arlo` console
verbs, and the `arlo cal capture` procedure. It exists so every host↔MCU
interaction — interactive or scripted — goes through **one** client
implementation with identical session, retry, and safety semantics, and so
calibration is a reproducible, auditable procedure rather than ad-hoc commands.

In scope:

- `link/` — framing, session client, retries, `flock` ownership, transports
  (USB CDC, sim TCP, bridge relay) ([plan §2](../specs/repo-plan-v0.md)).
- `cli/` — the `arlo` console: `hello`, `status`, `mode`, `cmd`, `estop`,
  `estop-clear`, `ping` [E106], plus `arlo cal` entry.
- `cal/` — the capture procedure per
  [cal-capture-v0](../specs/cal-capture-v0.md).

Out of scope: the ROS 2 bridge
([ros-bridge-deployment.md](ros-bridge-deployment.md)); the generated codec
itself ([protocol-shared-data.md](protocol-shared-data.md)); MCU-side
behavior ([mcu-firmware.md](mcu-firmware.md)). The dist stays ROS-free; only
the bridge imports `rclpy`, lazily (plan D5) — nothing in this component may
import ROS.

## 2. Responsibilities

| # | Responsibility | Frozen source |
|---|---|---|
| R1 | Frame encode/decode via the generated codec; COBS + CRC framing on any transport | protocol §1 |
| R2 | Session: `HELLO` gate + major-version refusal, seq counter, window-1 dispatch, ACK/NACK with ≤3 retries (100 ms; 500 ms for `CFG_SAVE`/`CAL_WRITE_TABLE`) | protocol §2, §3.1–§3.2 [E22], [E23], [E127] |
| R3 | Port ownership: acquire/release `flock`; "port busy — use --via-bridge" on contention; relay client for the bridge's local TCP socket | protocol §2 [E110] |
| R4 | Console verbs with the cal-style exit-code conventions | plan §2 (`cli/`), cal §9 |
| R5 | Calibration orchestration: preconditions gate, 20 Hz fire-and-forget heartbeat, ladder timing/settling, table assembly, write/readback/validation spin, JSONL artifact | cal §1–§9 [E61], [E66] |
| R6 | Config hygiene: live `CFG_SET` only from tools; restore owned values on exit; never `CFG_SAVE` implicitly | protocol §3.2 B6 pattern, nvram §10 |
| R7 | Abort-fast on ESTOP / watchdog expiry / link loss / NACK-after-retries, with the frozen abort sequence and distinct exit codes | cal §6, §9 |

## 3. Internal decomposition

Design intent behind the frozen `plan §2` layout:

| Unit | Design role | Coupling rule |
|---|---|---|
| `link/` transports | one byte-stream interface, three bindings: `serial` (CDC, `flock`-guarded), `tcp` (sim, `TCP_NODELAY` [E16]), `relay` (bridge local socket, session-blind [E110]) | transports never parse protocol frames |
| `link/` session client | the **only** place window-1 + retry + timeout logic exists; CLI and cal both drive it | no CLI/cal knowledge inside |
| `link/` ownership | `flock` acquire/release around the serial transport; failure is an error result, never a silent retry | one function, both entry points |
| `cli/` | thin verb layer: parse args → one or a few client calls → print + exit code | no protocol logic of its own |
| `cal/ladder` | ladder generation + step timing state machine (discard 700 ms, 800 ms window, median, settling gate, retries — cal §4, cited not restated) | pure logic; clock/IO injected for testability |
| `cal/assembly` | table assembly rules + gates (cal §5) | pure logic |
| `cal/run` | procedure driver: session handling, heartbeat task, abort-fast checks, write/readback/spin (cal §6–§7) | drives the client; owns the run clock |
| `cal/artifacts` | JSONL writer (cal §9) | append-only, flushed per record |

**Heartbeat concurrency (the one real concurrency decision here):** the 20 Hz
`RAW_MOTOR` heartbeat (cal §4) runs independently of ladder progress —
`RAW_MOTOR` is ACK-exempt and window-exempt (protocol §3.4, B2 amendment), so
the heartbeat never serializes on the command window [E19]. The design keeps
this single-threaded: the run driver ticks a 50 ms scheduler in its own loop
and interleaves heartbeat sends with dwell/sample polling; no threads, no
asyncio. Rationale: the whole procedure is deadline-loose (seconds per point)
and single-threaded code keeps the abort-fast path trivially synchronous —
an abort cannot race a concurrent writer.

## 4. Provided and required interfaces

### 4.1 Required

- **The MCU link contract** — everything in protocol §1–§5 via the generated
  Python codec ([protocol-shared-data.md](protocol-shared-data.md)).
- **The sim board** as the M1–M3 test peer (TCP, `TCP_NODELAY`, multi-client
  `HELLO`-handover rules, protocol §2 [E16], [E26]).
- **The bridge relay** (local TCP socket relaying raw COBS frames, session-
  blind) as the only path to a port a running bridge owns [E110].
- Serial device access (POSIX `flock`); the serial library is pyserial per
  [ADR-0026](../adr/0026-serial-library-cdc-semantics.md) (§9 D1 resolved).

### 4.2 Provided

- **`LinkClient` API** to CLI/cal/bridge alike: `open(transport)`, `hello()`,
  `command(msg) → ack|nack|timeout`, `close()` — window-1 and retries hidden.
  The bridge imports the same client (its design reuses this component).
- **`arlo` console** — the seven v1 verbs [E106] plus `arlo cal capture`
  (flags per cal §8) and the X1 tuning verbs `arlo tune capture|report|apply`
  (step-response FOPDT fit → ZN PI proposal; `apply` is two-gated —
  reviewed `proposal.json` + `--confirm` — refuses out-of-bounds proposals
  before touching the link, and `--rollback` restores the capture's config
  snapshot). Exit-code conventions follow cal §9 across the CLI, plus
  `6 = validation fail` for the X2 verbs.
- **`arlo validate run|report`** (X2) — six fixed motion profiles (straight
  fwd/bwd, rotate cw/ccw, one-wheel cps sweep) whose measured metrics are
  gated against a committed sim-derived baseline
  (`host/src/arlobot/validate/baseline/`). `run` requires PID mode, clamps
  every command to `lim.v_max`/`lim.w_max`, refreshes `CMD_VEL` at more than
  twice the `tmo.cmd_s` rate, and clears odometry per profile. `report` is
  offline.
- **Calibration run artifacts** — one JSONL per run (audit trail, per-point
  records, gate verdicts, final table, readback + spin results; cal §9) and
  the frozen exit-code table (0/1/2/3/4/5).
- **Tuning run artifacts** (X1) — one run dir per capture: `capture.jsonl`
  (header record = full config snapshot, which is also the rollback source;
  then raw SAMPLE records), `proposal.json` (the sole input to `apply` —
  apply never re-fits, so what was reviewed is what is written), and
  `apply.json` (proposal/rollback audit). `report` is fully offline.
- **Validation run artifacts** (X2) — one run dir per run: `NN-<profile>.jsonl`
  (header = plan + config snapshot, then every STATUS/ODOM/SAMPLE frame) and
  `summary.json` (per-metric measured/threshold/verdict plus the overall
  verdict), which `report` re-renders offline.
- **Session hygiene guarantees** callers can rely on: every exit path leaves
  the board IDLE and restores config the tool raised (cal §4 session rules);
  no tool ever sends `CFG_SAVE` implicitly [E53].

## 5. Behavior and concurrency

**Session lifecycle (all three entry points):** `flock` → open transport →
`HELLO` (refuse on major mismatch [E127]) → work → `SET_MODE(IDLE)` where
applicable → restore owned config → close → release `flock`. A repeated
`HELLO` is a control handover (protocol §2.2): the design surfaces this to
operators explicitly (the CLI prints that control was taken and the board is
now IDLE) because it silently stops the previous controller's motion.

**Window-1 discipline:** one outstanding ACKed command at a time [E18];
timeouts/retries exactly per protocol §3.2 (100 ms / 500 ms, ≤3 retries).
The heartbeat exception (cal §4 B2) is implemented as: heartbeat sends bypass
the window entirely; window-1 governs only handshake and telemetry-config
commands around the ladder.

**Cal run timeline** (structure only; values are frozen in cal §4–§7 and not
restated): precondition checklist + single typed confirmation (`--yes`
skips typing, checklist always prints) → `HELLO` → `CFG_SET telem.sample_hz
=100` (live) → two-step RAW arm → ladder loop with 20 Hz heartbeat →
assembly + gates → `CAL_WRITE_TABLE` (single message, 500 ms ACK budget) →
`CAL_GET_TABLE` byte-compare → validation spin (warn-only) → IDLE + restore
+ artifact close. Abort-fast checks (ESTOP flag, mode fell to IDLE, 500 ms
telemetry silence, NACK after retries) run at every scheduler tick; the abort
sequence is the frozen one (hold 1500 µs beats → IDLE → report + partial
artifact, cal §6).

**No pause-and-resume, no replay:** matches the frozen v0 stance (cal §6);
interrupted runs restart from scratch.

## 6. Error and safety handling

- **Exit codes are the operator-facing error surface** and are frozen (cal
  §9): distinct codes separate point failure (2), abort (3), MCU rejection/
  readback mismatch (4), and precondition/port-busy/version errors (5);
  a successful `--dry-run` exits 0.
- **Safety-relevant host rules are the MCU's, not ours:** the 200 ms RAW
  watchdog and 2 s PID timeout run on the board regardless of host state
  ([mcu-firmware.md](mcu-firmware.md) §6); the host's duty is to never be the
  thing keeping motors alive — hence the fire-and-forget heartbeat stops
  instantly on abort, and the CLI never re-sends control commands after a
  timeout is exhausted.
- **ESTOP/ESTOP_CLEAR verbs** are plain windowed commands; the component adds
  no local latch semantics — the MCU latch is the truth [E43], [E45].
- **Config restore with ownership check:** restore-on-exit writes back a
  saved value only if the live value still equals what the tool set (same
  concurrent-modification rule the bridge follows, protocol §3.2 B6 v0.6);
  a third party's value is never clobbered.
- **Crash behavior:** a killed tool leaves live config raised (accepted, same
  ruling as bridge B6 abnormal teardown) and the board's own watchdogs land
  it in IDLE; `flock` releases with the process automatically.
- **Evidence class:** everything here is verifiable in sim (cal §10 parity,
  heartbeat smoke per cal §8); hardware capture on a real rig is **F4-gated**
  and simulated parity never closes it [E139].

## 7. Resource constraints

| Constraint | Value / rule | Source |
|---|---|---|
| Python | ≥ 3.10 host package (index/plan D5); ROS-free dist, `rclpy` never imported by this component | plan D5, §2 |
| Dependencies | keep the runtime dist minimal (generated codec is PyYAML-free at runtime, D3/D10 [E117]); serial library: pyserial — pure Python, zero transitive deps (§9 D1 → [ADR-0026](../adr/0026-serial-library-cdc-semantics.md)) | plan §2, §5, §7 H0 |
| Timing | heartbeat 50 ms period with seconds-scale tolerance; ACK budgets per protocol §3.2; nominal full capture ≈ 70 s + 15 s spin (cal §8) | cal §4, §8 |
| Artifacts | one JSONL per run, flushed per record (crash-resilient audit trail) | cal §9 |
| Concurrency | single-threaded by design (§3); no asyncio/threading in cal/link | design decision |

## 8. Verification

**Simulated / CI (closes M1/M2 markers only):**
- pytest suites for framing/session client against the codec vectors, and for
  ladder/assembly as pure functions (clock injected).
- End-to-end against the sim board: full headless capture (`--yes`) meeting
  the frozen CI acceptance criteria (cal §10): recovery tolerance
  max(2 %, 50 cps), no PAVA merges on the clean plant, spin passes, seeded
  stall → exit 2 with failed point recorded.
- Heartbeat smoke requirement (cal §8 B2): steady 20 Hz, no ACK stalls, no
  watchdog re-arms, sim emits no ACK for 0x34.
- Contention tests: second opener gets "port busy — use --via-bridge" [E110];
  relay path reaches a bridge-owned board.
- All executed under `tools/ci.sh` [E120].

**Hardware-gated (F4):** real-rig capture (stand, battery behavior, USB CDC
timing) and the abort paths on hardware. No simulated evidence closes these
[E139], [E126].

## 9. Unresolved decisions

| # | Open point | Status / gate |
|---|---|---|
| D1 | Serial library + CDC connect/disconnect semantics on Linux (e.g. pyserial vs raw termios) | **Resolved (2026-12-22)** — pyserial + `flock` via `Serial.fileno()`; connect/disconnect semantics frozen in [ADR-0026](../adr/0026-serial-library-cdc-semantics.md); real-CDC `flock`/unplug confirmation is an F4 checklist item there |
| D2 | `--via-bridge` relay latency under bridge load (CLI responsiveness, not safety) | **Resolved (2026-12-23)** — measured with `tools/measure_relay_latency.py` under the approved load (STATUS 50 Hz + ODOM 100 Hz + continuous `cmd_vel` while LINK_UP + 2 concurrent relay consoles; probe = `CFG_GET` config read → ACK, n=200): **p50 41.8 / p95 42.3 / p99 42.3 / max 42.3 ms** — bar (p95 ≤ 100 ms, p99 ≤ 500 ms) met with headroom; R9 held at the tail (bridge `cmd_vel` control responses ≤ 0.1 ms). The ~42 ms floor is the bridge loop's 20 ms poll cadence (relay serviced once per step), not congestion. Corroborated on the real stack as CI runs it (committed C sim, STATUS 5 Hz fixed + ODOM clamped to the 50 Hz tick): p50 41.2 / p95 41.4 / p99 41.5 / max 42.5 ms. The relay stays session-blind by design [E110]; measuring required adding the frozen B7 `TCP_NODELAY` to the sim adapter's accepted sockets (`firmware/adapters/sim/link_tcp.c`) — without it Nagle + delayed-ACK inflated every sim reply by ~60 ms |
| D3 | Battery health is prompt-only (no battery telemetry in v0, cal §6) | frozen limitation — revisit only via protocol amendment |
| D4 | Calibration ergonomics if the onboard-SBC topology is chosen (where the CLI runs) | **U** — rides [ADR-0025](../adr/0025-robot-deployment-topology.md) [E142]; A-vs-B explicitly re-deferred to F4 (ADR-0025 addendum, 2026-12-22) |
| D5 | Custom ladder files / settle-knob exposure | frozen deferred (cal §8) — not re-decided here |

Everything not listed above is frozen: this document cites spec sections and
restates no table; conflicts resolve in favor of [`../specs/`](../specs/)
(ADR-0016).
