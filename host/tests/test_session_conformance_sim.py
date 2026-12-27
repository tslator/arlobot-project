"""test_session_conformance_sim.py — §2.2 repeated-HELLO conformance (amendment v0.4, §8).

Drives the built ``arlobot_sim`` over TCP and asserts the five §2.2 cases
(a)–(e) end-to-end on the wire, complementing the C-side session suite
(firmware/test/test_session.c):

(a) repeated HELLO while in PID forces IDLE (observable as STATUS.mode = IDLE;
    zero PWM / relay off are the C-level modectl contract, test_force_idle);
(b) estop latch survives a repeated HELLO — mode entry stays NACK(ESTOP_ACTIVE)
    until ESTOP_CLEAR;
(c) live config (pid.* and telem.*) is unchanged across a repeated HELLO;
(d) a CFG_SAVE in flight completes and its ACK precedes HELLO_ACK;
(e) a HELLO rejected on major mismatch produces none of the §2.2 effects.

Skips when the sim binary is not built (same policy as test_cli_e2e).

The sim is a real single-client subprocess: its accept loop notices a
dropped socket only on its next poll pass, and its 5 Hz STATUS stream
lags under full-suite load, so every wall-clock window here is
load-scaled (see :func:`load_timeouts.timeout_scale`, arlobot-87a).
Scaling widens observation windows, not the firmware's safety deadlines.
"""

from __future__ import annotations

import subprocess
import time
from collections.abc import Iterator

import pytest
from arlobot.gen import codec
from arlobot.link import PROTOCOL_MAJOR, LinkClient, TcpTransport
from arlobot.link.session import DEFAULT_HOST_ID
from load_timeouts import timeout_scale
from test_cli_e2e import find_sim_binary, free_port

# One load measurement shared by the module (see module docstring).
SCALE = timeout_scale()

INTER_SESSION_S = 0.25  # sim is single-client — let the previous socket drop
STATUS_WAIT_S = 2.0  # STATUS streams at a fixed 5 Hz

KEY_PID_KP_L = 0x0100
KEY_LIM_V_MAX = 0x0300
KEY_TELEM_STATUS_HZ = 0x0500
ESTOP_CLEAR_MAGIC = 0x53544F50  # "STOP" (§4)
CFG_SAVE_MAGIC = 0x43464753  # "CFGS" (§4)


@pytest.fixture(scope="module")
def sim_port(tmp_path_factory: pytest.TempPathFactory) -> Iterator[int]:
    """Boot the sim once on a free loopback port; yield the port."""
    sim = find_sim_binary()
    if sim is None:
        pytest.skip("arlobot_sim not built (run tools/ci.sh build or set ARLOBOT_SIM)")
    port = free_port()
    nvm = tmp_path_factory.mktemp("sess-conf-nvm") / "nvm.bin"
    proc = subprocess.Popen(
        [str(sim), "--tcp", f"127.0.0.1:{port}", "--nvm-file", str(nvm)],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    try:
        import socket as _socket

        deadline = time.monotonic() + 5.0 * SCALE
        while True:
            try:
                with _socket.create_connection(("127.0.0.1", port), timeout=0.2):
                    break
            except OSError:
                if time.monotonic() > deadline:
                    raise RuntimeError("sim did not start listening") from None
                time.sleep(0.05)
        time.sleep(INTER_SESSION_S * SCALE)
        yield port
    finally:
        proc.terminate()
        proc.wait(timeout=5)


@pytest.fixture()
def client(sim_port: int) -> Iterator[LinkClient]:
    """Fresh HELLO-established session per test; sim drops the socket between tests."""
    time.sleep(INTER_SESSION_S * SCALE)
    transport = TcpTransport.connect("127.0.0.1", sim_port, 2.0 * SCALE)
    with LinkClient(transport) as c:
        c.hello()
        yield c
    time.sleep(INTER_SESSION_S * SCALE)  # let the single-client sim drop this socket


def set_mode(client: LinkClient, mode: int) -> codec.CommandResult:
    return client.command(
        int(codec.MsgId.SET_MODE), codec.set_mode_encode(codec.SetModeFields(mode=mode))
    )


def cfg_set(client: LinkClient, key: int, value: float) -> None:
    result = client.command(
        int(codec.MsgId.CFG_SET),
        codec.cfg_set_encode(codec.CfgSetFields(key=key, value=value)),
    )
    assert result.ok, f"CFG_SET key 0x{key:04X} NACKed (err {result.nack_code})"


def cfg_get(client: LinkClient, key: int) -> float:
    result = client.command(
        int(codec.MsgId.CFG_GET), codec.cfg_get_encode(codec.CfgGetFields(key=key))
    )
    assert result.ok, f"CFG_GET key 0x{key:04X} NACKed (err {result.nack_code})"
    deadline = time.monotonic() + 1.0 * SCALE
    while time.monotonic() < deadline:
        for frame in client.poll(0.05):
            if frame.msg_id == int(codec.MsgId.CFG_SNAPSHOT):
                snap = codec.cfg_snapshot_decode(frame.body)
                if snap.key == key:
                    return float(snap.value)
    raise AssertionError(f"CFG_GET accepted but no CFG_SNAPSHOT for key 0x{key:04X}")


def wait_status_mode(
    client: LinkClient, expect: int, timeout: float = STATUS_WAIT_S
) -> None:
    """Block until a STATUS frame reports ``expect`` as the mode (§5.1).

    The window is load-scaled because the sim's STATUS stream can lag
    under contention.
    """
    seen: list[int] = []
    deadline = time.monotonic() + timeout * SCALE
    while time.monotonic() < deadline:
        for frame in client.poll(0.05):
            if frame.msg_id == int(codec.MsgId.STATUS):
                mode = codec.status_decode(frame.body).mode
                seen.append(mode)
                if mode == expect:
                    return
    names = [codec.Mode(m).name for m in seen]
    raise AssertionError(
        f"no STATUS with mode {codec.Mode(expect).name} in {timeout}s; saw {names}"
    )


def ack_ref(frame: codec.Frame) -> tuple[int, int] | None:
    """(ref_id, ref_seq) if the frame is an ACK, else None."""
    if frame.msg_id == int(codec.MsgId.ACK):
        a = codec.ack_decode(frame.body)
        return int(a.ref_id), int(a.ref_seq)
    return None


# --------------------------------------------------------------- (a) -----


def test_rehello_from_pid_forces_idle(client: LinkClient) -> None:
    """§2.2(a): repeated HELLO while in PID forces IDLE (STATUS.mode = IDLE)."""
    assert set_mode(client, int(codec.Mode.PID)).ok
    client.send_unacked(
        int(codec.MsgId.CMD_VEL),
        codec.cmd_vel_encode(codec.CmdVelFields(v_m_s=0.3, w_rad_s=0.1)),
    )
    wait_status_mode(client, int(codec.Mode.PID))
    client.hello()  # repeated HELLO: control handover
    wait_status_mode(client, int(codec.Mode.IDLE))


# --------------------------------------------------------------- (b) -----


def test_estop_latch_survives_rehello(client: LinkClient) -> None:
    """§2.2(b): estop_latched survives HELLO; mode entry stays NACK(ESTOP_ACTIVE)."""
    assert client.command(
        int(codec.MsgId.ESTOP), codec.estop_encode(codec.EstopFields())
    ).ok
    client.hello()  # repeated HELLO must not clear the latch
    for mode in (int(codec.Mode.PID), int(codec.Mode.RAW)):
        result = set_mode(client, mode)
        assert result.nack_code == int(codec.NackCode.ESTOP_ACTIVE), (
            f"SET_MODE {codec.Mode(mode).name} after HELLO: expected ESTOP_ACTIVE, "
            f"got err {result.nack_code}"
        )
    # Normal release path still works: magic-gated ESTOP_CLEAR, then mode entry.
    clear = client.command(
        int(codec.MsgId.ESTOP_CLEAR),
        codec.estop_clear_encode(codec.EstopClearFields(magic=ESTOP_CLEAR_MAGIC)),
    )
    assert clear.ok, f"ESTOP_CLEAR NACKed (err {clear.nack_code})"
    assert set_mode(client, int(codec.Mode.PID)).ok
    assert set_mode(client, int(codec.Mode.IDLE)).ok


# --------------------------------------------------------------- (c) -----


def test_live_config_unchanged_across_rehello(client: LinkClient) -> None:
    """§2.2(c): live config (pid.* and telem.*) is board state — HELLO never changes it."""
    cfg_set(client, KEY_PID_KP_L, 3.25)
    cfg_set(client, KEY_TELEM_STATUS_HZ, 3.0)
    assert cfg_get(client, KEY_PID_KP_L) == pytest.approx(3.25)
    client.hello()  # repeated HELLO
    assert cfg_get(client, KEY_PID_KP_L) == pytest.approx(3.25)
    assert cfg_get(client, KEY_TELEM_STATUS_HZ) == pytest.approx(3.0)
    cfg_set(client, KEY_PID_KP_L, 2.95)  # restore ROM default for later tests
    cfg_set(client, KEY_TELEM_STATUS_HZ, 10.0)


# --------------------------------------------------------------- (d) -----


def test_cfg_save_in_flight_acks_before_hello_ack(client: LinkClient) -> None:
    """§2.2(d): an in-flight CFG_SAVE completes and its ACK precedes HELLO_ACK."""
    save_seq = client.send_unacked(
        int(codec.MsgId.CFG_SAVE),
        codec.cfg_save_encode(codec.CfgSaveFields(magic=CFG_SAVE_MAGIC)),
    )
    client.send_unacked(
        int(codec.MsgId.HELLO),
        codec.hello_encode(
            codec.HelloFields(major=PROTOCOL_MAJOR, minor=0, host_id=DEFAULT_HOST_ID)
        ),
    )
    # Collect both responses, in wire order: the commit ACK first, HELLO_ACK second.
    responses: list[codec.Frame] = []
    deadline = time.monotonic() + 2.0 * SCALE
    while len(responses) < 2 and time.monotonic() < deadline:
        responses.extend(client.poll(0.05))
    kinds = [
        (f.msg_id, ack_ref(f))
        for f in responses
        if ack_ref(f) or f.msg_id == int(codec.MsgId.HELLO_ACK)
    ]
    assert (
        len(kinds) == 2
    ), f"expected ACK(CFG_SAVE) + HELLO_ACK, got {[k[0] for k in kinds]}"
    first, second = kinds
    assert first == (
        int(codec.MsgId.ACK),
        (int(codec.MsgId.CFG_SAVE), save_seq),
    ), f"CFG_SAVE ACK must precede HELLO_ACK, got {first}"
    assert second[0] == int(codec.MsgId.HELLO_ACK), f"second response: {second[0]}"


# --------------------------------------------------------------- (e) -----


@pytest.mark.parametrize("delay_before_hello", [0.0, 3.0])
def test_major_mismatch_hello_has_no_effects(
    client: LinkClient, delay_before_hello: float
) -> None:
    """§2.2(e): a HELLO rejected on major mismatch changes nothing."""
    assert set_mode(client, int(codec.Mode.PID)).ok
    cfg_set(client, KEY_PID_KP_L, 7.5)
    wait_status_mode(client, int(codec.Mode.PID))
    # PID has no command timeout until the first CMD_VEL. The active
    # command case is covered with a controlled clock in test_app.c.
    time.sleep(delay_before_hello)
    hello_started = time.monotonic()
    bad_seq = client.send_unacked(
        int(codec.MsgId.HELLO),
        codec.hello_encode(
            codec.HelloFields(
                major=PROTOCOL_MAJOR + 1, minor=0, host_id=DEFAULT_HOST_ID
            )
        ),
    )
    nack_seen = False
    status = None
    observed = []
    deadline = time.monotonic() + STATUS_WAIT_S * SCALE
    while status is None and time.monotonic() < deadline:
        for frame in client.poll(0.05):
            if not nack_seen and frame.msg_id == int(codec.MsgId.NACK):
                n = codec.nack_decode(frame.body)
                assert n.ref_id == int(codec.MsgId.HELLO)
                assert n.ref_seq == bad_seq
                assert n.err_code == int(codec.NackCode.VERSION_MISMATCH)
                nack_seen = True
            elif frame.msg_id == int(codec.MsgId.STATUS):
                current = codec.status_decode(frame.body)
                observed.append(f"STATUS after_nack={nack_seen}: {current}")
                if nack_seen:
                    status = current
                    break
            elif frame.msg_id == int(codec.MsgId.FAULT):
                observed.append(f"FAULT: {codec.fault_decode(frame.body)}")
    diagnostics = f"elapsed={time.monotonic() - hello_started:.3f}s, frames={observed}"
    assert nack_seen, f"no NACK(VERSION_MISMATCH) for rejected HELLO; {diagnostics}"
    assert status is not None, f"no STATUS after rejected HELLO; {diagnostics}"
    assert status.mode == int(codec.Mode.PID), (
        f"STATUS after rejected HELLO: mode={codec.Mode(status.mode).name}, "
        f"flags={status.flags:#x}, cmd_age_ms={status.cmd_age_ms}, "
        f"packet={status.packet_number}; {diagnostics}"
    )
    # No config change; the session remains intact.
    assert cfg_get(client, KEY_PID_KP_L) == pytest.approx(7.5)
    client.hello()
    assert set_mode(client, int(codec.Mode.IDLE)).ok
