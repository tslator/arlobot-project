> **Provenance** — Kind: `frozen-spec` · Imported 2026-12-20 from the planning workspace
> (`/app/.opencode/plan/cal-capture-v0.md`) into this repository as the source of truth.
> Change rule: this document is edited only through a stamped amendment recorded here
> and as an ADR in [`../adr/`](../adr/) — see [ADR-0016](../adr/0016-spec-change-process.md).
> Set index: [docs/README.md](../README.md).

# ArloBot Calibration Capture Procedure — v0 (Frozen)

**Status:** frozen design, agreed 2026-12-19 across four grilling rounds.
**Scope:** the host-side `arlo cal capture` procedure that produces the motor
calibration tables defined by `arlobot-protocol-v0.md` §6, plus the MCU-side
interpretation conventions the capture depends on.
**Depends on:** `arlobot-protocol-v0.md` (frozen), `nvram-blob-v0.md` (frozen).
**Reference (read-only):** `arlobot_freesoc` `cal.c` / `motor.c` — the reference's
menu-driven calibration half is dead code; this procedure is a redefinition, not a port.

---

## 1. Model and division of labor

- Capture is **entirely host-side** (console CLI). The MCU only stores and applies
  tables every 50 Hz control tick (CPS→PWM inverse evaluated per lookup at
  query time on the stored PWM→CPS points).
  > **Amendment (2027-01-01, protocol §6 v0.12 / ADR-0048):** this bullet
  > said the inverse is derived "by interpolation at load"; the MCU
  > evaluates it per lookup at query time on the stored points —
  > mathematically equivalent for the piecewise-linear curve (modulo
  > rounding). Editorial alignment only; the capture procedure is
  > unchanged.
- Procedure skeleton per protocol v0 §6:
  `SET_MODE(RAW)` → enable `SAMPLE` @ 100 Hz → step `RAW_MOTOR` setpoints →
  aggregate → assemble table → `CAL_WRITE_TABLE` → readback + validation spin.
- Physical setup (v0 default and only mode): **wheels off ground on a stand**.
  Unloaded cps runs slightly higher than loaded; this is accepted and printed
  as a caveat in the run report. Free-drive capture is out of scope for v0.

## 2. Direction model — forward-only, mirrored reverse

Protocol v0 stores one table per motor with `pwm` strictly monotonic in
[1000, 2000] and `cps` in **[0, 8000] (non-negative)**, so the stored table is a
**magnitude curve**. Convention:

- Capture drives only the forward side: ladder points live in **[1500, 2000] µs**.
  The tool never commands `RAW_MOTOR` below 1500 µs.
- The MCU interprets the table as |pwm−1500| ↔ |cps| and **mirrors it for
  negative commanded CPS**:
  `pwm(cps<0) = 1500 − (f(|cps|) − 1500)`, where `f` is the interpolated
  inverse of the stored table.
- Reverse-direction asymmetry is accepted error in v0 (the reference's separate
  fwd/bwd tables are not reproduced).

> **Cross-document requirement:** the mirror-reverse convention is MCU
> behavior. It must be recorded as a requirement in the core firmware design
> (protocol v0 is frozen and does not state sign handling). Tracked as a
> follow-up against the core design doc.
>
> **Amendment (B4, 2026-12-20):** the mirror-reverse ambiguity is resolved —
> the MCU `CAL_WRITE_TABLE` validator requires every stored `pwm` point to be
> **≥ 1500 µs** (protocol §6). The stored domain [1500, 2000] µs makes
> |pwm−1500| a strictly monotonic magnitude curve, so the mirror fully defines
> negative commanded PWM. Points below 1500 µs are rejected
> (`NACK(BAD_PAYLOAD)`) and never stored; the capture tool already never
> generates them.

## 3. Setpoint ladder

Fixed 14-point ladder per motor (µs), dense across the deadband/low-speed
region, 50 µs steps at the top:

```
1500, 1520, 1540, 1560, 1580, 1600, 1650, 1700, 1750, 1800, 1850, 1900, 1950, 2000
```

- 1500 µs is a **measured table point** (stop anchor), not a forced constant:
  dwell and aggregate like any other point; the run **fails** if
  |median cps| > 30 cps at 1500 (catches dead/stuck encoders or a binding
  drivetrain before wasting the ladder).
- **Zero band (amended 2026-12-20):** a point is **measured zero** when
  |median cps| ≤ 30 cps — the same 30 cps floor used by the 1500 gate above
  and the §4 settling gate. A 1500 point measuring 1–30 cps therefore
  **passes** §3 and is stored as `(1500, 0)` through the §5.2 collapse: the
  anchor is a rounded measurement, never a forced constant. See §5.2 for the
  full collapse and storage rule.
- Wheels are captured **sequentially: left ladder fully, then right ladder**.
- Rationale for spacing: reference evidence (`cal.c` `Cal_PrintSamples` JSON
  sample) shows cps = 0 persists until ~1480–1490 µs, so the deadband knee
  needs 20 µs resolution; nominal full-scale is ~4100 cps (r = 0.0775 m,
  2000 cpr, 1.0 m/s), so the 8000-cps cap is never approached.
- No custom ladder file in v0 (§8).

## 4. Step timing, settling, aggregation

| Parameter | Value |
|---|---|
| Transient discard per point | 700 ms |
| Sample window | 800 ms (~80 samples @ 100 Hz) |
| Aggregation | **median** of the window |
| Settling gate | stddev of cps over last 30 samples < max(2 % of \|median\|, 30 cps) |
| Unsettled handling | one 2.5 s extension; if still unsettled → point fails to retry |
| Point retries | 1 (full re-dwell of the point) |
| Encoder quantization at low cps | handled by the 30-cps absolute floor |

> **Known limitation — low-speed controllability floor (added 2027-01-01,
> ADR-0050 / bead arlobot-tfc4.9):** the 30-cps floor used in §3/§4/§5 is not
> only a capture-time gate — it reflects a hard quantization limit on closed-loop
> low-speed control, recorded here so finer low-speed behavior is not promised:
>
> - **Feedback quantization:** the MCU control tick is 20 ms (50 Hz) and speed is
>   observed as whole encoder counts — with the 2000-cpr ×4 quadrature encoder,
>   one count per tick is **50 cps**, so measured speed moves in 50-cps steps.
> - **Output quantization:** PWM commands quantize to **integer microseconds**;
>   the stored table's slope is roughly **8–16 cps/µs near cruise** (cal-table
>   slope) and steeper near the deadband knee, so commanded speed is quantized
>   by at least that much as well.
> - **Practical minimum controllable speed ≈ 100–150 cps (~0.04 m/s).** Below
>   that the loop is dominated by quantization, not motor dynamics: feedback
>   jumps in whole counts and the output cannot resolve the difference. The
>   existing 30-cps capture floor (§3's 1500 gate, §4's settling gate, §5's zero
>   band) already acknowledges part of this.
>
> **Escalation path (named, not committed):** an M/t or moving-average velocity
> estimator would resolve sub-tick speeds by counting over a longer window; it
> is deferred as more complexity than v0 warrants.

**Watchdog discipline:** the tool sends `RAW_MOTOR` at a fixed **20 Hz (50 ms)**
heartbeat for the entire run — during dwells, inter-point gaps (PWM 1500), and
while computing — keeping the 200 ms RAW watchdog continuously fed independent
of ladder state. **B2 amendment (2026-12-20):** `RAW_MOTOR` is exempt from ACK
scope (protocol §3.4) — the heartbeat is fire-and-forget and does **not**
serialize on the window-1 ACK; the window applies only to the handshake and
telemetry-config commands around the ladder.

**Session handling by the tool:**
- `HELLO` handshake; refuse to start on major mismatch.
- Two-step RAW arm: `SET_MODE(RAW)`, then first nonzero `RAW_MOTOR` arms.
- Telemetry config owned for the duration: `CFG_SET telem.sample_hz=100`
  (live, not saved); previous config values restored on exit (success, abort,
  or failure).
- `SET_MODE(IDLE)` on every exit path.

## 5. Table assembly rules

1. Per-point measured value = median cps of the settled window.
2. **Deadband collapse:** a point is **measured zero** when its median lies in
   the zero band **|median cps| ≤ 30 cps** (amended 2026-12-20; same floor as
   §3's 1500 gate and §4's settling gate). The stored table contains **exactly
   one zero-cps point**: the **highest pwm of the contiguous run of
   measured-zero points starting at 1500** — the anchor `(pwm_z, 0)`. If every
   point above 1500 measured above the zero band, the anchor is `(1500, 0)`;
   otherwise the 1500 anchor is **replaced** by the highest measured-zero point
   `(pwm_z, 0)`. **Storage:** the anchor's stored cps value is clamped to
   exactly 0 even when it measured 1–30 cps (the table's `cps` domain is
   [0, 8000] and the §2 mirror convention requires the curve to start at 0);
   the raw artifact (§9) records the true median, so 1–30 cps measurements
   stay auditable. Example: 1520 measures 0, 1540 measures 18, and 1560
   measures 210 → stored points start `(1540, 0), (1560, 210), …`. The
   zero→positive jump is the modeled deadband; two zero points are never
   stored (strict monotonicity). The zero band applies only to the deadband
   run at the foot of the ladder; a point clearly above the deadband measuring
   ~0 cps is a stall and still fails under rule 5.
   > **Amendment (2026-12-31, protocol §6 v0.11 / ADR-0047):** MCU-side
   > interpretation consequence of the anchor: a commanded **0 cps** outputs
   > the stored anchor `pwm_z` (creep-at-knee), **not** a forced 1500 µs
   > neutral — `pwm_z` may exceed 1500 µs, and the mirror identity
   > `pwm(+m) + pwm(−m) = 3000` reads `2·pwm_z` at `m = 0`. The capture
   > procedure above is unchanged: storing the measured knee as the single
   > zero-cps anchor is exactly what makes this the intended behavior.
3. **Monotonicity:** after retries, if the point series still violates strict
   monotonicity, apply **PAVA (pool-adjacent-violators)** smoothing on cps and
   keep the run; log which points were merged. PAVA yields non-decreasing
   plateaus — **plateaus are collapsed to a single point** so the stored table
   is **strictly** monotonic in both arrays, as the MCU's inverse-interpolation
   validator requires.
   > **Cross-document requirement:** the MCU validator and the capture tool must
   > agree on *strict* (not non-decreasing) monotonicity of both `pwm_us[]` and
   > `cps[]`. Stated here explicitly to prevent silent divergence.
4. **Full-scale plausibility gate:** if the 2000 µs point measures
   **< 3000 cps**, the run **fails** with
   `implausible top speed — check battery / drivetrain` (nominal unloaded is
   ≥ ~4100 cps; a low top point invalidates the whole curve).
5. Per-point implausibility: any point with cps outside [0, 8000], or a
   point clearly above the deadband measuring ~0 cps (stall), fails the point
   → retry → contributes to run failure if unresolved.

## 6. Preconditions, operator confirmation, abort semantics

**Start gate (single typed confirmation):** the CLI prints a checklist and
requires one explicit confirmation before energizing:

- wheels secured off ground / stand engaged, clear of obstructions;
- battery known healthy **and pack condition stated** (prompt-only —
  protocol v0 has **no battery telemetry**): the operator states the pack
  condition (e.g. "freshly charged / partial / unknown") alongside the
  single typed confirmation, supplied via `--pack-state`; the stated string
  is recorded in the run-header artifact record (§9). When the flag is
  omitted (e.g. headless `--yes` CI), the artifact records `"not stated"`;
- clear floor area even for the post-write validation spin.

`--yes` skips the typed confirmation and is allowed on hardware as well as
sim (for scripted runs), but the checklist is always printed first.

> **Amendment (2027-01-01, ADR-0049 / bead arlobot-tfc4.6):** the battery
> item read "battery known healthy (prompt-only — protocol v0 has no
> battery telemetry)" and the operator's answer was printed-and-discarded.
> The operator must now **state** the pack condition, supplied via the new
> `--pack-state` flag (added to the §8 CLI surface) and recorded verbatim
> in the §9 run-header record. Measured-voltage recording remains
> out of scope (§11) until battery telemetry exists.

> **Curve-drift risk (ADR-0049):** the PWM→CPS curve shifts with battery
> voltage — a sagging pack lowers achieved cps at the same PWM — and drifts
> **low** as the pack ages. Symptom: the PID quietly saturates at
> previously-working commands while every capture gate still passes; the
> |cps| ≤ 8000 plausibility check (§5 rule 5) will **not** catch a
> uniformly drifted-low curve. Remedy: **recapture** the tables. The
> recorded pack-state string (§9) is the only audit handle until battery
> telemetry exists (§11).

**Abort-fast.** Any of the following immediately ends the run:

- `ESTOP` latch observed (STATUS flag);
- RAW watchdog expiry (mode fell back to IDLE);
- link loss > 500 ms (no telemetry);
- any command `NACK` after the standard ≤3 retries.

Abort sequence: stop ladder → hold `RAW_MOTOR(1500)` for a few heartbeat beats
→ `SET_MODE(IDLE)` → report the failed point and write the partial raw file.
No pause-and-resume in v0.

## 7. Write, readback, validation spin

1. **Merge:** `CAL_WRITE_TABLE` carries both motors' arrays in one message.
   A single-wheel capture (`--wheels left|right`) first reads the current
   table via `CAL_GET_TABLE` and replaces **only** the captured side; the other
   side is preserved byte-for-byte.
2. **Write:** single-shot `CAL_WRITE_TABLE` (embedded CRC). On
   `NACK(BAD_PAYLOAD)` the run fails with a distinct exit code; the old table
   remains active on the MCU.
3. **Readback:** `CAL_GET_TABLE` and byte-compare against what was written;
   mismatch = fail (distinct exit code).
4. **Validation spin (warn-only):** back into RAW, 3 checks at
   **1600 / 1750 / 1950 µs**, ~2 s each (same dwell/settling rules), compare
   measured median cps to the table prediction within
   **±5 % or ±75 cps (whichever is larger)**. Failure → warning + non-zero
   exit code; **the table stays written** (no auto-rollback in v0).
5. `SET_MODE(IDLE)`.

## 8. CLI surface (v0)

```
arlo cal capture [--wheels left|right|both] [--out FILE] [--dry-run] [--yes] [--dwell-ms N]
                 [--pack-state TEXT]
```

- `--wheels` (default `both`): which motor(s) to capture; single-wheel merges
  with the stored table (§7.1).
- `--out FILE`: raw artifact path (default §9).
- `--dry-run`: print ladder, timing, estimated duration, and predicted table
  shape; energize nothing.
- `--yes`: skip the start confirmation (checklist still printed).
- `--dwell-ms N`: scale the per-point window (discard stays proportional);
  everything else fixed.
- `--pack-state TEXT`: operator-stated battery pack condition (e.g.
  "freshly charged", "partial", "unknown"), recorded verbatim in the §9
  run-header record; absent → `"not stated"` (ADR-0049).
- **Heartbeat transport (B2, 2026-12-20):** the 20 Hz `RAW_MOTOR` heartbeat is
  fire-and-forget — `RAW_MOTOR` is never ACKed (protocol §3.4 amendment), so it
  never blocks on the window-1 command window. **Sim-smoke requirement:** a
  full sim capture must show the heartbeat flowing at a steady 20 Hz with no
  ACK stalls and no RAW-watchdog re-arms, and the sim MCU must emit no ACK for
  0x34.
- **Deferred:** custom ladder files, window/settle-knob exposure, capture
  profiles, free-drive mode, MCU-run calibration profiles (protocol IDs
  0x35–0x37 remain reserved).

Estimated nominal run time (both wheels, defaults): ~70 s capture + ~15 s
spin/setup.

## 9. Run artifacts

One **JSONL** file per run, default
`./cal-capture-<board_id>-<UTC-timestamp>.jsonl`, containing:

- a **run-header** record: board id, wheels, ladder, timing, and the
  operator-stated pack-state string (§6) — `"not stated"` when the flag was
  omitted;
- every received `SAMPLE` frame (audit trail);
- per-point records: pwm, median, stddev, n, settle verdicts, retries;
- gate verdicts (deadband collapse, PAVA merges, full-scale gate);
- the final assembled table (both sides, post-merge);
- readback result and validation-spin results.

`--out` overrides the path. No separate report format; stdout gets a human
summary at the end. No local history manifest in v0.

> **Amendment (2027-01-01, ADR-0049 / bead arlobot-tfc4.6):** the run-header
> record now carries the operator-stated pack-state string from the §6
> start gate (previously the checklist answer was printed-and-discarded);
> an omitted `--pack-state` records `"not stated"`, so headless `--yes` CI
> runs are unchanged. Measured-voltage recording is deferred until battery
> telemetry exists (§11).

**Exit codes (distinct):**

| Code | Meaning |
|---|---|
| 0 | success, table written, spin passed — **or** successful `--dry-run` preview |
| 1 | table written, validation spin warning |
| 2 | point failure (retry exhausted / gate failed) — nothing written |
| 3 | aborted (ESTOP / watchdog / link loss / NACK) — nothing written |
| 4 | MCU rejected `CAL_WRITE_TABLE` or readback mismatch |
| 5 | usage / precondition error (port busy, version mismatch) |

A successful `--dry-run` exits **0**: a completed preview is a success, not a
precondition failure, so CI and scripted invocations can use it directly. Only
a *failed* dry-run (bad flags, port busy, version mismatch) exits 5.

## 10. Sim parity and CI acceptance criteria

The identical procedure runs against the Linux sim binary (first-order motor
lag + quantization plant). CI runs the full CLI **headless** (`--yes`):

- **Recovery tolerance:** every stored point within
  **max(2 %, 50 cps)** of the sim ground-truth PWM→CPS curve.
- Monotonicity/assembly gates pass with no PAVA merges on the clean plant.
- Validation spin passes.
- **Fault case:** sim plant seeded to stall one ladder point → run aborts with
  exit code 2 (point failure) and the raw file records the failed point.

## 11. Explicitly out of scope (v0)

- Reverse-direction independent calibration (mirrored convention instead).
- Free-drive / on-floor capture.
- Battery-state-aware capture (no telemetry exists). The §6/§9 amendment
  (ADR-0049) records only the operator-**stated** pack condition; recording
  a **measured** battery voltage is deferred until protocol telemetry
  exists, at which point the run-header record should carry it.
- Auto-rollback of a failed validation spin.
- Custom ladders, settle-knob flags, capture profiles, MCU-run profiles.
- PID tuning workflows and motion-validation profiles (deferred console scope).
