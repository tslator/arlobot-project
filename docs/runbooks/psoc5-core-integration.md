# Runbook — PSoC 5LP Creator session: integrate core files one cycle at a time

Beads: `arlobot-4dts` (cycle 0) → `arlobot-9ate` → `arlobot-6toi` →
`arlobot-6tgc` → `arlobot-6s6k` → `arlobot-lcsj` → `arlobot-eprf` →
`arlobot-vnvx` → `arlobot-xd3q` → `arlobot-a5s0` → `arlobot-3fm5` →
`arlobot-n0zn` → `arlobot-d0na` → `arlobot-28m2`, follow-up `arlobot-j8og`.
Design basis: [psoc5-adapter-mapping](../design/psoc5-adapter-mapping.md),
[mcu-firmware](../design/mcu-firmware.md), safety-v0 §3 boot order.
Resumes the parked `arlobot-v1o` F2/F3 work per owner direction (2026-12-28).

## Why this runbook exists

With the full core set in `firmware.cyprj`, single-stepping `main()` in the
Creator debugger jumped into `app.c` lines instead of entering
`motor_hw_boot()`. With the core files removed and only the motor/encoder
boot calls present, stepping worked. Since `psoc_main.c` calls no core
function, the jump cannot be real control flow — it is a debug-info /
address-mapping artifact of unknown origin (stale objects, mixed build
state, or one specific file). This runbook integrates the core **one file
per verification cycle** so that if the symptom reappears it lands on
exactly one file, and so every step of the integration is observable.

## Architecture facts this plan relies on

- `core/app.c` is the **only** core file `psoc_main.c` calls. It embeds all
  core module structs in `arlo_app_t` and drives them from
  `arlo_app_init` / `arlo_app_step` / `arlo_app_boot` (see `core/app.h`
  usage contract). The other nine core files are reached only through it.
- Because `app.c` calls into every core module, it cannot link without
  them. The stub strategy (cycle 4) breaks that coupling: a temporary
  `adapters/psoc5/adapters/core_stubs.c` provides neutral stubs for the
  core functions `app.c` calls, and each later cycle replaces one stub
  group with the real file.
- Port bindings already implemented by PSoC adapters: `motor_set_pwm` /
  `motor_set_relay` (`motor_hw.c`), `encoder_get_counts` /
  `encoder_clear` (`encoder_hw.c`), `nvm_read` / `nvm_write_rows` /
  `nvm_erase_rows` (`nvm_eeprom.c`), `link_read` / `link_write_all` /
  `link_flush` (`link_usbuart.c`). Missing until cycles 1–2: `time_ms`
  (`time_tick.c`) and the `fault_*` family (`fault_wdt.c`).
- Link dependency order of the core files (verified from includes and
  external symbol references): `framing.c` needs only `arlobot_codec.c`
  (already in the project); `session.c` needs `caltab.c` + `odom.c`;
  `nvmcore.c` needs `caltab.c` + `config.c` + `nvm_eeprom.c`; `app.c`
  needs everything.
- The `.cyprj` Debug configuration compiles unoptimized (`-On`,
  `--no_inline`, optimization level “Debug”), so the optimizer is not the
  expected culprit — but every Windows cycle must confirm the Debug
  configuration is the one being built and stepped.

## Per-cycle protocol (applies to every cycle)

Agent side (Linux repo):

1. Make **exactly one change** (the cycle’s file edit — `.cyprj` entry
   add/remove, adapter file, or `psoc_main.c` wiring).
2. Claim and work the cycle bead; commit the change locally with the bead
   id in the message. **Never `git push` — the maintainer pushes.**

Maintainer side (Windows):

1. Sync the repo, **Clean + Rebuild** in PSoC Creator (Debug, CortexM3).
2. Flash, attach the debugger, single-step `main()`.
3. Verify the cycle’s expected observation (below).
4. Commit the Creator-regenerated `.cyprj` (and `.cydwr` if touched) back
   to the repo so the repository tracks Creator’s canonical form, and
   report: build result (errors/warnings), debugger behavior, observation.

Only then does the next cycle start. If any cycle shows the jump-to-`app.c`
symptom or a new failure, that cycle’s file is the prime suspect and the
sequence pauses for analysis.

Note: while nothing calls the newly added file and “Remove Unused
Functions” is enabled, the flashed binary may be byte-identical to the
previous cycle. That is expected and fine — the cycle tests compile/link
and debugger sanity.

## `.cyprj` editing mechanics

**Standing policy (owner decision 2026-12-28, after cycle-0 debugging):
the project contains only `.c` files that are actually called by code
already in the project.** Compiled-but-uncalled objects were proven to
corrupt the Creator debug session: the linker garbage-collects their
code out of the ELF (map shows their `.text.*` at address `0x00000000`)
while their debug info remains, and the debugger then resolves addresses
against the mismatched metadata — producing fabricated call frames
(`motor_hw_boot → arlo_cal_write_table_encode`) that cannot exist. With
only called files present, stepping is correct. Headers are not compiled
and are not project entries.

Each source file is a `CyPrjMgmtFileSerialize` block under the *Source
Files* folder whose inner item carries `persistent="..\..\..\core\<f>.c"`
(core), `..\adapters\<f>.c` (adapters), or `..\..\..\gen\<f>.c`. Adding a
file = copying an existing block with the name/path changed; removing =
deleting the block. Include paths (`..\..\..\core`, `..\..\..\ports`,
`..\..\..\gen`, `..\adapters`) are already configured and need no change.
Headers are not project-gated.

## The cycles

| # | Bead | Change | Windows verification |
|---|------|--------|----------------------|
| 0 | `arlobot-4dts` | Strip **all** unrelated entries from `firmware.cyprj`: the 10 core `.c` files, the 4 other user sources (`arlobot_codec.c`, `sincos_bench.c`, `nvm_eeprom.c`, `link_usbuart.c`), and every Header Files entry — user sources are only `psoc_main.c` + `motor_hw.c` + `encoder_hw.c` | Clean build; step enters `motor_hw_boot()` then `encoder_hw_boot()` correctly |
| 1 | `arlobot-9ate` | New `adapters/time_tick.c/.h`: 1 kHz SysTick, `time_ms()` per `ports/time.h`, `time_boot()`; `psoc_main` calls `time_boot()` | Build; step; watch tick counter increment |
| 2 | `arlobot-6toi` | New `adapters/fault_wdt.c/.h`: **link-satisfying stub only** — `wdt_enable()` no-op (hardware OFF so it never bites during single-step), `fault_wdt_feed()` no-op, `fault_reset_cause()` → power-on, static markers, `fault_lvd_event()` false; bind `nvm_eeprom_set_feed()` to the no-op | Build; step. Real WDT is follow-up `arlobot-j8og` |
| 3 | `arlobot-6tgc` | No `.cyprj` change: `psoc_main` adds `nvm_eeprom_init()` + `link_usbuart_boot()` | USB CDC enumerates; COM port appears on Windows |
| 4 | `arlobot-6s6k` | Add `core/app.c` + real `gen/arlobot_codec.c` (deviation: not stubbed — `app.c` references the frozen `arlo_config_keys[]` table defined only in codec.c) + temporary `adapters/core_stubs.c` (neutral stubs for every core function `app.c` calls — never fake success); `psoc_main` becomes the real superloop (`arlo_app_init` → `arlo_app_step` / `take_tx_error` / `link_up`) | Build; step; superloop runs; no reset |
| 5 | `arlobot-lcsj` | Add `core/config.c`, delete config stub group | Build; step; loop runs |
| 6 | `arlobot-eprf` | Add `core/caltab.c`, delete caltab stub group — **folded into cycle 9**: caltab has no stub group and its only callers (session.c, nvmcore.c) are still stubs, so it enters with `session.c` | — |
| 7 | `arlobot-vnvx` | Add `core/odom.c`, delete odom stub group | Build; step; loop runs |
| 8 | `arlobot-xd3q` | Add `core/framing.c`, delete framing stub group | Build; step; loop runs |
| 9 | `arlobot-a5s0` | Add `core/session.c`, delete session stub group — **serial milestone**: framing + session + link_usbuart all real | HELLO → HELLO_ACK, PING → PONG on the COM port |
| 10 | `arlobot-3fm5` | Add `core/nvmcore.c`, delete nvm stub group | Build; step; NVRAM boot path runs (watch `arlo_nvm_boot` state) |
| 11 | `arlobot-n0zn` | Add `core/pid.c`, delete pid stub group | Build; step; 20 ms ticks run |
| 12 | `arlobot-d0na` | Add `core/safety.c`, delete safety stub group | Build; step; tick/watchdog policy runs (against the stub WDT) |
| 13 | `arlobot-28m2` | Add `core/modectl.c`; remove now-empty `core_stubs.c` from project and repo | Full-firmware verification: HELLO/PING, mode path, motion policy quiescent |
| — | `arlobot-j8og` | Follow-up (post-integration): real WDT behind `fault_wdt.c` with a debug-safe configuration (no reset while stepping), real feed / reset-cause / LVD / nvm row-write feed | On-target WDT evidence |

## Decisions recorded for this sequence

- **Owner decisions (2026-12-28):** baseline is its own cycle; the time and
  WDT/fault adapters are minimal stubs with no host L2 tests (deviation
  from the `motor_hw`/`nvm_eeprom` pattern, accepted for these two only);
  the WDT hardware stays disabled until after full integration; the agent
  commits, the maintainer pushes; one bead per cycle.
- **Why not bottom-up (framing first)?** Core files are unreachable at
  runtime until `app.c` lands, and `app.c` cannot link without them — the
  stub file converts the indivisible core bundle into a one-file-per-cycle
  sequence that follows the `psoc_main.c` call order instead.
- **Known trap:** a live WDT resets the chip mid-single-step. Cycle 2
  deliberately keeps the WDT hardware off; `arlobot-j8og` must configure
  stop-on-halt (or an equivalent debug-safe timeout) before enabling it.

## Status log

Append one entry per completed cycle: date, bead, commit, build result,
observation, deviations.

- 2026-12-28, `arlobot-4dts`, commits `4a2604b` + `6e76f4e`: cycle 0
  first pass (strip the 10 core `.c` entries) **FAILED verification** —
  stepping still entered `arlobot_codec.c` (`arlo_cal_write_table_encode`,
  ~line 1004) via a fabricated call stack `motor_hw_boot →
  arlo_cal_write_table_encode → main`; no adapter references the codec,
  so the frame is impossible. Deleting all object files + Clean did not
  help. Two observations for the next Windows run: (a) the call stack
  showed parameters as `<optimized out>`, which contradicts the expected
  unoptimized Debug build — confirm the Debug configuration's C/C++
  optimization is `-On` and that the debugger loads the freshly built
  `.elf`/`.cld`; (b) per owner direction the `.cyprj` is now stripped to
  the minimal relevant set — user sources are only `psoc_main.c`,
  `motor_hw.c`, `encoder_hw.c` (all Header Files entries and
  `arlobot_codec.c`, `sincos_bench.c`, `nvm_eeprom.c`, `link_usbuart.c`
  removed; `cyapicallbacks.h` stays on disk because generated sources
  `#include` it, but it is no longer a project entry). If stepping is
  correct with this set, the culprit is one of the four removed files
  (bisect by re-adding in cycle 1+); if it still jumps, the cause is the
  toolchain/debug state, not project content.
- 2026-12-28, root-cause evidence from the maintainer's Windows build
  artifacts (`docs/firmware.{elf,map,hex,a}`, build 15:55): the linked
  ELF contains **no codec code at all** — the map places every
  `arlobot_codec.o` `.text.*` section at address `0x00000000` (discarded
  by linker section GC), while the ELF `.debug_str` still names
  `arlobot_codec.c`. The debugger displayed a frame for code that was not
  in the flashed binary, i.e. the debug session resolved addresses against
  **stale/mismatched debug metadata**, not the fresh build. Fresh-build
  layout: `main` at `0x84`, `motor_hw_boot` at `0x94`. Next Windows run:
  delete the entire `CortexM3` output tree (not just Clean), rebuild,
  verify `firmware.cld`/`firmware.elf` carry the new timestamp before
  attaching, and confirm Debug optimization is `-On` (the screenshot's
  `<optimized out>` contradicts it). With the minimal `.cyprj`
  (`6e76f4e`), stepping must enter `motor_hw_boot`.
- 2026-12-28, `arlobot-4dts` **CLOSED — verified**: maintainer confirmed
  that with the minimal `.cyprj` (only called `.c` files) the debug
  session steps correctly. No `.cld` file was found on Windows; moot
  given the fix. The "only called `.c` files" rule is now the standing
  policy (see editing mechanics). Cycle 1 (`arlobot-9ate`) lands
  `time_tick.c` + `time_tick.h` and wires `time_boot()` into
  `psoc_main.c`, so the new file is called the moment it enters the
  project.
- 2026-12-28, `arlobot-9ate` **CLOSED — owner approved**: `time_tick.c/.h`
  committed (`309c961`), `time_boot()` wired after `encoder_hw_boot()`.
- 2026-12-28, `arlobot-6toi` landed: `fault_wdt.c/.h` — hardware-free
  stub of the full `ports/fault.h` seam (`fault_wdt_feed` no-op,
  `fault_reset_cause` → POR, static marker flags with take-once
  semantics, `fault_lvd_event` false), plus a `fault_wdt_boot()` entry
  called from the boot table after `time_boot()` so the file is called
  on day one per the standing policy. **Deviation from the bead text:**
  the `nvm_eeprom_set_feed()` binding is deferred to cycle 3 —
  `nvm_eeprom.c` is not in the project yet, and binding it now would
  create a link dependency on a file the policy excludes. Real WDT stays
  with `arlobot-j8og`.
- 2026-12-28, cycle-2 verification hit a Creator **"unexpected xml"** error on
  the `.cyprj`. The hand-stripped file was well-formed and the new block was
  byte-identical in shape to the accepted `time_tick.c` block, but the
  cycle-0 strip had left the *Header Files* folder empty (24→0 entries) and
  had removed `cyapicallbacks.h`, which Creator manages itself — structures
  no Creator-generated project file has. Fix: rebuilt `firmware.cyprj`
  from the last Creator-generated baseline (`d6f2c8e`, pre-cycle-0) with
  only the minimal deltas — remove the 14 uncalled `.c` blocks, add
  `time_tick.c` and `fault_wdt.c` after `encoder_hw.c`; all header entries
  restored. **Refined policy: hand-edit the `.cyprj` only by deleting or
  adding whole `CyPrjMgmtFileSerialize` blocks against a
  Creator-generated baseline; never empty a folder or remove
  Creator-managed entries like `cyapicallbacks.h`.**
- 2026-12-28, `arlobot-6toi` **CLOSED — owner approved**: rebuilt `.cyprj`
  loads and steps correctly on Windows; Creator made no `.cyprj` changes.
- 2026-12-28, `arlobot-6tgc` landed: `psoc_main.c` boot table gains
  `nvm_eeprom_init()`, `nvm_eeprom_set_feed(&fault_wdt_feed)` (the
  cycle-2 deferral, now bound), and `link_usbuart_boot()` last
  (mapping §11.3). **Deviation from the bead text ("no .cyprj
  change"):** `nvm_eeprom.c` and `link_usbuart.c` were added to the
  project — the bead predates the called-files policy, and both files
  are now called, so the policy requires them. Gate: USB CDC enumerates
  and a Windows COM port appears.
- 2026-12-28, `arlobot-6s6k` landed: `core/app.c` + `adapters/core_stubs.c`
  + `gen/arlobot_codec.c` added to the project; `psoc_main.c` is now the
  real superloop (boot table → `arlo_app_init` → loop of
  `link_usbuart_service` → `arlo_app_step`, with reboot / tx-error →
  link-down handling per `app.h`). **Deviation from the bead text:** the
  generated codec enters as the **real** file instead of being stubbed —
  `app.c` references the frozen `arlo_config_keys[]` table (defined only
  in `arlobot_codec.c`), and hand-copying that table into a stub is a
  correctness hazard; the codec is pure byte-math and stays dead code at
  runtime until framing/session land (cycle 9). Stub semantics
  (fail-neutral, never fake success): framing never emits; session
  swallows every frame (state stays UNSYNC → silent device); modectl
  accepts nothing, IDLE standstill (relay off, PWM centered); safety runs
  no detectors, only honest latch/counter bookkeeping, `enc_sample`
  passes `delta*1000/dt` through; pid outputs stay 0 and the ramp seam
  reports immediate completion; odom tracks baselines with zero pose
  change; nvmcore reports both blobs INVALID/faulted (honest
  "unverified" — the NVM_ERROR gate stays closed); config is the one
  functional stub (pure lookup over the real `arlo_config_keys[]`, §7
  telem.* → RATE_LIMIT mapping). `psoc_main` seeds: fw 0.0.0,
  `git_hash="psoc5"`, caps 0, max_sample_hz 100, `nvm_ops=NULL` (binds
  the `nvm_eeprom.c` globals), pid/lim/kin initial values from the frozen
  ROM defaults (kin.cpr = 2000 — `app.c` divides by it); `board_id` is a
  placeholder until the real session derives it from the 96-bit unique ID
  (protocol §2, cycle 9). Gate: build; step; superloop runs; no reset.
- 2026-12-28, activity LED (owner change, outside the cycle plan): Creator
  added a `LED` Pin component on P2.1 (CY8CKIT-059 blue user LED) —
  `.cysch`/`.cydwr`/`.cyprj` accepted as Creator generated them (the
  regenerated `.cyprj` kept all ten user `.c` blocks and added the
  `LED.c/.h/_aliases.h` generated entries). The owner's initial blink in
  `psoc_main.c` used blocking `CyDelay(500)` calls, which would starve
  the 20 ms control tick and the link drain (and bite once the real WDT
  lands); reconciled to a non-blocking 1 Hz heartbeat (500 ms on /
  500 ms off) driven by `time_ms()` deadlines in the superloop, matching
  the `arlo_app_step()` re-prime pattern. Gate: build; LED blinks 1 Hz
  while the superloop runs at full speed.
- 2026-12-28, `arlobot-lcsj` landed (cycle 5): `core/config.c` added to
  the project (one whole `CyPrjMgmtFileSerialize` block after `app.c`);
  the config stub group deleted from `core_stubs.c` (file now holds
  seven groups: framing, session, modectl, safety, pid, odom, nvmcore).
  The real `config.c` is self-contained (`config.h` → generated
  `arlobot_codec.h` + `stddef` only) and semantically identical to the
  stub it replaces — same ROM defaults and inclusive bounds from
  `arlo_config_keys[]`, same §7 telem.* → RATE_LIMIT mapping (real
  version keys off the 0x05 high byte instead of the stub's
  0x0500–0x0503 range: same result for all 19 keys), same NaN rejection
  via the negated range test. `core_stubs.c` keeps `#include "config.h"`
  for the `arlo_nvm_cfg_load`/`commit_config` signatures. Gate: build;
  step; loop runs.
- 2026-12-28, `arlobot-eprf` closed as **no-op folded into cycle 9**
  (cycle 6): `caltab` was never stubbed in `core_stubs.c` (nothing linked
  called it), and its only callers are `session.c`
  (`arlo_caltab_validate_write_table`) and `nvmcore.c`
  (`arlo_caltab_validate_body`) — both still stubs. Adding `caltab.c`
  now would create a linker-GC'd-but-still-debugged object, the proven
  debugger-corruption root cause, so it violates the called-files-only
  policy. `caltab.c` enters with `session.c` in the cycle-9 bead
  (`arlobot-a5s0`, scope note added).
- 2026-12-28, `arlobot-vnvx` landed (cycle 7): `core/odom.c` added to the
  project (one whole `CyPrjMgmtFileSerialize` block after `config.c`;
  user sources now 12); the odom stub group deleted from `core_stubs.c`
  (6 groups remain: framing, session, modectl, safety, pid, nvmcore) and
  the now-unneeded `#include "odom.h"` removed. `odom.c` is
  self-contained (`odom.h` only — core-internal float trig, no libc, no
  libm per decision A6); `app.c` already calls `arlo_odom_init`/
  `arlo_odom_update` and divides by the seeded `odom_params.cpr = 2000`.
  Gate: build; step; loop runs; with zero encoder deltas the pose stays
  0 (real integrator now, same observable as the stub).
- 2026-12-28, `arlobot-xd3q` landed (cycle 8): `core/framing.c` added to
  the project (one whole `CyPrjMgmtFileSerialize` block after `odom.c`;
  user sources now 13); the framing stub group deleted from
  `core_stubs.c` (5 groups remain: session, modectl, safety, pid,
  nvmcore) and the now-unneeded `#include "framing.h"` removed.
  `framing.c` needs only `framing.h` + `string.h`; its external deps
  (`arlo_cobs_decode`, `arlo_crc16_ccitt_false`) were already linked via
  `gen/arlobot_codec.c` since cycle 4. Observable change: the reader now
  validates COBS + CRC-16 and delivers well-formed frames to the sink —
  which is still the session stub, so the device stays silent on COM,
  but `s_app.reader.resync_count` now moves on malformed input and a
  valid CRC'd frame reaches `arlo_session` dispatch (swallowed there).
  Gate: build; step; loop runs; device still silent.
- 2026-12-28, `arlobot-a5s0` landed (cycle 9, **serial milestone**):
  `core/session.c` AND `core/caltab.c` added to the project (two whole
  `CyPrjMgmtFileSerialize` blocks after `framing.c`; user sources now
  15 — caltab enters here per the folded cycle-6 decision); the session
  stub group deleted from `core_stubs.c` (4 groups remain: modectl,
  safety, pid, nvmcore) and the now-unneeded `#include "session.h"`
  removed. `session.c` deps: `caltab.c` (this cycle), `odom.c`
  (clear_pose/clear_counters for CAL_CLEAR), codec (already linked);
  `caltab.c` is self-contained. `psoc_main` now derives the real
  `board_id` = CRC-32/ISO-HDLC over `CyGetUniqueId()`'s 12 bytes
  (protocol §2/E129; the spec doesn't pin the CRC32 variant and the
  host treats board_id as opaque, so the standard zlib-style CRC is
  documented as the choice). With framing + session + link all real,
  the device answers HELLO → HELLO_ACK and PING → PONG on the COM
  port. Note: HELLO/PING dispatch is synchronous with link bytes, so
  they work even if the SysTick ms clock is not running; the 20 ms
  telemetry tick needs `time_ms()` advancing — if the activity LED
  still does not blink at 1 Hz, SysTick is not firing and telemetry
  will not stream (investigate `time_tick.c`/SysTick, not session).
  CAL_WRITE commits still NACK honestly (nvmcore stub). Gate: HELLO →
  HELLO_ACK, PING → PONG on the COM port.
- 2026-12-28, cycle 9 gate attempt 1 FAILED (owner bench): COM port
  enumerates, "HELLO"/"PING" sent, no reply, LED still not blinking.
  Diagnosis notes: (a) the protocol is binary (COBS + CRC-16, 0x00-
  delimited) — raw text typed into a terminal is correctly ignored, so
  HOW the commands were sent is the first question; (b) the frozen LED
  means `time_ms()` is not advancing (SysTick not firing) or the
  superloop is not running — separate real bug, telemetry will not
  stream until fixed; HELLO/PING do NOT depend on it (dispatch is
  synchronous with RX bytes). Added `tools/psoc_probe.py`: standalone
  Windows-safe pyserial probe (no arlobot package, no flock/select)
  that sends real HELLO/PING frames and decodes every reply; its
  framing was verified byte-identical to `host/arlobot` and accepted
  by the real `core/framing.c` decoder compiled on the host
  (resync_count 0). Run with `uv run tools\psoc_probe.py COM<n> hello`
  (PEP 723 inline deps pull pyserial into a temp env — nothing
  installed globally). Debugger watch list to localize: `arlo_ms_counter`
  (time_tick.c static — frozen ⇒ SysTick; advancing ⇒ look at the
  loop), `s_app.reader.resync_count` (>0 ⇒ bytes arrived but invalid
  ⇒ raw text was sent), `s_app.link_up` and `s_cdc_ready` (0 ⇒ USB
  config edge never seen), `s_app.session.state` (1 = READY ⇒ HELLO
  worked, problem is TX-side), `s_rx_tail - s_rx_head` (RX ring
  occupancy).
- 2026-12-28, cycle 9 `arlobot-a5s0` CLOSED approved (probe received
  HELLO_ACK + PONG). Frozen LED split to `arlobot-rw30` and fixed:
  `time_boot()` registered the SysTick slot-0 callback BEFORE
  `CySysTickStart()`, and `CySysTickStart()`→`CySysTickInit()` zeroes
  the whole callback table on first call — the counter increment was
  silently wiped, so `time_ms()` never advanced (SysTick itself fired
  fine; the dispatcher found all-NULL callbacks). Fix: start first,
  then claim slot 0 on the initialized table. Unblocks the 1 Hz LED
  blink and the 20 ms telemetry tick. Gate: LED blinks 1 Hz;
  `uv run tools\psoc_probe.py COM<n> listen 5` streams telemetry after
  a HELLO.
- 2026-12-28, `arlobot-3fm5` landed (cycle 10): `core/nvmcore.c` added
  to the project (one whole `CyPrjMgmtFileSerialize` block after
  `caltab.c`; user sources now 16); the nvmcore stub group deleted from
  `core_stubs.c` (3 groups remain: modectl, safety, pid) plus header
  cleanup and removal of the now-dead `#include`s (`nvmcore.h`,
  `config.h`, `arlobot_codec.h` — nothing in the remaining groups uses
  them). `nvmcore.c` deps all resolve to linked files: `caltab.c`
  (validate_body), `config.c` (config_init), codec (crc16); its
  default ops wrap the `ports/nvm.h` globals (`nvm_read`/
  `nvm_write_rows`/`nvm_erase_rows`) provided by `nvm_eeprom.c` since
  cycle 3, and `nvm_eeprom_init()` already runs before `arlo_nvm_boot`
  in the boot table. Observable change: the stub always reported both
  blobs INVALID+faulted (NVM_ERROR gate permanently closed); the real
  code classifies a blank EEPROM as FACTORY (never written, no fault),
  so STATUS.nvm_error (bit 0x0008) now clears and CAL/CFG commit
  paths can work for real. Gate: build; LED blinks; HELLO/PING answer;
  STATUS frames no longer flag NVM_ERROR.
  **Approved 2026-12-28** — bench capture: HELLO_ACK CRC-OK with real
  `board_id` `0x81d6a670`, ODOM streaming every 20 ms, every STATUS
  frame `mode=0 flags=0x0000[-]`.
- 2026-12-28, `arlobot-n0zn` landed (cycle 11): `core/pid.c` added to
  the project (one whole `CyPrjMgmtFileSerialize` block after
  `nvmcore.c`; user sources now 17); the pid stub group deleted from
  `core_stubs.c` (2 groups remain: modectl, safety) plus its
  fail-neutral bullet and the `pid.h` include. `pid.c` is
  self-contained — it includes only `pid.h` and `<stddef.h>` and calls
  nothing outside itself (no `math.h`: the limiter/PID math is plain
  arithmetic), so there is no new link dependency at all. All 7
  stub-defined symbols exist in the real file. Safety note:
  `arlo_pid_update()` runs unconditionally from
  `arlo_app_control_tick()`, but its outputs are applied only when
  `modectl.relay_on && mode == ARLO_MODE_PID`; the modectl stub keeps
  the mode IDLE with the relay off, so the real PID math now runs every
  20 ms tick and its results are discarded — no path to the motor PWM
  until cycle 13. Gate: build; LED blinks; HELLO/PING answer; telemetry
  still streams; STATUS flags unchanged (`pid_enabled` stays clear).
  **Approved 2026-12-28** — bench capture: HELLO_ACK CRC-OK
  (`board_id` `0x81d6a670`), PING→PONG CRC-OK, ODOM streaming every
  20 ms, STATUS `mode=0 flags=0x0000[-]` with `uptime_ms` advancing and
  `resync_count` 0 — no regression from the real PID now running each
  control tick.
- 2026-12-28, `arlobot-d0na` landed (cycle 12): `core/safety.c` added to
  the project (one whole `CyPrjMgmtFileSerialize` block after `pid.c`;
  user sources now 18); the safety stub group deleted from
  `core_stubs.c` (1 group remains: modectl) plus its fail-neutral
  bullet and the `safety.h` include. `safety.c` is self-contained —
  it includes only `safety.h` and `<stddef.h>` and calls nothing
  outside itself, so there is no new link dependency. All 8
  stub-defined symbols exist in the real file (it also defines
  `arlo_safety_fault_latched`, which nothing calls yet — harmless).
  Behavior change: the two self-raising detectors are now live —
  `loop_overrun` (5 consecutive ticks with gap > 20 ms; the app's
  suspend/resume windows already absorb NVRAM commits) and
  `encoder_implausible` (5 consecutive samples beyond ±8000 cps).
  A stationary bench robot trips neither; any latched fault shows as
  STATUS `fw_fault` (bit 9, 0x0200) and freezes in `latched_mask`
  until RESET. Gate: build;
  LED blinks; HELLO/PING answer; telemetry streams; STATUS flags stay
  0x0000 (no self-raised fault).
  **Approved 2026-12-28** — bench `gate` run ALL PASS: HELLO_ACK
  CRC-OK, PONG, 250 ODOM + 25 STATUS in 5 s, median ODOM gap 20 ms,
  497/497 frames CRC-OK, flags OR=0x0000, resync_max=0 — neither
  self-raising detector tripped on the stationary bench robot.
- 2026-12-28, `arlobot-28m2` landed (cycle 13, final stub cycle):
  `core/modectl.c` added to the project (one whole
  `CyPrjMgmtFileSerialize` block after `safety.c`) and the now-empty
  `core_stubs.c` removed from the project and deleted from the repo
  (user sources still 18: +modectl.c, -core_stubs.c). `modectl.c`
  includes only `modectl.h` and `<string.h>` — no calls into
  pid/nvmcore/caltab/config — so no new link dependency; all 9
  stub-defined symbols exist in the real file. Link audit of the
  whole core+gen layer (compile all to objects, diff undefined vs
  defined): the only unresolved symbols are libc (`memset`/`memcpy`/
  `memcmp`, stack-guard, GOT) and the 12 `ports/` APIs
  (`time_ms`, `link_read`/`link_write_all`/`link_flush`,
  `motor_set_pwm`/`motor_set_relay`, `encoder_get_counts`/
  `encoder_clear`, `nvm_read`/`nvm_write_rows`/`nvm_erase_rows`,
  `fault_wdt_feed`) — all implemented by adapter
  files already in the project. `psoc_main.c` header comment updated
  (stub-file reference retired). Behavior change: the mode FSM is
  live — SET_MODE/CMD_VEL/ESTOP/RESET now get real ACK/NACK, the
  2 s CMD_TIMEOUT and PID ramp apply, and STATUS `mode`/`pid_enabled`
  become observable. Quiescent gate (robot stationary, no commands):
  `gate` ALL PASS with `flags OR=0x0000`, `mode=0`; optional
  positive check: SET_MODE(PID)+CMD_VEL(0,0) → ACKs, `pid_enabled`
  set, then ESTOP → `estop_latched`.
  **Approved 2026-12-28** — owner set the **quiescent gate** as the
  cycle-13 acceptance criterion: full-firmware build+link with zero
  stubs, HELLO/PING, telemetry streams, `mode=0`, flags OR=0x0000.
  The positive mode-path exercise (SET_MODE(PID)+CMD_VEL+ESTOP with
  the relay energizing) is deliberately deferred to a dedicated bench
  session — tracked as a follow-up bead, not a gate for this chain.
  The integration chain (cycles 0–13) is COMPLETE; only the WDT
  follow-up `arlobot-j8og` remains open.
- 2026-12-28, `arlobot-j8og` landed (WDT follow-up): `fault_wdt.c` is
  the real adapter — no stubs remain anywhere. Hardware facts from the
  project-generated `CyLib.c/h` drove three documented deltas from the
  frozen safety §2 text (all owner-accepted 2026-12-28):
  **WDT interval** — the part offers only 4/32/256/2048 ms-scale fixed
  windows, so the spec's 200 ms is unrealizable; `CyWdtStart(CYWDT_128_TICKS,`
  `CYWDT_LPMODE_NOCHANGE)` (256–384 ms) is the closest above spec and
  still bounds the ≤20 ms NVRAM row gap. **Debug safety** — the WDT
  cannot be disabled or reconfigured once started, so `fault_wdt_boot()`
  reads ARM DHCSR `C_DEBUGEN` and skips `CyWdtStart` entirely while a
  debugger is attached (live-watch `arlo_wdt_enabled`: 1 = armed);
  standalone runs always arm it. **DLVI latch** — the droop/LVD
  interrupt is hard-wired to vector 0 (AN54460 Table 1) which Creator
  assigns to `Left_QuadDec_isr`, so `fault_lvd_event()` polls
  `CyVdStickyStatus(CY_VD_LVID)` instead (read-and-clear, one true per
  event, nothing missed between polls); a droop pends vector 0, causing
  one harmless extra QuadDec ISR run per event. ISR wiring is follow-up
  bead `arlobot-437s` (move the QuadDec ISR to a free vector in the
  cydwr Interrupts tab first). DLVI itself is configured exactly per
  spec: `CyVdLvDigitEnable(0, 5)` — interrupt-not-reset, ≈2.95 V.
  Reset cause decodes `CyResetStatus` (RESC): WD→WDT, LVID/LVIA/HVIA→
  BROWNOUT, SW→SOFTWARE, GPIO0/1→EXTERNAL, 0→POR. Markers live in two
  `.noinit` words (magic + bits), never cleared at boot, so they survive
  warm resets and die with power-off. `psoc_main.c` now classifies the
  boot after `arlo_app_init()`: WDT cause → `arlo_safety_boot_latch(2)`
  (markers 3/6 lower priority, always taken), mirrored into modectl —
  the sim's boot-latch pattern. Host: mock `project.h` extended with
  the WDT/VD/RESC surface; `fault_wdt.c` passes
  `gcc -fsyntax-only -std=c11 -Wall -Wextra -Wpedantic` against it.
  Gate (bench): `gate` ALL PASS on clean power-on (flags OR=0x0000);
  debugger session shows `arlo_wdt_enabled=0` and survives
  single-stepping; standalone, stopping the superloop (e.g. breakpoint
  outside a debug session) must produce a reset whose next boot latches
  `fw_fault` code 2 (`gate` shows `fw_fault` + fault code 2); supply
  droop below ≈2.95 V sets the LVD latch (observable via
  `fault_lvd_event()` once a core consumer exists — runtime
  force-IDLE consumption of LVD is not yet wired in the core).

- 2026-12-28, `arlobot-j8og` follow-up (bench LOOP_OVERRUN diagnosis +
  `link_flush` fix): bench runs showed `FAULT active=1 latched=1 ev=1`
  (loop_overrun, near_miss=0) latching seconds after an otherwise-clean
  boot, while the gate itself passed hello/telemetry/cadence/crc. Root
  cause: the §11.3 flush spec — “until the ring is empty **and**
  `CDCIsReady()`” — busy-waits up to the 50 ms cap on **every** superloop
  iteration once the host stops polling IN (probe closes `/dev/ttyACM0`;
  `cdc-acm` stops IN URBs but the device stays configured, so
  `s_cdc_ready` stays true and `CDCIsReady()` stays low forever). ~50 ms
  iterations → five consecutive >20 ms tick gaps → `loop_overrun` latches
  ≈250 ms after every port-close; near_miss stays 0 because every gap is
  inside the missed-tick streak. The cap break also left the backlog in
  the ring, so a full ring made *every* following flush spin the cap.
  Fix (mapping §11.3 updated): flush returns immediately on an empty ring
  (never waits on `CDCIsReady()` with nothing to send) and DISCARDS the
  ring on cap expiry (decision (c) made real: “lost, never re-queued”).
  Worst case is now one bounded 50 ms stall (one missed tick, streak
  breaks) then fast iterations; C21 flush-then-reset is unaffected with a
  live host. Tests: `test_flush_returns_at_cap_when_host_gone` now asserts
  the drop; new `test_flush_idle_empty_ring_never_waits_on_cdc` regression
  (frozen clock — any spin hangs it). Bench gate after fix: `gate 5`
  ALL PASS incl. “fault state”, and the port-close window between runs
  must stay clean (re-query `fault` after ≥10 s closed: expect
  active=0 latched=0).
- 2026-12-28, `arlobot-j8og` bench evidence recording (the two
  automatable checks): first `uv run tools/psoc_probe.py /dev/ttyACM0
  gate` run — hello/ping/telemetry/cadence/crc PASS but **fault state
  and no-faults FAIL**: `latched=0x0001[LOOP_OVERRUN(1)] ev=1 near=0`
  at `t=2128575ms` (≈35 min uptime) — a stale latch from earlier in
  that boot (latches clear only via RESET). Cleared with a protocol
  RESET (0x08 + magic `0xDEADBEEF`, throwaway script importing
  `psoc_probe` framing — no repo change; deviation disclosed) and
  re-ran: `gate` **ALL PASS** — HELLO_ACK CRC-OK, fault state
  `active=0 latched=0` (`t=2242565ms`), PONG CRC-OK, 250 ODOM + 25
  STATUS in 5.0 s, median ODOM gap 20 ms, 553/553 frames CRC-OK, flags
  OR=0x0000, resync_max=0. The port-close check then **FAILED**: after
  ≥10 s closed, `uv run tools/psoc_probe.py /dev/ttyACM0 fault`
  re-queried `active=0x0000[-] latched=0x0001[LOOP_OVERRUN(1)] ev=1
  near=0 t=2271495ms` (STATUS `flags=0x0200[FW_FAULT]`, up≈21.5 s).
  That is the exact pre-`9384f25` signature (latch within seconds of
  every port-close, near_miss 0): the bench device is running firmware
  that **predates the `link_flush` fix** — the fix is in the repo with
  host tests, but the device was never reflashed. Action: reflash the
  bench device with firmware containing `9384f25`, then re-run both
  checks; the port-close window must stay clean before this evidence
  can be recorded as passing. Three gate items remain human-gated
  Windows-bench work regardless: debugger attach shows
  `arlo_wdt_enabled=0` and survives single-stepping; standalone
  superloop stall produces a WDT reset whose next boot latches fault
  code 2; supply droop below ≈2.95 V sets the LVD latch.
- 2026-12-29, `arlobot-j8og` reflash re-run — **the previous entry's
  diagnosis was wrong**. The maintainer reflashed with firmware
  containing `9384f25`; board re-enumerated as `/dev/ttyACM1`. `gate`
  ALL PASS on the fresh boot (`active=0 latched=0` at `t=323603ms`,
  553/553 CRC-OK, flags OR=0x0000, resync_max=0), but the port-close
  check **still FAILED**: `fault` re-query after ≥10 s closed showed
  `latched=0x0001[LOOP_OVERRUN(1)] ev=1 near=0 t=370110ms`. The fix
  was flashed and is still insufficient: the core refills the TX ring
  with telemetry every tick, so after one cap drop the very next
  `link_flush` sees a non-empty ring and spins the full 50 ms cap
  again — every iteration stalls ~50 ms → five >20 ms tick gaps →
  `loop_overrun` latches ≈350 ms after every port-close. The
  empty-ring early return only covered the idle case. Fix (this
  commit): the cap-expiry drop is now STICKY (`s_tx_stalled`) in
  `link_flush` — while the host is not polling IN, later flushes drop
  the incoming backlog fast (zero stall) until `CDCIsReady()` shows
  the host returned, which clears the flag and restores the bounded
  drain (C21 flush-then-reset unaffected: a host that just sent a
  command is polling). Config-UP edge clears the flag. Tests: new
  `test_flush_refill_after_cap_drops_fast` (regression: fails against
  the pre-sticky code — second flush must advance the clock by zero)
  and `test_flush_sticky_clears_when_host_returns`. `make quick`
  PASS (24/24 ctest, 319/319 pytest, format clean). Action: reflash
  with this fix, protocol RESET to clear the latch, re-run `gate` +
  the ≥10 s port-close `fault` re-query; expect `active=0 latched=0`.
- 2026-12-29, `arlobot-j8og` sticky-fix bench verification — **both
  automatable gate items now PASS on silicon**. Board reflashed with
  `c9be3b0` (fresh boot, `latched=0x0000` at `t=96920ms`, no RESET
  needed). On `/dev/ttyACM0`: `gate` **ALL PASS** (`t=106110ms`, 250
  ODOM + 25 STATUS, median gap 20 ms, 553/553 CRC-OK, flags OR=0x0000,
  resync_max=0). Port-close check **PASS**: `fault` re-query after
  ≈27 s closed → `active=0x0000[-] latched=0x0000[-] ev=0 near=0`
  (`t=133360ms`) — the check that failed within ~350 ms of every
  port-close before the sticky drop. Second cycle confirms
  reproducibility and host-return recovery: `gate` **ALL PASS** again
  (`t=142231ms`, telemetry flowing after the host came back, so the
  sticky flag cleared correctly) and a second ≥10 s port-close re-query
  stayed clean (`t=163472ms`). Remaining for this bead: the three
  human-gated Windows-bench items only — debugger attach shows
  `arlo_wdt_enabled=0` and survives single-stepping; standalone
  superloop stall produces a WDT reset whose next boot latches fault
  code 2; supply droop below ≈2.95 V sets the LVD latch.
- 2026-12-31, `arlobot-4jd6.8` landed (reboot act is a physical reset):
  the superloop's `arlo_app_step() == 1` branch in `psoc_main.c` no
  longer does a software `arlo_app_boot()` re-init — it takes the boot
  code and calls the new `fault_wdt_reboot()` (`fault_wdt.c/.h`), which
  writes the `.noinit` erase marker first when the code is 6, then
  issues `CySoftwareReset()`. Every peripheral resets and the USB link
  severs with them, so the boot table runs as the natural boot sequence
  and a newcomer must HELLO again. The `CY_RESET_SW` cause decodes to
  `RESET_CAUSE_SOFTWARE` and classifies to boot code 0 — the safety-v0
  §5 RESET-only latch clear; the NVM_ERASE code-6 stays marker-owned.
  `decode_reset_cause` is exposed as `fault_wdt_decode_reset_cause()`
  for host tests only. Tests: `test_fault_wdt.c` gains the reboot-seam
  cases (physical reset issued, marker-before-reset, software cause →
  code 0) and `test_app.c` pins the core-side contract (latch cleared by
  boot 0, motors IDLE-blocked pre-HELLO, re-HELLO re-opens control).
  **On-target verification is deferred** to the existing hardware epic:
  the reset act, peripheral reset, and USB re-enumeration after
  `CySoftwareReset` are verified on the host adapter seam only.
- 2027-01-01, `arlobot-kalu.1` landed (NVRAM feed ownership unified,
  ADR-0031 addendum): the adapter-side inter-row feed hook is **removed**
  — `nvm_eeprom_set_feed`/`nvm_eeprom_feed_fn` are deleted from
  `nvm_eeprom.h/.c`, the in-loop `s_feed()` calls in
  `nvm_write_rows`/`nvm_erase_rows` are gone, and `nvm_wdt_feed` now
  forwards straight to `fault_wdt_feed` (no bindable seam, no unbound
  no-op state). `psoc_main.c` drops the `nvm_eeprom_set_feed(&fault_wdt_feed)`
  boot row. Canonical invariant: *the owner of the row loop owns the
  feed* — the core feeds after each successfully completed row of its
  one-row-per-call loops, the adapter never feeds, and a direct multi-row
  `ports/nvm.h` call outside the core is unfed by contract (none exists
  in v0). No behavior change on any shipped composition (the hook was
  unreachable from the core); the invariant is now structural. Tests:
  `test_nvm_eeprom` feed-absence + forwarding cases replace the old
  between-rows cases; new `test_nvm_feed_compose` proves the default
  composition end-to-end (boot 0 feeds, config commit 6, second-slot
  commit 6, `erase_all` 64, failed first row 0 — each feed strictly
  between rows). Docs: mapping §9.2/§9.3 C3+C8/§9.5 updated, ADR-0031
  addendum appended, safety-v0 §2 amendment note added, `ports/nvm.h`
  header clarified (no signature changes — port stays frozen).
- 2027-01-01, `arlobot-vi1x` landed (bench suite on `make`): the three
  automatable checks above are one command —
  `make bench psoc5 /dev/ttyACM1` (or `./tools/make.sh bench psoc5 <dev>`;
  the verb was `hw` when this entry landed, renamed by `arlobot-ofpj`
  below). `tools/bench_psoc5.sh` runs inside the tools container:
  `psoc_probe gate`
  → 12 s closed-port window → `psoc_probe faultcheck` (new verb: same
  wire sequence as `fault`, but exits non-zero unless active=0
  latched=0) → `scripts/link_rx_timing.py` continuity+eviction phases
  with JSON evidence under `build/`. The device node reaches the
  container via the new `ARLOBOT_DEVICE` knob in `tools/run.sh` (unset
  default → no `--device` flag, CI byte-identical); the bench verb is
  generic — a new board port adds a `tools/bench_<platform>.sh` runner and
  a case arm in `tools/make.sh`, not a new make target. Bench run on
  this board: gate ALL PASS, faultcheck PASS (no LOOP_OVERRUN latch
  after 12 s closed), link RX timing ALL PASS (continuity 0 drops /
  150 STATUS; eviction 12/1500 = 0.80% ≤ 1%, 0 unanswered PINGs, no
  latched faults), evidence `build/link_rx_timing-hw-20270101.json`.
  Gate tests: `host/tests/test_make_bench_targets.py` (source-grep contract
  over make.sh/run.sh/Makefile/runner, same pattern as
  `test_make_sh_operator_targets.py`).
- 2027-01-01, `arlobot-ofpj` landed (bench verb rename + sim parity):
  `hw` → `bench` as a clean break (no alias) — `make bench psoc5 <dev>`
  and the new `make bench sim`. The sim runner
  (`tools/bench_sim.sh`) starts `arlobot_sim` itself on a free loopback
  port with a fresh NVM twin (uncalibrated boot, same starting signature
  as a fresh board), runs the shared link RX timing step over `--tcp`,
  and prints explicit `SKIP (psoc5-only: …)` lines for the probe gate
  and port-close re-query so the parity delta is auditable. Evidence is
  sim-prefixed (`build/link_rx_timing-sim-*.json`) so a sim PASS can
  never masquerade as board evidence: the sim link has no TX ring and
  cannot backpressure, so this runner proves the host bench tool and
  the shared core app, not the PSoC5 USB path. Gate test renamed to
  `host/tests/test_make_bench_targets.py`; it pins the bench dispatch
  contract, both runner contracts, and guards that no `hw` verb
  remnants survive.

