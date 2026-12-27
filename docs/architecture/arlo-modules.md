> **Provenance** — Kind: `derived-guide` · Follows the frozen specs in
> [`../specs/`](../specs/) and never overrides them. Set index:
> [arlo-index.md](arlo-index.md). Evidence IDs `[E##]` →
> [arlo-evidence.md](arlo-evidence.md).

# ArloBot Core — Modules and Containers

**Viewpoint:** Logical / container. **Question:** how does the system
decompose, and where does each behavior live?

![ArloBot Core container decomposition — protocol YAML codegen feeding
generated C and Python, arlobot_core shared by sim and PSoC project, host CLI
and bridge, tools gate scripts](arlo-modules.svg)
Source: [`src/arlo-modules.puml`](src/arlo-modules.puml)

## Decomposition rules

1. **One protocol source of truth.** `protocol/spec.yaml` defines messages,
   config keys, and the cal schema; codegen emits
   `firmware/gen/arlobot_codec.{h,c}` and `host/src/arlobot/gen/codec.py`.
   Generated files are committed; `check_codegen.py`
   regenerates and fails on any diff [E116], [E117], [E118].
2. **One firmware core.** `arlobot_core` (static lib: `core/*.c` + `gen/*.c`)
   is compiled identically into the PSoC firmware and the sim board — the sim
   is not a mock-up, it runs the real state machines [E111], [E114].
3. **Hardware only through ports.** The core calls the outside world only via
   the include-only `firmware/ports/` interface; the real PSoC implementation
   is bead F4 work (**unknown** today) [E114], [E126].
4. **No libm, minimal libc.** Core builds `-std=c11 -Wall -Wextra -Werror`;
   no libc beyond `<stdint.h>`/`<string.h>`; trig via core-internal float
   `arlo_sincos` (≤ 5e-7 abs error) [E51], [E115].

## Where each behavior lives

| Behavior | Container | Evidence |
|---|---|---|
| Mode FSM, control loops, watchdogs | `arlobot_core` (`core/*.c`) | [E42], [E46], [E48] |
| Odometry (`core/odom.c`): differential-drive model — wrap-safe i32 encoder deltas, forward/inverse cps conversions, midpoint integration (`x`, `y` integrated at `theta + dtheta/2`) per protocol §4.1 (amendment v0.5, [ADR-0019](../adr/0019-odom-model-frozen-midpoint.md)); heading trig via core-internal `arlo_sincos` ([ADR-0013](../adr/0013-no-libm-core-arlo-sincos.md)); fixed per-tick `dt` 20 ms (plan B10) | `arlobot_core` (`core/odom.c`) | [E70], [E51] |
| Framing / session / message codec (C) | `arlobot_core` + `gen/*` | [E9], [E116] |
| NVRAM slot logic | `arlobot_core` | [E74], [E77] |
| Sim board process | `firmware/adapters/sim/main.c` | [E111] |
| Operator CLI (`hello`, `status`, `mode`, `cmd`, `estop`, `estop-clear`, `ping`) | `host/src/arlobot/cli/` | [E106] |
| Calibration capture procedure | `host/src/arlobot/cal/` (`arlo cal capture`) | [E61], [E66] |
| ROS 2 translation + B6/B7 policies + frozen ROS contract (plan §7.1) | `host/src/arlobot/bridge/` | [E108], [E109], [E113], [E136] |
| Port-ownership `flock` | host tools | [E110] |
| Gate orchestration | `tools/ci.sh` (authoritative step list in its header) | [E120], [E121] |
| PSoC Creator project | `firmware/adapters/psoc5/` (in-place source refs) + source-root gate `host/tests/test_psoc_source_roots.py` | [E119] |

## Ownership boundary

`arlobot_freesoc/` and `docs/` are read-only; no build, codegen, or generated
artifact ever writes into them [E2]. The PSoC Creator project is maintained
in a Windows Creator session (its `.cyprj` declares itself machine-generated
— file items are added via *Add Existing Item*, never hand-edited); the CI
source-root gate checks the result [E119].
