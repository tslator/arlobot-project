> **Provenance** — Kind: `context-brief` · Raw interview input behind the frozen specs and ADRs. Imported 2026-12-20 from `/app/.opencode/plan/open-item-2-nvram-brief.md`. Superseded by the spec it fed; kept for audit trail only.

# Context Brief — Open Item 2: NVRAM Blob Design (ArloBot Core)

**Status: RESOLVED 2026-12-19.** The discussion concluded across four question
rounds; the frozen deliverable is **`/app/.opencode/plan/nvram-blob-v0.md`**.
Resolution of each numbered item below:

1. **Blob layout** → two separate blobs (config, cal), each A/B ping-pong with
   256 B slots; 16 B header (magic, fmt_version, exact payload_size, seq,
   CRC16 over header+payload); defaults live in code (ROM), never in NVRAM.
2. **PSoC5LP EEPROM constraints** → **datasheet-verified** (CY8C58LP 001-84932
   Rev *O): 2048 B total; 128 rows × 16 B (row = erase/write granularity);
   erased/factory state = **0x00** (not 0xFF!); row write 10 ms typ / 20 ms max;
   endurance 100k cycles/row at ≤55 °C (10k at ≥85 °C). Writes only on explicit
   host action → wear is a non-issue; no wear leveling.
3. **Atomicity** → A/B ping-pong with the "never erase the only valid copy"
   invariant; commit to stale slot, read-back verify before ACK; power loss
   always falls back to the intact copy or FACTORY state.
4. **Version/migration** → strict v0: exact magic/version/size match, no
   auto-migration; mismatch → defaults + per-blob fault. fmt_version +
   payload_size reserved for future per-version migrators.
5. **Reference defects** → all four not-inherited defects recorded in
   nvram-blob-v0.md §11 (size mismatch, no magic/version/CRC, no atomicity,
   silent all-zero reads).
6. **Sim backing** → 2048 B file via CLI path; create-if-missing (fill **0x00** —
   superseded on this fill-value point: nvram-blob-v0 amendment A1 (2026-12-19)
   established erased/factory state = 0x00, not 0xFF; annotation 2026-12-20),
   refuse wrong size; blob logic in pure-C core behind an `nvm` port;
   exhaustive byte-level torn-write injection shared by both targets.
7. **Wear policy** → confirmed: only CFG_SAVE / CAL_WRITE_TABLE / NVM_ERASE
   write; odom/pose stay volatile; CAL_CLEAR/CFG_CLEAR are RAM-only.

Protocol v0 was **not amended** — all NVRAM semantics map onto existing
messages (nvram-blob-v0.md §10).

---

*(original brief text retained below for provenance)*

You are starting a fresh planning discussion. Read this brief and
`/app/.opencode/plan/arlobot-protocol-v0.md`, then begin the discussion with the
user: propose a concrete NVRAM design, then grill them with focused questions,
one round at a time (use the question tool). Do not write files other than a
final consolidated design doc into `/app/.opencode/plan/` when asked.

## Project context (locked decisions)

- Clean-slate reimplementation of `arlobot_freesoc` (read-only reference at
  `/workspace/arlobot_freesoc`; reverse-engineering doc at
  `/workspace/docs/arlobot_freesoc/README.md`).
- Ports-and-adapters: pure-C core; adapters for PSoC5LP (real target) and a
  Linux sim binary. Differential-drive robot, 2 wheel PIDs @ 50 Hz.
- Host link: USB CDC, COBS+CRC16 framed protocol (see protocol-v0 doc).
- Calibration: host computes PWM→CPS tables; **MCU stores and applies them**.
- Config: 19 float32 keys (protocol-v0 §7); `CFG_SET` applies live,
  `CFG_SAVE` persists the config blob; `CAL_WRITE_TABLE` persists the cal blob;
  `NVM_ERASE` erases both blobs then reboots.
- STATUS flags include `nvm_error`; mode entry into PID/RAW is NACK'd while
  `nvm_error` is set.

## What open item 2 must decide

1. **Blob layout**: one combined NVRAM image vs separate cal and config blobs;
   header format (magic, format version, payload size, CRC); where defaults
   live (in-code table vs NVRAM).
2. **PSoC5LP EEPROM constraints**: on-chip emulated EEPROM (component capacity
   configured in PSoC Creator; reference used ~2 KB). Row size, erase granularity,
   wear limits (100k cycles/row), and how write patterns must respect them.
   Verify assumptions against the reference (`source/nvstore.c`, `nvstore.h`,
   `calstore.h`) rather than trusting this brief.
3. **Atomicity / power-loss safety**: single write can tear mid-flash. Options:
   A/B ping-pong copies with sequence numbers, journal, or accept-tear + CRC
   reject-to-defaults. What does each cost in EEPROM bytes and wear?
4. **Version/migration rules**: on magic/version mismatch at boot — reject to
   defaults + `nvm_error`? auto-migrate known old versions? forward-compat
   (size field so newer firmware can skip unknown trailing bytes)?
5. **Reference defects to not inherit**: `CalStore_t` was 2048 B while
   `NVSTORE_CAL_EEPROM_SIZE` said 1280 (latent overflow, worked only because the
   component was configured larger); stored struct had no magic/version/CRC, so
   stale data from an old layout was indistinguishable from valid data.
6. **Sim adapter backing**: file-backed NVRAM (path arg), same blob format,
   same torn-write tests.
7. **Wear policy**: writes only on explicit host action (CFG_SAVE /
   CAL_WRITE_TABLE / NVM_ERASE) — confirm nothing else ever writes (e.g.
   odom persistence is NOT wanted; pose is volatile).

## Deliverable of the discussion

A frozen `nvram-blob-v0` design doc: byte-level blob layout(s), header struct,
validation rules at boot, write/commit algorithm, error semantics mapped to
protocol (`nvm_error`, NACK codes), size budget vs EEPROM capacity, and a test
matrix (CRC reject, version mismatch, torn write, erase, sim parity).
