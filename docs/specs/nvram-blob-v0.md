> **Provenance** — Kind: `frozen-spec` · Imported 2026-12-20 from the planning workspace
> (`/app/.opencode/plan/nvram-blob-v0.md`) into this repository as the source of truth.
> Change rule: this document is edited only through a stamped amendment recorded here
> and as an ADR in [`../adr/`](../adr/) — see [ADR-0016](../adr/0016-spec-change-process.md).
> Set index: [docs/README.md](../README.md).

# ArloBot NVRAM Blob Design — nvram-blob-v0 (Frozen)

**Status:** frozen design, agreed 2026-12-19 across four review rounds.
**Amendment 2026-12-19 (from `safety-v0.md` §7):** config slot VALIDity includes
value range-checks against the safety-v0 ROM bounds table (§5 below). No format,
size, or protocol change.
**Amendment A1 (2026-12-19):** verified against the CY8C58LP datasheet
(`docs/datasheets/infineon-psoc-5lp-cy8c58lp-datasheet-datasheet-en.pdf`, 001-84932 Rev *O).
Two corrections: erased state is **0x00** (not 0xFF), and row write time is
**10 ms typ / 20 ms max** — save-command ACK gets an extended host timeout (§4).
**Amendment A2 (2026-12-20):** the slot `crc16` variant is pinned by
`arlobot-protocol-v0.md` §1.4 to **CRC-16/CCITT-FALSE** (poly 0x1021, init 0xFFFF,
refin/refout false, xorout 0x0000; KAT: ASCII `123456789` → 0x29B1). No format,
size, or protocol change.
**Amendment A3 (2026-12-25)** ([ADR-0035](../adr/0035-nvram-commit-verify-durability-scope.md)):
§4 step 5 becomes **byte-exact read-back verification** — the complete 16-byte
header and exactly `payload_size` payload bytes must match the intended image,
the slot CRC is validated, padding/trailing rows are ignored; read failure,
mismatch, or invalid slot → fault + `NACK(NVM_ERROR)`; ACK only after successful
verification. §9 gains the **scoped durability contract** for adapters: durable
w.r.t. storage-subsystem reset, write-through-only caching (write-back echo
nonconforming), sim host-crash/power-loss fidelity explicitly out of scope
(MCU power loss is modeled at the ops level by §12 T7). No format, size, or
protocol change.
**Amendment A4 (2026-12-25)** ([ADR-0036](../adr/0036-nvram-commit-abort-on-read-failure.md)):
§4 step 2 gains the **classification read-failure abort** — if *any*
classification read of either slot fails (header row **or** payload), the commit
aborts **before any write**: blob fault set, in-flight commit flag cleared,
`NACK(NVM_ERROR)`; target selection and seq derivation must not proceed on a
slot whose header or payload could not be read. Boot classification (§5) is
**not** changed by A4 — the boot-side read-failure swallow is tracked separately
(bead arlobot-54n.10). No format, size, or protocol change.
**Amendment A5 (2026-12-25):** RESET/NVM_ERASE contract decisions ([ADR-0033](../adr/0033-reset-nvm-erase-contracts.md), companion safety-v0 **C21**):
§4 req. 7's "never preempts" is pinned to **deferral** — a `RESET`/`NVM_ERASE`
arriving mid-commit is queued and answered after the commit returns (exactly
one response per frame, arrival order), never `NACK(BUSY)` (reserved for
reentrant saves, step 6); the **post-ACK erase-failure contract** is frozen
(§4: per-row result check, `.noinit` erase-fault marker, reboot anyway, boot
classification + safety-v0 `fw_fault` code 6 `nvm_erase_failed`); the
**magic/body rejection rule** is stated for this doc's magic commands (§10,
T19); "ACK, then reboot" requires the ACK **fully transmitted** (UART TX FIFO
drained) before the reset acts. Letter note: beads arlobot-54n.1/.2 informally
reserved A3/A4 but had not executed at amendment time — this amendment takes
A5 so those reservations stay intact (no renumbering).
**Amendment A6 (2026-12-25)** ([ADR-0037](../adr/0037-nvram-boot-classification-read-failure.md)):
§5 gains the **boot classification read-failure rule** — if a slot's
classification read fails (header row **or** payload), the blob fault is set
even when the other slot classifies VALID and loads cleanly; the failed slot
is reported INVALID (no new READ_ERROR slot state), the readable slot's image
is still loaded so the robot stays usable, and the degraded medium surfaces
via `STATUS.nvm_error` instead of being silently swallowed. Symmetric with A4
on the commit side. No format, size, or protocol change.
**Amendment A7 (2026-12-26)** ([ADR-0040](../adr/0040-nvram-seq-exhaustion-pre-write-rejection.md)):
§4 step 3 gains the **seq-exhaustion pre-write rejection** — if
`max(valid seq) == 0xFFFFFFFE` the derived seq would be the reserved
`0xFFFFFFFF`, so the commit is rejected **before any write** (no row erased
or programmed; only step 2's read-only classification has touched the
medium): blob fault set, in-flight commit flag cleared, `NACK(NVM_ERROR)`;
recovery requires `NVM_ERASE` (wipes **both** blobs — no per-blob erase in
v0; FACTORY reboot, seq restarts at 1). §5 decision: boot does **not** set
the fault when the highest-seq VALID slot has `seq == 0xFFFFFFFE` — boot
faults continue to arise only from INVALID classifications and classification
read failures; exhaustion surfaces at the first save attempt. The host
protocol cannot distinguish exhaustion from a simultaneous media failure (no
seq exposure; shared `NVM_ERROR`/fault). No format, size, or protocol change.
**Scope:** persistent storage on PSoC5LP emulated EEPROM (and its sim file twin) for the
clean-slate `arlobot_freesoc` reimplementation. Companion to `arlobot-protocol-v0.md`
(frozen); this document requires **no protocol changes** — all interactions map onto
existing messages (§10).
**Reference defects explicitly not inherited:** see §11.

---

## 1. Hardware facts (PSoC 5LP emulated EEPROM)

| Property | Value | Source |
|---|---|---|
| Total capacity | 2048 B ("The CY8C58LP has 2 KB of EEPROM") | datasheet §5.4 ✓ |
| Row size = write/erase granularity | 16 B; "divided into 128 rows of 16 bytes each" | datasheet §5.4 ✓ (`CYDEV_EEPROM_ROW_SIZE`) |
| **Erased / factory state** | **all 0x00** — "The factory default values of all EEPROM bytes are 0" | datasheet §5.4 (A1: NOT 0xFF) |
| Row write time `T_WRITE` | single-row erase/write cycle: **10 ms typ, 20 ms max** | datasheet Table 11-64 (A1) |
| Endurance | 100k erase/program cycles at T_A ≤ 55 °C; **10k cycles at T_A ≥ 85 °C** | datasheet Table 11-64 retention conditions |
| Retention | 20 years at T_A ≤ 55 °C (10 years at 85 °C) | datasheet Table 11-64 |
| CPU during write | "CPU code execution can continue from flash during EEPROM writes" — a flash-bus statement only, **not** that the 50 Hz control loop keeps ticking during a commit (see B10 note below) | datasheet §5.4 ✓ |
| **Reset prohibition** | "It can take as much as 20 ms to write… during this time the device should not be reset": watchdog timeout must exceed row-write time; LVD must interrupt, not reset | datasheet §5.4 (A1, hard requirement) |
| Write API | `EEPROM_Write` = full row, `EEPROM_WriteByte` = byte; row op is a blocking erase+program cycle | `nvstore.c` + datasheet |

Writes occur **only** on explicit host commands (`CFG_SAVE`, `CAL_WRITE_TABLE`,
`NVM_ERASE`). Nothing else ever writes: odom/pose is volatile, telemetry never
persists, no background writes.

**(B10, 2026-12-20 wording reconciliation):** the "CPU during write" datasheet
fact above means only that flash instruction/data fetches are not stalled while
the EEPROM block writes. The `EEPROM_Write*` API is nonetheless **blocking** —
it does not return until the row write completes — so the superloop cannot
start a new control tick during a commit: the control loop is blocked and
motors hold their last PWM for the commit duration, exactly as
`safety-v0.md` §4 states. The two docs tell one story. Because PID and odom
integrate with a fixed per-tick dt (repo-plan E4), a 120–200 ms commit stall
degrades to skipped ticks, not one giant integration step.

## 2. Region map — two independent blobs, each A/B ping-pong

```
Offset  Size   Purpose
0x0000  256 B  CONFIG region, slot A
0x0100  256 B  CONFIG region, slot B
0x0200  256 B  CAL region, slot A
0x0300  256 B  CAL region, slot B
0x0400  1024 B Reserved — unused, stays 0x00 (future growth; never written by v0)
```

- Separate blobs: a torn config save can never damage a good cal table, and vice
  versa. Independent validation, independent fault state (§5).
- Slots are a generous 256 B (16 rows) so future payload growth never moves region
  base addresses. Regions are fixed at compile time.
- Total committed layout: 512 B of 2048 B.

## 3. Slot layout — 16-byte header (exactly one row) + payload

```c
typedef struct {            /* 16 bytes, little-endian (matches Cortex-M3 + protocol LE) */
    uint32_t magic;         /* CONFIG: 0x43464701 ("CFG" + 0x01)  CAL: 0x43414C01 ("CAL" + 0x01) */
    uint16_t fmt_version;   /* starts at 1 */
    uint16_t payload_size;  /* bytes of payload that count; must equal expected size (§7) */
    uint32_t seq;           /* monotonic; higher wins; 0x00000000 and 0xFFFFFFFF reserved (erased); valid seqs start at 1 */
    uint16_t crc16;         /* CRC-16/CCITT-FALSE (arlobot-protocol-v0.md §1.4: poly 0x1021, init 0xFFFF, refin/refout false, xorout 0x0000) over header bytes 0..11 + payload[0..payload_size) */
    uint16_t reserved;      /* 0x0000 */
} NvmHeader;
```

- One CRC covers header + payload jointly: a slot is VALID or not — no partial trust.
  Header-first or payload-first tearing both invalidate a half-written slot.
- `seq` comparison is plain u32 `>` (no wrap handling: 2^32 saves is unreachable at
  human save rates). Equal seq on two VALID slots is impossible by construction
  (§4); if ever observed, treat both as INVALID (belt-and-braces). The
  `0xFFFFFFFF` boundary is enforced at commit — the core never derives a
  reserved seq (§4 step 3, A7).

### 3.1 Payloads

**Config (76 B):** fixed array of 19 × f32, position *i* ↔ the frozen key order of
protocol §7. Key order **is** the schema; reordering keys bumps `fmt_version`.
Growth is append-only at the tail with a `fmt_version` bump.

**Cal (134 B):** the protocol §6 calibration-table body **verbatim** (n_left, n_right,
reserved, four i16 arrays, table_crc). Same bytes on wire and in NVRAM → one codec.
The embedded `table_crc` is redundant with the slot CRC but retained for codec
identity and double validation.

Slot row usage per commit: config = 6 rows (header + 76 B), cal = 10 rows
(header + 134 B). Only the rows the payload needs are written; stale trailing rows
under a valid header are ignored (CRC covers `payload_size` bytes only).

## 4. Commit algorithm (CFG_SAVE / CAL_WRITE_TABLE)

1. Validate payload in RAM first (config: value ranges per key; cal: §6 monotonicity,
   ranges, wire CRC). Reject → `NACK(BAD_PAYLOAD)`, no NVRAM touched.
2. Read both slot headers of the target blob. **Target = the non-VALID slot; if both
   VALID, the lower-seq slot.** Invariant: *never erase the only VALID copy* — at any
   instant during a commit, at least one intact copy (VALID or FACTORY-clean) exists.
   **Classification read-failure abort (A4, [ADR-0036](../adr/0036-nvram-commit-abort-on-read-failure.md)):**
   if any classification read of either slot fails — the header row **or** the
   payload — abort the commit **before any write**: set this blob's fault, clear
   the in-flight commit flag, `NACK(NVM_ERROR)`. Target selection and seq
   derivation (step 3) must not proceed on a slot whose header or payload could
   not be read: a failed read is **not** INVALID. Classifying on one could pick
   the only intact copy as the target and overwrite it — and there is no
   FACTORY safety net: an interrupted overwrite of the misclassified slot can
   leave it INVALID (header written, payload write failed), so either outcome
   can lose the saved data. Boot classification (§5) is **not** changed by A4;
   its read-failure handling is tracked separately (bead arlobot-54n.10).
3. `seq = max(valid seqs) + 1` (or 1 if none valid).
   **Exhaustion pre-write rejection (A7, [ADR-0040](../adr/0040-nvram-seq-exhaustion-pre-write-rejection.md)):**
   if `max(valid seq) == 0xFFFFFFFE`, the derived seq would be the reserved
   `0xFFFFFFFF` (§5 excludes it from VALID), so reject the commit **before
   any write** — no row is erased or programmed; only step 2's read-only
   classification has touched the medium. Set this blob's fault, clear the
   in-flight commit flag, `NACK(NVM_ERROR)`. Recovery requires `NVM_ERASE`
   (erases **both** blobs — no per-blob erase in v0 — FACTORY reboot, seq
   restarts at 1). The host cannot distinguish this rejection from a media
   failure: seq is not exposed in the protocol and both surface as
   `NACK(NVM_ERROR)` + `STATUS.nvm_error`.
4. Erase + program the header row, then the payload rows.
5. Read back the target header and payload. Verify that the complete 16-byte
   header and exactly `payload_size` payload bytes match the intended image,
   and validate the slot CRC (A3, [ADR-0035](../adr/0035-nvram-commit-verify-durability-scope.md):
   self-consistency alone is insufficient — the read-back must be compared
   against the image being committed). Ignore padding and trailing rows (§3.1).
   On read failure, mismatch, or invalid slot, set this blob's fault,
   `NACK(NVM_ERROR)`. ACK only after successful verification; success → clear
   this blob's fault. A successful `write_rows`/`erase_rows` is durable:
   subsequent reads must reflect the completed operation (§9).
6. **ACK is sent only after commit + verify** (ACK means *durably persisted*).
   Per-row `T_WRITE` is 10 ms typ / 20 ms max (datasheet Table 11-64), so worst
   case ≈ config 6 × 20 = **120 ms**, cal 10 × 20 = **200 ms**, plus fast read-back
   verify. This exceeds the generic 100 ms ACK timeout, therefore
   **the host uses an extended 500 ms ACK timeout for `CFG_SAVE` and
   `CAL_WRITE_TABLE` only** (protocol v0.1 additive clarification). All other
   commands keep the 100 ms budget. A host retry arriving while a commit is in
   progress → `NACK(BUSY)`.
7. **Reset-during-write prohibition** (datasheet §5.4): the firmware must ensure
   no reset source can fire mid-row-write — watchdog timeout ≫ 20 ms (and serviced
   around row ops), low-voltage detect configured to **interrupt, not reset**, and
   `RESET`/`NVM_ERASE` handling never preempts an in-flight commit.
   **Deferral rule (A5, [ADR-0033](../adr/0033-reset-nvm-erase-contracts.md)):**
   "never preempts" means **deferred, not rejected** — a `RESET` or `NVM_ERASE`
   frame arriving while a commit is in flight is queued and handled after the
   commit returns, answered in arrival order with exactly one response per
   frame (the commit's own ACK/NACK first, then the deferred command's ACK,
   then its action: deferred `RESET` → ACK, TX drain, reboot; deferred
   `NVM_ERASE` → ACK, force IDLE, erase, reboot). `NACK(BUSY)` is reserved for
   reentrant save commits (step 6) and is **not** the mid-commit response for
   `RESET`/`NVM_ERASE` (safety-v0 §3/§4 C21; T16).

Power loss anywhere in steps 4–5 leaves at most one torn slot; boot (§5) falls back
to the intact copy or FACTORY state.

`CAL_CLEAR` / `CFG_CLEAR` are **RAM-only** (identity fallback / code defaults in RAM);
they never write NVRAM. Persistence requires an explicit SAVE. Reboot restores the
stored blob.

`NVM_ERASE` (protocol: ACK, then act, then reboot): after ACK, the core **forces
IDLE** (zero PWM, relay off — safety-v0 §4 A4: no last-PWM hold through the erase,
hold-then-cut rejected as risk), then erases **all 64 rows of both regions**
(config + cal, both slots), then reboot. Post-ACK duration ≈ 0.6 s typ / 1.3 s
worst case (64 × 10–20 ms); the host must tolerate the MCU being offline for
up to ~2 s before HELLO succeeds again. The erase loop feeds the WDT between rows
and the `loop_overrun` monitor is suspended for its duration — same inter-row
feeding rule as the commit algorithm above (safety-v0 §2, §4 A4), so the 200 ms
WDT never fires mid-erase despite the ≥ 0.6 s total. Result: guaranteed true
FACTORY state (rows read 0x00), no `nvm_error`.

**TX drain (A5):** the `NVM_ERASE` ACK (and the `RESET` ACK) must be **fully
transmitted** — the adapter drains/flushes the UART TX FIFO — before the erase
or the reboot acts (safety-v0 §3 C21). **Post-ACK erase-failure contract
(A5, [ADR-0033](../adr/0033-reset-nvm-erase-contracts.md)):** because the
frozen order is ACK → force IDLE → erase → reboot, a row failure discovered
during the erase occurs **after** the only permitted response — a
`NACK(NVM_ERROR)` is impossible and must not be attempted. The erase loop
checks each row result (port status; where the backend reports none, read-back
that the row reads all-`0x00`), stops at the first failed row, writes an
erase-fault marker to a `.noinit` RAM word, and **reboots anyway**. Boot
latches `fw_fault(nvm_erase_failed)` from the marker (safety-v0 §5 code 6) and
classifies the region normally per §5 — erased header → ERASED (payload
residue ignored), untouched slot → old VALID data restored, torn slot →
INVALID → blob fault — so the host learns via `STATUS`/`FAULT` after re-HELLO
and recovers by `RESET` + re-erase (safety-v0 §4 C21). Frames arriving during
the erase window go unanswered: the reboot follows and the host re-HELLOes.

## 5. Boot validation & state machines

**Per slot:**
- **ERASED** — header row is all `0x00` (the PSoC 5LP factory/erased state per
  datasheet §5.4; all-`0xFF` is also accepted as a defensive alias). Payload
  residue under an erased header is ignored — robust to a tear during NVM_ERASE
  that erased the header row but not payload rows.
- **VALID** — magic match ∧ `fmt_version` supported ∧ `payload_size` exact (§7) ∧
  CRC pass ∧ `seq ∉ {0x00000000, 0xFFFFFFFF}` ∧ (config blob only) all 19 values
  pass the safety-v0 ROM bounds table.
- **INVALID** — anything else, including a CRC-valid config slot whose values
  violate the bounds table (safety-v0 amendment: "VALID or nothing" extends from
  bytes to values; symmetric with the commit-time range validation of §4 step 1).

**Per blob:**
| Slot states | Blob state | Action |
|---|---|---|
| ≥1 VALID | VALID | highest-seq VALID slot loaded into RAM |
| both ERASED | FACTORY | load in-code defaults; **no fault**; robot fully usable (identity cal fallback) |
| VALID + ERASED | VALID | normal after the first-ever save |
| no VALID, ≥1 INVALID | INVALID | defaults loaded + **blob fault set** |

**Classification read failure (A6):** a failed slot read (header row **or**
payload) is a fault condition, not evidence of invalidity. The failed slot is
reported **INVALID** — no READ_ERROR slot state is added — but the blob fault
is **set even when the other slot is VALID** and its image loads normally: the
degraded medium surfaces via `STATUS.nvm_error` instead of being silently
swallowed alongside the readable slot. The fault lifecycle is unchanged (a
successful commit of that blob or an `NVM_ERASE` reboot clears it).

Blob fault flags are internal, per blob. `STATUS.nvm_error` (protocol bit3) = OR of
the two blob faults. **Lifecycle:** set by boot-INVALID, a boot classification
read failure (A6), failed commit-verify, or the seq-exhaustion rejection (A7);
cleared by a successful commit of
*that* blob (host recovers without reboot) or by
`NVM_ERASE` (clean FACTORY reboot). Not sticky beyond that. An
**exhaustion-set fault (A7)** is the one exception to the commit-clears route:
no commit of an exhausted blob can succeed, so only `NVM_ERASE` (seq space
reset at FACTORY) clears it.

**VALID at the seq boundary (A7, [ADR-0040](../adr/0040-nvram-seq-exhaustion-pre-write-rejection.md)):**
if the highest-seq VALID slot has `seq == 0xFFFFFFFE` (the blob is
save-exhausted: the next commit would derive the reserved `0xFFFFFFFF`),
boot loads it normally and sets **no fault**. Boot faults arise only from
INVALID classifications and classification read failures — never from a
VALID-but-unsaveable slot; a save-blocked robot stays drivable, and the
exhaustion surfaces via the §4 step-3 rejection at the first save attempt
(after which the fault lifecycle above applies, with `NVM_ERASE` as the only
clear).

While `nvm_error` is set, mode entry into PID/RAW is `NACK(NVM_ERROR)` (protocol §5.2,
unchanged).

## 6. Defaults

Defaults live **only in code** (ROM table): config defaults = protocol §7 Default
column; cal default = identity fallback (n = 0). NVRAM never stores defaults
implicitly — a FACTORY boot is how "defaults" are realized.

## 7. Version & size rules (v0: strict)

- `fmt_version` mismatch or unknown magic → slot INVALID → blob INVALID → defaults +
  fault. **No auto-migration in v0.**
- `payload_size` must **exactly equal** the expected size for its `fmt_version`
  (76 config / 134 cal). No accept-smaller-and-fill — never silently paper over a
  truncated-but-CRC-valid write.
- `fmt_version` + `payload_size` fields exist so a **future** firmware can carry
  per-version migration code (read old exact size → convert in RAM → rewrite at new
  version on next save). Old firmware reading a newer blob rejects; it never
  partial-parses.

## 8. Wear budget

Writes only on explicit host action. Per save: 6 rows (config) or 10 rows (cal),
alternating slots. Endurance is 100k cycles/row at T_A ≤ 55 °C, 10k at T_A ≥ 85 °C
(Table 11-64): even at the hot derating, ≥ 10k saves per slot — wear is a non-issue
for this write pattern. **No wear leveling.** Reserved region untouched.

## 9. Sim adapter

- Backing file: exactly 2048 B, path via CLI arg.
- Missing file → create, filled `0x00` (matches the PSoC 5LP factory/erased state →
  FACTORY). Existing 2048 B file → use as-is (lets tests plant corrupt blobs).
  Wrong size → **refuse to start** with a clear error (never truncate/recreate —
  protects planted fixtures and surfaces operator mistakes).
- Access via `pread`/`pwrite` at identical offsets. All blob logic (header, CRC,
  state machines, commit algorithm) lives in the **pure-C core** behind a minimal
  `nvm` port:
  ```c
  bool nvm_read(uint16_t off, uint8_t *buf, uint16_t len);
  bool nvm_write_rows(uint16_t off, const uint8_t *buf, uint16_t n_rows);
  bool nvm_erase_rows(uint16_t off, uint16_t n_rows);   /* fills 0x00 (PSoC erased state) */
  ```
  Adapters: PSoC (EEPROM component) and Linux sim (file). Identical format,
  identical tests on both.
- **Durability contract (A3, [ADR-0035](../adr/0035-nvram-commit-verify-durability-scope.md)):**
  a `write_rows`/`erase_rows` that returns true is **durable with respect to
  storage-subsystem reset**: subsequent `nvm_read` results reflect the completed
  operation. An adapter may serve reads from a cache only if the cache is
  coherent with the medium and the write was durable before the call returned
  (write-through); write-back caching that defers persistence past the return is
  nonconforming. Host-crash/power-loss fidelity of the sim backing file is
  **out of scope** — this spec models MCU power loss at the ops level via the
  §12 T7 torn-write injection; no `fsync`/`O_DSYNC` is required of the sim.

## 10. Protocol interpretation (no protocol changes)

| Protocol surface | nvram-blob-v0 meaning |
|---|---|
| `caps` bit1 `CAL_TABLES_PRESENT` | cal blob is VALID at boot (FACTORY or INVALID → clear) |
| `STATUS.nvm_error` (bit3) | OR of config-blob fault and cal-blob fault (§5) |
| `NACK(NVM_ERROR)` on SET_MODE | any blob fault (§5) |
| `CFG_SAVE` / `CAL_WRITE_TABLE` ACK | commit + read-back verify complete (§4); **host ACK timeout extended to 500 ms for these two commands only** (protocol v0.1 clarification); mid-save retry → `NACK(BUSY)` |
| `CFG_LOAD` | reload persisted blob over RAM config. FACTORY → load defaults, ACK. INVALID → `NACK(NVM_ERROR)`, running config untouched |
| `CFG_SET` / `CAL_CLEAR` / `CFG_CLEAR` | RAM-only; persistence only via SAVE |
| `NVM_ERASE` | full erase of both regions (64 rows), then reboot → FACTORY; host tolerates MCU offline up to ~2 s before re-HELLO (§4); mid-commit arrival → **deferred** (req. 7 A5); post-ACK row failure → marker + reboot anyway + boot `fw_fault(nvm_erase_failed)` (§4 A5); ACK fully transmitted before erase/reboot acts (A5); also the **only recovery from seq exhaustion** (A7 — wipes both blobs, seq restarts at 1) |
| Magic mismatch / malformed body (A5) | `CFG_SAVE`/`CFG_LOAD`/`CFG_CLEAR`/`CAL_CLEAR` (and `RESET`/`NVM_ERASE`/`ESTOP_CLEAR`, safety-v0 §7): magic mismatch or wrong body length → `NACK(BAD_PAYLOAD)`, **no effect** — no NVRAM touch, no RAM change, no reboot; checked **after** the pre-HELLO gate (`NACK(NOT_READY)`, protocol §2) and the non-controlling-client gate (`NACK(BUSY)`, protocol §2 C7), **before** command state gates (e.g. `CFG_LOAD` on an INVALID blob → `NACK(NVM_ERROR)`) |
| Per-blob fault diagnosis by host | `CFG_LOAD` NACKs `NVM_ERROR` only for a bad config blob; `caps` bit1 / `CAL_GET_TABLE` reveal cal-blob state — no new protocol surface needed |
| Config FACTORY vs VALID indistinguishable to host (C8, 2026-12-20) | `CFG_LOAD` ACKs identically whether the config blob was FACTORY (in-code defaults loaded) or VALID (saved values reloaded), so the host cannot tell "never saved" from "saved values" without reading all 19 keys; unlike cal (`caps` bit1), config has no capability bit. **Accepted for v0** — no new protocol surface; revisit if a host need emerges |

## 11. Reference defects explicitly not inherited

1. **Size mismatch:** reference `CAL_EEPROM_TYPE` was 2048 B while
   `NVSTORE_CAL_EEPROM_SIZE` said 1280 — latent overflow masked by an oversized
   component. Here: every size is a single compile-time constant per region,
   `static_assert`-checked against slot capacity (payload ≤ 240 B).
2. **No magic/version/CRC:** reference could not distinguish stale-layout data from
   valid data. Here: magic + fmt_version + exact-size + CRC16 per slot (§3, §5).
3. **No atomicity:** reference wrote the single copy in place. Here: A/B ping-pong
   with the never-erase-the-only-valid-copy invariant (§4).
4. **Silent all-zero "valid" data** (README: fresh EEPROM read as zeroes, calibration
   silently wrong). Here: FACTORY is an explicit state with defaults, never
   misread as data.

## 12. Test matrix

| # | Case | Expected |
|---|---|---|
| T1 | Boot on FACTORY (all 0x00) | defaults, no fault, PID/RAW allowed, caps bit1 clear, identity cal |
| T2 | Save → reboot | blob VALID, values restored, seq preserved |
| T3 | CRC corrupt 1 byte in slot A payload (plant in sim file) | slot A INVALID; slot B (older) wins; no fault if B VALID |
| T4 | CRC corrupt both slots | blob INVALID → defaults + fault; SET_MODE(PID/RAW) → NACK(NVM_ERROR) |
| T5 | Magic mismatch / fmt_version = 2 / payload_size ≠ expected | INVALID (each checked independently) |
| T6 | seq tiebreak: A newer vs B newer | higher seq wins, both directions |
| T7 | **Exhaustive torn-write injection:** for each commit (config & cal), simulate power loss at every byte offset within the written row sequence; reboot after each tear | boot yields: new blob iff commit fully completed; else old blob or FACTORY; **never** a corrupt acceptance; invariant "≥1 intact copy" holds at every tear point |
| T8 | Torn NVM_ERASE (header row erased, payload rows stale) | slot ERASED (header-row rule), FACTORY if both slots so, no fault |
| T8b | Boot with header row all-0xFF (defensive alias) | treated as ERASED, same as T8 |
| T9 | Commit verify-failure injection (sim: corrupt between write and read-back) | NACK(NVM_ERROR), fault set, old blob still authoritative |
| T10 | Mid-save retry | NACK(BUSY); after completion, normal operation |
| T11 | Fault recovery: boot INVALID cal → CAL_WRITE_TABLE success | fault cleared without reboot, PID allowed |
| T12 | CFG_LOAD matrix: VALID / FACTORY / INVALID | reload / defaults+ACK / NACK(NVM_ERROR) untouched-RAM |
| T13 | NVM_ERASE → reboot | FACTORY, no fault, both regions all 0x00 |
| T14 | Sim↔PSoC parity: golden blob images byte-identical for the same command sequence (shared core code, shared codec) | identical bytes |
| T15 | Sim file policy: missing → created 0x00; wrong size → refuse start | as specified §9 |
| T16 | Reset-during-write guard (PSoC): watchdog period ≫ 20 ms row write; LVD → interrupt not reset; RESET command deferred while commit in flight (**deferred, not `NACK(BUSY)`** — ACK after the commit returns, then act; A5) | no torn row from any reset source (§4 req. 7) |
| T17 | CRC-valid config slot with one out-of-bounds value (e.g. `lim.v_max = 500`, safety-v0 bounds table) | slot INVALID → defaults + config-blob fault → `nvm_error`; `SET_MODE(PID/RAW)` → `NACK(NVM_ERROR)` (safety-v0 amendment) |
| T18 | `NVM_ERASE` with injected mid-erase row failure (sim file backend) | the ACK is the only response; the reboot still happens (§4 A5); boot: `fw_fault(nvm_erase_failed)` latched + §5 classification of the torn region (ERASED / old VALID / INVALID per rows reached) — no silent success claim; `RESET` clears the latch, re-erase recovers |
| T19 | Magic mismatch / short body on `CFG_SAVE`/`CFG_LOAD`/`CFG_CLEAR`/`CAL_CLEAR` | `NACK(BAD_PAYLOAD)`, NVRAM and RAM untouched (§10 A5); pre-HELLO → `NACK(NOT_READY)` and non-controlling-client → `NACK(BUSY)` take precedence over the magic/body check |
| T20 | Seq exhaustion (A7): plant a VALID slot with `seq = 0xFFFFFFFE` (sim file) + older VALID/ERASED partner | boot: blob VALID, **no fault** (§5 A7); `CFG_SAVE`/`CAL_WRITE_TABLE` → `NACK(NVM_ERROR)` with **zero write/erase ops** (medium byte-identical), fault set, PID/RAW entry then `NACK(NVM_ERROR)`; `NVM_ERASE` → FACTORY, seq restarts at 1, saves work again |

## 13. Size budget summary

| Item | Bytes | Rows |
|---|---|---|
| Config slot (header 16 + payload 76, used) | 92 → 6 rows written | 6 |
| Cal slot (header 16 + payload 134, used) | 150 → 10 rows written | 10 |
| Committed regions (4 slots × 256 B) | 1024 | 64 |
| Reserved | 1024 | 64 |
| **Total EEPROM** | **2048** | 128 |

---

*Frozen decisions of record: A/B ping-pong per blob; separate blobs; FACTORY-clean
semantics; RAM-only CLEAR; ACK-after-commit with 500 ms host timeout for save
commands (A1); full-region NVM_ERASE; CFG_LOAD = reload-from-NVRAM; exhaustive fault
injection; fixed-array config payload; header-row-all-0x00 ERASED rule (0xFF alias);
good-save-clears-fault; exact size match; sim create-if-missing/refuse-wrong-size;
protocol amended by v0.1 (save-ACK timeout — the only change this companion
doc forced), v0.2 (safety additive surface — comes from safety-v0.md, not this
doc), and v0.3 (CRC-16/CCITT-FALSE pinning, which references this doc's §3 CRC
usage) (C10, 2026-12-20). Safety-v0
amendment: config value range-check at load is part of slot VALIDity (§5, T17).
A3 (ADR-0035): commit verify is **byte-exact** — complete 16-byte header +
exactly `payload_size` payload bytes vs the intended image, slot CRC validated,
padding ignored; read failure/mismatch/invalid slot → fault + `NACK(NVM_ERROR)`,
ACK only after successful verification; adapter writes are durable w.r.t.
storage-subsystem reset with write-through-only caching (sim host-crash
fidelity out of scope).
A4 (ADR-0036): commit **aborts before any write** when any classification read
of either slot fails (header row or payload) — blob fault set, in-flight commit
flag cleared, `NACK(NVM_ERROR)`; target selection and seq derivation never
proceed on unreadable state; boot classification unchanged (arlobot-54n.10).
A5 (ADR-0033): mid-commit `RESET`/`NVM_ERASE` **deferral** (not `BUSY`);
post-ACK erase failure → marker + reboot anyway + boot classification +
`fw_fault(nvm_erase_failed)`; magic/body rejection `NACK(BAD_PAYLOAD)` after
the session gates; ACK fully transmitted before reset acts.
A6 (ADR-0037): boot classification read failure (header row or payload) →
**blob fault set even with a VALID other slot**; failed slot reported
INVALID (no READ_ERROR state), readable image still loaded; degraded medium
surfaces via `STATUS.nvm_error` instead of being swallowed.
A7 (ADR-0040): seq exhaustion — commit with `max(valid seq) == 0xFFFFFFFE`
is rejected **before any write** (blob fault, in-flight flag cleared,
`NACK(NVM_ERROR)`); recovery only via `NVM_ERASE` (both blobs, seq restarts
at 1); boot does **not** fault a VALID max-seq slot at `0xFFFFFFFE` (boot
faults stay INVALID/read-failure only); exhaustion is host-indistinguishable
from media failure.*
