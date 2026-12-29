#!/usr/bin/env python3
"""gen_validate_baseline.py — regenerate the X2 sim threshold baseline.

Boots the built sim, runs a full wheel calibration through the real CLI
(the sweep profiles need a stored CAL_TABLE), then runs the complete
validation profile set twice in metrics-only mode (no thresholds) and
writes the per-metric worst (maximum) of the two runs as the committed
baseline:

    host/src/arlobot/validate/baseline/baseline.json
    host/src/arlobot/validate/baseline/README.md

Run inside the tools container from the repo root:

    tools/run.sh sh -c 'sh tools/bootstrap.sh && .venv/bin/python tools/gen_validate_baseline.py'

The sim binary is found via $ARLOBOT_SIM, else build*/arlobot_sim under
the repo root (same policy as the e2e tests).
"""

from __future__ import annotations

import os
import socket
import subprocess
import tempfile
import time
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
BASELINE_DIR = REPO_ROOT / "host" / "src" / "arlobot" / "validate" / "baseline"

# Same shortened-dwell policy as the cal e2e test: keeps the run
# CI-friendly while the virtual-clock-adapted settling stays honest.
CAL_DWELL_MS = "300"
SIM_START_TIMEOUT_S = 5.0


def find_sim_binary() -> Path | None:
    env = os.environ.get("ARLOBOT_SIM")
    if env:
        p = Path(env)
        return p if p.exists() else None
    for cand in sorted(REPO_ROOT.glob("build*/arlobot_sim")):
        if cand.exists():
            return cand
    return None


def free_port() -> int:
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def wait_for_port(port: int) -> None:
    deadline = time.monotonic() + SIM_START_TIMEOUT_S
    while True:
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=0.2):
                return
        except OSError:
            if time.monotonic() > deadline:
                raise RuntimeError("sim did not start listening") from None
            time.sleep(0.05)


def git_head() -> str:
    """Provenance commit. Read-only git; 'unknown' outside a checkout."""
    try:
        out = subprocess.run(  # noqa: PLW1510
            ["git", "rev-parse", "HEAD"],
            cwd=REPO_ROOT,
            capture_output=True,
            text=True,
        )
        return out.stdout.strip() if out.returncode == 0 else "unknown"
    except OSError:
        return "unknown"


def main() -> int:
    from arlobot.cli.main import main as cli_main
    from arlobot.link import LinkClient, TcpTransport
    from arlobot.validate import artifacts
    from arlobot.validate.baseline import (
        BASELINE_NAME,
        BASELINE_README,
        DEFAULT_MARGIN,
        write_baseline,
    )
    from arlobot.validate.run import EXIT_OK, ValidateConfig, run_validation

    sim = find_sim_binary()
    if sim is None:
        print("error: no sim binary (set ARLOBOT_SIM or build build*/arlobot_sim)")
        return 1

    port = free_port()
    with tempfile.TemporaryDirectory(prefix="validate-baseline-") as td:
        nvm = Path(td) / "nvm.bin"
        proc = subprocess.Popen(
            [str(sim), "--tcp", f"127.0.0.1:{port}", "--nvm-file", str(nvm)],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        try:
            wait_for_port(port)
            time.sleep(0.25)  # sim single-client inter-session gap

            print(f"sim on port {port} ({sim}); capturing calibration …")
            rc = cli_main(
                [
                    "cal",
                    "capture",
                    "--port",
                    str(port),
                    "--yes",
                    "--dwell-ms",
                    CAL_DWELL_MS,
                ]
            )
            if rc != 0:
                print(f"error: cal capture exited {rc}")
                return 1
            time.sleep(0.25)

            print("running full validation profile set (metrics only) …")
            values: dict[str, float] = {}
            for run_no in (1, 2):
                # Two consecutive sessions: the second run's straight and
                # rotate profiles start from the first run's post-sweep
                # friction state, which is the noisiest context the CLI
                # sees in practice. Keeping the per-metric worst makes the
                # committed baseline context-robust instead of best-case.
                transport = TcpTransport.connect("127.0.0.1", port, 5.0)
                client = LinkClient(transport)
                with client:
                    client.hello()
                    result = run_validation(
                        client,
                        ValidateConfig(
                            profiles=("all",),
                            out_dir=Path(td) / f"run{run_no}",
                            baseline=None,
                        ),
                    )
                for line in (
                    artifacts.render_summary(result.summary)
                    if result.summary
                    else [result.message]
                ):
                    print(line)
                if result.exit_code != EXIT_OK or result.summary is None:
                    print(
                        f"error: validation exited {result.exit_code}: {result.message}"
                    )
                    return 1
                for prof in result.summary["profiles"]:
                    for key, m in prof["metrics"].items():
                        if m["measured"] is None:
                            print(f"error: {prof['name']}:{key} did not measure")
                            return 1
                        full = f"{prof['name']}:{key}"
                        values[full] = max(values.get(full, 0.0), m["measured"])
                time.sleep(0.25)  # sim single-client inter-session gap
        finally:
            proc.terminate()
            proc.wait(timeout=5)

    commit = git_head()
    write_baseline(BASELINE_DIR / BASELINE_NAME, values, source_commit=commit)
    readme = BASELINE_DIR / BASELINE_README
    readme.write_text(
        f"""# Validation threshold baseline

Generated measurements of the full `arlo validate run all` profile set
against the reference sim plant. The set is run twice per generation and
the per-metric worst (maximum) of the two runs is stored: the second
run's straight and rotate profiles start from the first run's post-sweep
friction state, which is the noisiest context the CLI sees, so the
baseline reflects worst-case sim variance rather than one lucky pass.
`baseline.json` holds the raw measured
values; pass thresholds are `max(value x margin, noise floor)` with the
uniform margin `{DEFAULT_MARGIN}` and per-metric floors documented in
`arlobot.validate.baseline`. Floors stop near-zero baseline values from
becoming impossible gates: the sim odometry wobbles by one encoder tick
(±0.079 deg) depending on tick phase, so a run that measures 0.0 heading
drift must not gate the next run at 0.0.

- Generator: `tools/gen_validate_baseline.py` (run via `tools/run.sh`)
- Source commit: `{commit}`
- Metric keys: `<profile>:<metric>`; sweep steps are numbered by
  staircase position (`step0`…`step6`), not cps value, so keys stay
  stable across boards with different calibration tables.
- Stall rows (`stepN_stall_frac`) are gated by the fixed stall fraction
  in `arlobot.validate.profiles`, not by these values.

Do not edit by hand: regenerate with the command above after any change
to the sim plant, PID defaults, or the metric definitions.
""",
        encoding="utf-8",
    )
    print(f"wrote {BASELINE_DIR / BASELINE_NAME} ({len(values)} metrics)")
    print(f"wrote {readme}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
