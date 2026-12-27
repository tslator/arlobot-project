"""repl.py — the console REPL pane: transcript, input line, verb completion.

The pane owns the left console column: a scrollable transcript above a
command line. Every result line it prints comes from the shared builders
in :mod:`arlobot.cli.format`, so TUI and CLI wording is identical by
construction (the a4u.6 rule).

Command model (mirrors the CLI over the session's window-1 FIFO):

* ``status`` prints the freshest STATUS from the telemetry store (the
  reader thread already ingests the stream; no request is sent);
* ``mode idle|pid|raw``, ``cmd <v> <w>`` and ``estop-clear`` ride
  ``ConsoleSession.submit`` (FIFO, ACKed); ``estop`` uses the priority
  slot (``send_estop``); ``ping`` is the fire-and-forget
  ``ConsoleSession.ping`` whose answer is the PONG RTT in the store;
* ``help`` lists the verbs, ``quit`` exits the app.

Window-1 bookkeeping: at most one command is in flight, so the transcript
carries a single pending marker while an ACK is outstanding. A command
submitted while one is pending is *queued* (not refused) behind it in the
session's FIFO and the transcript says so; the marker moves to the next
command as each result lands. When the teleop drive stream is active
(a steering ``CMD_VEL`` was sent within the MCU's 2 s command window),
submitting a FIFO command also prints a notice that it waits behind the
drive slot.

Untracked results (the steering slot's own CMD_VEL ACKs) are ignored:
the transcript shows operator commands, not teleop traffic. The session
store records only the PONG RTT, so the TUI ping line echoes the sent
t_ms and cannot flag an echo mismatch the way ``arlo ping`` does.
"""

from __future__ import annotations

import time
from collections import deque
from collections.abc import Callable, Iterable
from dataclasses import dataclass
from typing import ClassVar

from rich.text import Text
from textual import on
from textual.binding import Binding
from textual.containers import Vertical
from textual.widgets import Input, RichLog

from arlobot.cli.format import (
    cmd_vel_accepted,
    estop_accepted,
    estop_clear_accepted,
    format_status,
    nack_line,
    pong_line,
    set_mode_accepted,
)
from arlobot.console import ConsoleNotConnectedError, ConsoleSession
from arlobot.gen import codec
from arlobot.link import CommandResult

#: Transcript lines kept (RichLog's own default cap; we re-render from
#: this buffer, so the pane enforces it itself).
MAX_LINES = 1000

#: How fresh a steering CMD_VEL must be for the drive-stream notice
#: (mirrors the MCU's 2 s command timeout, protocol §4 PID note).
DRIVE_STREAM_WINDOW_S = 2.0

#: Verb set the input completes over, and the SET_MODE argument names.
VERBS = ("status", "mode", "cmd", "estop", "estop-clear", "ping", "help", "quit")
MODE_ARGS = ("idle", "pid", "raw")

PENDING_MARKER = "… pending ACK"
QUEUED_NOTE = "queued: window-1 has one command in flight; this waits behind it"
DRIVE_NOTE = "notice: drive stream active — this command waits behind the CMD_VEL slot"
HELP_LINE = "verbs: status | mode idle|pid|raw | cmd <v> <w> | estop | estop-clear | ping | help | quit"

_MODE_IDS = {
    "idle": int(codec.Mode.IDLE),
    "pid": int(codec.Mode.PID),
    "raw": int(codec.Mode.RAW),
}


class CommandError(ValueError):
    """Bad operator input: one clear line in the transcript, never a crash."""


class SteadyInput(Input):
    """Input whose cursor never blinks.

    Textual blinks the cursor on a wall-clock timer even in headless test
    mode, so snapshot screenshots would randomly capture the cursor mid-
    blink. A steady cursor looks the same between blinks and keeps the
    screenshots deterministic.
    """

    def _toggle_cursor(self) -> None:  # pragma: no cover - blink disabled
        self._cursor_visible = True


class ReplInput(SteadyInput):
    """Command line with up/down history and Tab completion over the verb set.

    ``Input`` binds neither up, down, nor tab (verified against the
    installed Textual), so these widget bindings claim them while the
    line is focused; everything else keeps the stock editing behavior.
    """

    BINDINGS: ClassVar[list[Binding]] = [
        Binding("up", "history_prev", "history back", show=False),
        Binding("down", "history_next", "history forward", show=False),
        Binding("tab", "complete", "complete", show=False),
    ]

    def __init__(self, *args: object, **kwargs: object) -> None:
        super().__init__(*args, **kwargs)  # type: ignore[arg-type]
        self._history: list[str] = []
        self._history_idx = 0
        self._draft = ""
        # Tab-completion cycle state: the matches and the value they last
        # produced, so a second Tab advances to the next candidate.
        self._matches: list[str] = []
        self._match_index = 0
        self._completed_value: str | None = None

    def push_history(self, command: str) -> None:
        """Record a submitted command and reset the recall cursor."""
        if command and (not self._history or self._history[-1] != command):
            self._history.append(command)
        self._history_idx = len(self._history)
        self._draft = ""

    def action_history_prev(self) -> None:
        if not self._history:
            return
        if self._history_idx == len(self._history):
            self._draft = self.value
        self._history_idx = max(0, self._history_idx - 1)
        self.value = self._history[self._history_idx]

    def action_history_next(self) -> None:
        if self._history_idx == len(self._history):
            return
        self._history_idx += 1
        at_end = self._history_idx == len(self._history)
        self.value = self._draft if at_end else self._history[self._history_idx]

    def action_complete(self) -> None:
        """Tab: complete the last token; repeat Tab cycles the matches."""
        if (
            self._matches
            and self.value == self._completed_value
            and len(self._matches) > 1
        ):
            self._match_index = (self._match_index + 1) % len(self._matches)
            self.value = self._completion(self._matches[self._match_index])
            return
        head, token, candidates, suffix = self._completion_context()
        matches = [c for c in candidates if c.startswith(token)]
        if not matches:
            return
        self._matches = matches
        self._match_index = 0
        self.value = self._completion(matches[0], head=head, suffix=suffix)

    def _completion_context(self) -> tuple[str, str, Iterable[str], str]:
        """(head words, token to complete, candidates, suffix to append)."""
        tokens = self.value.split()
        if not tokens:
            return "", "", VERBS, " "
        head = " ".join(tokens[:-1])
        if tokens[0] == "mode" and len(tokens) >= 2:
            return head, tokens[-1], MODE_ARGS, ""
        return head, tokens[-1], VERBS, " "

    def _completion(
        self, completed: str, *, head: str | None = None, suffix: str | None = None
    ) -> str:
        """Build the completed value and remember it for Tab cycling."""
        if head is None or suffix is None:
            # Cycling: reuse the context captured at the first Tab.
            tokens = self.value.split()
            head = " ".join(tokens[:-1])
            suffix = (
                "" if (tokens and tokens[0] == "mode" and len(tokens) >= 2) else " "
            )
        value = f"{head} {completed}{suffix}" if head else f"{completed}{suffix}"
        self._completed_value = value
        self.cursor_position = len(value)
        return value


@dataclass
class _Plan:
    """A parsed command ready to hand to the session."""

    kind: str  # "fifo" | "estop" | "ping"
    msg_id: int
    body: bytes = b""
    ack_line: str = ""


@dataclass
class _Pending:
    """One submitted command awaiting its result."""

    msg_id: int
    ack_line: str
    kind: str = "cmd"  # "cmd" | "ping"
    sent_t_ms: int = 0
    pong_baseline: float | None = None


class ReplPane(Vertical):
    """Transcript + command line wired to a :class:`ConsoleSession`.

    ``drive_stream_active`` reports whether a teleop drive stream is live
    (owned by the app, which is the only sender of steering CMD_VEL).

    Safety gates (a4u.9): ``armed`` reports the app's ARM state — the
    motion verbs ``mode``/``cmd`` refuse while disarmed, mirroring the
    DRIVE gate; ``confirm_estop_clear`` is the app's two-press confirm
    gate for ``estop-clear`` (returns True when the release may go out).
    Both default to permissive so the pane works standalone in tests.
    """

    def __init__(
        self,
        session: ConsoleSession,
        *,
        clock: Callable[[], float] = time.monotonic,
        drive_stream_active: Callable[[], bool] = lambda: False,
        armed: Callable[[], bool] = lambda: True,
        confirm_estop_clear: Callable[[], bool] = lambda: True,
        **kwargs: object,
    ) -> None:
        super().__init__(**kwargs)  # type: ignore[arg-type]
        self._session = session
        self._clock = clock
        self._drive_stream_active = drive_stream_active
        self._armed = armed
        self._confirm_estop_clear = confirm_estop_clear
        self._pending: deque[_Pending] = deque()
        self._marker_open = False
        self._pong_timer = None
        self._entries: list[tuple[str, Text | str]] = []

    # -- widget wiring ---------------------------------------------------------

    def compose(self):
        # markup=False: protocol lines carry literal brackets
        # (e.g. flags=0x0000[PID_ENABLED]) that must never parse as tags.
        yield RichLog(id="console-log", markup=False, wrap=True)
        yield ReplInput(placeholder="command (help lists verbs)", id="cmdline")

    def on_mount(self) -> None:
        self.query_one(ReplInput).focus()

    def on_unmount(self) -> None:
        self._stop_pong_watch()

    @on(Input.Submitted, "#cmdline")
    def _on_submitted(self, event: Input.Submitted) -> None:
        self._submit(event.value)

    # -- public surface (app) ----------------------------------------------------

    def write_line(self, line: str) -> None:
        """Append one plain transcript line (app notices use this too)."""
        self._write(line)

    @property
    def lines(self) -> list[str]:
        """Plain-text transcript mirror (tests assert against this)."""
        return [plain for plain, _ in self._entries]

    def note_command_result(self, result: CommandResult) -> None:
        """Resolve a tracked pending command from its COMMAND_RESULT."""
        entry = next(
            (e for e in self._pending if e.kind == "cmd" and e.msg_id == result.msg_id),
            None,
        )
        if entry is None:
            return  # steering CMD_VEL ACK or untracked result: not operator traffic
        self._pending.remove(entry)
        line = (
            entry.ack_line if result.ok else nack_line(result.msg_id, result.nack_code)
        )
        self._write(line)

    # -- submit path -----------------------------------------------------------

    def submit_command(self, raw: str) -> None:
        """Submit one command line programmatically (app key actions use
        this so every path runs the same gates as typing it)."""
        self._submit(raw)

    def _submit(self, raw: str) -> None:
        command = raw.strip()
        line_input = self.query_one(ReplInput, ReplInput)
        if not command:
            return
        line_input.value = ""
        line_input.push_history(command)
        self._write(f"> {command}")
        try:
            self._dispatch(command)
        except CommandError as exc:
            self.write_line(f"error: {exc}")
        except ConsoleNotConnectedError:
            # ConsoleSession._require_client: the link is not up yet.
            self.write_line("error: not connected")

    def _dispatch(self, command: str) -> None:
        tokens = command.split()
        verb, args = tokens[0].lower(), tokens[1:]
        if verb == "help":
            self.write_line(HELP_LINE)
            return
        if verb == "quit":
            self.app.exit()
            return
        if verb == "status":
            if args:
                raise CommandError("usage: status")
            status = self._session.store.latest_status
            self.write_line(
                format_status(status)
                if status is not None
                else "no STATUS received yet"
            )
            return

        plan = self._plan(verb, args)
        # Arm gate (a4u.9): the motion verbs ride the same ARM contract
        # as DRIVE — no motion commands while disarmed. ESTOP itself is
        # never gated: stopping is always allowed.
        if verb in ("mode", "cmd") and not self._armed():
            raise CommandError(f"{verb} refused: not armed (press g)")
        # Two-press confirm gate for estop-clear (S10): the app owns the
        # latch state and logs the prompt; a refused gate stops here.
        if verb == "estop-clear" and not self._confirm_estop_clear():
            return
        if plan.kind == "fifo" and self._drive_stream_active():
            self.write_line(DRIVE_NOTE)
        if plan.kind == "ping":
            entry = self._send_ping()
        else:
            if plan.kind == "estop":
                self._session.send_estop()
            else:
                self._session.submit(plan.msg_id, plan.body)
            entry = _Pending(msg_id=plan.msg_id, ack_line=plan.ack_line)
        self._pending.append(entry)
        if len(self._pending) > 1:
            self.write_line(QUEUED_NOTE)
        else:
            self._ensure_marker()
        if entry.kind == "ping":
            self._start_pong_watch()

    def _plan(self, verb: str, args: list[str]) -> _Plan:
        if verb == "mode":
            if len(args) != 1 or args[0].lower() not in _MODE_IDS:
                raise CommandError("usage: mode idle|pid|raw")
            mode = _MODE_IDS[args[0].lower()]
            return _Plan(
                "fifo",
                int(codec.MsgId.SET_MODE),
                codec.set_mode_encode(codec.SetModeFields(mode=mode)),
                set_mode_accepted(mode),
            )
        if verb == "cmd":
            if len(args) != 2:
                raise CommandError("usage: cmd <v_m_s> <w_rad_s>")
            try:
                v_m_s, w_rad_s = float(args[0]), float(args[1])
            except ValueError:
                raise CommandError("cmd needs numeric v (m/s) and w (rad/s)") from None
            return _Plan(
                "fifo",
                int(codec.MsgId.CMD_VEL),
                codec.cmd_vel_encode(codec.CmdVelFields(v_m_s=v_m_s, w_rad_s=w_rad_s)),
                cmd_vel_accepted(v_m_s, w_rad_s),
            )
        if verb == "estop":
            if args:
                raise CommandError("usage: estop")
            return _Plan("estop", int(codec.MsgId.ESTOP), ack_line=estop_accepted())
        if verb == "estop-clear":
            if args:
                raise CommandError("usage: estop-clear")
            return _Plan(
                "fifo",
                int(codec.MsgId.ESTOP_CLEAR),
                codec.estop_clear_encode(
                    codec.EstopClearFields(magic=codec.ESTOP_CLEAR_MAGIC)
                ),
                estop_clear_accepted(),
            )
        if verb == "ping":
            if args:
                raise CommandError("usage: ping")
            return _Plan("ping", int(codec.MsgId.PING))
        raise CommandError(f"unknown command {verb!r} (try 'help')")

    def _send_ping(self) -> _Pending:
        """Fire-and-forget PING; the answer is the store's PONG RTT."""
        baseline = self._session.store.last_pong_rtt_s
        sent_t_ms = int(self._clock() * 1000.0) & 0xFFFFFFFF
        self._session.ping()
        return _Pending(
            msg_id=int(codec.MsgId.PING),
            ack_line="",
            kind="ping",
            sent_t_ms=sent_t_ms,
            pong_baseline=baseline,
        )

    # -- pending marker bookkeeping ----------------------------------------------

    def _write(self, line: str, renderable: Text | str | None = None) -> None:
        """Append a line; the pending marker always trails the transcript."""
        if self._marker_open:
            self._entries.pop()
            self._marker_open = False
        self._entries.append((line, renderable if renderable is not None else line))
        del self._entries[:-MAX_LINES]
        if self._pending:
            self._append_marker()
        self._refresh_log()

    def _ensure_marker(self) -> None:
        if self._pending and not self._marker_open:
            self._append_marker()
            self._refresh_log()

    def _append_marker(self) -> None:
        self._entries.append((PENDING_MARKER, Text(PENDING_MARKER, style="dim")))
        self._marker_open = True

    def _refresh_log(self) -> None:
        log = self.query_one("#console-log", RichLog)
        log.clear()
        for _, renderable in self._entries:
            log.write(renderable)

    # -- ping/PONG resolution ------------------------------------------------------

    def _start_pong_watch(self) -> None:
        if self._pong_timer is None:
            self._pong_timer = self.set_interval(0.05, self._check_pong)

    def _stop_pong_watch(self) -> None:
        if self._pong_timer is not None:
            self._pong_timer.stop()
            self._pong_timer = None

    def _check_pong(self) -> None:
        if not any(entry.kind == "ping" for entry in self._pending):
            self._stop_pong_watch()
            return
        if not self._pending or self._pending[0].kind != "ping":
            return  # a ping may still be queued behind a command: keep watching
        entry = self._pending[0]
        rtt_s = self._session.store.last_pong_rtt_s
        if rtt_s is None or rtt_s == entry.pong_baseline:
            return  # PONG not ingested yet
        self._stop_pong_watch()
        self._pending.remove(entry)
        self._write(pong_line(entry.sent_t_ms, rtt_s * 1000.0))
