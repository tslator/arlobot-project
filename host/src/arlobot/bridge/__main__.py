"""__main__.py — ``arlo-bridge`` entry point (``python -m arlobot.bridge``).

Frozen startup policy (protocol §2, v0.6 / ADR-0020):

* ``flock`` acquisition failure is **terminal**: immediate non-zero exit
  with the "port busy — use --via-bridge" diagnostic — no silent retry;
* protocol major mismatch is a refusal to start (non-zero exit);
* a lost link during operation follows the §3.2 reconnect policy inside
  the supervisor; a terminal failure there (port stolen, version change)
  also exits non-zero.

The rclpy node (B2) wraps this core; this module stays ROS-free so the
dist contract holds (plan D5/D11).
"""

from __future__ import annotations

import argparse
import sys
from collections.abc import Callable, Sequence

from arlobot.link import (
    LinkError,
    PortBusyError,
    SerialTransport,
    TcpTransport,
    Transport,
    TransportError,
    VersionMismatchError,
)

from .relay import RelayServer
from .supervisor import BridgeSupervisor

# Local-only relay default (protocol §2 [E110]); loopback so the relay
# never exposes the link off the host.
DEFAULT_RELAY = "127.0.0.1:7777"

EXIT_LINK_REFUSED = 1


def _split_host_port(spec: str) -> tuple[str, int]:
    host, sep, port = spec.rpartition(":")
    if not sep or not host:
        raise argparse.ArgumentTypeError(f"expected host:port, got {spec!r}")
    try:
        port_num = int(port)
    except ValueError as exc:
        raise argparse.ArgumentTypeError(f"bad port in {spec!r}") from exc
    if not 1 <= port_num <= 65535:
        raise argparse.ArgumentTypeError(f"port out of range in {spec!r}")
    return host, port_num


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="arlo-bridge",
        description="Arlobot link bridge: owns the port (flock), relays "
        "raw COBS frames to console clients, and enforces the link-loss "
        "fail-safe.",
    )
    target = parser.add_mutually_exclusive_group(required=True)
    target.add_argument(
        "--port",
        help="serial device path (CDC, flock-owned; /dev/serial/by-id preferred)",
    )
    target.add_argument(
        "--tcp",
        type=_split_host_port,
        metavar="HOST:PORT",
        help="TCP link peer (sim) instead of a serial device",
    )
    parser.add_argument(
        "--relay",
        type=_split_host_port,
        metavar="HOST:PORT",
        default=DEFAULT_RELAY,
        help=f"local relay socket for console clients (default {DEFAULT_RELAY})",
    )
    return parser


def main(argv: Sequence[str] | None = None) -> int:
    args = build_parser().parse_args(argv)

    def log(message: str) -> None:
        print(f"arlo-bridge: {message}", file=sys.stderr)

    relay_host, relay_port = args.relay
    relay = RelayServer(relay_host, relay_port, log=log)
    link_factory: Callable[[], Transport]
    if args.port is not None:
        port = args.port
        link_factory = lambda: SerialTransport.open(port)
    else:
        host, tcp_port = args.tcp
        link_factory = lambda: TcpTransport.connect(host, tcp_port)

    supervisor = BridgeSupervisor(link_factory, relay=relay, log=log)
    try:
        try:
            supervisor.connect_once()
        except PortBusyError as exc:
            # v0.6 §2: terminal — exit non-zero with the frozen diagnostic.
            print(f"arlo-bridge: {exc}", file=sys.stderr)
            return exc.exit_code
        except VersionMismatchError as exc:
            log(f"protocol major mismatch — refusing to start: {exc}")
            return EXIT_LINK_REFUSED
        except (TransportError, LinkError) as exc:
            log(f"cannot open link: {exc}")
            return EXIT_LINK_REFUSED
        supervisor.run()
        return 0
    except (PortBusyError, VersionMismatchError) as exc:
        # Terminal failure observed during reconnect (port stolen by
        # another owner, or the firmware major changed).
        log(f"terminal: {exc}")
        return getattr(exc, "exit_code", EXIT_LINK_REFUSED)
    except KeyboardInterrupt:
        return 0
    finally:
        supervisor.shutdown()
        relay.close()


if __name__ == "__main__":
    sys.exit(main())
