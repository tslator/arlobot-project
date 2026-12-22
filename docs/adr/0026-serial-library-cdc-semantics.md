# ADR-0026 — Serial transport: pyserial over raw termios; CDC connect/disconnect and `flock` semantics

**Status:** Accepted (2026-12-22)
**Source:** bead `arlobot-7ms.2` (M1 gate on [host-link-cli-cal.md](../design/host-link-cli-cal.md)
§9 D1) · [repo-plan-v0 §7 H0](../specs/repo-plan-v0.md) ·
[arlobot-protocol-v0 §2, §3.2 (v0.6)](../specs/arlobot-protocol-v0.md) ·
[ADR-0020](0020-bridge-session-link-rules.md) · [ADR-0025](0025-robot-deployment-topology.md) ·
evidence [E108], [E110] · change process [ADR-0016](0016-spec-change-process.md)

## Context

Design §9 D1 left open the serial-library choice for the `arlobot.link`
serial transport (pyserial vs raw termios) with one hard requirement —
`flock` support on the device node — and a gate: pick at M1, before the H0
transports land.

Adjudication inputs:

1. **The frozen plan already names pyserial.** repo-plan-v0 §7 H0's acceptance
   line reads "framing/session/retry over TCP + **pyserial** transports; flock
   port ownership …" — the only serial-library mention in the frozen specs.
   Choosing raw termios would therefore require an ADR-0016 plan amendment;
   choosing pyserial conforms to the frozen text as written.
2. **What the transport actually needs is small** (design §3): a byte stream,
   single-threaded blocking reads with timeouts, Linux-only (plan D11,
   ADR-0025 decision 1), nominal 1 Mbps baud that CDC ignores (protocol §1),
   no hardware flow control (the window-1 session and telemetry caps are the
   flow control, plan §7), and `flock` ownership (protocol §2 [E110]).
3. **Sandbox verification of `flock` semantics** (no physical CDC device is
   attached here; kernel 7.0.0-48-generic, Python 3.13.5; probes run against
   the closest available tty-class and devtmpfs nodes — results recorded here
   so the ADR is self-contained):

   | # | Probe (node class) | Result |
   |---|---|---|
   | T1 | second `LOCK_EX\|LOCK_NB` while held — `/dev/pts` slave (tty `tty_fops` path) | `EWOULDBLOCK` — real contention |
   | T2 | lock held by a process that is then killed | auto-released on process death |
   | T3 | fresh `open()` + `LOCK_EX` from the *same* process | conflicts — lock is per open file description |
   | T4 | plain `open()` + `write()` while locked | succeeds — `flock` is **advisory**; every link owner must cooperate |
   | T5 | `flock` contention on a devtmpfs node (`/dev/null`) | contention works (`EWOULDBLOCK`) — `/dev/ttyACM*` nodes are devtmpfs too |
   | T6 | pty slave read after master close | returns EOF (`b''`), **not** an error — a pty is *not* a faithful model of a CDC unplug |
   | T7 | stdlib `termios` capability check | **no `cfmakeraw`** in Python's `termios` module; no `B1000000` constant |

4. **pyserial facts relevant to the choice** (library behavior as documented;
   re-confirmed at H0 implementation): pure Python with zero transitive
   dependencies; exposes `Serial.fileno()`, so `fcntl.flock` applies to the
   device-node fd directly; asserts DTR|RTS on POSIX open by default; wraps
   low-level `OSError`s into `SerialException` (the underlying errno remains
   only via the exception context); offers `exclusive=True` (Linux
   `TIOCEXCL`) as a *different* exclusion mechanism than `flock`.

## Decision

1. **pyserial is the serial transport library.** Rationale: (a) it is what the
   frozen plan §7 H0 already names — no amendment needed (ADR-0016); (b) pure
   Python with zero transitive deps is consistent with design §7 "keep the
   runtime dist minimal" (the bar there is the PyYAML-free codec, D3/D10);
   (c) it owns the fiddly, easy-to-get-wrong parts — raw-mode factory (the
   stdlib has no `cfmakeraw`, probe T7), arbitrary baud (the stdlib has no
   1 Mbps constant), `VMIN`/`VTIME` timeout handling — as tested library code
   rather than ours; (d) the frozen `flock` requirement is satisfied
   unchanged via `Serial.fileno()` (T1–T5 above).
   **Rejected: raw termios** — it would force a plan amendment to H0,
   re-implements battle-tested library code, and saves no dependency
   footprint (pyserial adds none transitively).
   Pin `pyserial>=3.5,<4` in `host/pyproject.toml` when H0 lands; the exact
   floor is confirmed against PyPI at H0 (this sandbox has no network, so the
   current release line was not re-verified here).
2. **`flock` is the sole ownership mechanism** (frozen protocol §2 [E110]):
   apply `fcntl.flock(serial.fileno(), LOCK_EX | LOCK_NB)` immediately after
   `Serial.open()`. On `EWOULDBLOCK`: close the port and report
   "port busy — use --via-bridge" — CLI exits 5 (cal §9 port-busy class);
   bridge startup failure is terminal with non-zero exit (v0.6, ADR-0020
   decision 1), never a silent retry. Pyserial's `exclusive=True`
   (`TIOCEXCL`) is **not** used: two exclusion mechanisms invite split-brain
   ownership, and `flock` is the frozen inter-process contract between bridge
   and CLI. The open→flock window is benign: the lock is advisory (T4), no
   bytes are read or written before it is held, and the loser closes
   immediately.
3. **CDC connect sequence** (binding on the H0 serial transport): resolve a
   stable device path — prefer the `/dev/serial/by-id/…` udev symlink, since
   raw `/dev/ttyACMn` numbering is not replug-stable → `Serial(...)` open
   with `rtscts=False, dsrdtr=False` (no hardware flow control), nominal
   `baudrate=1_000_000` (CDC-ignored, protocol §1), read/write timeouts per
   the session budgets → `flock` (decision 2) → `HELLO`. Never open at
   1200 baud: PSoC 5 CDC bootloader entry is a 1200-baud DTR pulse, and the
   normal open sequence must not approach it.
4. **CDC disconnect semantics:** any read failure (`SerialException`),
   zero-length read, or write failure on the open port is **link loss**:
   close the fd (the `flock` releases with it), then follow the frozen
   ADR-0020 reconnect policy — bounded backoff 0.5 s → 1 s → 2 s, cap 5 s;
   on return, re-open + re-`flock` + re-`HELLO`; no session resumption, no
   `cmd_vel` replay. The transport does **not** branch on errno: pyserial
   wraps the underlying `OSError` (expected `ENXIO` on unplug — unverified
   here, see below), and every failure mode lands on the same safe path
   (the MCU's own watchdogs land the board regardless, design §6). A
   re-enumerated device is a **new inode**: a lock on the old node never
   carries over, which is exactly why ADR-0020 mandates re-`flock` after
   reconnect (T3: locks are per open file description).
5. **Crash behavior:** `flock` releases automatically when the holding
   process dies (T2) — matching design §6 ("`flock` releases with the
   process automatically"). No lock files, no stale-lock cleanup.

## Hardware confirmation still required at F4

No physical CDC device was attached in the decision sandbox; the probes above
ran on tty-class (`/dev/pts`) and devtmpfs nodes as the closest available
substitutes. The F4 rig must confirm, on a real `/dev/ttyACM*` node:

1. `flock` contention (`EWOULDBLOCK`) and release-on-process-death behave on
   `cdc-acm`/devtmpfs as verified on the substitute nodes (T1/T2/T5).
2. The read errno on physical unplug (expected `ENXIO`) and the fate of an
   in-flight blocking read — note the pty analog (T6) returned EOF, so this
   is genuinely unverified.
3. pyserial's DTR|RTS assertion at open causes no PSoC 5 reset and no
   bootloader entry (decision 3 keeps the 1200-baud trigger unreachable).
4. Replug timing: new inode, `/dev/serial/by-id` symlink stability, and
   re-open latency within the frozen backoff budget.
5. Close semantics: pending TX is drained (`tcdrain`) before close on clean
   exit, so the final frame is not truncated.

## Consequences

- `host/pyproject.toml` gains its **first runtime dependency** (`pyserial`)
  when H0 lands; the generated-codec runtime stays PyYAML-free (D3/D10
  unchanged) and the dist stays ROS-free.
- [host-link-cli-cal.md](../design/host-link-cli-cal.md) §9 D1 is marked
  resolved pointing here; its §4.1 and §7 "open point" references are
  updated in the same change set.
- **No amendment stamp:** this decision *conforms to* frozen plan §7 H0
  ("pyserial transports") rather than changing frozen content; §9 D1 is
  derived-guide content (ADR-0016).
- No new evidence-ledger row: D1 was tracked as **U** in design §9 rather
  than in the ledger (existing practice for §9 items); the F4 list above is
  the checklist, referenced from §9.
- The H0 serial transport implements decisions 2–4 verbatim behind the
  byte-stream transport interface (design §3); the TCP and relay transports
  are unaffected.
