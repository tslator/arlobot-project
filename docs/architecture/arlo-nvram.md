> **Provenance** — Kind: `derived-guide` · Follows the frozen specs in
> [`../specs/`](../specs/) and never overrides them. Set index:
> [arlo-index.md](arlo-index.md). Evidence IDs `[E##]` →
> [arlo-evidence.md](arlo-evidence.md).

# ArloBot Core — NVRAM Persistence

**Viewpoint:** Data. **Question:** how do config and calibration persist —
slot layout, headers, commit protocol, and recovery from invalid state?

![ArloBot Core NVRAM slot map and commit logic — four slots (config A/B, cal A/B) in 2048 B of PSoC 5LP emulated EEPROM, volatile RAM image committed by CFG_SAVE, write-non-VALID-slot / read-highest-seq-VALID rules, torn-write fallback](arlo-nvm-slots.svg)
Source: [`src/arlo-nvm-slots.puml`](src/arlo-nvm-slots.puml)

![ArloBot Core slot header and payloads — 16 B header (magic u32, fmt_version u16, payload_size u16, seq u32, crc16 u16, reserved u16) preceding the 76 B config and 134 B Cal-table payloads; ROM bounds enforced at CFG_SET, save, and load; payload layouts frozen: 19 × f32 config in protocol §7 key order, cal = protocol §6 verbatim](arlo-nvram-blob.svg)
Source: [`src/arlo-nvram-blob.puml`](src/arlo-nvram-blob.puml)

## Flash and slot map

Persistence is the PSoC 5LP on-chip flash array (the datasheet calls it
"emulated EEPROM" — synonym only): 2048 B total, 16 B rows, erased state all
`0x00` [E72]. NVRAM slots are four fixed regions, each a 16 B header row plus
payload [E74], [E75]:

| Slot | Base | Payload | Rows written per commit |
|---|---|---|---|
| config A | 0x0000 | 76 B config [E76] | 6 |
| config B | 0x0100 | 76 B config [E76] | 6 |
| cal A | 0x0200 | 134 B Cal table [E76] | 10 |
| cal B | 0x0300 | 134 B Cal table [E76] | 10 |

Config and cal are **independent A/B blobs**: a torn config save can never
damage a good Cal table (`nvram §2`). Writes happen only on explicit host
commands (`CFG_SAVE`, `CAL_WRITE_TABLE`, `NVM_ERASE`) — odom, telemetry, and
`CFG_SET` never touch flash [E53], `nvram §1`.

## Slot header — what each field guards

The 16 B header is exactly one flash row; one CRC covers header + payload
jointly, so a slot is VALID or not — no partial trust (`nvram §3`) [E75]:

| Field | Width | Guards |
|---|---|---|
| magic | u32 | blob identity (CONFIG `0x43464701` vs CAL `0x43414C01`) — stale or foreign data is rejected [E75], `nvram §3` |
| fmt_version | u16 | payload layout; mismatch → INVALID, **no auto-migration in v0** [E128], `nvram §7` |
| payload_size | u16 | must equal the expected size exactly (76 / 134) — never accept-smaller-and-fill [E76], `nvram §7` |
| seq | u32 | monotonic commit number, higher wins; `0x00000000`/`0xFFFFFFFF` reserved as erased values; a commit that would derive `0xFFFFFFFF` is rejected pre-write — no wrap (A7) [E77], `nvram §3–§4` |
| crc16 | u16 | CRC-16/CCITT-FALSE over header bytes 0..11 + payload — catches tearing either side of the write order [E86], `nvram §3` |
| reserved | u16 | must be `0x0000` [E75] |

Payload layouts are **frozen** [E87], `nvram §3.1`: config is a fixed array of
19 × f32 in the frozen protocol §7 key order — key order *is* the schema, so
reordering keys bumps `fmt_version`; the cal payload is the protocol §6 body
verbatim, so wire and NVRAM share one codec. `fmt_version` guards future
layout changes: **no auto-migration in v0** — a mismatch or unknown magic
makes the slot INVALID (defaults + fault); the field exists so a future
firmware can carry per-version migration code [E88], `nvram §7`.

## Commit protocol (CFG_SAVE / CAL_WRITE_TABLE)

`CFG_SET` is volatile RAM; only a save command commits [E53]. The commit
targets the non-VALID slot (the lower-seq slot if both are VALID) and never
rewrites in place; boot loads the highest-seq VALID slot [E77], `nvram §4`:

1. Validate the RAM payload first (config: ROM bounds; cal: monotonicity,
   ranges, wire CRC); reject → NACK, NVRAM untouched [E79], `nvram §4`.
2. Target the non-VALID slot (lower seq if both are VALID) — invariant:
   *never erase the only VALID copy* `nvram §4`.
3. `seq = max(valid seqs) + 1`; if `max(valid seq) == 0xFFFFFFFE` the commit
   is rejected **before any write** — fault + `NACK(NVM_ERROR)`, `NVM_ERASE`
   is the only recovery (A7) `nvram §4`. Otherwise: erase + program header
   row, then payload rows.
4. Read back, recompute CRC; mismatch → `NACK(NVM_ERROR)` + blob fault;
   success → ACK — **ACK means durably persisted** `nvram §4`.

Timing is why the two save commands are special:

| Fact | Value | Evidence |
|---|---|---|
| Row write (erase+program, blocking) | 10 ms typ / 20 ms max | [E73] |
| Worst-case commit stall of the superloop | config ≈ 120 ms, cal ≈ 200 ms | [E73], `nvram §4` |
| Host ACK timeout for these two commands only | 500 ms | [E23] |
| Retry arriving mid-commit | `NACK(BUSY)` | `nvram §4` |
| Reset during a row write | prohibited — the core feeds the WDT between rows, LVD interrupts instead of resetting (C18: frozen DLVI config, safety §2) | [E80], [E140], [E144], `nvram §4`, `safety §2` |
| Feed ownership during commit / `NVM_ERASE` | the core is the exclusive feeder — one feed after each successfully completed row of its one-row-per-call loops, never inside a row, never after a failed row; adapters never feed, and a direct multi-row `ports/nvm.h` call outside the core is unfed (caller's responsibility) | [E144], [ADR-0031 addendum](../adr/0031-nvm-erase-wdt-feed-hook.md) |

Power loss anywhere in the write leaves at most one torn slot, which reads
INVALID; the previous commit (or FACTORY) survives [E81], [E77]. The
hardware halves of this guard (nvram T16) and the Sim↔PSoC golden-blob parity
(T14) are hardware-gated at bead F4, with report content frozen in
safety §8.2 V1–V2 (C17) [E139].

## ROM bounds at every boundary

The frozen ROM bounds table is enforced at three points — `CFG_SET` apply,
`CFG_SAVE` pre-commit, and NVRAM **load** [E54], `safety §7`. An
out-of-range `CFG_SET` is NACKed `BAD_PAYLOAD` with the live config untouched
[E55]; a CRC-valid config
slot whose values violate the bounds is treated INVALID — "VALID or nothing"
extends from bytes to values [E79], `nvram §5`.

## Boot validation and recovery

Each slot is ERASED, VALID, or INVALID; each blob is FACTORY, VALID, or
INVALID [E78], `nvram §5`:

| Blob condition | Blob state | Action |
|---|---|---|
| ≥1 VALID slot | VALID | highest-seq VALID slot loaded into RAM [E77] |
| both slots ERASED | FACTORY | in-code defaults, **no fault**; identity-cal fallback `nvram §5–§6` |
| no VALID, ≥1 INVALID | INVALID | defaults loaded + blob fault → `nvm_error` (STATUS bit3) [E83] |

A VALID slot at the seq boundary (`seq == 0xFFFFFFFE`, save-exhausted) boots
normally with **no fault** — boot faults stay INVALID/read-failure only; the
exhaustion surfaces at the first save via the §4 pre-write rejection, after
which only `NVM_ERASE` clears the fault (A7) `nvram §4–§5`.

A cal blob with no VALID slot → identity fallback defaults + cal-blob fault →
`nvm_error`; while `nvm_error` is set, `SET_MODE(PID/RAW)` is refused with
`NACK(NVM_ERROR)` [E84], [E60]. Defaults live only in code — a FACTORY boot is
how "defaults" are realized `nvram §6`; they are fully pinned: config defaults
are the protocol §7 Default column (all 19 values), and the cal default is the
identity fallback (n = 0) [E89]. A successful commit of a blob
clears its fault without a reboot; `NVM_ERASE` forces IDLE, erases all 64
rows of both regions, and reboots into true FACTORY (host tolerates ~2 s
offline) `nvram §4`. Boot-time slot loading is step 2–3 of the
[runtime view](arlo-runtime.md).

## Host interpretation — the C8 limitation

`CFG_LOAD` reloads the persisted blob over the RAM config: FACTORY → load
defaults + ACK; INVALID → `NACK(NVM_ERROR)` with the running config untouched
`nvram §10`. **C8 limitation (accepted for v0):** `CFG_LOAD` ACKs identically
whether the blob was FACTORY (defaults) or VALID (saved values), so the host
cannot distinguish "never saved" from "saved values" without reading every
key — cal has a capability bit (`CAL_TABLES_PRESENT`), config has none.
Per-blob diagnosis is still possible: `CFG_LOAD` NACKs only for a bad config
blob, and cal-blob state is visible via the caps bit / table read `nvram §10`.

## Cal table linkage

The cal payload is the protocol §6 Cal-table body verbatim — the table holds
up to 16 points per motor as (µs, cps) pairs, and capture produces a fixed
14-point ladder; the CPS→PWM inverse is derived by interpolation at load
[E57], [E76] — so wire and NVRAM share one codec `nvram §3.1`. `CAL_WRITE_TABLE`
carries the full 134 B table in one message [E41]; capture is entirely
host-side (`arlo cal capture`), the MCU only stores and applies tables [E61].
Activation is commit + read-back verify [E65]; `CAL_CLEAR`/`CFG_CLEAR` are
RAM-only (identity fallback / code defaults) and never write NVRAM —
persistence requires an explicit SAVE [E85], [E40].

## Wear

Writes occur only on explicit saves, alternating slots. Endurance is 100k row
cycles at T_A ≤ 55 °C (10k at T_A ≥ 85 °C); even at the hot derating that is
≥ 10k saves per slot — wear is a non-issue for this write pattern, and wear
leveling is deliberately absent [E82], `nvram §8`.
