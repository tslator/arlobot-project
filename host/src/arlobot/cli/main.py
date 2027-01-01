"""``arlo`` argument parsing, connection setup, and exit-code mapping.

The connection model is ``--tcp HOST:PORT`` or ``--port N`` (shorthand for
127.0.0.1:N, the sim's usual address); exactly one is required per
invocation. Serial ``--serial``/``--via-bridge`` entry points arrive with
the bridge beads (B1) — v1 is the TCP path (repo-plan §7 H1).

Exit-code classes (cal §9, applied CLI-wide by design R4):

* 0 success;
* 3 link abort — link loss, retries exhausted, or a missing expected
  reply (PONG/STATUS stream);
* 4 MCU rejection — the board NACKed a command;
* 5 usage/precondition — bad flags, connect failure, port busy, protocol
  version mismatch;
* 6 validation failure — a ``validate`` run completed cleanly but at
  least one profile missed its baseline threshold (X2, arlobot-5b5.2.2).
"""

from __future__ import annotations

import argparse
import sys
from collections.abc import Sequence

from arlobot.link import (
    LinkClient,
    LinkFaultError,
    LinkLost,
    PortBusyError,
    TcpTransport,
    TransportError,
    VersionMismatchError,
)

from . import cal as cal_verb
from . import tune as tune_verb
from . import validate as validate_verb
from . import verbs
from .verbs import NackRejection, NoReply

EXIT_OK = 0
EXIT_ABORT = 3
EXIT_REJECTED = 4
EXIT_PRECONDITION = 5
EXIT_VALIDATION_FAIL = 6

DEFAULT_CONNECT_TIMEOUT_S = 5.0


class UsageError(Exception):
    """Bad flags or connection spec (exit class 5)."""


class _Parser(argparse.ArgumentParser):
    """Parser whose usage errors take the frozen precondition class."""

    def error(self, message: str) -> None:  # pragma: no cover - via SystemExit
        self.print_usage(sys.stderr)
        self.exit(EXIT_PRECONDITION, f"{self.prog}: error: {message}\n")


def build_parser() -> argparse.ArgumentParser:
    """Top-level parser with one subparser per v1 verb."""
    common = argparse.ArgumentParser(add_help=False)
    conn = common.add_argument_group("connection")
    conn.add_argument("--tcp", metavar="HOST:PORT", help="connect to HOST:PORT")
    conn.add_argument(
        "--port",
        type=int,
        metavar="N",
        help="connect to 127.0.0.1:N (sim loopback shorthand)",
    )

    parser = _Parser(prog="arlo", description="ArloBot operator console (v1)")
    sub = parser.add_subparsers(dest="verb", required=True)

    sub.add_parser("hello", parents=[common], help="HELLO handshake; print board id")

    p_status = sub.add_parser("status", parents=[common], help="stream STATUS frames")
    p_status.add_argument(
        "--count", type=int, metavar="N", help="stop after N STATUS frames"
    )
    p_status.add_argument(
        "--duration", type=float, metavar="S", help="stop after S seconds"
    )

    p_mode = sub.add_parser("mode", parents=[common], help="SET_MODE")
    p_mode.add_argument(
        "mode", choices=("idle", "pid", "raw"), help="target mode (§5.2)"
    )

    p_cmd = sub.add_parser(
        "cmd", parents=[common], help="CMD_VEL (PID mode, then back to IDLE)"
    )
    p_cmd.add_argument("v_m_s", type=float, help="forward velocity, m/s")
    p_cmd.add_argument("w_rad_s", type=float, nargs="?", default=0.0, help="turn rate")
    p_cmd.add_argument(
        "--watch",
        type=float,
        default=0.0,
        metavar="S",
        help="stream telemetry for S s while the command is live",
    )

    sub.add_parser("estop", parents=[common], help="ESTOP (latching)")
    sub.add_parser("estop-clear", parents=[common], help="clear the ESTOP latch")
    sub.add_parser("ping", parents=[common], help="PING/PONG round-trip")

    p_cal = sub.add_parser("cal", help="calibration capture (cal-capture-v0)")
    cal_sub = p_cal.add_subparsers(dest="cal_command", required=True)
    p_capture = cal_sub.add_parser("capture", parents=[common], help="run a capture")
    p_capture.add_argument(
        "--wheels",
        choices=("left", "right", "both"),
        default="both",
        help="which motor(s) to capture (default both)",
    )
    p_capture.add_argument(
        "--out", metavar="FILE", help="raw JSONL artifact path (default §9 name)"
    )
    p_capture.add_argument(
        "--dry-run",
        action="store_true",
        help="print ladder/timing/estimate; energize nothing",
    )
    p_capture.add_argument(
        "--yes",
        action="store_true",
        help="skip the start confirmation (checklist still printed)",
    )
    p_capture.add_argument(
        "--dwell-ms",
        type=int,
        metavar="N",
        help="scale the per-point sample window (discard stays proportional)",
    )
    p_capture.add_argument(
        "--pack-state",
        metavar="TEXT",
        help=(
            "operator-stated battery pack condition (e.g. 'freshly charged'); "
            "recorded in the run artifact (cal §6/§9); absent -> 'not stated'"
        ),
    )

    p_tune = sub.add_parser("tune", help="PID tuning capture (X1)")
    tune_sub = p_tune.add_subparsers(dest="tune_command", required=True)
    p_tcap = tune_sub.add_parser("capture", parents=[common], help="run a step capture")
    p_tcap.add_argument(
        "--step",
        type=float,
        default=0.2,
        metavar="M_S",
        help="CMD_VEL step size in m/s (default 0.2; refused if above lim.v_max)",
    )
    p_tcap.add_argument(
        "--wheel",
        choices=("left", "right", "both"),
        default="both",
        help="which wheel(s) to identify (default both: straight-line step)",
    )
    p_tcap.add_argument(
        "--settle",
        type=float,
        default=0.5,
        metavar="S",
        help="pre-step baseline window in s (default 0.5)",
    )
    p_tcap.add_argument(
        "--record",
        type=float,
        default=3.0,
        metavar="S",
        help="step response record window in s (default 3.0)",
    )
    p_tcap.add_argument(
        "--out", metavar="DIR", help="run dir (default tune-<board>-<utc>/)"
    )
    p_tcap.add_argument(
        "--yes", action="store_true", help="skip the start confirmation"
    )
    p_trep = tune_sub.add_parser(
        "report", help="print a run dir's fit + proposal (offline, no link)"
    )
    p_trep.add_argument("run_dir", metavar="RUN_DIR")
    p_tapply = tune_sub.add_parser("apply", parents=[common], help="apply a proposal")
    p_tapply.add_argument("run_dir", metavar="RUN_DIR")
    p_tapply.add_argument(
        "--confirm", action="store_true", help="required: proposal reviewed"
    )
    p_tapply.add_argument(
        "--save", action="store_true", help="CFG_SAVE too (persist past reboot)"
    )
    p_tapply.add_argument(
        "--rollback",
        action="store_true",
        help="restore this capture's pre-capture snapshot instead of the proposal",
    )

    p_val = sub.add_parser("validate", help="motion validation profiles (X2)")
    val_sub = p_val.add_subparsers(dest="validate_command", required=True)
    p_vrun = val_sub.add_parser(
        "run", parents=[common], help="run motion-validation profiles"
    )
    p_vrun.add_argument(
        "profile",
        choices=("all", *validate_verb.PROFILE_NAMES),
        help="one profile or the full set",
    )
    p_vrun.add_argument(
        "--out", metavar="DIR", help="run dir (default validate-<board>-<utc>/)"
    )
    p_vrun.add_argument(
        "--speed-scale",
        type=float,
        default=1.0,
        metavar="F",
        help="scale commands down only, F in (0,1] (default 1)",
    )
    p_vrep = val_sub.add_parser(
        "report", help="print a run dir's summary table (offline, no link)"
    )
    p_vrep.add_argument("run_dir", metavar="RUN_DIR")
    return parser


def resolve_endpoint(args: argparse.Namespace) -> tuple[str, int]:
    """(--tcp HOST:PORT | --port N) → (host, port); exactly one required."""
    if args.tcp is not None and args.port is not None:
        raise UsageError("--tcp and --port are mutually exclusive")
    if args.tcp is not None:
        host, sep, port_s = args.tcp.rpartition(":")
        if not sep or not host or not port_s.isdigit() or not 1 <= int(port_s) <= 65535:
            raise UsageError(f"--tcp wants HOST:PORT, got {args.tcp!r}")
        return host, int(port_s)
    if args.port is not None:
        if not 1 <= args.port <= 65535:
            raise UsageError(f"--port out of range: {args.port}")
        return "127.0.0.1", args.port
    raise UsageError("one of --tcp HOST:PORT or --port N is required")


def dispatch(args: argparse.Namespace, client: LinkClient) -> int:
    """Run the selected verb against a HELLO-gated client."""
    if args.verb == "hello":
        return verbs.hello(client)
    if args.verb == "status":
        return verbs.status(client, args.count, args.duration)
    if args.verb == "mode":
        return verbs.mode(client, args.mode)
    if args.verb == "cmd":
        return verbs.cmd(client, args.v_m_s, args.w_rad_s, args.watch)
    if args.verb == "estop":
        return verbs.estop(client)
    if args.verb == "estop-clear":
        return verbs.estop_clear(client)
    if args.verb == "ping":
        return verbs.ping(client)
    if args.verb == "cal":
        if args.cal_command == "capture":
            if args.dwell_ms is not None and args.dwell_ms < 100:
                raise UsageError(f"--dwell-ms too small: {args.dwell_ms}")
            return cal_verb.capture(
                client,
                args.wheels,
                args.out,
                args.dry_run,
                args.yes,
                args.dwell_ms,
                args.pack_state,
            )
        raise UsageError(f"unknown cal command {args.cal_command!r}")
    if args.verb == "tune":
        if args.tune_command == "capture":
            return tune_verb.capture(
                client,
                args.step,
                args.wheel,
                args.settle,
                args.record,
                args.out,
                args.yes,
            )
        if args.tune_command == "apply":
            return tune_verb.apply(
                client,
                args.run_dir,
                confirm=args.confirm,
                save=args.save,
                rollback=args.rollback,
            )
        raise UsageError(f"unknown tune command {args.tune_command!r}")
    if args.verb == "validate":
        if args.validate_command == "run":
            return validate_verb.run(client, args.profile, args.out, args.speed_scale)
        raise UsageError(f"unknown validate command {args.validate_command!r}")
    raise UsageError(f"unknown verb {args.verb!r}")  # pragma: no cover


def main(argv: Sequence[str] | None = None) -> int:
    """Console-script entry point (``arlo = arlobot.cli:main``)."""
    args = build_parser().parse_args(argv)
    if args.verb == "tune" and args.tune_command == "report":
        return tune_verb.report(args.run_dir)  # offline verb: no link
    if args.verb == "validate" and args.validate_command == "report":
        return validate_verb.report(args.run_dir)  # offline verb: no link
    try:
        host, port = resolve_endpoint(args)
    except UsageError as exc:
        print(f"arlo: error: {exc}", file=sys.stderr)
        return EXIT_PRECONDITION

    try:
        transport = TcpTransport.connect(host, port, DEFAULT_CONNECT_TIMEOUT_S)
    except (OSError, TransportError) as exc:
        print(f"arlo: cannot connect to {host}:{port}: {exc}", file=sys.stderr)
        return EXIT_PRECONDITION

    client = LinkClient(transport)
    try:
        with client:
            client.hello()
            return dispatch(args, client)
    except VersionMismatchError as exc:
        print(f"arlo: protocol refused: {exc}", file=sys.stderr)
        return EXIT_PRECONDITION
    except PortBusyError as exc:
        print(f"arlo: {exc}", file=sys.stderr)
        return EXIT_PRECONDITION
    except NackRejection as exc:
        print(f"arlo: {exc}", file=sys.stderr)
        return EXIT_REJECTED
    except (LinkLost, LinkFaultError, NoReply) as exc:
        print(f"arlo: link abort: {exc}", file=sys.stderr)
        return EXIT_ABORT
    except TransportError as exc:
        print(f"arlo: transport failure: {exc}", file=sys.stderr)
        return EXIT_ABORT


if __name__ == "__main__":  # pragma: no cover
    raise SystemExit(main())
