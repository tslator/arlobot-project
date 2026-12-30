# C Implementation & Regression-Test Completion Review — 2026-12-30

Bead: arlobot-thlj.14 (review-only). This report completes the review sweep
left open by the 2026-12-29 risk-focused review. No code, tests, specs, or
beads were changed by this sweep. Findings here are **for the pilot to file
as beads**; none were filed by the reviewer.

---

## 1. Scope & method

**What 2026-12-29 covered (arlobot-thlj.1–.13):** a static, risk-focused
review of the core superloop and persistence paths. It produced 13 closed
findings: NVM erase/commit safety, LVD shutdown, link drain/flush, encoder
clears, config application, caltab path, reboot dispatch gate, telemetry
scheduling, and wrap arithmetic. Those areas were examined line-by-line
then; this sweep re-skimmed them supplementarily (headers, contracts, and
the code around each prior finding) and found no regressions of that class,
but it did **not** re-audit every core line a second time.

**What this sweep adds:**

1. A complete inventory of in-scope C material with first-party /
   generated / third-party classification (§2).
2. First full review of the material the 2026-12-29 review did not reach:
   all 8 sim adapter `.c` files, all 8 PSoC 5 adapter `.c` files, the
   `firmware/ports/` contract headers, the generated codec's status, and
   the test corpus itself.
3. A test-adequacy matrix (§4): per module/adapter, whether tests exercise
   happy path, real-collaborator integration seams, and failure paths —
   including where a thlj.1–.13-class sequencing defect could still hide.
4. Recorded coverage evidence (§5), including the explicit statement that
   no line-coverage harness exists.

**Method:** static reading of every first-party file against the frozen
specs (`docs/specs/arlobot-protocol-v0.md`, `nvram-blob-v0.md`,
`safety-v0.md`, `cal-capture-v0.md`) and the design docs
(`docs/design/mcu-firmware.md`, `psoc5-adapter-mapping.md`,
`wdt-sim-race-fix.md`); test-corpus analysis via the Unity `RUN_TEST`
inventories and `firmware/CMakeLists.txt` link graphs (which test binary
links which real collaborator vs a mock); one fresh sanctioned test run
(`./tools/make.sh test-ctest`, 27/27 pass, §5). No hardware was touched;
hardware-dependent claims are marked as such.

**Excluded from review (documented, not reviewed):**

| Material | Files | Lines | Why excluded |
|---|---:|---:|---|
| `firmware/vendor/unity`, `firmware/vendor/cmock` | 6 | 5,297 | third-party test frameworks |
| `firmware/adapters/psoc5/firmware.cydsn/Generated_Source`, `codegentemp` | 237 | 125,961 | PSoC Creator generated vendor material |
| `firmware.cydsn/cyapicallbacks.h` | 1 | — | Creator-managed file |

---

## 2. Inventory (in-scope first-party C)

92 first-party C/H files, 27,394 lines. Classification: **first-party**
(hand-written project code), **generated** (project-generated from
`protocol/spec.yaml`), **test** / **mock** (host test material).

### 2.1 Core (`firmware/core/`) — first-party, 21 files, 6,058 lines

| Path | Lines | Class |
|---|---:|---|
| `core/app.c` / `app.h` | 1,285 / 271 | first-party |
| `core/caltab.c` / `caltab.h` | 168 / 119 | first-party |
| `core/config.c` / `config.h` | 82 / 85 | first-party |
| `core/dbc.h` | 156 | first-party (header-only contracts) |
| `core/framing.c` / `framing.h` | 125 / 156 | first-party |
| `core/modectl.c` / `modectl.h` | 516 / 402 | first-party |
| `core/nvmcore.c` / `nvmcore.h` | 717 / 284 | first-party |
| `core/odom.c` / `odom.h` | 247 / 193 | first-party |
| `core/pid.c` / `pid.h` | 188 / 236 | first-party |
| `core/safety.c` / `safety.h` | 234 / 235 | first-party |
| `core/session.c` / `session.h` | 406 / 270 | first-party |

### 2.2 Port contracts (`firmware/ports/`) — first-party, 6 headers, 401 lines

| Path | Lines |
|---|---:|
| `ports/encoder.h` | 49 |
| `ports/fault.h` | 83 |
| `ports/link.h` | 56 |
| `ports/motor.h` | 67 |
| `ports/nvm.h` | 76 |
| `ports/time.h` | 44 |

### 2.3 Generated codec (`firmware/gen/`) — generated, 2 files, 1,916 lines

| Path | Lines | Generator |
|---|---:|---|
| `gen/arlobot_codec.c` | 1,333 | `host/src/arlobot/gen/codec.py` (itself generated from `protocol/spec.yaml` by `arlobot_codegen`) |
| `gen/arlobot_codec.h` | 583 | same |

Do-not-edit banners present in both the C file and the Python twin. The C
codec is validated behaviorally by the golden-vector replay (§4), which is
the right check for generated code; the generator itself is Python and out
of C-review scope.

### 2.4 Sim adapters (`firmware/adapters/sim/`) — first-party, 14 files, 2,302 lines

| Path | Lines |
|---|---:|
| `adapters/sim/main.c` | 640 |
| `adapters/sim/link_tcp.c` / `.h` | 103 / 56 |
| `adapters/sim/nvm_file.c` / `.h` | 213 / 60 |
| `adapters/sim/sim_ports.c` / `.h` | 207 / 49 |
| `adapters/sim/dbc_sim.c` | 23 |
| `adapters/sim/faultinj.c` / `.h` | 585 / 175 |
| `adapters/sim/plant.c` / `.h` | 66 / 90 |
| `adapters/sim/wdt.c` / `.h` | 251 / 83 |

### 2.5 PSoC 5 adapters (`firmware/adapters/psoc5/adapters/`) — first-party, 15 files, 1,947 lines

| Path | Lines |
|---|---:|
| `adapters/psoc5/adapters/encoder_hw.c` / `.h` | 133 / 61 |
| `adapters/psoc5/adapters/fault_wdt.c` / `.h` | 223 / 44 |
| `adapters/psoc5/adapters/link_usbuart.c` / `.h` | 306 / 49 |
| `adapters/psoc5/adapters/motor_hw.c` / `.h` | 107 / 23 |
| `adapters/psoc5/adapters/nvm_eeprom.c` / `.h` | 219 / 43 |
| `adapters/psoc5/adapters/psoc_main.c` | 240 |
| `adapters/psoc5/adapters/sincos_bench.c` / `.h` | 181 / 57 |
| `adapters/psoc5/adapters/time_tick.c` / `.h` | 47 / 21 |

### 2.6 Tests (`firmware/test/`) — first-party test material, 33 files, 14,772 lines

23 Unity `test_*.c` suites (listed with counts in §4), plus
`test/mocks/psoc5/` (mock Creator APIs, 3 files), `test/mocks/cyspc/`
(mock SPC/Flash, 3 files), `test/mocks/psoc5usb/` (mock USBUART CDC,
4 files). Python system drivers `sim_smoke.py`, `tsan_smoke.py`,
`test_fi_stall_pin.py`, `test_port_mocks.py` are CTest-registered but were
assessed as test *harness*, not audited line-by-line (see §7).

---

## 3. Per-file review status

Legend: **clean** = reviewed this sweep, no finding · **clean (risk)** =
line-reviewed 2026-12-29 (thlj.1–.13), supplementary skim 2026-12-30, no
regression found · **finding** = see §6 · **known-delta** = reviewed, with
an owner-accepted spec delta or pending hardware validation already
documented in the file.

### 3.1 Core

| File | Status |
|---|---|
| `app.c` | clean (risk) — thlj.2/.4/.7/.8/.9 area; skim consistent with tests `test_nvm_erase_safe_outputs_before_first_erase_row`, `test_reboot_*`, `test_telem_*` |
| `nvmcore.c` | clean (risk) — thlj.1 area; erase/commit feed hooks and slot logic match `nvram-blob-v0` §2–§8 |
| `modectl.c` | clean (risk) — estop/RAW/PID-timeout FSM matches safety §3/§8; skim of S2/S12/S13 paths |
| `session.c` | clean (risk) — HELLO/handover/ACK-scope matches protocol §2–§3; skim |
| `framing.c` | clean (risk) — thlj.4 drain/flush area; COBS+CRC+gap rules match protocol §1 |
| `odom.c` | clean (risk) — thlj.13 wrap arithmetic; `arlo_sincos` deviation documented in header |
| `pid.c` | clean (risk) — skim; ramp/anti-windup match pid.h contract |
| `safety.c` | clean (risk) — latch/suspend/commit-window rules match safety §4–§7 |
| `caltab.c` | clean (risk) — thlj.6 area; strict monotonicity per cal-capture §5.3 |
| `config.c` | clean (risk) — thlj.5 area; bounds from generated table, telem RATE_LIMIT rule |
| all core `.h` + `dbc.h` | clean — contracts read alongside each `.c` |

### 3.2 Ports

All six `ports/*.h`: **clean** — contracts read in full; both adapter
families were checked against them this sweep (nullability, units,
durability and atomic-snapshot claims all consistent with the adapter
implementations).

### 3.3 Generated

`gen/arlobot_codec.c` / `.h`: **clean (generated)** — spot-checked (CRC
table KAT, envelope layout, bounds checks) and behaviorally pinned by the
golden-vector corpus; not line-audited, which is the correct treatment for
generated output. Regenerating from `protocol/spec.yaml` and diffing is
the enforcement mechanism, and the host codec mirrors it exactly.

### 3.4 Sim adapters

| File | Status |
|---|---|
| `main.c` | **finding F1** (Low) — exit-code inconsistency on failed WDT re-arm; see §6 |
| `link_tcp.c` | clean — blocking-socket setup/teardown, `TCP_NODELAY`, send-all loop with MSG_NOSIGNAL, errno preservation correct |
| `nvm_file.c` | clean — `transfer_all` short-transfer/EINTR loop, size policy per nvram §9, 0x00 erase fill, per-row WDT feed placement |
| `sim_ports.c` | clean — plant step at the motor pair boundary, fault-injection hook slot, link closed-latch semantics match the header contract |
| `dbc_sim.c` | clean — 23-line print-and-abort handler, correct for a dev tool |
| `faultinj.c` | clean — deterministic LCG schedule, env-pin precedence, window arithmetic; compiled only under `ARLO_FAULT_INJECTION` with a symbol-check CTest guarding the default binary |
| `plant.c` | clean — fixed-dt lag/floor/quantization model, no libm, int32 encoder wrap |
| `wdt.c` | clean — single-mutex design closes the late-feed race documented in `wdt-sim-race-fix.md` §1 D2; condvar CLOCK_MONOTONIC; callback outside lock |

### 3.5 PSoC 5 adapters

| File | Status |
|---|---|
| `encoder_hw.c` | **known-delta (F2)** — `ENCODER_LEFT_SIGN`/`ENCODER_RIGHT_SIGN` are +1 placeholders pending F4 hand-spin hardware validation (documented in file); logic otherwise clean |
| `fault_wdt.c` | **known-delta (F3)** — two owner-accepted spec deltas (WDT window 256–384 ms vs frozen 200 ms; DLVI polled via `CyVdStickyStatus` instead of interrupt, follow-up bead arlobot-437s); marker-priority logic clean |
| `nvm_eeprom.c` | clean — raw CySpc path per mapping §9.5 (wrapper and `cy_em_eeprom` correctly avoided), alignment/bounds rejection before any SPC call, feed-between-rows, fail-stop on status error |
| `link_usbuart.c` | clean — no-ZLP and no-ISR-code decisions per mapping §11.3 implemented as documented; ring flush/50 ms cap logic wrap-safe |
| `motor_hw.c` | clean — 1 µs identity mapping, no datasheet-offset compensation (rationale documented), saturating clamp, relay idempotence |
| `time_tick.c` | clean — volatile 32-bit SysTick counter, wrap-safe by ports/time.h rule |
| `psoc_main.c` | clean — boot order per safety §3, composition-root only, no policy |
| `sincos_bench.c` | clean — bench harness (DWT CYCCNT), not shipped control logic; corr_2 tripwire documented as unreachable-by-scan |

---

## 4. Test adequacy matrix

Ratings: **adequate** / **thin** / **missing**. Evidence is test names from
the suites (Unity `RUN_TEST` inventories) and the CMake link graph (which
binary links real collaborators vs mocks). "Seam" = whether the test
exercises the module against real collaborators rather than only stubs.

### 4.1 Core modules

| Module (test, n) | Happy | Seam | Failure paths | Rating |
|---|---|---|---|---|
| `app.c` (test_app, 45) | HELLO/ready, tick cadence, telemetry rates | integration-style harness: full `arlo_app_step` over stubbed ports with scripted wire frames (`test_reply_order_within_drain`, `test_blocking_commit_skips_missed_ticks`) | strong: LVD mid-erase/mid-commit, erase failure, reboot trailing-frame drops, estop under busy queue, tx-error stickiness | **adequate** |
| `nvmcore.c` (test_nvram, 37 + test_nvm_boot, 15) | factory boot, save/reboot seq | **real seam**: test_nvram links the real `nvm_file.c` + `wdt.c` (true file-backed medium); test_nvm_boot uses scripted read failures | torn writes, corrupt slots, CRC-collision substitution, header-read/payload-read failures, seq exhaustion, feed-hook failure placement | **adequate** |
| `modectl.c` (test_modectl, 46) | mode transitions, raw arm | collaborators are pure (by design: no ports dep); PID seam test drives the real ramp callback (`test_modectl_seam_timeout_ramps_real_limiter`) | estop latch incl. IDLE, watchdog expiry/refresh/malformed-PING, settle hold, non-finite rejection, clamp persistence | **adequate** |
| `session.c` (test_session, 33) | HELLO happy, ping | end-to-end via real `framing` reader (`test_end_to_end_via_framing`) | version mismatch, pre-HELLO gate all classes, unknown-ID NACK, handover behind inflight CFG_SAVE, blind-client watchdog | **adequate** |
| `framing.c` (test_framing, 26) | valid frames, split feeds | pure module | bad CRC, garbage, flood, gap timeout incl. exact-50 ms boundary, wraparound, COBS cap edges | **adequate** |
| `odom.c` (test_odom, 25) | sweep, seeded random, arcs | pure; cross-checked vs libm (`test_odom_circular_vs_libm`) | θ wrap at π, i32 rollover, huge-dtheta NaN + recovery, skipped ticks | **adequate** |
| `pid.c` (test_pid, 10) | clamp, gains, ramp | real modectl callback seam | anti-windup, stall-during-CFG_SAVE no-jump, null safety | **adequate** |
| `safety.c` (test_safety, 17) | init, counters | pure | latch RESET-only recovery, overrun 5-tick, suspend/resume gap, commit-window success/failure/busy/partial, encoder substitute + 5-consecutive | **adequate** |
| `caltab.c` (test_caltab, 23) | mirror symmetry/interpolation | session dispatch seam (`test_session_valid_table_dispatched`) | validator rejects sub-1500, non-monotonic (both arrays), cps range, bad CRC, pre-B4 golden | **adequate** |
| `config.c` (test_config, 7) | defaults match generated table | generated-table coupling pinned by test | bound edges per key, unknown key, telem rate cap, rejected-set untouched, reset | **adequate** (small suite, but each case is a dense per-key sweep) |
| `dbc.h` (test_dbc 8 + test_dbc_disabled 2) | all kinds | — | compile-out build + `allege` still evaluates | **adequate** |

### 4.2 Generated codec

| Target (test) | Evidence | Rating |
|---|---|---|
| `gen/arlobot_codec.c` (test_vectors, data-driven) | replays the full `protocol/vectors` golden corpus (34 per-message files + envelope edges + negatives.json): encode→wire, wire→decode round-trips and expected codec errors for every message | **adequate** — corpus replay is the correct pin for generated code |

### 4.3 Sim adapters

| Adapter | Test | Rating | Evidence |
|---|---|---|---|
| `wdt.c` | test_wdt (9, run twice: real-clock + `ARLO_WDT_TEST_SEAM` fake clock) | **adequate** | exact-deadline feed ±1 ms, stop-before/after-wake, callback-lifetime join, latch restart |
| `nvm_file.c` | test_nvm_file (7) + linked real into test_nvram | **adequate** | size policy, erase fill, short-transfer completion; plus full nvram stack on the real file medium |
| `plant.c` | test_plant (8) | **adequate** | convergence, quantization floor, determinism, int32 encoder wraps |
| `faultinj.c` | test_faultinj (13) + `fi_stall_pin.py` system test + `faultinj_symbol_check` CTest | **adequate** | seed determinism/bit-identical replay, env-pin precedence, invalid-pin rejection; symbol absence enforced on default binary |
| `link_tcp.c` | none dedicated | **thin** | only exercised through `sim_smoke`/`tsan_smoke` end-to-end; no unit test of listen/bind/send-all edges (e.g. partial-send loop) |
| `sim_ports.c` | none dedicated | **thin** | exercised by sim_smoke end-to-end; injection-hook slot and closed-latch semantics untested at unit level |
| `main.c` | none dedicated | **thin** | CLI contract + S5 reboot mechanics covered by `sim_smoke`/`tsan_smoke` (system layer), but shell sequencing regressions (the F1 class) would not be caught by the unit layer |
| `dbc_sim.c` | none | **missing** (accepted) | 23-line print+abort; the dbc macros themselves are tested with their own handler in test_dbc |

### 4.4 PSoC 5 adapters (host L2 tests against mocked Creator APIs)

| Adapter | Test (n) | Rating | Evidence / gap |
|---|---|---|---|
| `nvm_eeprom.c` | test_nvm_eeprom (23) | **adequate** | command sequence, alignment/bounds rejection with zero SPC calls, feed-between-rows, per-call-site SPC errors, durability read-back |
| `link_usbuart.c` | test_link_usbuart (26) | **adequate** | edge up/down sequencing, ring-full drop, TX chunking/stall, flush cap on steppable clock, no-ZLP, GetChar-never assertion |
| `fault_wdt.c` | test_fault_wdt (10) | **adequate** | marker-priority matrix, take-once semantics, full latching pattern |
| `motor_hw.c` | test_motor_hw (9) | **adequate** (host-verifiable scope) | boot order, identity mapping, clamp saturation, relay idempotence; actual HB-25 pulse behavior is hardware-only (F4-class) |
| `encoder_hw.c` | test_encoder_hw (8) | **thin** | boot order, sign pass-through, clear isolation, INVALID_IN bits are covered — but the sign constants themselves are unvalidated placeholders (F2, requires hardware) |
| `time_tick.c` | none | **missing** (accepted) | 47-line counter over CySysTick; no host seam exists; trivially reviewable and reviewed |
| `psoc_main.c` | none | **missing** (accepted) | composition root, compiled only in the Creator project; boot order is review-verified, not test-verified |
| `sincos_bench.c` | none | **missing** (accepted) | measurement harness; its outputs are recorded in `docs/reports/a4r-sincos-psoc5-timing.md` |

### 4.5 Where a thlj.1–.13-class defect could still hide

The thlj findings were **sequencing** defects in the sim/core boundary
(safe outputs before erase rows, reboot dispatch gating, telemetry
scheduling). The core side of that class is now pinned by test_app and
test_nvram. Residual hiding places:

1. **`main.c` shell sequencing** — reboot-vs-WDT-expiry precedence and
   teardown ordering are only exercised by the two Python smoke drivers;
   F1 is exactly such a shell-level inconsistency. A wrong-order teardown
   or a mis-signed exit path would likely pass the unit layer.
2. **`psoc_main.c` boot order on target** — the safety §3 ordering is
   review-verified only; nothing host-side runs it.
3. **`link_tcp.c` partial-send path** — `send_all` loops on short writes;
   on loopback TCP a short send is nearly impossible, so the loop body is
   effectively untested. Low risk (dev tool), but it is untested code.
4. **`encoder_hw.c` sign convention** — a wrong sign is invisible to every
   host test (they pin the placeholder behavior, not the physical truth);
   only the F4 hand-spin validation catches it.

---

## 5. Coverage evidence

Sanctioned checks run (all through `./tools/make.sh`, per ADR-0027/0028):

| Check | Result | When |
|---|---|---|
| `./tools/make.sh test-ctest` | **27/27 pass** (labels: unit 24, system 2, plus sim_smoke/fi_stall_pin) | re-run fresh during this sweep, 2026-12-30 |
| `./tools/make.sh sanitize` (ASan + UBSan) | 27/27 clean | run earlier on 2026-12-30 |
| `./tools/make.sh quick` (build + unit layer + format) | pass | run earlier on 2026-12-30 |

**No gcov/lcov C-coverage harness exists in the sanctioned toolchain.**
Coverage is therefore recorded as the qualitative matrix in §4, not line
percentages. This is stated explicitly per the acceptance criteria.
(Adding a coverage gate would be a toolchain change — out of scope here;
noted as informational item F5.)

---

## 6. Findings

Severity scale: High / Medium / Low / Info. **For the pilot to file.**

### F1 — Low, confirmed (sim-only): exit-code inconsistency on failed WDT re-arm

`firmware/adapters/sim/main.c`. The documented exit-code contract (the
"Entry point. Exit codes:" block at ~lines 325–331) states that "a poll
error or a failed WDT re-arm also breaks the loop and exits 0". The two
reboot paths disagree with each other and one contradicts the contract:

- `wdt_expired()` path (line ~535): `sim_reboot(...) != 0` → `break` →
  teardown → **exit 0** (matches the comment).
- `arlo_app_step()` reboot path (line ~621): `sim_reboot(...) != 0` →
  **`exit(1)`** — skips the teardown and contradicts the documented
  contract; `sim_reboot`'s own header says "-1 … fatal" without naming an
  exit code.

Impact: dev-tool only. The TSan S5 runner asserts exit 0 for the
wdt-expiry scenario, so the divergence only bites the command-reboot +
re-arm-failure combination (rare: requires `wdt_start` to fail). Fix is
one line either way (make both paths `break`, or update the contract and
make both `exit(1)`); reviewer recommends `break` in both for teardown
symmetry. **Confirmed by reading; no runtime repro attempted** (would
require fault-injecting `wdt_start` failure).

### F2 — Requires hardware validation (known, documented): encoder sign placeholders

`firmware/adapters/psoc5/adapters/encoder_hw.c`: `ENCODER_LEFT_SIGN` and
`ENCODER_RIGHT_SIGN` are +1 placeholders pending the F4 hand-spin
validation. Host tests pin the placeholder behavior, not the physical
sign. A wrong sign inverts odometry direction and is invisible to every
host test (§4.5 item 4). Already documented in-file; recorded here so the
required-hardware-validation criterion is explicitly satisfied.

### F3 — Documented spec deltas (owner-accepted, no action): fault_wdt.c

`firmware/adapters/psoc5/adapters/fault_wdt.c`: (1) WDT window
256–384 ms vs frozen safety §2 200 ms (closest realizable above spec,
NVRAM row-write budget still bounded); (2) DLVI polled via
`CyVdStickyStatus` instead of the spec's interrupt (vector-0 conflict,
AN54460 Table 1), follow-up bead **arlobot-437s** already exists.
Owner-accepted 2026-12-28; listed for completeness, not a new finding.

### F4 — Low, unverified hypothesis: sim shell layer has no unit-level tests

`link_tcp.c`, `sim_ports.c`, `main.c` are covered only by the system-layer
smokes (§4.3, §4.5). F1 is an instance of the defect class that can hide
there. Whether to add unit seams for the shell is a pilot decision; the
reviewer notes the smokes do cover the *common* paths (CLI contract, S5,
config surface, persistence across restart) so this is a hardening
suggestion, not a hole in current behavior.

### F5 — Info: no line-coverage harness

No gcov/lcov target exists in the sanctioned toolchain (§5). Qualitative
matrix is the recorded coverage evidence. Informational; a coverage gate
would be a toolchain bead.

**Counts: 0 High, 0 Medium, 2 Low (F1 confirmed, F4 hypothesis),
1 requires-hardware-validation (F2, known), 2 informational (F3 accepted
deltas, F5 coverage tooling).**

---

## 7. Explicitly not-reviewed

- `firmware/vendor/` (unity, cmock) — third-party, excluded by scope.
- `firmware/adapters/psoc5/firmware.cydsn/Generated_Source/`,
  `codegentemp/`, `cyapicallbacks.h` — PSoC Creator generated vendor
  material, excluded by scope.
- `gen/arlobot_codec.c` line-by-line — generated; spot-checked + pinned by
  the golden-vector corpus instead (§3.3).
- The Python test drivers (`sim_smoke.py`, `tsan_smoke.py`,
  `test_fi_stall_pin.py`, `test_port_mocks.py`) — assessed as harness for
  §4, not audited line-by-line.
- `test/mocks/*` mock internals — read enough to confirm what they fake
  (used in §4 seam ratings), not audited for their own correctness.
- The 23 test suites' individual assertions beyond their RUN_TEST
  inventories and the CMake link graph — adequacy was assessed at the
  named-test level, not by re-auditing every assertion body.
- Host Python (`host/`), `ros/`, `protocol/` tooling — outside C scope.
- Core files' full second line-by-line pass — see §1; they carry the
  2026-12-29 risk review plus a supplementary skim, not a fresh full
  audit.
