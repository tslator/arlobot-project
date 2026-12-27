> **Provenance** — Kind: `derived-guide` · Follows the frozen specs in
> [`../specs/`](../specs/) and never overrides them. Set index:
> [arlo-index.md](arlo-index.md). This note describes the **implemented**
> host console layer (beads arlobot-a4u.\*), so its evidence is
> `file:line` under [`host/src/arlobot/`](../../host/src/arlobot/)
> rather than `[E##]` ledger rows.

# ArloBot Core — Operator Console

**Viewpoint:** Logical (host console layer). **Question:** how do the
framework-agnostic console core, the `arlo` CLI verbs, and the Textual TUI
layer, who owns operator wording, what does install/run look like, and why
is every rendered pose an estimate?

## Three layers

| Layer | Lives in | Owns |
|---|---|---|
| Console core | `host/src/arlobot/console/` | link ownership, session state, telemetry, DR pose |
| CLI verb adapters | `host/src/arlobot/cli/` | operator text, exit-code classes |
| Textual TUI | `host/src/arlobot/tui/` (optional `[tui]` extra) | rendering, keymap, focus model |

**Console core (`arlobot.console`)** — framework-agnostic; imports nothing
from Textual. `ConsoleSession` (`session.py`) owns the transport and the
`LinkClient`: `connect()` runs the HELLO gate, one reader thread pumps
`client.poll()` into the `TelemetryStore`, commands serialize through a
FIFO (window-1), `ESTOP` preempts via a priority slot, and `CMD_VEL` uses a
latest-value drop-intermediate slot. Commands submitted without a session
raise `ConsoleNotConnectedError`, a `RuntimeError` subclass. The verbs in
`console/verbs.py` are
**data-returning** (`StatusResult`, `ModeResult`, `CmdResult`, …) — no
printing, no UI types. `PoseEstimator` (`pose.py`) is part of this layer
(see [the DR caveat](#dr-estimate-caveat) below).

**CLI verb adapters (`arlobot.cli`)** — `cli/verbs.py` wraps each core verb:
call the data-returning function from `arlobot.console.verbs`, render the
result through the builders in `cli/format.py`, and map failures to the
frozen exit-code classes (0 success, 3 link abort, 4 MCU rejection, 5
usage/precondition; cal §9). All link interaction stays in the console
core; this layer owns only text and exit codes.

**Textual TUI (`arlobot.tui`)** — `ConsoleApp` (`app.py`) drives the *same*
`ConsoleSession`; the UI thread never touches `LinkClient`. The blocking
`connect()` runs in a Textual thread worker, and reader-thread events are
marshalled with `App.post_message` (the one thread-safe Textual call).
Panes: the REPL column (`repl.py`), the reactive status stack
(`status.py`), and the top-down DR canvas (`topdown.py`).

## Shared-wording rule

`cli/format.py` is the **single source of transcript text**: pure builders,
decoded results in, operator lines out, no I/O. The CLI verbs render
through it, and `tui/repl.py` imports the *same* builders — so CLI and TUI
wording is identical by construction. A wording change is made once, in
`cli/format.py`, and both front ends follow; divergent per-front-end strings
are a defect.

## Install and run

The base distribution needs **only pyserial** (ADR-0026); `textual` arrives
exclusively through the optional `[tui]` extra
(`arlobot[tui]`, pinned `textual>=8.2.8,<9` — [ADR-0029](../adr/0029-textual-operator-console.md)).
`host/tests/test_packaging_tui_extra.py` gates that no base-dist module has
a textual import path.

- Dev loop: `uv sync` at the repo root installs the editable `arlobot[tui]`
  into `.venv`, providing both `arlo` and `arlo-tui`.
- Without the extra, `arlo-tui` fails at import with
  `ModuleNotFoundError: No module named 'textual'` (raised at the first
  textual import in `tui/app.py`); the remedy is `pip install arlobot[tui]`.

**Manual sim smoke** (needs a real terminal — it cannot run headlessly in
CI; the automated entry-point smoke covers the wiring):

```sh
tools/ci.sh build                                   # builds build/arlobot_sim
build/arlobot_sim --tcp 127.0.0.1:7777 --nvm-file /tmp/arlo-nvm.bin
arlo-tui --tcp 127.0.0.1:7777                       # separate terminal
```

The TUI should connect (HELLO gate), show the status pane streaming at the
STATUS cadence, and accept REPL verbs with the same wording as `arlo`.

## DR estimate caveat

**STATUS carries no pose.** The frame (§4.1) carries measured chassis
velocities `v_meas` (m/s) and `w_meas` (rad/s CCW) — never a position. Any
on-screen pose is therefore a **host-side dead-reckoning estimate**:
`PoseEstimator` integrates the STATUS stream with the frozen **midpoint
integration rule** (protocol §4.1 amendment v0.5,
[ADR-0019](../adr/0019-odom-model-frozen-midpoint.md)), driven by the
injected monotonic clock at real STATUS cadence.

Pure DR drifts without bound: encoder noise, slip, and calibration error
integrate linearly with distance, and any heading error rotates everything
after it. The estimate is a short-horizon smoothing of the STATUS stream —
**never ground truth**; the firmware `ODOM` frame (§4.1) remains the
authoritative pose. The rule is enforced in the data model, not by
convention: `Pose.estimated` is `True` unconditionally, and the top-down
canvas emits the **`ESTIMATED (DR)`** label on every render, so no widget
can present a DR sample as measured truth.
