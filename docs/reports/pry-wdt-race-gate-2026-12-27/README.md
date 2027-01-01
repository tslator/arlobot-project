# arlobot-pry.7 — Sim WDT race fix: full-gate + race-detector evidence

Status: **PASS** (validation run 2026-12-27). Bead: `arlobot-pry.7`,
epic `arlobot-pry`; plan:
[`docs/design/wdt-sim-race-fix.md`](../../design/wdt-sim-race-fix.md).

Code under validation: `6dc650e` (mutex/condvar `wdt.c` rewrite, seam
tests, `tsan_smoke.py`, `make tsan` leg) plus the `main.c` single-latch +
SIGTERM shutdown from `f19ecf2`; validated at trunk `a7b68b7`.

## 1. Environment

Run inside the sanctioned tools container (`arlobot-tools:dev`, gcc 13,
valgrind 3.22.0) via `tools/make.sh` with `ARLOBOT_BUILD_DIR=build-pry7`.
Two sandbox deviations recorded while running:

- The opencode-container host has **no valgrind and no system C
  compiler**; the `tools/zig-cc` shim legs are unreliable here because
  `/tmp` filled to 100 % (zig link aborts, `I/O error`). All gate legs
  below therefore ran in the tools container, which is the canonical
  gate location anyway (ADR-0027).
- **TSan cannot execute on this kernel** (shared by host and container):
  high ASLR entropy + blocked `personality()`. Exact failure in
  `gate-container.log` (§ LEG: tsan):
  `FATAL: ThreadSanitizer: unexpected memory mapping …`, preflight exit
  66 — the documented signature in `tools/ci.sh` `step_tsan`. Per the
  bead note, **helgrind evidence is substituted** as the race proof
  (§ 3–4).

## 2. Gate results (`gate-container.log`)

| Leg | Command | Result |
| --- | --- | --- |
| test | `tools/make.sh test` | **PASS** — ctest 22/22 (incl. `sim_smoke` #1, 36.1 s); `pytest host/` 474 passed / 10 skipped; codegen suite 110 passed |
| sanitize | `tools/make.sh sanitize` | **PASS** — ASan+UBSan tree, ctest 22/22 |
| valgrind | `tools/make.sh valgrind` | **PASS** — memcheck clean over all 20 Unity binaries incl. `test_wdt`, `test_wdt_seam` |
| sim smoke | `tools/make.sh sim` | **PASS** — `sim_smoke: PASS` (S5 included) |
| tsan | `tools/make.sh tsan` | **kernel-blocked** (exit 66 preflight, § 1); helgrind substituted |

## 3. Race evidence — post-fix (zero races on `g_wdt` / removed latch)

Helgrind (valgrind 3.22.0) transcripts archived beside this file:

| Run | Log | Data-race reports |
| --- | --- | --- |
| `test_wdt` | `helgrind-test_wdt.log` | **0** (`ERROR SUMMARY: 0 errors from 0 contexts`) |
| `test_wdt_seam` | `helgrind-test_wdt_seam.log` | **0** |
| S5 sim scenario under helgrind (`tsan_smoke.py` driving `arlobot_sim` through HELLO → stall → FAULT(wdt_reset) → sever → reconnect → SIGTERM exit 0) | `helgrind-sim-s5.log` | **0 on `g_wdt` and the removed `g_wdt_expired` latch**; 2 reports on `g_shutdown_requested` — see note |

`g_shutdown_requested` note: the 2 reports are the pry.3 SIGTERM flag,
declared `static volatile sig_atomic_t` and written only from the signal
handler — the C11 §7.14.1.1-conforming pattern. Helgrind does not model
signal delivery (it attributes the handler write to the interrupted
thread), so it flags every such flag; this is a known false-positive
class, not a defect, and outside this bead's acceptance scope (`g_wdt`,
removed latch). Driver transcripts: `helgrind-postfix.log` (all exit 0,
`tsan_smoke: PASS` incl. SIGTERM exit 0 and no sanitizer lines).

## 4. Baseline reproduction — pre-fix (the documented 10 reports)

`helgrind-baseline-test_wdt.log`: the pre-fix tree (`cf665b4`, the commit
before the latch removal) built in the same container, old `test_wdt`
under helgrind: **10 “Possible data race” contexts (89 error
instances)** — 9 on `g_wdt` (`running`/`expired`/`last_feed_ms` paths
through `wdt_thread`/`wdt_feed`/`wdt_stop`/`wdt_expired`) and 1 on
`g_cb_count`. This matches the pre-fix baseline recorded in the
remediation plan § 1. Post-fix the same detector and suites report zero
races on those objects (§ 3). Driver transcript:
`helgrind-baseline-run.log`.

## 5. S5 wire behavior — byte-for-byte unchanged

- The S5 scenario code itself is unchanged: `smoke_wdt_reset` in
  `firmware/test/sim_smoke.py` is **identical (5244 bytes, zero diff)**
  between the pre-fix baseline `cf665b4` and HEAD `a7b68b7`
  (`git diff cf665b4..HEAD -- firmware/test/sim_smoke.py` touches only
  the newer PING liveness suite).
- The S5 assertions — FAULT frame with `wdt_reset` (taxonomy code 2 →
  mask bit 1 → **0x0002**) active+latched, link severed by the reset,
  boot-table reconnect (HELLO_ACK → IDLE, `fw_fault` bit9,
  `SET_MODE(PID)` → `NACK(FW_FAULT)`) — passed in four independent
  executions: ctest `sim_smoke` in the plain tree, ctest `sim_smoke` in
  the ASan+UBSan tree, the `sim` smoke leg, and the helgrind-instrumented
  S5 run under `tsan_smoke.py` (§ 3).

## 6. Raw artifacts (sha256 prefix, size)

| File | Content |
| --- | --- |
| `f3189dc0a51d1c33` `gate-container.log` (57 KB) | full five-leg `tools/make.sh` output incl. the TSan preflight failure |
| `f6db51758bd67e2c` `helgrind-test_wdt.log` (520 B) | post-fix unit suite, 0 races |
| `29476e737a4af94e` `helgrind-test_wdt_seam.log` (536 B) | post-fix seam suite, 0 races |
| `87265de4d07e4d51` `helgrind-sim-s5.log` (4.1 KB) | S5 under helgrind; 2 `g_shutdown_requested` false positives (§ 3) |
| `e6a6cebf1785ee32` `helgrind-baseline-test_wdt.log` (13.7 KB) | pre-fix baseline: 10 race contexts |
| `0a2bf6f64ef75a34` `helgrind-postfix.log` (2.1 KB) | post-fix driver transcript (exit codes, race counts) |
| `3f32b3d61d3f1915` `helgrind-baseline-run.log` (887 B) | baseline driver transcript |

Reproduce with: `ARLOBOT_BUILD_DIR=build-pry7 ./tools/make.sh <leg>` and
the driver scripts `build-pry7/helgrind-evidence.sh` /
`build-pry7/baseline-helgrind.sh` (same container).

## 7. Conclusion

All five gate legs pass on the sanctioned toolchain (TSan leg fails
closed at its preflight exactly as designed on this kernel; helgrind
substituted per the bead note). The pre-fix baseline of 10 helgrind race
contexts on `g_wdt`/`g_cb_count` is reproduced, and the post-fix code
shows **zero races** on `g_wdt`, the removed `main.c` latch, and
`g_cb_count` across unit, seam, and full S5 scenario runs. S5 wire
behavior is byte-for-byte unchanged.
