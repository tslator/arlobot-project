# F4 Hardware Session Report Template

Use this report for C12 discharge of
[safety-v0 §8.1](../specs/safety-v0.md) and F4 acceptance in
[repo-plan-v0.md](../specs/repo-plan-v0.md). Attach raw traces and the
instrumentation configuration; prose-only measurements are insufficient.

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

Record one of these values for R1-R4:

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

## Overall disposition

- R1 classification:
- R2 classification:
- R3 classification:
- R4 classification:
- C6 status: `VALID` / `REOPEN REQUIRED`
- Crewed-use status: `APPROVED` / `PROHIBITED`
- Required follow-up issue/amendment:
- Approving reviewer:
- Approval date:

R1 or R3 failure reopens C6 and prohibits crewed use. R2 failure requires an
approved operational disposition and also reopens C6. R4 failure prohibits
crewed use until the boot-table/relay-init design is corrected.
