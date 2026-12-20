# ADR-0024 — Freeze LVD configuration and behavior as F4 report item V6 (safety §8.2)

**Status:** Proposed (2026-12-20) — draft for the C18 amendment cycle; not yet
stamped into the frozen specs (ADR-0016 process).
**Source:** follow-up assessment of the second independent review (the ADR-0023
review). The review named "low-voltage detect behavior" among the hardware
evidence deferred behind F4; C17 closed six of the seven named items with
frozen report content (V1–V5), but LVD is only covered *indirectly*.

## Context

Safety-v0 §2 makes two load-bearing LVD claims, and nvram-blob §4 req. 7
(datasheet §5.4, amendment A1) makes one of them a hard requirement:

1. **LVD is configured to interrupt, not reset** — LVD must never reset
   mid-row-write, because the EEPROM must not be reset during the ≤ 20 ms
   write window.
2. **On LVD interrupt the core forces IDLE (relay off) immediately.**

Current F4 coverage of LVD is indirect:

- **R3** (§8.1) proves the *physical* motor rail de-energizes on an "LVD
  event" — but says nothing about *how* the event presented (interrupt vs.
  reset) or *where* it tripped.
- **V2** (§8.2) proves no torn row when an "LVD event" lands mid-write —
  but only during an in-flight row write, and it labels LVD a "reset
  source", which contradicts §2's "interrupt, not reset" rule.

Nothing in the frozen report content requires measuring the **actual LVD trip
threshold** against the configured value, or demonstrating that a trip in
steady operation is classified as an **interrupt** (not a reset) and forces
IDLE. A firmware build with a misconfigured LVD (wrong threshold, or reset
mode instead of interrupt mode) could still pass R3 and V2 as written: R3
passes if the rail drops for any reason, and V2 only samples mid-write
windows. That is the same class of soft gate C17 closed for the WDT
("verified math" → measured timeout, V4).

## Decision (proposed)

1. **Add §8.2 item V6 — LVD configuration and behavior (this doc §2;
   nvram §4 req. 7).** Proposed table row, copy-ready for the C18 stamp:

   > | V6 | LVD configuration and behavior (this doc §2; nvram §4 req. 7) |
   > With the board in an active mode and the motor rail energized, ramp the
   > supply slowly through the configured LVD threshold (≤ 0.1 V/s near the
   > threshold). Report: the configured threshold, the **measured** trip
   > voltage for ≥ 3 descending ramps (plus ≥ 1 ascending ramp to record
   > hysteresis if the part specifies one), the datasheet-stated tolerance
   > and whether every trip fell within it, evidence that each event was
   > handled as an **interrupt** and **not** a reset (LVD ISR counter or boot
   > log increment with an unchanged reset-cause register and no reboot),
   > the measured time from trip to IDLE force and relay command, and
   > confirmation the motor rail de-energizes ≤ 100 ms and stays open until
   > mode entry (cross-reference the R3 LVD row). Pass = every trip within
   > the datasheet tolerance of the configured threshold, interrupt-not-reset
   > classification holds on every trip, and IDLE is forced on every trip.
   > A misconfigured threshold or any reset-mode behavior is a **DOCUMENTED
   > GAP** at minimum; a trip that resets the device is **UNSAFE / CREWED USE
   > PROHIBITED** because it invalidates the nvram §4 req. 7 mid-write guard
   > claim (see V2).

2. **Extend the §8.2 close rule:** V6 joins the blocking group — "A V1–V3 or
   **V6** failure blocks F4 close; a V4/V5 gap requires an approved
   operational disposition." Rationale: an LVD that resets (rather than
   interrupts) reopens the datasheet hard requirement behind nvram A1, the
   same severity class as V2.

3. **Ancillary editorial fix (non-semantic):** V2's "Trigger each reset
   source — POR, WDT reset, `RESET` command, LVD event" mislabels LVD, which
   §2 requires *not* to reset. Re-word to "each disturbance source — POR, WDT
   reset, `RESET` command, or LVD event (which must present as an interrupt
   per §2)". Same wording fix in the template's V2 table header. No test
   content changes.

4. **§2 pointer:** the safety-v0 §2 LVD bullet gains "verified on-target as
   §8.2 V6 (C18)", mirroring the existing WDT → V4 pointer.

## Consequences

- Completes the review-item → frozen-criterion mapping: all seven items the
  second review named now have a named F4 criterion.
- No protocol, format, build-gate, or firmware-behavior change: verification
  report content only, exactly as C17.
- Documents to touch in the C18 change set (ADR-0016 path, `plan:`-scoped
  commit):
  - `docs/specs/safety-v0.md` — header stamp **C18**; §2 LVD pointer; §8.2
    V6 row; close-rule sentence; §2 header summary line.
  - `docs/specs/repo-plan-v0.md` — header stamp **C18**; §6 milestone status
    rule and §7 F4 row: "V1–V5" → "V1–V6".
  - `docs/templates/f4-hardware-session-report-template.md` — new **V6**
    section; Overall disposition gains a V6 line; close-rule wording
    ("BLOCKED while any R or V item is missing, or any V1–V3 or V6 item
    failed"); V2 header editorial fix.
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
