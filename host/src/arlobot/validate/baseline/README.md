# Validation threshold baseline

Generated measurements of the full `arlo validate run all` profile set
against the reference sim plant. The set is run twice per generation and
the per-metric worst (maximum) of the two runs is stored: the second
run's straight and rotate profiles start from the first run's post-sweep
friction state, which is the noisiest context the CLI sees, so the
baseline reflects worst-case sim variance rather than one lucky pass.
`baseline.json` holds the raw measured
values; pass thresholds are `max(value x margin, noise floor)` with the
uniform margin `3.0` and per-metric floors documented in
`arlobot.validate.baseline`. Floors stop near-zero baseline values from
becoming impossible gates: the sim odometry wobbles by one encoder tick
(±0.079 deg) depending on tick phase, so a run that measures 0.0 heading
drift must not gate the next run at 0.0.

- Generator: `tools/gen_validate_baseline.py` (run via `tools/run.sh`)
- Source commit: `e5ca4b71d17baf47525a48d1116e4b79ee1f679a`
- Metric keys: `<profile>:<metric>`; sweep steps are numbered by
  staircase position (`step0`…`step6`), not cps value, so keys stay
  stable across boards with different calibration tables.
- Stall rows (`stepN_stall_frac`) are gated by the fixed stall fraction
  in `arlobot.validate.profiles`, not by these values.

Do not edit by hand: regenerate with the command above after any change
to the sim plant, PID defaults, or the metric definitions.
