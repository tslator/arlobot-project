# ADR-0044 — Amend the frozen WDT timeout to the realizable PSoC5LP window; record the DLVI poll interim

**Status:** Accepted (2026-12-29) — stamped as safety-v0 amendment **C23**
(ADR-0016 process). Owner-accepted deltas 2026-12-28 during F2 adapter
integration (beads arlobot-j8og, arlobot-437s; recorded here by arlobot-v1o.3).
**Source:** F2 PSoC adapter implementation against the frozen safety §2.

## Context

Safety-v0 §2 freezes two hardware configurations that the PSoC 5LP cannot
deliver literally:

1. **WDT timeout 200 ms.** The PSoC 5LP watchdog counter runs from a fixed
   32.768 kHz low-frequency oscillator with only four selectable divide
   windows — **4–6, 32–48, 256–384, 2048–3072 ms** (`CYWDT_*_TICKS`, CyLib.h).
   200 ms is not one of them, and there is no prescaler to synthesize it.
   §8.2 V4 requires a *measured* timeout within ±10 % of the configured
   nominal, so as written F4 V4 **fails by construction**: no configuration
   can produce 180–220 ms.

2. **DLVI "interrupt, not reset."** The requirement itself is realizable and
   unchanged, but the droop/LVD interrupt is hard-wired to **interrupt vector
   0** (AN54460 Table 1), which Creator 4.4 assigns to `Left_QuadDec_isr` in
   the integrated project (cyfitter.h). Until the QuadDec ISR is moved to a
   free vector (bead arlobot-437s), the shipped adapter **polls** the sticky
   status bit — `CyVdStickyStatus(CY_VD_LVID)` reads and clears the same latch
   the ISR would, and the bit persists until read, so no event is missed
   between polls. This satisfies the *safety purpose* (detect droop, force
   IDLE, never reset mid-row-write) but produces no ISR-entry evidence, which
   §8.2 V6 demands as its interrupt-not-reset proof.

The owner accepted both deltas on 2026-12-28; they were recorded in code
(`firmware/adapters/psoc5/adapters/fault_wdt.c` header) and the integration
runbook, but the frozen spec still carried the unrealizable numbers — exactly
the silent spec/implementation drift ADR-0016 exists to prevent.

## Decision

1. **WDT window amended (semantic correction).** The frozen §2 nominal becomes
   **`CYWDT_128_TICKS` = 256–384 ms** — the closest fixed window *above* the
   200 ms design value. The safety-case invariant the timeout protects is
   unchanged and re-argued with margin: the WDT gap during NVRAM commits and
   erases is ≤ 20 ms per row (nvram §4), which is ≤ 7.8 % of the 256 ms floor,
   and 256 ms ≥ 12.8× the 20 ms worst-case row write, so V4's "≥ 10× row
   write" condition holds at the window's lower edge. §8.2 **V4** is
   re-targeted: pass = measured timeout **inside the datasheet window
   (256–384 ms)** and ≥ 10× the measured worst-case row-write time; the
   ±10 %-of-200 ms criterion is retired as unrealizable. §1 layer-5 latency
   becomes 256–384 ms. The software RAW-mode 200 ms watchdog (layer 3) is a
   different mechanism and is **not** amended. The sim twin keeps its 200 ms
   timeout as a conservative floor (it fires no later than the hardware
   window in every case); the binding rule — feed gated on control-task
   liveness — is identical on both targets.
2. **DLVI interim recorded (implementation status, not a requirement change).**
   §2 gains a dated note that the F2 adapter polls the sticky LVD bit until
   arlobot-437s restores the literal interrupt wiring, and that **V6's
   ISR-entry evidence requirement can only be satisfied after that fix**. The
   frozen DLVI configuration (`LVI_D_SEL = 0101b`, interrupt-not-reset) is
   untouched.

## Consequences

- F4 V4 becomes measurable: the report measures the actual timeout against
  256–384 ms instead of an impossible 200 ms ±10 %.
- F4 V6 (and V2's LVD disturbance row) inherit a hard prerequisite: run them
  only after arlobot-437s lands, or classify the interrupt-not-reset evidence
  as a DOCUMENTED GAP per §8.2 rules — the poll interim cannot produce it.
- The WDT gap-budget argument (inter-row feeding) is unchanged and holds with
  more margin than before; no nvram-blob amendment is needed.
- Fault-detection worst-case latency for a full CPU hang grows from the
  nominal 200 ms to at most 384 ms; layer 4 (software loop-health, ~100 ms)
  still fires first by design, so the ordering rationale in §1 is preserved.
- Derived docs follow in the same change set: `mcu-firmware.md` §4.1-adjacent
  timing summary re-pointed to the amended window.
