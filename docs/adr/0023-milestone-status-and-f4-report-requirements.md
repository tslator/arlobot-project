# ADR-0023 — Milestone tags are code-complete markers; F4 report content frozen (safety §8.2 V1–V5)

**Status:** Accepted (2026-12-20)
**Source:** second independent review of the architecture document set
(2026-12-20): "hardware validation is deferred too heavily — the CI gate may
give a misleading sense of completion for milestones through M4." Stamped as
repo-plan amendment **C17** and safety-v0 amendment **C17** (ADR-0016
process).

## Context

ADR-0011 already quarantines hardware-dependent work: M4 "done" means
*code-complete and review-verified*, not *flashed and proven*, and no CI step
claims an on-target result. ADR-0017 (C12) hardened the safety-critical part
of F4 into measurable requirements R1–R4. The follow-up review confirmed the
quarantine but identified four residual ways the deferral could still read as
completion:

1. **Milestone tags carry no caveat.** ADR-0012 cuts `m4-psoc` / `m5-parity`
   tags on green trunk; nothing in the tag convention repeats that these are
   code-complete markers, so the tag names themselves invite the misreading.
2. **The F4 report template only discharged C12.** The pre-existing F4 items —
   nvram T14 (golden-blob parity), T16 (reset-during-write guard), safety S15
   (`RESET` while driving), WDT prescaler math — were accepted with "session
   report attached" but with no defined report content: a soft gate.
3. **"WDT prescaler math verified" was not measurable** — it could be
   discharged by a desk calculation instead of a measurement.
4. **Real motor and encoder behavior had no named F4 criterion** — only
   implicit coverage (S15 requires PID driving at speed); motion parity sat
   in the M5 placeholder (X2).

## Decision

1. **Milestone status rule (plan §6, C17).** Milestone tags denote
   code-complete work on green trunk only. F3/F4 beads stay open until their
   session reports are attached; no status surface (tag message, tracker
   status, release note, or report) may present PSoC parity or on-target
   behavior as complete on CI evidence alone.
2. **Freeze F4 report content for the pre-existing items (safety-v0 §8.2,
   items V1–V5, C17).** V1 = T14 golden-blob parity (command sequence, both
   blob images or hashes, byte-diff); V2 = T16 reset-during-write guard (per
   reset source, ≥ 3 repetitions); V3 = S15 on-target with measured
   relay-open time; V4 = **measured** WDT timeout, within ±10% of the
   configured nominal and ≥ 10× the measured worst-case row-write time;
   V5 = real motor and encoder behavior (sign, proportionality, 8000 cps
   plausibility bound, no spurious `encoder_implausible`). The §8.1
   classifications (VERIFIED / DOCUMENTED GAP / UNSAFE) apply verbatim; F4
   closes only when R1–R4 and V1–V5 each carry a report entry.
3. **Create the F3 bead** so the human-gated Creator build is tracker-visible
   before the `m4-psoc` tag can be cut (F4 already has a blocked bead).

## Consequences

- The misleading-completion vector is closed at the reporting layer, not by
  weakening the quarantine: CI stays hardware-blind (ADR-0011), and the
  tracker plus the frozen report content carry the completion claim.
- `safety-v0.md` gains §8.2 and a §2 pointer; `repo-plan-v0.md` gains the §6
  status rule and C17 extensions to the §7 F3/F4 rows — both via the C17
  stamp. Derived docs (development, maintenance notes, evidence ledger E139,
  safety/nvram viewpoints, index) follow in the same change set.
- The F4 session report template gains V1–V5 sections; prose-only F4 reports
  no longer satisfy acceptance.
- No protocol, format, build-gate, or firmware-behavior change: these are
  verification-report and status-reporting requirements only.
- ADR-0012 gains a dated addendum pointing at this rule; the tag vocabulary
  itself is unchanged.

## Addendum (2026-12-20, ADR-0024 / safety amendment C18)

§8.2 gains a seventh item, **V6** (LVD configuration and behavior), and the
close rule becomes "V1–V3 or V6 failure blocks F4 close". The blocking group
therefore covers all seven hardware-evidence items the review that produced
this ADR named; V1–V5 alone left LVD covered only indirectly. A V6 trip that
resets the device is additionally UNSAFE / CREWED USE PROHIBITED. See
[ADR-0024](0024-lvd-on-target-report-item.md) and safety §8.2 (C18).

## Addendum (2026-12-23, plan amendment C19)

Milestone tags were waived by owner decision — no tag is cut
([ADR-0012 addendum](0012-trunk-milestone-tags-commits.md)). Decision 1's
tag-caveat vector is therefore moot, and decision 3's "before the `m4-psoc`
tag can be cut" reads as "before the F3 work is presented as done". All other
rules of this ADR — the F3/F4 session-report close requirements, the frozen
F4 report content (V1–V6), and the prohibition on presenting PSoC parity or
on-target behavior as complete on CI evidence alone — are unchanged and bind
tracker status and every status surface exactly as before.
