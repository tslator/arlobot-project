> **Provenance** — Kind: `derived-guide` · Follows the frozen specs in
> [`../specs/`](../specs/) and never overrides them. Set index:
> [arlo-index.md](arlo-index.md). Evidence IDs `[E##]` →
> [arlo-evidence.md](arlo-evidence.md).

# ArloBot Core — Maintenance Notes

**Viewpoint:** Maintenance / operations. **Question:** what must a maintainer
keep honest as this design is implemented — hazards, accepted risks, open
questions, and what to re-verify when beads m1+ land?

This document rolls up the [evidence ledger](arlo-evidence.md)'s Assumption
(A) and Unknown (U) rows, the accepted risks recorded as stamped spec
amendments, and the deferred (gated) work. It changes nothing: every item
traces to an `[E##]` row or a spec citation.

## 1. Assumptions (grade A) — confirm during bring-up

These are plausible and derived from spec intent, but not literally stated.
Each needs confirmation (promote to F) or correction once code exists.

| ID | Assumption | What could change it | Viewpoint affected |
|---|---|---|---|
| [E4] | Operator is a student/hobbyist persona driving the CLI | An enumerated operator/audience list in the plan | [overview](arlo-overview.md) (external actor) |
| [E131] | Core runs as a single-threaded superloop — control tick, link RX, watchdog feeding, NVRAM writes are sequential steps, no preemption inside the core (the 1 kHz timer ISR only increments a tick counter) | A spec amendment stating the execution model as a requirement, or the implementation pinning it | [runtime](arlo-runtime.md) |

**Resolved:** [E26] (repeated-`HELLO` reset semantics) was promoted A → F by protocol
amendment v0.4, new protocol §2.2 ([ADR-0018](../adr/0018-repeated-hello-reset-semantics.md),
2026-12-20): handover forces IDLE; safety latches, live config, and NVRAM state survive.

**Resolved:** [E70] (exact cps → chassis v/w conversion formula) was promoted A → F by protocol
amendment v0.5, new protocol §4.1 ([ADR-0019](../adr/0019-odom-model-frozen-midpoint.md),
2026-12-20): frozen forward/inverse conversions, wrap-safe i32 encoder deltas, and fixed-`dt`
(20 ms) midpoint integration.

**Resolved:** [E113] (bridge ROS-side QoS/types) was promoted A → F by repo-plan amendment
C14, new plan §7.1, with protocol amendment v0.6 ([ADR-0020](../adr/0020-bridge-session-link-rules.md),
2026-12-20): frozen topic/type/QoS table, stale representation, overload rule, contract test
T1–T10 (T9 added by C15, T10 by C16); plus bridge session rules — `flock`-failure policy, B6 teardown edge cases, reconnect
policy ([E133]–[E136]).

## 2. Unknowns (grade U) — open questions with next steps

| ID | Unknown | Owner / next step | Viewpoint affected |
|---|---|---|---|
| [E71] | Temperature drift of the cal deadband edge | Not addressed in any spec; observe during hardware bring-up (bead F4) | [nvram](arlo-nvram.md) (cal blob), [state-machines](arlo-state-machines.md) |
| [E101] | Physical e-stop button / hardware interlock | **F4 hardware requirement R1 (C12)** — verify ≤ 100 ms independent isolation or classify it UNSAFE / CREWED USE PROHIBITED ([ADR-0017](../adr/0017-f4-hardware-safety-requirements.md), safety §8.1) | [safety](arlo-safety.md) |
| [E102] | Motor-driver-level overcurrent cutoff | **F4 hardware requirement R2 (C12)** — verify the measured cutoff/thermal behavior and 125%-load trip within 100 ms; unresolved R2 needs approved operational disposition (safety §8.1) | [safety](arlo-safety.md) |
| [E105] | Fault-log persistence across resets | Latches live in RAM only and `RESET` clears them (safety §5); an NVRAM fault log would need a spec amendment | [safety](arlo-safety.md), [nvram](arlo-nvram.md) |
| [E142] | Robot deployment topology — onboard SBC (option A) vs. off-board host laptop | [ADR-0025](../adr/0025-robot-deployment-topology.md): **B assumed** (host laptop, USB, M1–M4 + F4 rig), **A open** with named criteria (battery budget, WiFi control-path acceptability vs frozen timers, SBC imaging ownership, F4-rig impact), **C rejected for now**; decide in the F4 timeframe | [deployment](arlo-deployment.md), [ADR-0025](../adr/0025-robot-deployment-topology.md) |

## 3. Accepted-risk register (stamped spec amendments)

| Ref | Risk | Why accepted | Source |
|---|---|---|---|
| C6 | `ESTOP` during an in-flight NVRAM commit is handled at commit completion — worst-case added latency ≈ 200 ms (10 rows × 20 ms max) | Deferral never exceeds one commit; exposure is the same last-PWM hold already accepted for commits; the L6 relay backstop cuts motor power independently of firmware progress. **Conditional (C12):** holds only while R1–R3 are verified under safety §8.1. R1 or R3 failure prohibits crewed use and reopens C6; R2 failure requires an approved operational disposition before crewed use and also reopens C6; R4 failure prohibits crewed use until corrected | safety §4, §8 (C12 condition); [E96], [E73], [E132] |
| C8 | `CFG_LOAD` ACKs identically for FACTORY (defaults) vs VALID (saved values) — host cannot tell "never saved" from "saved values" without reading all 19 keys (cal has `CAL_TABLES_PRESENT`, config has no caps bit) | Accepted for v0: no new protocol surface; revisit if a host need emerges; per-blob diagnosis still possible via `CFG_LOAD` NACK behavior | nvram §10; [E60] |
| C5 | `tmo.raw_watchdog_ms` ROM bound tightened to [50, 500] ms (was 2000 ms) | Layer 3 is a safety envelope, not a free knob; the old bound let an operator stretch the timeout 10× past the frozen 200 ms design value | safety §7; [E103] |
| B6 | Safety layer 1 (500 ms link-loss detector) depends on the bridge forcing `telem.status_hz ≥ 1` (live `CFG_SET`, never `CFG_SAVE`) for the session's duration | Guarantees a ≥ 1 Hz STATUS heartbeat always exists to watch; a muted heartbeat with live ACKs is re-raised before declaring loss | protocol §3.2; [E30], [E109] |
| B2 | `RAW_MOTOR` (0x34) is exempt from ACK scope and window-1 serialization (fire-and-forget) | The 20 Hz cal-capture heartbeat would otherwise serialize on an ACK per frame; liveness is covered by the 200 ms RAW watchdog that `RAW_MOTOR` itself feeds | protocol §3.4, cal §4; [E19], [E47] |
| C7 | In sim, control transfers atomically to the client that most recently completed `HELLO`; others get `NACK(BUSY)` | Sim-only session-management rule; the residual uncertainty (full reset semantics) was **resolved** by protocol amendment v0.4 (protocol §2.2, [ADR-0018](../adr/0018-repeated-hello-reset-semantics.md)) — [E26] is now F | protocol §2, §2.2; [E26] |

## 4. Deferred work — gated, not forgotten

- **F3 — PSoC Creator build: human-gated.** No Windows/Creator exists in the
  acceptance environment (plan D11, B9); CI only checks the source-root
  gate (path policy + Creator↔CMake parity, ADR-0043), it
  never builds on-target. The build happens on a Windows machine with a
  session report [E126]. → [development](arlo-development.md)
- **F4 — on-target verification: hardware-gated**
  ([ADR-0011](../adr/0011-acceptance-environment-no-hw.md)): nvram T14
  (golden-blob parity) and T16 (reset-during-write guard), safety S15
  (`RESET` while driving → instant relay open), and WDT prescaler math
  [E126], nvram §10, safety §9. **Extended by C12:** safety §8.1 hardware
  requirements R1–R4 — physical ESTOP interlock and motor-driver overcurrent
  cutoff verified or gap documented; relay backstop measured open on POR /
  WDT reset / LVD / RESET / aborted init; cutoff threshold measured
  [E132]. **Extended by C17/C18:** the report content for the pre-existing items
  is frozen as safety §8.2 V1–V6 — T14/T16/S15 report requirements, a
  *measured* WDT timeout (±10% of nominal, ≥ 10× worst-case row write),
  real motor/encoder behavior, and (C18) measured LVD trip behavior against
  the frozen §2 DLVI configuration with interrupt-not-reset evidence and a
  timestamped trip→IDLE→relay chain; F4 closes only when R1–R4 and V1–V6 each
  carry a report entry, and a V6 trip that resets the device is UNSAFE
  [E139], [E140]. → [nvram](arlo-nvram.md), [safety](arlo-safety.md)
- **Milestone tags are waived (C19, 2026-12-23)** [E143] — the project works
  directly out of `main` and no tag is cut. The C17 rule survives unchanged as
  a **bead-close and status-surface rule** [E139]: F3/F4 beads stay open until
  their session reports are attached, and no status surface may report PSoC
  parity or on-target behavior as complete from CI evidence alone
  ([ADR-0012 addendum](../adr/0012-trunk-milestone-tags-commits.md),
  [ADR-0023](../adr/0023-milestone-status-and-f4-report-requirements.md),
  plan §6 C17/C19).
- **Physical e-stop and motor-driver cutoff remain hardware-gated until F4**
  [E101], [E102] — they are **F4 hardware requirements** (R1/R2, C12), not
  optional enhancements: F4 must classify each result VERIFIED or DOCUMENTED
  GAP, with an approved operational disposition; R1 or R3 failure prohibits
  crewed use and R4 failure also prohibits crewed use until corrected;
  the real `firmware/ports/` PSoC implementation also lands
  with F4 (index glossary; plan §3.1).

## 5. Re-verify when m1+ implementation lands

- [ ] Ledger gains `file:line` evidence columns beside the spec-section
      citations ([index deviation 1](arlo-index.md#deviations-from-the-template)).
- [ ] A rows [E4], [E113] are promoted to F or corrected as the
      implementation pins each fact. ([E26] was promoted by protocol amendment
      v0.4 / [ADR-0018](../adr/0018-repeated-hello-reset-semantics.md); the §8
      v0.4 session conformance item is its test hook. [E70] was promoted by
      protocol amendment v0.5 / [ADR-0019](../adr/0019-odom-model-frozen-midpoint.md);
      protocol §4.1 is its source of truth.)
- [ ] S1–S18 sim fault-injection results are recorded against safety §9
      ([E99]); CI steps 5–6 (sim smoke, cal acceptance) exercise them
      continuously [E121].
- [ ] Diagrams are re-checked against code once m1+ implementation lands.
      The `.puml` sources and rendered SVGs were already re-verified against
      the re-derived ledger on 2026-12-20 (no fabricated tokens remain in
      `src/` or the SVGs; every `[E##]` reference in the sources resolves to
      a ledger row), and the [index acceptance checklist](arlo-index.md#acceptance-checklist)
      records that re-check — the remaining open half is the comparison
      against real code.
- [ ] U rows [E71], [E101], [E102], [E105] are resolved at F4 or explicitly
      re-deferred with a note here. **E101/E102/E132 are F4 hardware requirements
      (R1–R4, C12): the report must classify each result VERIFIED, DOCUMENTED
      GAP, or UNSAFE / CREWED USE PROHIBITED; R1/R3 failure reopens C6, R4
      failure prohibits crewed use, and no silent re-deferral is allowed [E132].**
- [ ] The CRC-16/CCITT-FALSE known-answer test (`"123456789"` → 0x29B1)
      passes in every C, Python, and PSoC codec [E10].
- [ ] Milestone tags are waived (C19) — no tag checklist applies; instead, no
      status report or tracker surface may present PSoC parity or on-target
      behavior as complete, and the F3/F4 beads remain open until their
      session reports are attached (C17/C19) [E139], [E143].

## 6. History note — contamination repair (2026-12-20)

A pre-repair draft of this set contained **fabricated protocol facts**
(`MODE_SET`, `WDT_TEST` as a real feature, `link_epoch`, "115200 8N1 UART",
`STATUS_SNAP`, `watchdog_fault`, `rom_violation`). The ledger was fully
re-derived from the frozen specs on 2026-12-20; the fabricated entries were
tombstoned — E14 (`link_epoch`) and E39 (`WDT_TEST`) carry no grade and each
records the correct spec fact instead. The markdown views, the `.puml`
sources, and the rendered SVGs were all corrected and re-verified against the
ledger on 2026-12-20; no outstanding pre-correction artifact remains.
Maintenance rule: treat the corrected ledger as the source of truth and never
reintroduce a tombstoned token as a fact.
