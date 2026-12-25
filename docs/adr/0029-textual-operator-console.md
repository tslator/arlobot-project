# ADR-0029 — Textual for the operator console, contained in an optional extra

**Status:** Accepted (2026-12-25)
**Related:** [console architecture note](../architecture/arlo-console.md) · [ADR-0014](0014-python-floor-3-10.md) (Python ≥ 3.10 floor) · [ADR-0019](0019-odom-model-frozen-midpoint.md) (frozen midpoint odometry) · [ADR-0026](0026-serial-library-cdc-semantics.md) (base-dist weight precedent)

## Context

The a4u work stream needs an operator console for the frozen sim/dev loop:
live telemetry (mode, ESTOP/fw-fault latches, v/w, link health), a command
REPL, and a top-down pose view — all runnable and testable in an
environment with no hardware and no GUI toolkit (plan D11, ADR-0011).
Candidates considered: raw curses/ANSI rendering, a web dashboard, and
terminal app frameworks. The constraints that decide the choice:

- the `arlobot` dist stays minimal at runtime — pyserial only (plan D5,
  ADR-0026); a console framework must not tax bridge/calibration installs;
- every gate runs headless in `tools/ci.sh`, so the UI must be testable
  without a real terminal;
- the CLI already owns the operator transcript wording (`cli/format.py`),
  and the console core (`arlobot/console/`) is deliberately framework-
  agnostic — the UI layer must not pull link or protocol logic in.

## Decision

1. **Textual 8.x is the console framework** (`host/src/arlobot/tui/`,
   shipped as the `arlo-tui` console script). Python-native — no extra
   process, browser stack, or second language; Rich-based terminal
   rendering, matching the Rich `Text` transcript the console already
   builds (`tui/repl.py`); and — decisive for the gate — snapshot-testable
   headlessly via `pytest-textual-snapshot`, which the dev toolchain pins.
2. **`textual` is contained in an optional `[tui]` extra**
   (`arlobot[tui]`, pinned `textual>=8.2.8,<9`). The base dist stays
   pyserial-only; no base-dist module may import textual. This is gated,
   not just intended: `host/tests/test_packaging_tui_extra.py` imports
   every base-dist module with textual blocked and fails on any textual
   import path.
3. **The `arlo-tui` script ships unconditionally** in `[project.scripts]`.
   Without the extra it fails at import with
   `ModuleNotFoundError: No module named 'textual'` — verified to be
   raised at the first textual import (`arlobot/tui/app.py`, via
   `arlobot/tui/__init__.py`); the remedy (`pip install arlobot[tui]`) is
   named in the `arlobot.tui` package docstring and the pyproject
   comment. No custom wrapper or lazy shim: the plain interpreter error
   already names the missing module and the fix is one install away.

## Consequences

- **Snapshot determinism becomes a standing test rule.** SVG snapshots
  only reproduce with a frozen injected clock (last-frame age never
  drifts), no focused widget (no cursor blink), and no reader-thread hot
  spin — hence `SteadyInput` (`tui/repl.py`) and `QuietTransport`
  (`host/tests/test_tui_app.py`), which also keep timing-sensitive tests
  elsewhere in the suite from starving.
- **The textual version is pinned by the extra** (`>=8.2.8,<9`); upgrades
  are a deliberate `pyproject.toml` + `uv lock` change with the snapshot
  suite as the regression gate, not incidental drift.
- **The DR label rule belongs to the console layer** (a4u.8): every
  rendered pose carries `ESTIMATED (DR)` — `Pose.estimated` is `True`
  unconditionally and the top-down canvas emits the label
  unconditionally — so no future widget can present a dead-reckoned
  sample as measured truth (protocol §4.1, ADR-0019).
- **Install weight is unchanged for non-console users**: `pip install
  arlobot` still pulls only pyserial; only console operators opt into
  textual. The shared-wording rule (`cli/format.py` as the single source
  of transcript text) keeps the CLI and TUI outputs identical by
  construction, so console wording changes stay one-file changes.
