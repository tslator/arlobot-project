> **Provenance** — Kind: `context-brief` · Raw interview input behind the frozen specs and ADRs. Imported 2026-12-20 from `/app/.opencode/plan/open-item-4-safety-brief.md`. Superseded by the spec it fed; kept for audit trail only.

# Context Brief — Open Item 4: Safety Semantics (ArloBot Core)

You are starting a fresh planning discussion. Read this brief and
`/app/.opencode/plan/arlobot-protocol-v0.md`, and consult
`/workspace/docs/arlobot_freesoc/README.md` (runtime structure §4, control §7) as
read-only reference. Then begin the discussion with the user: propose a concrete
safety design, then grill them with focused questions, one round at a time (use the
question tool). Write a final consolidated design doc into `/app/.opencode/plan/`
only when asked.

## Project context (locked decisions)

- Pure-C core, timer-tick superloop (1 kHz tick, 50 Hz control), no RTOS; PSoC5LP
  target + Linux sim; USB CDC link, protocol v0 frozen (see doc).
- Already frozen: e-stop = relay cut + PWM center + latch, `ESTOP_CLEAR` magic only;
  PID cmd timeout 2 s → ramp to zero; RAW watchdog 200 ms → zero + IDLE; bridge
  link-loss 500 ms → zero `cmd_vel`; mode entry NACK'd while `estop_latched` or
  `nvm_error`; STATUS has reserved `fw_fault` bit; two-step RAW arm.
- Physical plant: HB-25 motor controllers (servo-style PWM, 1500 µs center),
  relay-controlled power enable line, quadrature encoders. No IMU, no physical
  e-stop button in the reference design, no battery sensing in core scope.

## What open item 4 must decide

1. **Hardware watchdog (PSoC WDT)**: does the superloop feed it; timeout value;
   what a WDT expiry actually does on PSoC5LP (reset? which pin states result —
   are PWM/relay GPIO safe-state across reset?); who owns feeding (adapter).
2. **Control-loop health**: overrun detection (missed 50 Hz ticks), jitter budget,
   what happens on sustained overrun — define `fw_fault` bit semantics and the
   fault → IDLE transition rules.
3. **Boot/power-on safety**: GPIO default states before and during init (relay
   must stay open until explicitly enabled), HB-25 init sequence ownership
   (adapter), behavior if HB-25 init fails, NVRAM load failure at boot.
4. **Fault taxonomy**: enumerate the `fw_fault` conditions (loop_overrun, wdt
   near-miss, encoder implausible rate, pwm output verify?) and map each to
   STATUS flags + allowed transitions + recovery path.
5. **Encoder sanity**: implausible-rate filtering (spikes vs real motion),
   counter wrap assumptions (i32 cumulative), what triggers `nvm_error` vs
   `fw_fault`.
6. **E-stop sources & wiring**: ROS topic name/type the bridge maps to `ESTOP`
   (e.g. `/emergency_stop` std_msgs/Bool), CLI command, whether ESTOP during a
   ramp or during RAW differs; confirm latch semantics under all modes.
7. **Command-path guards**: CMD_VEL NaN/inf rejection, absurd-value rejection
   beyond clamping, duplicate-frame effects under window-1, behavior when
   config keys are set to dangerous values (v_max huge) — bound at apply time?
8. **Test matrix**: fault-injection cases in sim (link drop mid-command, watchdog
   expiry, torn NVRAM, encoder spike, loop overrun) with expected observable
   behavior on the wire.

## Deliverable of the discussion

A frozen `safety-v0` design doc: WDT configuration, fault taxonomy with STATUS
mapping, boot-state table, guard rules for command/config validation, e-stop
source wiring, and the sim fault-injection test matrix.
