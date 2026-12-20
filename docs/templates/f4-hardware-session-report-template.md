# F4 Hardware Session Report Template

Use this report for C12 discharge of
[safety-v0 §8.1](../specs/safety-v0.md) and C17 discharge of
[safety-v0 §8.2](../specs/safety-v0.md), and for F4 acceptance in
[repo-plan-v0.md](../specs/repo-plan-v0.md). Attach raw traces and the
instrumentation configuration; prose-only measurements are insufficient.
The F4 bead closes only when R1–R4 **and** V1–V5 each carry a completed
section with a recorded classification.

## Session identity

- Report date:
- Board/robot revision:
- Motor-driver model/revision:
- Relay model/revision:
- Firmware version/git hash:
- PSoC Creator/build report:
- Operator(s):
- Supply nominal voltage:
- Supply low/high test voltage:
- Motor load at each test:
- Ambient temperature:
- Instrumentation:
- Test photograph/evidence links:

## Test classification

Record one of these values for R1-R4 and V1-V5:

- `VERIFIED`
- `DOCUMENTED GAP`
- `UNSAFE / CREWED USE PROHIBITED`

Do not mark a requirement `VERIFIED` without the trigger, conditions,
instrumentation, raw trace, repetitions, and measured result.

## R1 — Physical ESTOP interlock

- Independent ESTOP input/chain:
- Trigger method:
- MCU state during trigger: running / held in reset
- Motor-rail voltage before trigger:
- Motor-rail voltage after trigger:
- Measured isolation time:
- Isolation held ≥ 1 s: yes / no
- Supply extreme A result:
- Supply extreme B result:
- Repetition count:
- Classification:
- Raw trace(s):
- Gap consequence and mitigation, if applicable:

R1 passes only if motor power isolates in ≤ 100 ms under both declared supply
extremes and remains isolated for at least 1 s or until release.

## R2 — Motor-driver overcurrent/thermal cutoff

- Motor-driver model/revision:
- Driver datasheet/current-limit method:
- Supply voltage:
- Load conditions:
- Ambient temperature:
- Measured steady cutoff `I_cutoff`:
- Repeatability measurements:
- Repeatability band:
- Current for 125% trip test:
- Measured trip time(s):
- Maximum trip time:
- Thermal shutdown trip temperature/current:
- Cooling/recovery behavior:
- Repetition count:
- Classification:
- Raw trace(s):
- Gap consequence and mitigation, if applicable:

R2 passes only if cutoff/thermal behavior is measured on the actual
supply/load and the 125% trip is ≤ 100 ms with a repeatability band of ±20%.

## R3 — Relay backstop reset behavior

| Trigger | Measured open time | Motor rail remains open until mode entry | Repetitions | Trace | Result |
|---|---:|---|---:|---|---|
| POR | | | 5 | | |
| WDT reset | | | 5 | | |
| LVD event | | | 5 | | |
| `RESET` while driving / S15 | | | 5 | | |
| Aborted firmware init | | | 5 | | |

R3 passes only if each motor-rail de-energizes in ≤ 100 ms and remains open
until mode entry.

## R4 — Relay init-failure bound

- Relay/PWM initialization boundaries tested:
- Boot-table strong-low pin state verified: yes / no
- Relay-coil state during every abort:
- Motor-power state during every abort:
- Repetition count per boundary:
- Maximum abort interval measured:
- Firmware recovery required to keep relay open: yes / no
- Classification:
- Raw trace(s):
- Gap consequence and mitigation, if applicable:

R4 passes only if the relay remains off and motor power remains isolated at
every initialization boundary, for ten repetitions per boundary, without
firmware recovery.

## V1 — NVRAM golden-blob parity (nvram T14)

- Command sequence run (config saves + cal-table writes):
- Sim blob image or SHA-256:
- PSoC blob image or SHA-256:
- Byte-diff result:
- Repetition count:
- Classification:
- Raw artifacts/traces:

V1 passes only if the sim and PSoC blob images are byte-identical for the
same command sequence.

## V2 — Reset-during-write guard (nvram T16)

| Reset source | Trigger timing into row write | Post-boot slot state | Torn row accepted? | Repetitions | Trace | Result |
|---|---|---|---|---:|---|---|
| POR | | | | 3 | | |
| WDT reset | | | | 3 | | |
| `RESET` command | | | | 3 | | |
| LVD event | | | | 3 | | |

- Classification:
- Gap consequence and mitigation, if applicable:

V2 passes only if no torn row is accepted from any reset source
(nvram §4 req. 7 / T7 rules).

## V3 — `RESET` while driving, on-target (safety S15)

- PID speed at trigger:
- ACK received: yes / no
- Reboot latency measured:
- Measured relay-open time (must be ≤ 100 ms):
- Boot state table held: yes / no
- Repetition count:
- Classification:
- Raw trace(s):

## V4 — WDT prescaler accuracy (measured)

- Configured nominal timeout and prescaler/match values:
- Measurement method (stop-feed + timestamped reset):
- Measured timeout per repetition (≥ 3):
- Measured worst-case row-write time:
- Measured within ±10% of nominal: yes / no
- Measured ≥ 10× worst-case row write: yes / no
- Classification:
- Raw trace(s):

V4 passes only on the **measured** timeout meeting both bounds; a desk
calculation of prescaler math is not sufficient.

## V5 — Real motor and encoder behavior

- Drive profile (RAW/PID, duty, both directions):
- Commanded vs measured encoder counts (sign, proportionality):
- Peak measured cps (bound: 8000):
- `enc_spike_count` / `encoder_implausible` events (pass = none spurious):
- Odom vs measured travel, straight run (deviation):
- Repetition count:
- Classification:
- Raw trace(s):
- Gap consequence and mitigation, if applicable:

## Overall disposition

- R1 classification:
- R2 classification:
- R3 classification:
- R4 classification:
- V1 classification:
- V2 classification:
- V3 classification:
- V4 classification:
- V5 classification:
- C6 status: `VALID` / `REOPEN REQUIRED`
- Crewed-use status: `APPROVED` / `PROHIBITED`
- F4 close: `READY` / `BLOCKED` — BLOCKED while any R or V item is missing,
  or any V1–V3 item failed (C17)
- Required follow-up issue/amendment:
- Approving reviewer:
- Approval date:

R1 or R3 failure reopens C6 and prohibits crewed use. R2 failure requires an
approved operational disposition and also reopens C6. R4 failure prohibits
crewed use until the boot-table/relay-init design is corrected. V1–V3
failure blocks F4 close; V4/V5 gaps require an approved operational
disposition before further on-target work (safety §8.2, C17).
