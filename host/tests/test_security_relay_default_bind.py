"""test_security_relay_default_bind.py — the relay's default bind is
loopback (security review arlobot-4jd6.30, docs/security/
control-interface-boundaries.md §3/§6.1).

The relay has **no authentication** — containment is the loopback default
bind, so that default is machine-checked here: the frozen constant, both
entry-point parsers, and the address a default-constructed ``RelayServer``
actually binds. These tests guard the *defaults only*: an operator who
passes ``--relay 0.0.0.0:7777`` widens the reachable set on purpose, and
no test here (or anywhere) can prevent that — see the security review for
the deployment restriction that forbids it.
"""

from __future__ import annotations

from arlobot.bridge import __main__ as bridge_main
from arlobot.bridge import node as bridge_node
from arlobot.bridge.relay import RelayServer


def test_default_relay_constant_is_loopback() -> None:
    # The frozen default (protocol §2 [E110]): loopback so the relay
    # never exposes the link off the host.
    assert bridge_main.DEFAULT_RELAY == "127.0.0.1:7777"


def test_bridge_cli_defaults_relay_to_loopback() -> None:
    # No --relay given: the arlo-bridge entry point must default to
    # loopback:7777 (the DEFAULT_RELAY constant, not a restatement).
    args = bridge_main.build_parser().parse_args(["--port", "/dev/null"])
    assert args.relay == ("127.0.0.1", 7777)


def test_bridge_node_defaults_relay_to_loopback() -> None:
    # Same contract for the ROS node entry point (it shares the parser
    # helper and constant — asserted here so a fork cannot drift).
    args = bridge_node.build_parser().parse_args(["--port", "/dev/null"])
    assert args.relay == ("127.0.0.1", 7777)


def test_default_relay_server_binds_loopback() -> None:
    # The constructor default, not just the CLI default: a RelayServer
    # built with no host argument really binds 127.0.0.1 (port 0 = any
    # free port; the bound address is what is under test).
    relay = RelayServer(port=0)
    try:
        bound_host = relay._listener.getsockname()[0]
        assert bound_host == "127.0.0.1"
    finally:
        relay.close()
