"""test_cli.py — CLI argument/connection/exit-class units (no sim needed).

Covers the frozen exit-code classes the CLI maps (cal §9 via design R4)
for usage, connection, and NACK paths that do not need a live peer.
"""

from __future__ import annotations

import pytest
from arlobot.cli import main
from arlobot.cli.format import format_status, nack_name
from arlobot.cli.main import resolve_endpoint
from arlobot.gen import codec


def parse_conn(*argv: str):
    from arlobot.cli.main import build_parser

    return build_parser().parse_args(list(argv))


def test_tcp_flag_parses_host_and_port() -> None:
    args = parse_conn("hello", "--tcp", "10.0.0.2:9999")
    assert resolve_endpoint(args) == ("10.0.0.2", 9999)


def test_port_flag_defaults_to_loopback() -> None:
    args = parse_conn("hello", "--port", "9000")
    assert resolve_endpoint(args) == ("127.0.0.1", 9000)


def test_missing_connection_is_class_5(capsys) -> None:
    assert main(["hello"]) == 5
    assert "required" in capsys.readouterr().err


def test_tcp_and_port_mutually_exclusive(capsys) -> None:
    assert main(["hello", "--tcp", "127.0.0.1:1", "--port", "2"]) == 5
    assert "mutually exclusive" in capsys.readouterr().err


def test_bad_tcp_form_is_class_5(capsys) -> None:
    assert main(["hello", "--tcp", "no-colon"]) == 5
    assert main(["hello", "--tcp", "host:notaport"]) == 5
    assert main(["hello", "--tcp", ":1234"]) == 5


def test_unknown_verb_exits_class_5() -> None:
    with pytest.raises(SystemExit) as excinfo:
        main(["frobnicate"])
    assert excinfo.value.code == 5


def test_connect_refused_is_class_5(capsys) -> None:
    # Port 1 on loopback: nothing listens, connect fails immediately.
    assert main(["hello", "--port", "1"]) == 5
    assert "cannot connect" in capsys.readouterr().err


def test_nack_name_known_and_unknown() -> None:
    assert nack_name(int(codec.NackCode.ESTOP_ACTIVE)) == "ESTOP_ACTIVE"
    assert nack_name(99) == "ERR_99"
    assert nack_name(None) == "UNKNOWN"


def test_format_status_decodes_mode_and_flags() -> None:
    st = codec.StatusFields(
        mode=int(codec.Mode.PID),
        flags=int(codec.StatusFlag.ESTOP_LATCHED) | int(codec.StatusFlag.PID_ENABLED),
        cmd_age_ms=120,
        v_cmd=0.25,
        w_cmd=-0.1,
        v_meas=0.24,
        w_meas=-0.09,
        uptime_ms=1234,
        packet_number=7,
        resync_count=0,
    )
    line = format_status(st)
    assert "mode=PID" in line
    assert "ESTOP_LATCHED" in line and "PID_ENABLED" in line
    assert "cmd_age_ms=120" in line
