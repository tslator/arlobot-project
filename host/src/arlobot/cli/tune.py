"""``arlo tune`` — CLI glue over :mod:`arlobot.tune` (X1 design (c)).

``capture`` and ``apply`` run on the already-HELLO-gated client like the
cal verb; ``report`` is offline (reads a run dir, opens no link), so
``cli.main`` dispatches it before connecting.
"""

from __future__ import annotations

from pathlib import Path

from arlobot.link import LinkClient
from arlobot.tune import artifacts
from arlobot.tune.apply import apply_proposal, rollback_from_snapshot
from arlobot.tune.run import EXIT_PRECONDITION, CaptureConfig, run_capture


def capture(
    client: LinkClient,
    step: float,
    wheel: str,
    settle: float,
    record: float,
    out: str | None,
    assume_yes: bool,
) -> int:
    """Run one capture session; returns the frozen exit class (0/3/4/5)."""
    if step <= 0.0:
        print(f"arlo: error: --step must be positive, got {step}")
        return EXIT_PRECONDITION
    if settle < 0.0 or record <= 0.0:
        print("arlo: error: --settle must be >= 0 and --record > 0")
        return EXIT_PRECONDITION
    config = CaptureConfig(
        step_mps=step,
        settle_s=settle,
        record_s=record,
        wheel=wheel,
        out_dir=Path(out) if out else None,
        assume_yes=assume_yes,
    )
    result = run_capture(client, config)
    print(result.message)
    return result.exit_code


def report(run_dir: str) -> int:
    """Print a run dir's fit, proposal, and apply audit (offline)."""
    run = Path(run_dir)
    proposal_path = run / artifacts.PROPOSAL_NAME
    if not proposal_path.exists():
        print(f"arlo: error: no {artifacts.PROPOSAL_NAME} in {run_dir}")
        return EXIT_PRECONDITION
    proposal = artifacts.read_json(proposal_path)
    print(f"tune report: {run_dir}")
    print(
        f"  board 0x{proposal.get('board_id', 0):08x}  generated {proposal.get('generated_utc')}"
        f"  wheel {proposal.get('wheel')}"
    )
    step = proposal.get("step", {})
    print(f"  step v={step.get('v_m_s')} m/s w={step.get('w_rad_s')} rad/s")
    for wheel, data in proposal.get("wheels", {}).items():
        f, p, cur = data["fit"], data["proposal"], data["current_gains"]
        print(f"  {wheel}:")
        print(
            f"    fit: K={f['K_mps_per_us']:.6f} m/s/us tau={f['tau_s'] * 1000:.1f} ms"
            f" theta={f['theta_s'] * 1000:.1f} ms rms={f['rms_error_mps']:.4f} m/s"
            f" (n={f['n_samples']} @ {1.0 / f['sample_dt_s']:.0f} Hz)"
        )
        print(
            f"    current: kp={cur['kp']:.3f} ki={cur['ki']:.3f} kd={cur['kd']:.3f}"
            f"   IAE={data['iae_mps_s']:.4f} m/s*s"
        )
        flag = "" if p["in_bounds"] else "   [OUT OF BOUNDS [0,100] — apply refuses]"
        clamped = " (theta clamped to one sample)" if p["theta_clamped"] else ""
        print(
            f"    proposed: kp={p['kp']:.3f} ki={p['ki']:.3f} kd={p['kd']:.3f}"
            f" Ti={p['ti_s']:.3f} s{clamped}{flag}"
        )
    apply_path = run / artifacts.APPLY_NAME
    if apply_path.exists():
        audit = artifacts.read_json(apply_path)
        print(
            f"  applied {audit.get('utc')} (mode {audit.get('mode')}, saved={audit.get('saved')})"
        )
        for name, value in sorted(audit.get("applied", {}).items()):
            print(f"    {name} = {value}")
    else:
        print("  not applied yet (arlo tune apply RUN_DIR --confirm [--save])")
    return 0


def apply(
    client: LinkClient, run_dir: str, *, confirm: bool, save: bool, rollback: bool
) -> int:
    """Apply a proposal or roll back to the capture snapshot."""
    run = Path(run_dir)
    if rollback:
        result = rollback_from_snapshot(client, run, confirm=confirm)
    else:
        result = apply_proposal(client, run, save=save, confirm=confirm)
    print(result.message)
    return result.exit_code


# Exit-class mapping symmetry with the cal verb: capture/apply return the
# frozen classes directly.
__all__ = ["apply", "capture", "report"]
