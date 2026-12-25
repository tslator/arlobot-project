> **Provenance** — Kind: `remediation-plan` · Derived from an independent review
> (2026-12-25) and its two feedback rounds; tracks work under epic
> `arlobot-pry`. Does not override the frozen specs
> ([`../specs/safety-v0.md`](../specs/safety-v0.md) §3, §5 case S5).
> Set index: [arlo-index.md](../architecture/arlo-index.md).

# Remediation Plan — Sim WDT Cross-Thread Races and Late-Feed Arithmetic

**Component:** `firmware/adapters/sim/wdt.c|h`, the S5 reset path in
`firmware/adapters/sim/main.c`, `firmware/test/test_wdt.c`, and the sanitizer
CI legs. **Audience:** implementers of epic `arlobot-pry` and reviewers of
sim watchdog behavior.

## 1. Defects

**D1 — C11 data races (UB).** `wdt_thread()` (monitor pthread) reads
`g_wdt.running`, `g_wdt.expired`, `g_wdt.last_feed_ms`, and the callback
fields while `wdt_feed()` / `wdt_stop()` write from the superloop. All are
plain `volatile` — volatile provides neither atomicity nor happens-before
(C11 §5.1.2.4 only forbids eliding the access; unsynchronized concurrent
non-atomic access is a data race, §1.9p10). `main.c` adds a second latch,
`g_wdt_expired`, written by the expiry hook **on the monitor thread** and
polled/cleared by the superloop. Confirmed empirically with helgrind:
10 "Possible data race" reports covering `running`, `expired`,
`last_feed_ms`, and the test's own `g_cb_count`.

**D2 — late-feed arithmetic defect.** `wdt_thread()` reads the clock
(`wdt_now_ms()`) **before** reading `last_feed_ms` (confirmed in the gcc 13
`-O2` disassembly: `call clock_gettime` then `movl 24+g_wdt`). A feed
landing between the reads makes `last_feed_ms > now`, the unsigned delta
wraps to ≈2³², and the monitor falsely expires. Because timestamps are
milliseconds, a natural hit additionally requires the feed to cross a ms
tick inside the read window; the window is normally nanoseconds wide but
scheduler preemption between the reads can widen it. **The defect is proven
(widened-window repro: false expiry on poll 4, `wrap_hits=1`); its natural
frequency is unmeasured** — 0 hits in 595 polls establishes at most a weak
upper bound, not a rate. C11 atomics alone remove D1's UB but do **not**
remove D2: the compound {clock read, timestamp read, compare} still needs
serialization.

**Not a defect (withdrawn claims).** The callback fields `on_expiry`/`user`
are *not* independently racy: under the single-control-thread contract they
are written between `pthread_join` and `pthread_create`, which are full
synchronization edges. Snapshotting them is not a synchronization fix. The
initial "TSan needs `vm.mmap_min_addr ≤ 32768`" conclusion was also
unsupported — see §5.

## 2. Design decisions (settled in review)

- **D-A Strict window.** `wdt_feed()` takes the mutex and updates
  `last_feed_ms` only if `!expired && (uint32_t)(now - last_feed_ms) <
  timeout_ms`. A feed arriving after the window elapsed cannot extend a
  passed deadline, even if the monitor has not reached its decision yet.
  Guarantee: *no feed within the window ⇒ expiry* (within condvar wake
  latency). A feed defeats expiry only by landing inside the window —
  matching hardware, where a refresh before counter overflow defeats the
  reset and overflow/reset are atomic.
- **D-B Well-defined, not predictable, stop winner.** The mutex makes
  expiry-vs-stop deterministic per acquisition, but either outcome is
  legal: expiry-wins may run the callback *during* `wdt_stop()` (the join
  waits for it); stop-wins exits without latch or callback.
- **D-C Lock discipline.** Callback invoked **outside** the lock;
  `pthread_join` performed **outside** the lock; the callback must never
  call `wdt_stop()` (self-join deadlock) — stated in the header contract.
- **D-D Single latch.** The duplicate `g_wdt_expired` flag in `main.c` is
  removed; the superloop polls `wdt_expired()`. Reset behavior preserved:
  `sim_boot_reset(); g_wdt_expired = 0; wdt_start(...)` becomes
  `sim_boot_reset(); wdt_start(...)` — `wdt_start` already clears the latch.
- **D-E Scope.** Sim-only (`adapters/sim`); the PSoC5 hardware WDT is
  unaffected. Build is already `-std=c11`.

## 3. Target design (`wdt.c`)

Mutex + `pthread_cond_timedwait` with a `CLOCK_MONOTONIC` condattr (also
retires the 5 ms poll):

- State: `pthread_mutex_t`, `pthread_cond_t`, `running`, `expired`,
  `timeout_ms`, `last_feed_ms`, `on_expiry`, `user`, `thread`, `started`.
- Monitor: lock; loop `pthread_cond_timedwait` (predicate: `running &&
  now < last_feed_ms + timeout_ms`) until the deadline or `running == 0`;
  on deadline, re-evaluate under the lock, latch `expired` under the lock;
  unlock; invoke callback outside the lock; exit.
- `wdt_feed()`: lock; strict-window update (D-A); broadcast; unlock.
- `wdt_stop()`: lock; `running = 0`; broadcast; **unlock**; `pthread_join`
  outside the lock.
- `wdt_start()`: unchanged control-thread contract (stop/join first, write
  fields, create thread).
- `wdt.h`: rewrite the thread-safety section — locking rules, callback
  outside lock, feeds after window close ignored until `wdt_start` re-arms,
  callback must not call `wdt_stop`. No public API change.

`main.c`: remove `g_wdt_expired` + `wdt_expiry_hook`; poll `wdt_expired()`.
Add SIGTERM/SIGINT clean shutdown (flag set in handler, checked by the
superloop → existing teardown → `exit(0)`), signal-safe, so sanitizer legs
can assert exit status.

## 4. Tests

`test_wdt.c` rework (bead `arlobot-pry.5`):

- Fix `g_cb_count` (atomic or mutex-guarded) — it has the same D1 race.
- Build-time seam (`ARLO_WDT_TEST_SEAM`) injecting the clock and letting
  the test advance it and signal the condvar — decisions are test-driven,
  **no sleeps** in boundary cases.
- Deterministic cases: feed at `deadline − 1` defeats expiry; feed at
  `deadline + 1` does **not** (D-A regression); no feed fires;
  stop-vs-expiry asserts exactly one legal outcome, never both.
- Callback/user-data lifetime: callback signals "entered", blocks until
  released; main waits for "entered", calls `wdt_stop()`, releases, and
  frees the user object only after `wdt_stop` returns — proves the join
  waits for callback completion before the pointer can be reclaimed.
- Any remaining wall-clock timeouts scaled for sanitizer slowdown.

## 5. TSan leg

TSan cannot share the ASan+UBSan `sanitize` gate (mutually exclusive).
Separate `build-tsan` variant + `make tsan` target (bead `arlobot-pry.4`).

Runner diagnosis (do **not** prescribe host changes): the
`FATAL: ThreadSanitizer: unexpected memory mapping` abort on kernels ≥ 6.5
is the `vm.mmap_rnd_bits=32` ASLR-entropy bump colliding with TSan's
x86_64 shadow layout (Ubuntu LP #2056762, google/sanitizers #1716).
Remedies: `mmap_rnd_bits ≤ 30`, `setarch -R`, or a TSan runtime with
ASLR-off re-exec (LLVM ≥ 18.1, GCC ≥ 15). Observed on this dev host: TSan
aborts with that signature; `mmap_rnd_bits` is unreadable here and
`setarch -R` fails inside the tools container (`personality` blocked) —
the leg must verify which remedy works on the actual runner. Helgrind
(valgrind 3.22 in the tools image) is the confirmed-working fallback and
produced the pre-fix baseline.

S5 smoke under TSan (bead `arlobot-pry.6`) — `smoke_wdt_reset` discards
stdout/stderr (`DEVNULL`) and tears down via `terminate()`/`kill()`, so
sanitizer output would be lost. The dedicated runner asserts **all of**:

1. Scenario reaches `HELLO_ACK` — doubles as proof the TSan runtime
   initialized (a startup FATAL kills the sim early).
2. All existing S5 assertions pass (FAULT `wdt_reset` mask `0x0002`, link
   severed, rebooted HELLO/IDLE/fw_fault) — the scenario completes.
3. Captured stderr contains no `ThreadSanitizer` line (`WARNING` or `FATAL`).
4. Final exit status is 0 (requires the SIGTERM clean-shutdown path).

`test_wdt` runs under the same leg with exit-code checks.

## 6. Work breakdown

| Bead | Scope | Depends on |
| --- | --- | --- |
| `arlobot-pry` | Epic: sim WDT race fix | — |
| `arlobot-pry.1` | `wdt.c` rewrite (mutex + monotonic condvar, strict window) + `wdt.h` contract | — |
| `arlobot-pry.2` | `main.c` polls `wdt_expired()`; drop duplicate latch/hook | — |
| `arlobot-pry.3` | SIGTERM/SIGINT clean shutdown, exit 0 | — |
| `arlobot-pry.4` | `build-tsan` variant + `make tsan` + runner notes | — |
| `arlobot-pry.5` | Deterministic tests: seam, boundaries, lifetime; fix `g_cb_count` | `.1` |
| `arlobot-pry.6` | TSan S5 smoke runner (stderr capture, 4 assertions) | `.2`, `.3`, `.4` |
| `arlobot-pry.7` | Validation: full gates + race-detector evidence | `.5`, `.6` |

Validation gate (`arlobot-pry.7`): `make test`, `make sanitize`,
`make valgrind`, `make sim` (S5 wire behavior byte-for-byte unchanged),
`make tsan`; archive detector output showing zero races on `g_wdt`
(baseline: 10 helgrind reports).
