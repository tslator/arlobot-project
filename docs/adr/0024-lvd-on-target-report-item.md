# ADR-0024 — Freeze LVD configuration and behavior as F4 report item V6 (safety §8.2)

**Status:** Accepted (2026-12-20) — stamped as safety-v0 amendment **C18** and
repo-plan amendment **C18** (ADR-0016 process). Revised same day per
independent review of this ADR before acceptance.
**Source:** follow-up assessment of the second independent review (the ADR-0023
review). The review named "low-voltage detect behavior" among the hardware
evidence deferred behind F4; C17 closed six of the seven named items with
frozen report content (V1–V5), but LVD is only covered *indirectly*. This
revision incorporates the independent review of ADR-0024 itself (see
§Disposition below).

## Context

Safety-v0 §2 makes two load-bearing LVD claims, and nvram-blob §4 req. 7
(datasheet §5.4, amendment A1) makes one of them a hard requirement:

1. **LVD is configured to interrupt, not reset** — LVD must never reset
   mid-row-write, because the EEPROM must not be reset during the ≤ 20 ms
   write window.
2. **On LVD interrupt the core forces IDLE (relay off) immediately.**

Terminology (datasheet-precise, per the review): the PSoC 5LP datasheet's
configurable interrupt monitor is the **Digital Low-Voltage Interrupt (DLVI)**
on VDDD — "LVD" is the datasheet's umbrella glossary term ("LVD … see also
LVI"). DLVI trip levels are the 16 selectable codes `LVI_D_SEL[3:0]`
(datasheet Table 11-73, each with min/typ/max), response time ≤ 1 µs
(Table 11-74). The separate **PRES** circuit (1.62–1.68 V) is a *reset*, not an
interrupt, and is not configurable. The frozen specs' "LVD" claims are
therefore about a DLVI configuration — and **no threshold is frozen anywhere**:
safety §2 and nvram §4 req. 7 name the mode (interrupt, not reset) but no
voltage. A V6 that verifies "the configured threshold" against nothing but the
implementation's own choice is self-referential.

Current F4 coverage of LVD is indirect:

- **R3** (§8.1) proves the *physical* motor rail de-energizes on an "LVD
  event" — but says nothing about *how* the event presented (interrupt vs.
  reset), *which rail* tripped the monitor, or *where* it tripped.
- **V2** (§8.2) proves no torn row when an "LVD event" lands mid-write —
  but only during an in-flight row write, it labels LVD a "reset source",
  which contradicts §2's "interrupt, not reset" rule, and it does not require
  the LVD configuration to be the one V6 measures.

Nothing in the frozen report content requires measuring the **actual LVD trip
threshold** against a frozen configured value, or demonstrating that a trip in
steady operation is classified as an **interrupt** (not a reset) and forces
IDLE. A firmware build with a misconfigured LVD (wrong threshold, or reset
mode instead of interrupt mode) could still pass R3 and V2 as written: R3
passes if the rail drops for any reason, and V2 only samples mid-write
windows. That is the same class of soft gate C17 closed for the WDT
("verified math" → measured timeout, V4).

## Decision (proposed)

1. **Freeze the LVD configuration itself (new — review concern 1).** C18
   amends safety §2 to name the mechanism and the threshold, not just the
   mode:

   - Mechanism: **DLVI on VDDD** (the PSoC digital supply rail), interrupt
     output enabled, reset output **not** enabled.
   - Threshold: `LVI_D_SEL = 0101b` — trip window **2.87 / 2.95 / 3.04 V
     (min / typ / max, datasheet Table 11-73)** — proposed for a nominal
     3.3 V VDDD. Selection constraints, both of which the frozen code must
     satisfy: (a) above the 2.0 V brown-out-detect floor (datasheet §11.8.1,
     regulated mode); (b) far enough below the nominal VDDD that normal
     operation never trips, yet far enough above the PRES reset band
     (1.62–1.68 V) that the ISR has a voltage window to force IDLE before
     any reset. If the board's actual VDDD nominal differs when C18 is
     stamped, the code is re-selected against the same two constraints and
     the chosen code + Table 11-73 window are recorded in the §2 bullet.
   - Notes recorded alongside: DLVI is disabled during sleep/hibernate
     (periodically "buzzed"); req. 7's mid-write window occurs only in
     active mode, so this does not weaken the guard. The datasheet specifies
     **no hysteresis for LVI** (only PRES has separate rising/falling trip
     voltages, Table 11-71) — see concern 6 below.

2. **Add §8.2 item V6 — LVD configuration and behavior (this doc §2;
   nvram §4 req. 7).** Proposed table row, copy-ready for the C18 stamp:

   > | V6 | LVD configuration and behavior (§2 frozen DLVI config; nvram §4 req. 7) |
   > With the board in an active mode and the motor rail energized, ramp the
   > **PSoC supply rail feeding VDDD** slowly through the frozen DLVI
   > threshold (≤ 0.1 V/s near the threshold) while recording the **motor
   > rail** voltage on a separate channel throughout — the two rails are
   > distinct: the motor rail de-energizes only because firmware forces IDLE
   > and opens the relay, not because the DLVI trip cuts it. Report: the
   > configured `LVI_D_SEL` code and its Table 11-73 min/typ/max window; the
   > **measured** trip voltage for **≥ 3 descending ramps** and whether every
   > trip fell within the Table 11-73 window; evidence each event was handled
   > as an **interrupt** and **not** a reset (LVD ISR counter increment with
   > an unchanged reset-cause register and no reboot); a **common timestamped
   > trace per event** marking (a) threshold crossing, (b) ISR entry, (c) IDLE
   > state assignment, (d) relay GPIO command, and optionally (e) motor-rail
   > opening — the ISR counter alone proves interrupt delivery, not prompt
   > IDLE forcing, so the IDLE/relay timestamps are required, not optional;
   > the measured trip-to-IDLE and trip-to-relay-command times; and
   > confirmation the motor rail de-energizes ≤ 100 ms after trip and stays
   > open until mode entry (cross-reference the R3 LVD row). Pass = every
   > trip within the Table 11-73 window of the frozen code, interrupt-not-
   > reset classification holds on every trip, and IDLE is forced on every
   > trip. Classification (three tiers, replacing the previous ambiguous
   > "DOCUMENTED GAP at minimum" wording): threshold misconfiguration (any
   > trip outside the window) = **DOCUMENTED GAP** with named disposition;
   > correct threshold but interrupt-not-reset classification **not proven** =
   > **F4 close blocked** until proven; a trip that **resets** the device =
   > **UNSAFE / CREWED USE PROHIBITED** because it invalidates the nvram §4
   > req. 7 mid-write guard claim (see V2 and the close-rule note below).
   > The part specifies no LVI hysteresis, so no ascending-ramp pass criterion
   > is defined; one ascending ramp is recorded as informational only.

3. **Extend the §8.2 close rule with explicit severity reconciliation:** V6
   joins the blocking group — "A V1–V3 or **V6** failure blocks F4 close; a
   V4/V5 gap requires an approved operational disposition. A V6 trip that
   resets the device is additionally **UNSAFE / CREWED USE PROHIBITED** —
   same severity class as R1/R3 — because it invalidates the nvram §4 req. 7
   guard the C6/A1 risk acceptance depends on." Rationale for the split
   against V2 (which stays "blocks F4 close" rather than UNSAFE): V2 measures
   the *consequence* (a torn row was accepted — a data-integrity failure,
   recoverable and diagnosable after boot), while a V6 reset-mode trip shows
   the *guard mechanism itself does not exist* — the same severity class as an
   R3 relay-backstop failure, where the claimed hardware-independent safety
   property is simply false.

4. **V2/V6 shared configuration (new — review concern 5).** V2's LVD row must
   be run under the **same frozen DLVI configuration** as V6, and V2's report
   must record, per LVD repetition, that the event presented as an interrupt
   (unchanged reset-cause register, no reboot). Without this, V2's "no torn
   row" result could have been obtained under a configuration V6 later
   disproves. Both rows cross-reference each other.

5. **V2 wording fix (now semantic, not editorial):** V2's "Trigger each reset
   source — POR, WDT reset, `RESET` command, LVD event" mislabels LVD, which
   §2 requires *not* to reset. Re-word to "each disturbance source — POR, WDT
   reset, `RESET` command, or LVD event (which must present as an interrupt
   per §2)". Same wording fix in the template's V2 table header. No test
   content changes beyond the concern-4 cross-reference above.

6. **§2 pointer:** the safety-v0 §2 LVD bullet gains the frozen DLVI code and
   Table 11-73 window (decision 1) plus "verified on-target as §8.2 V6
   (C18)", mirroring the existing WDT → V4 pointer.

## Disposition of the independent review of this ADR

| # | Review concern | Disposition |
|---|---|---|
| 1 | No frozen nominal LVD threshold | **Accepted.** Decision 1 freezes DLVI-on-VDDD with a named `LVI_D_SEL` code and the Table 11-73 min/max window as the tolerance, with datasheet-grounded selection constraints. |
| 2 | MCU supply vs motor rail conflation | **Accepted.** V6 names the ramped rail (PSoC/VDDD supply), records the motor rail separately, and requires trigger→ISR and trigger→relay timestamps distinct from R3's trigger→rail-open measurement. |
| 3 | Reset classification ambiguous ("DOCUMENTED GAP at minimum" vs "UNSAFE") | **Accepted.** Three-tier classification in the V6 row; close-rule severity reconciliation against V2 stated explicitly (decision 3). |
| 4 | Timing boundary lacks observability | **Accepted.** Required timestamp ladder (threshold crossing, ISR entry, IDLE assignment, relay command, optional rail-open); ISR counter alone is insufficient. |
| 5 | V2 and V6 must share the LVD setup | **Accepted in substance.** V2 already induces LVD mid-write; the gap was configuration sharing and interrupt-presentation evidence — added as decision 4. |
| 6 | Hysteresis test incomplete | **Partially rejected.** ≥ 3 descending ramps were already required. The datasheet specifies **no LVI hysteresis** (only PRES has rising/falling trips), so no ascending-ramp pass criterion can be frozen; one ascending ramp is kept as informational. |

## Consequences

- Completes the review-item → frozen-criterion mapping: all seven items the
  second review named now have a named F4 criterion.
- No protocol, format, build-gate, or firmware-behavior change: verification
  report content plus one §2 configuration freeze, exactly as C17 in scope
  class. (The §2 threshold freeze is a configuration fact the F2 adapter must
  already implement; it adds no new behavior.)
- Documents to touch in the C18 change set (ADR-0016 path, `plan:`-scoped
  commit):
  - `docs/specs/safety-v0.md` — header stamp **C18**; §2 LVD bullet gains the
    frozen DLVI code + Table 11-73 window + sleep-buzz note + V6 pointer; §8.2
    V6 row; close-rule sentence (incl. the UNSAFE reconciliation); §2 header
    summary line.
  - `docs/specs/repo-plan-v0.md` — header stamp **C18**; §6 milestone status
    rule and §7 F4 row: "V1–V5" → "V1–V6"; F2 row's "LVD→interrupt-not-reset"
    gains the frozen code.
  - `docs/templates/f4-hardware-session-report-template.md` — new **V6**
    section with fields for: ramped rail and motor rail (separate traces),
    `LVI_D_SEL` code + window, per-ramp measured trip voltages (≥ 3),
    interrupt-not-reset evidence, the four required timestamps per event,
    trip-to-IDLE / trip-to-relay times, motor-rail open time, informational
    ascending ramp; Overall disposition gains a V6 line; close-rule wording
    ("BLOCKED while any R or V item is missing, or any V1–V3 or V6 item
    failed; a V6 reset-mode trip additionally prohibits crewed use"); V2
    header wording fix + shared-configuration note.
  - `docs/adr/0023-...md` — dated addendum pointing here (mirrors the
    ADR-0012 addendum pattern).
  - `docs/architecture/arlo-evidence.md` — new ledger row **E140**.
  - Derived docs citing "V1–V5": `arlo-safety.md`, `arlo-nvram.md`,
    `arlo-development.md`, `arlo-maintenance-notes.md`, `arlo-index.md`.
  - Bead F4 (`workspace-19u`) acceptance criteria: append V6.
- `nvram-blob-v0.md` is **not** amended: T16 already delegates report content
  to the safety view; the F4 report is the single place report content is
  frozen.
- If C18 is rejected, the residual gap stands as documented here; the F4 bead
  should then carry an explicit note that LVD threshold/interrupt-mode
  behavior has no frozen report content.
