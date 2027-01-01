"""test_tui_safety_journey_sim.py — one operator safety journey on the real sim (S12).

The fast TUI tests (``test_tui_teleop.py``, ``test_tui_app.py``) script a
fake transport and clock, and ``test_console_session.py`` covers command
prioritization at the session seam; ``test_session_conformance_sim.py``
proves the ESTOP-latch release on the raw wire. This file is the one
complementary *operator-facing* scenario: the real Textual
:class:`~arlobot.tui.app.ConsoleApp` over a real
:class:`~arlobot.console.ConsoleSession` over TCP against the real
``arlobot_sim`` subprocess, through the full safety journey:

connect → arm → DRIVE with PID confirmation → commanded motion (observed
in STATUS telemetry, not just queued frames) → ESTOP → stopped + latched
on BOTH the simulator state and the operator surface (banner, DRIVE
teardown) → DRIVE re-entry blocked with ``NACK(ESTOP_ACTIVE)`` → the
documented two-press clear → recovery (DRIVE re-enters and exits clean).

Scope note (F4 R1 / gap G9): this proves the firmware latch logic and the
operator surface above it *in simulation*. The physical ESTOP interlock —
a motor-power cutoff independent of the MCU — is hardware and is not
exercised or implied here.

Deterministic and bounded: isolated temp NVM file, dynamic loopback port,
every wall-clock wait goes through :func:`wait_for` with a deadline
scaled by :func:`load_timeouts.timeout_scale` (the sim is a single-client
subprocess whose 5 Hz STATUS stream lags under full-suite load), and the
sim is terminated in fixture teardown. Skips cleanly when textual or the
sim binary is missing (same policy as ``test_cli_e2e``).
"""

from __future__ import annotations

import asyncio
import math
import pathlib
import socket
import subprocess
import time
from collections.abc import Callable, Iterator

import pytest

pytest.importorskip("textual")

from arlobot.console import ConsoleEvent, ConsoleEventKind, ConsoleSession
from arlobot.gen import codec
from arlobot.link import CommandResult, TcpTransport
from arlobot.tui.app import ConsoleApp
from arlobot.tui.repl import ReplPane
from load_timeouts import timeout_scale
from test_cli_e2e import find_sim_binary, free_port
from textual.widgets import Static

# One load measurement shared by the module (see module docstring).
SCALE = timeout_scale()

INTER_SESSION_S = 0.25  # sim is single-client — let the probe socket drop
CONNECT_WAIT_S = 5.0
STATUS_WAIT_S = 3.0  # STATUS streams at a fixed 5 Hz
MOTION_WAIT_S = 4.0
PRESET_KEY = "3"  # preset 3 = 0.2 m/s — well above the plant's noise floor
MOTION_MIN_V_M_S = 0.10  # half the commanded 0.2: proves the plant tracked
STOP_MAX_V_M_S = 0.02  # below the 30-cps quantization floor (~0.0066 m/s)
HELD_REFRESH_S = 0.15  # < HELD_DEADLINE_S (0.4 s): keeps the held key alive


@pytest.fixture()
def sim_port(tmp_path: pathlib.Path) -> Iterator[int]:
    """Boot the sim on a free loopback port with an isolated NVM file."""
    sim = find_sim_binary()
    if sim is None:
        pytest.skip("arlobot_sim not built (run tools/ci.sh build or set ARLOBOT_SIM)")
    port = free_port()
    nvm = tmp_path / "journey-nvm.bin"
    proc = subprocess.Popen(
        [str(sim), "--tcp", f"127.0.0.1:{port}", "--nvm-file", str(nvm)],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    try:
        deadline = time.monotonic() + 5.0 * SCALE
        while True:
            try:
                with socket.create_connection(("127.0.0.1", port), timeout=0.2):
                    break
            except OSError:
                if time.monotonic() > deadline:
                    raise RuntimeError("sim did not start listening") from None
                time.sleep(0.05)
        time.sleep(INTER_SESSION_S * SCALE)  # let the probe socket drop
        yield port
    finally:
        proc.terminate()
        proc.wait(timeout=5)


def latest_mode(session: ConsoleSession) -> int:
    """MODE of the freshest STATUS, or -1 when none has arrived yet."""
    st = session.store.latest_status
    return -1 if st is None else int(st.mode)


def flag_set(session: ConsoleSession, flag: int) -> bool:
    """Whether the freshest STATUS carries ``flag`` (False before first STATUS)."""
    st = session.store.latest_status
    return st is not None and bool(st.flags & flag)


def speed(session: ConsoleSession) -> float:
    """|v_meas| of the freshest STATUS, or inf when none has arrived yet."""
    st = session.store.latest_status
    return math.inf if st is None else abs(float(st.v_meas))


def status_text(session: ConsoleSession) -> str:
    """One-line rendering of the freshest STATUS for failure diagnostics."""
    st = session.store.latest_status
    if st is None:
        return "no STATUS received yet"
    flags = [flag.name for flag in codec.StatusFlag if flag and st.flags & int(flag)]
    return (
        f"mode={codec.Mode(st.mode).name} flags={st.flags:#06x}"
        f"[{','.join(flags) or '-'}] v_meas={st.v_meas:+.3f} m/s"
    )


async def wait_for(
    pred: Callable[[], bool],
    what: str,
    timeout: float,
    diag: Callable[[], str],
) -> None:
    """Poll ``pred`` until true or the scaled deadline passes.

    On timeout the AssertionError carries the live diagnostics (latest
    STATUS + recent command results) so a failure names what the sim and
    the operator surface actually showed, not just what was awaited.
    """
    deadline = time.monotonic() + timeout * SCALE
    while time.monotonic() < deadline:
        if pred():
            return
        await asyncio.sleep(0.02)
    raise AssertionError(f"timed out waiting for {what}; {diag()}")


def test_operator_safety_journey_estop_latch_and_clear(sim_port: int) -> None:
    """The full connect→drive→ESTOP→blocked→clear→recovery journey on the sim."""

    async def journey() -> None:
        results: list[CommandResult] = []

        def record(event: ConsoleEvent) -> None:
            # Runs on the session reader thread; list.append is atomic.
            if event.kind is ConsoleEventKind.COMMAND_RESULT:
                results.append(event.payload)

        def diag() -> str:
            def label(r: CommandResult) -> str:
                name = codec.MsgId(r.msg_id).name
                return name if r.ok else f"{name}:NACK({r.nack_code})"

            recent = ", ".join(label(r) for r in results[-6:])
            transcript = " | ".join(app.query_one(ReplPane).lines[-4:])
            return (
                f"last STATUS: {status_text(session)}; results: [{recent}]; "
                f"transcript: [{transcript}]"
            )

        session = ConsoleSession(
            lambda: TcpTransport.connect("127.0.0.1", sim_port, 2.0 * SCALE),
            host_id="safety-journey-t",  # exactly 16 ASCII chars (§4 HELLO)
        )
        session.subscribe(record)
        app = ConsoleApp(
            session, endpoint=f"tcp 127.0.0.1:{sim_port}", auto_reconnect=False
        )
        try:
            async with app.run_test() as pilot:
                banner = app.query_one("#estop-banner", Static)
                repl = app.query_one(ReplPane)

                # -- connect: HELLO up, and the STATUS stream is flowing --
                await wait_for(
                    lambda: session.connected, "session connect", CONNECT_WAIT_S, diag
                )
                await wait_for(
                    lambda: session.store.latest_status is not None,
                    "first STATUS",
                    STATUS_WAIT_S,
                    diag,
                )
                assert "latched" not in banner.classes

                # -- arm and enter DRIVE (SET_MODE pid, PID confirmation) --
                await pilot.press("escape")  # blur the input so printables reach
                await pilot.press("g")  # arm
                assert app.armed
                await pilot.press("d")  # DRIVE: submits SET_MODE(pid)
                assert app.drive_active
                # The confirmation the operator waits for: the sim answers
                # with STATUS.mode = PID, which opens the entry gate.
                await wait_for(
                    lambda: latest_mode(session) == int(codec.Mode.PID),
                    "STATUS.mode = PID (DRIVE entry confirmation)",
                    STATUS_WAIT_S,
                    diag,
                )
                await wait_for(
                    lambda: app._drive_pid_seen,
                    "app PID-entry gate open",
                    STATUS_WAIT_S,
                    diag,
                )

                # -- command motion: preset 3 (0.2 m/s), held forward --
                await pilot.press(PRESET_KEY)
                moved = False
                motion_deadline = time.monotonic() + MOTION_WAIT_S * SCALE
                while time.monotonic() < motion_deadline:
                    await pilot.press("up")  # held-key refresh (< 0.4 s deadline)
                    await pilot.pause(HELD_REFRESH_S)
                    st = session.store.latest_status
                    if st is not None and st.v_meas >= MOTION_MIN_V_M_S:
                        moved = True
                        break
                assert moved, f"plant never tracked the command; {diag()}"
                assert app.drive_active, f"DRIVE dropped while driving; {diag()}"

                # -- ESTOP: priority slot, then stopped+latched everywhere --
                await pilot.press("ctrl+e")
                latched = int(codec.StatusFlag.ESTOP_LATCHED)
                await wait_for(
                    lambda: flag_set(session, latched),
                    "STATUS ESTOP_LATCHED flag",
                    STATUS_WAIT_S,
                    diag,
                )
                await wait_for(
                    lambda: latest_mode(session) == int(codec.Mode.IDLE),
                    "sim back in IDLE after ESTOP",
                    STATUS_WAIT_S,
                    diag,
                )
                # The plant actually stopped (not just the command zeroed):
                # v_meas decays through the 60 ms lag below the floor.
                await wait_for(
                    lambda: speed(session) < STOP_MAX_V_M_S,
                    "v_meas below the stop threshold",
                    STATUS_WAIT_S,
                    diag,
                )
                # Operator-facing state: banner up, DRIVE torn down.
                await wait_for(
                    lambda: "latched" in banner.classes,
                    "ESTOP banner raised",
                    STATUS_WAIT_S,
                    diag,
                )
                assert not app.drive_active, f"DRIVE survived ESTOP; {diag()}"

                # -- blocked re-entry: mode entry NACK(ESTOP_ACTIVE) --
                n_set_mode = sum(
                    1 for r in results if r.msg_id == int(codec.MsgId.SET_MODE)
                )
                await pilot.press("d")  # still armed; entry must be refused
                await wait_for(
                    lambda: any(
                        r.msg_id == int(codec.MsgId.SET_MODE) and not r.ok
                        for r in results[n_set_mode:]
                    ),
                    "SET_MODE NACK while latched",
                    STATUS_WAIT_S,
                    diag,
                )
                nack = next(
                    r
                    for r in reversed(results[n_set_mode:])
                    if r.msg_id == int(codec.MsgId.SET_MODE) and not r.ok
                )
                assert nack.nack_code == int(
                    codec.NackCode.ESTOP_ACTIVE
                ), f"expected NACK(ESTOP_ACTIVE), got NACK({nack.nack_code}); {diag()}"
                # The app drops DRIVE on the rejected entry (no dead arrows),
                # and the sim stays latched in IDLE.
                await wait_for(
                    lambda: not app.drive_active,
                    "DRIVE auto-exit after rejected entry",
                    STATUS_WAIT_S,
                    diag,
                )
                assert flag_set(session, latched), f"latch lost after NACK; {diag()}"
                assert "latched" in banner.classes

                # -- the documented clear: two-press confirm, then release --
                await pilot.press("ctrl+shift+e")  # first press: confirm prompt
                await wait_for(
                    lambda: any("confirm clearing" in ln for ln in repl.lines),
                    "estop-clear confirm prompt",
                    STATUS_WAIT_S,
                    diag,
                )
                assert not any(
                    r.msg_id == int(codec.MsgId.ESTOP_CLEAR) for r in results
                ), ("ESTOP_CLEAR went out before the confirm press; " + diag())
                await pilot.press("ctrl+shift+e")  # second press: release
                await wait_for(
                    lambda: any(
                        r.msg_id == int(codec.MsgId.ESTOP_CLEAR) and r.ok
                        for r in results
                    ),
                    "ESTOP_CLEAR ack",
                    STATUS_WAIT_S,
                    diag,
                )
                await wait_for(
                    lambda: not flag_set(session, latched),
                    "STATUS ESTOP_LATCHED cleared",
                    STATUS_WAIT_S,
                    diag,
                )
                await wait_for(
                    lambda: "latched" not in banner.classes,
                    "ESTOP banner cleared",
                    STATUS_WAIT_S,
                    diag,
                )

                # -- recovery: DRIVE re-enters with PID confirmation, exits --
                await pilot.press("d")
                await wait_for(
                    lambda: latest_mode(session) == int(codec.Mode.PID),
                    "STATUS.mode = PID after recovery",
                    STATUS_WAIT_S,
                    diag,
                )
                assert app.drive_active, f"DRIVE did not survive recovery; {diag()}"
                await pilot.press("d")  # DRIVE off: zero CMD_VEL + SET_MODE(IDLE)
                await wait_for(
                    lambda: latest_mode(session) == int(codec.Mode.IDLE),
                    "sim back in IDLE after DRIVE exit",
                    STATUS_WAIT_S,
                    diag,
                )
                assert not app.drive_active
        finally:
            # Exiting run_test() unmounts the app, which already stops
            # motion and shuts the session down (arlobot-47w9.4); this is
            # the idempotent backstop for a failure raised inside the block.
            session.shutdown()

    asyncio.run(journey())
