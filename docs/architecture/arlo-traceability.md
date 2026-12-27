> **Provenance** — Kind: `derived-guide` · Traceability aid derived from the
> frozen specs in [`../specs/`](../specs/) and never overriding them. Set
> index: [arlo-index.md](arlo-index.md). Evidence IDs `[E##]` →
> [arlo-evidence.md](arlo-evidence.md). Plan bead IDs (`P#`, `E#`, `B#`, …)
> are the [repo-plan-v0 §7](../specs/repo-plan-v0.md) breakdown identifiers;
> they become `bd` issues (suggested prefix `ARLO`) when M0 kicks off.

# ArloBot Core — Traceability Map (highest-risk behaviors)

**Question:** for each safety- or contract-critical behavior, what is the full
chain *frozen spec section → component design section → plan bead → test →
evidence class*? This map deliberately covers only the highest-risk chains,
not every requirement — the [evidence ledger](arlo-evidence.md) remains the
comprehensive F/A/U record, and plan §7 remains the full acceptance list. No
competing requirements database.

**Evidence classes:** `sim` = provable in the frozen acceptance environment
(D11: sim + Docker, closes code-complete markers only [E139]) · `F3` =
human-gated Creator build report [E126] · **`F4`** = hardware-gated on-target
evidence; **no simulated result ever closes an F4 item** [E139].

## Trace chains

| # | Behavior | Frozen source | Component design | Plan beads | Test / evidence | Class |
|---|---|---|---|---|---|---|
| T-1 | Calibration heartbeat chain: 20 Hz fire-and-forget `RAW_MOTOR` keeps the RAW watchdog fed without touching the command window | cal §4 + §8 (B2); protocol §3.4; safety §1 L3 | [host-link-cli-cal §5](../design/host-link-cli-cal.md); [mcu-firmware §5](../design/mcu-firmware.md) | C2, E3, S1, Z2 | cal §10 headless capture + heartbeat smoke (steady 20 Hz, no ACK for 0x34, no watchdog re-arms); sim S2 | sim |
| T-2 | ESTOP uniform in every state; latch released only by `ESTOP_CLEAR` | safety §8; protocol §5.2 | [mcu-firmware §6](../design/mcu-firmware.md); [ros-bridge-deployment §5](../design/ros-bridge-deployment.md) | E3, H1, B1, B2 | sim S-series ESTOP cases; bridge contract T2 (rising edge, held-true silent, `false` no-op) | sim |
| T-3 | Physical e-stop interlock + motor-driver overcurrent cutoff | safety §8.1 R1–R2 (C12) | [mcu-firmware §9 D4](../design/mcu-firmware.md) | F4 | §8.1 rig evidence in the F4 report | **F4** |
| T-4 | LVD: frozen DLVI config, interrupt-not-reset, measured trip window | safety §2 + §8.2 V6 (C18) [E140] | [mcu-firmware §6](../design/mcu-firmware.md) | F4 | §8.2 V6: ≥3 descending ramps vs 2.87/2.95/3.04 V window, ISR counter + unchanged reset cause, trip-to-IDLE/relay trace | **F4** |
| T-5 | NVRAM torn-write defense: commit non-VALID slot, read-back verify, no reset mid-row-write | nvram §4; safety §2 (LVD), §8.2 V1–V2 | [mcu-firmware §6](../design/mcu-firmware.md); [protocol-shared-data §3](../design/protocol-shared-data.md) | N1, N2 | nvram T1–T13/T15/T17 in sim (T7 exhaustive torn-write injection); **T14/T16 hardware halves → F4 report V1–V2** | sim + **F4** |
| T-6 | Session handshake + repeated-`HELLO` handover (force IDLE; latches/config/NVRAM survive) | protocol §2, §2.2 (v0.4, ADR-0018); ADR-0020 | [host-link-cli-cal §5](../design/host-link-cli-cal.md); [ros-bridge-deployment §5](../design/ros-bridge-deployment.md) | E2, H0, B1 | protocol §8 session conformance (both suites); bridge T8 (reconnect → IDLE, no replay) | sim |
| T-7 | B6 telemetry floor: `telem.status_hz ≥ 1` forced live, restored with ownership check | protocol §3.2 B6 + v0.6 edge cases [E109], [E135] | [ros-bridge-deployment §5](../design/ros-bridge-deployment.md) | B1, B2 | bridge contract T4–T6 | sim |
| T-8 | Link-loss fail-safe: 500 ms silence → zero `cmd_vel` once, stale status, no replay | protocol §3.2; plan §7.1 stale representation [E136] | [ros-bridge-deployment §5](../design/ros-bridge-deployment.md) | B1, B2 | bridge contract T3, T8 | sim |
| T-9 | Bridge loop deadline 200 ms → same fail-safe as link loss | plan §7.1 (C15, ADR-0021) [E137] | [ros-bridge-deployment §5](../design/ros-bridge-deployment.md) | B2 | bridge contract T9 (injected 250 ms stall) | sim |
| T-10 | Telemetry flood: control/ACK unaffected, relay best-effort, loop under deadline | plan §7.1 (C16, ADR-0022) [E138] | [ros-bridge-deployment §5](../design/ros-bridge-deployment.md) | B2 | bridge contract T10 | sim |
| T-11 | ROM bounds enforced at CFG_SET / CFG_SAVE / NVRAM load ("VALID or nothing" extended to values) | safety §7; nvram §5 [E54] | [mcu-firmware §6](../design/mcu-firmware.md); [protocol-shared-data §6](../design/protocol-shared-data.md) | E5, N1, N3 | sim S14 bound-edge sweep; nvram T-series load-validation cases | sim |
| T-12 | WDT: 200 ms reset-mode, feed gated on control liveness; WDT boot latches `fw_fault(wdt_reset)` | safety §2–§3 [E95], [E97] | [mcu-firmware §6](../design/mcu-firmware.md) | E3, S1 | sim S5 (WDT expiry → boot table); **measured timeout + reset-cause on target = §8.2 V4** | sim + **F4** |
| T-13 | PID command timeout: 2 s → ramp to zero through accel limiter (L2) | safety §1 L2; protocol §3.2 [E48] | [mcu-firmware §5](../design/mcu-firmware.md) | E3, E4 | sim S12-class cases; STATUS bit1 observed | sim |
| T-14 | Codec parity C↔Python + never-stale generated artifacts | plan §4; protocol §8; ADR-0003/0010 | [protocol-shared-data §5, §8](../design/protocol-shared-data.md) | P2, P3, C1, D1 | `test_vectors.{c,py}` identical-file replay; `check_codegen.py` regen-diff (CI step 1) | sim |
| T-15 | Cal table wire↔NVRAM single-codec identity + validator (strict monotonicity, ≥1500 µs mirror domain) | nvram §3.1; protocol §6; cal §2 (B4) [E87] | [protocol-shared-data §3](../design/protocol-shared-data.md); [mcu-firmware §3](../design/mcu-firmware.md) | N3, C2 | protocol §6 validation cases; E3 sub-1500 rejection + mirror tests; **golden-blob on-flash parity T14 → F4** | sim + **F4** |
| T-16 | PSoC Creator build of the in-place source-root project exists and matches reviewed sources | plan §3.2 (amended by C20) [E119] | [mcu-firmware §7](../design/mcu-firmware.md) | F3 | `test_psoc_source_roots.py` green in CI (path policy + source-set parity); **Creator build report is human-gated** | sim + **F3** |

## Reading rules

- A `sim` class row means the behavior is *fully* acceptance-testable in the
  frozen environment; rows marked `sim + F4` have a simulated half (logic
  correctness) and a hardware half (physical truth) — the F4 half stays open
  until the §8.1/§8.2 report content is attached [E139].
- Milestone tags in beads are code-complete markers only (C17 ruling
  [E139]); closing an M-bead never implies the F3/F4 half of a chain is done.
- Rows are chains, not requirements copies: every cell cites, never restates.

## Coverage policy

Extend this map when (a) a new amendment introduces a safety-relevant chain,
or (b) an incident shows a chain was assumed but untested. Keep it under
~100 rows; if it outgrows that, split by subsystem rather than adopting a
requirements database.
