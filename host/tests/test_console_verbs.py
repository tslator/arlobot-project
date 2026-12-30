"""test_console_verbs.py — data-returning console verbs (no hardware).

Scripted-peer pattern (``bridge_fakes``): each verb in
:mod:`arlobot.console.verbs` runs against a FakeTransport MCU twin and
is asserted on its **returned data only** — result shapes, error types,
``on_frame`` streaming order — plus capsys proofs that nothing in
``arlobot.console`` prints (the CLI adapter owns all operator text).
"""

from __future__ import annotations

import pytest
from arlobot.cli import verbs as cli_verbs
from arlobot.console import verbs
from arlobot.gen import codec
from arlobot.link import LinkClient, ReadTimeout
from bridge_fakes import FakeTransport, ack_bytes, sent_msgs, status_bytes


def make_transport(script: list[bytes] | None = None) -> FakeTransport:
    return FakeTransport(script=list(script or []))


def make_client(script: list[bytes] | None = None, *, gate: bool = False) -> LinkClient:
    client = LinkClient(make_transport(script))
    if gate:
        client.hello()
    return client


def pong_bytes(t_ms: int) -> bytes:
    body = codec.pong_encode(codec.PongFields(t_ms=t_ms))
    return codec.frame_encode(int(codec.MsgId.PONG), 0, body)


def nack_bytes(ref_id: int, ref_seq: int, err: int) -> bytes:
    body = codec.nack_encode(
        codec.NackFields(ref_id=ref_id, ref_seq=ref_seq, err_code=err)
    )
    return codec.frame_encode(int(codec.MsgId.NACK), 0, body)


# -- hello_info ---------------------------------------------------------------


def test_hello_info_returns_decoded_ack(capsys) -> None:
    client = make_client(gate=True)
    ack = verbs.hello_info(client)
    assert ack.board_id == 0x51C7_0001  # frozen sim identity (bridge_fakes)
    assert (capsys.readouterr().out, capsys.readouterr().err) == ("", "")


def test_hello_info_without_gate_raises_missing_reply() -> None:
    with pytest.raises(verbs.MissingReply):
        verbs.hello_info(make_client())


# -- run_ping -----------------------------------------------------------------


def test_run_ping_matched_round_trip(monkeypatch) -> None:
    # Pin the wall stamp so the scripted PONG echoes exactly what is sent.
    monkeypatch.setattr("time.monotonic_ns", lambda: 5_000_000_000)
    client = make_client(script=[pong_bytes(5000)])
    result = verbs.run_ping(client)
    assert (result.t_ms, result.echoed_ms) == (5000, 5000)
    assert result.matched and result.rtt_ms >= 0.0


def test_run_ping_mismatch_is_data_not_an_exception() -> None:
    client = make_client(script=[pong_bytes(4242)])
    result = verbs.run_ping(client)
    assert not result.matched
    assert result.echoed_ms == 4242  # the renderer decides fatality


def test_run_ping_timeout_raises_missing_reply() -> None:
    with pytest.raises(verbs.MissingReply, match="no PONG"):
        verbs.run_ping(make_client())


# -- stream_status ------------------------------------------------------------


def test_stream_status_count_streams_and_completes(capsys) -> None:
    script = [status_bytes(packet_number=n) for n in (1, 2, 3)]
    seen: list[codec.StatusFields] = []
    result = verbs.stream_status(
        make_client(script=script), count=3, duration=None, on_frame=seen.append
    )
    assert result.complete and not result.interrupted
    assert [st.packet_number for st in result.frames] == [1, 2, 3]
    assert seen == list(result.frames)  # callback saw every frame, in order
    assert (capsys.readouterr().out, capsys.readouterr().err) == ("", "")


def test_stream_status_duration_expiry_is_incomplete() -> None:
    result = verbs.stream_status(make_client(), count=None, duration=0.15)
    assert not result.complete and not result.interrupted
    assert result.frames == ()


def test_stream_status_captures_keyboard_interrupt() -> None:
    # One STATUS delivered by a completed poll, then the Ctrl-C lands on
    # a later read: frames already returned are kept, the stream is
    # flagged interrupted.
    script = [
        status_bytes(packet_number=9),
        ReadTimeout("gap"),
        KeyboardInterrupt(),
    ]
    result = verbs.stream_status(make_client(script=script), None, None)
    assert result.interrupted and not result.complete
    assert [st.packet_number for st in result.frames] == [9]


# -- set_mode / estop ---------------------------------------------------------


def test_set_mode_returns_mode_and_first_status() -> None:
    client = make_client(script=[status_bytes(mode=int(codec.Mode.PID))])
    result = verbs.set_mode(client, "pid")
    assert result.mode == int(codec.Mode.PID)
    assert result.status is not None and result.status.mode == int(codec.Mode.PID)


def test_set_mode_nack_raises_nack_rejected() -> None:
    err = int(codec.NackCode.ESTOP_ACTIVE)
    client = make_client(script=[nack_bytes(int(codec.MsgId.SET_MODE), 0, err)])
    with pytest.raises(verbs.NackRejected) as excinfo:
        verbs.set_mode(client, "pid")
    assert excinfo.value.msg_id == int(codec.MsgId.SET_MODE)
    assert excinfo.value.nack_code == err


def test_estop_and_clear_return_status(capsys) -> None:
    latched = int(codec.StatusFlag.ESTOP_LATCHED)
    result = verbs.assert_estop(make_client(script=[status_bytes(mode=0)]))
    assert result.status is not None
    cleared = verbs.clear_estop(make_client())  # quiet link → status None
    assert cleared.status is None
    assert latched  # flag exists; the MCU (not the console) sets it
    assert (capsys.readouterr().out, capsys.readouterr().err) == ("", "")


# -- run_cmd ------------------------------------------------------------------


def test_run_cmd_orders_commands_and_streams_watch() -> None:
    script = [status_bytes(packet_number=n) for n in (1, 2)]
    transport = make_transport(script)
    client = LinkClient(transport)
    events: list[str] = []
    result = verbs.run_cmd(
        client,
        0.2,
        0.05,
        0.2,
        on_frame=lambda st: events.append(f"frame:{st.packet_number}"),
        on_accepted=lambda: events.append("accepted"),
    )
    assert result.watch is not None and len(result.watch.frames) == 2
    assert events[0] == "accepted"  # acceptance precedes the watch stream
    assert events[1:] == ["frame:1", "frame:2"]
    sent = [msg for msg, _seq in sent_msgs(transport)]
    assert sent == [
        int(codec.MsgId.SET_MODE),
        int(codec.MsgId.CMD_VEL),
        int(codec.MsgId.SET_MODE),
    ]


def test_run_cmd_without_watch_returns_none_watch() -> None:
    result = verbs.run_cmd(make_client(), 0.1, 0.0, 0.0)
    assert result.watch is None


def set_mode_modes(transport: FakeTransport) -> list[int]:
    """Mode values of every SET_MODE frame written to ``transport``."""
    modes = []
    for raw in transport.written:
        frame = codec.frame_decode(raw)
        if frame.msg_id == int(codec.MsgId.SET_MODE):
            modes.append(int(codec.set_mode_decode(frame.body).mode))
    return modes


def test_run_cmd_cmd_vel_failure_still_returns_to_idle() -> None:
    # PID accepted, CMD_VEL NACKed: the IDLE hygiene transition must
    # still be attempted so the board never stays live in PID.
    err = int(codec.NackCode.WRONG_MODE)
    transport = FakeTransport(
        script=[
            ack_bytes(int(codec.MsgId.SET_MODE), 0),
            nack_bytes(int(codec.MsgId.CMD_VEL), 1, err),
            ack_bytes(int(codec.MsgId.SET_MODE), 2),
        ],
        auto_ack=False,
    )
    with pytest.raises(verbs.NackRejected) as excinfo:
        verbs.run_cmd(LinkClient(transport), 0.2, 0.0, 0.0)
    assert excinfo.value.msg_id == int(codec.MsgId.CMD_VEL)
    assert set_mode_modes(transport) == [int(codec.Mode.PID), int(codec.Mode.IDLE)]


def test_run_cmd_callback_failure_still_returns_to_idle() -> None:
    transport = make_transport()
    boom = RuntimeError("accepted callback boom")

    def on_accepted() -> None:
        raise boom

    with pytest.raises(RuntimeError) as excinfo:
        verbs.run_cmd(LinkClient(transport), 0.2, 0.0, 0.0, on_accepted=on_accepted)
    assert excinfo.value is boom
    assert set_mode_modes(transport) == [int(codec.Mode.PID), int(codec.Mode.IDLE)]


def test_run_cmd_watch_failure_still_returns_to_idle() -> None:
    # The scripted exception surfaces from the watch stream's poll; the
    # IDLE ack behind it must still be reached and consumed.
    transport = FakeTransport(
        script=[
            ack_bytes(int(codec.MsgId.SET_MODE), 0),
            ack_bytes(int(codec.MsgId.CMD_VEL), 1),
            RuntimeError("watch boom"),
            ack_bytes(int(codec.MsgId.SET_MODE), 2),
        ],
        auto_ack=False,
    )
    with pytest.raises(RuntimeError, match="watch boom"):
        verbs.run_cmd(LinkClient(transport), 0.2, 0.0, 0.2)
    assert set_mode_modes(transport) == [int(codec.Mode.PID), int(codec.Mode.IDLE)]


def test_run_cmd_idle_failure_raises_when_flow_succeeded() -> None:
    # Everything accepted but the closing IDLE NACKed: with no other
    # failure in flight, the stop failure itself propagates.
    err = int(codec.NackCode.ESTOP_ACTIVE)
    transport = FakeTransport(
        script=[
            ack_bytes(int(codec.MsgId.SET_MODE), 0),
            ack_bytes(int(codec.MsgId.CMD_VEL), 1),
            nack_bytes(int(codec.MsgId.SET_MODE), 2, err),
        ],
        auto_ack=False,
    )
    with pytest.raises(verbs.NackRejected) as excinfo:
        verbs.run_cmd(LinkClient(transport), 0.2, 0.0, 0.0)
    assert excinfo.value.msg_id == int(codec.MsgId.SET_MODE)
    assert excinfo.value.nack_code == err
    assert set_mode_modes(transport) == [int(codec.Mode.PID), int(codec.Mode.IDLE)]


def test_run_cmd_idle_failure_does_not_mask_original() -> None:
    # A failed stop must not replace the in-flight failure: the original
    # propagates unchanged with the stop failure recorded as a note.
    err = int(codec.NackCode.ESTOP_ACTIVE)
    transport = FakeTransport(
        script=[
            ack_bytes(int(codec.MsgId.SET_MODE), 0),
            ack_bytes(int(codec.MsgId.CMD_VEL), 1),
            nack_bytes(int(codec.MsgId.SET_MODE), 2, err),
        ],
        auto_ack=False,
    )
    boom = RuntimeError("accepted callback boom")

    def on_accepted() -> None:
        raise boom

    with pytest.raises(RuntimeError) as excinfo:
        verbs.run_cmd(LinkClient(transport), 0.2, 0.0, 0.0, on_accepted=on_accepted)
    assert excinfo.value is boom  # original exception propagates unchanged
    assert set_mode_modes(transport) == [int(codec.Mode.PID), int(codec.Mode.IDLE)]
    notes = getattr(excinfo.value, "__notes__", [])
    assert any(
        "SET_MODE(IDLE)" in note and "NackRejected" in note for note in notes
    ), notes


# -- CLI error translation stays in the CLI ------------------------------------


def test_cli_adapter_translates_console_errors_to_cli_classes() -> None:
    # NackRejected → NackRejection (exit class 4)
    err = int(codec.NackCode.ESTOP_ACTIVE)
    nack_client = make_client(script=[nack_bytes(int(codec.MsgId.SET_MODE), 0, err)])
    with pytest.raises(cli_verbs.NackRejection, match="ESTOP_ACTIVE"):
        cli_verbs.mode(nack_client, "pid")
    # MissingReply → NoReply (exit class 3)
    with pytest.raises(cli_verbs.NoReply):
        cli_verbs.hello(make_client())
