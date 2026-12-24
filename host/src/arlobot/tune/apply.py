"""apply.py — guarded gain apply + snapshot rollback (X1 design (e)).

Two-gated by design: the operator reviewed the proposal via
``arlo tune report`` (the file exists) AND passed ``--confirm``. The
proposal file is the only input — apply never re-fits, so what was
reviewed is exactly what is written (design (d)). Out-of-bounds
proposals are refused with the board-rejection exit class (4) before
any CFG_SET touches the link.
"""

from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path

from arlobot.gen import codec

from . import artifacts

EXIT_OK = 0
EXIT_ABORT = 3
EXIT_REJECTED = 4
EXIT_PRECONDITION = 5

# wheel → (kp key, ki key, kd key) and the snapshot names of the same.
_WHEEL_KEYS = {
    "left": (
        codec.ConfigKeyId.PID_KP_L,
        codec.ConfigKeyId.PID_KI_L,
        codec.ConfigKeyId.PID_KD_L,
    ),
    "right": (
        codec.ConfigKeyId.PID_KP_R,
        codec.ConfigKeyId.PID_KI_R,
        codec.ConfigKeyId.PID_KD_R,
    ),
}
_GAIN_NAMES = {
    "left": ("pid.kp_l", "pid.ki_l", "pid.kd_l"),
    "right": ("pid.kp_r", "pid.ki_r", "pid.kd_r"),
}


class ApplyRefusal(Exception):
    """Refused before touching the link (bounds, missing files) → exit 4/5."""


@dataclass
class ApplyResult:
    exit_code: int
    message: str


def _cfg_get(client, key: int) -> float:
    result = client.command(
        int(codec.MsgId.CFG_GET), codec.cfg_get_encode(codec.CfgGetFields(key=key))
    )
    if not result.ok:
        raise ApplyRefusal(f"CFG_GET {key:#06x} NACKed (err {result.nack_code})")
    for source in (0.001, 0.5):
        for f in client.poll(source):
            if f.msg_id == int(codec.MsgId.CFG_SNAPSHOT):
                snap = codec.cfg_snapshot_decode(f.body)
                if snap.key == key:
                    return snap.value
    raise ApplyRefusal(f"CFG_GET {key:#06x} returned no snapshot")


def _cfg_set(client, key: int, value: float) -> None:
    result = client.command(
        int(codec.MsgId.CFG_SET),
        codec.cfg_set_encode(codec.CfgSetFields(key=key, value=value)),
    )
    if not result.ok:
        raise ApplyRefusal(
            f"CFG_SET {key:#06x}={value} NACKed (err {result.nack_code})"
        )


def _write_gains(client, values: dict[str, float]) -> dict[str, float]:
    """CFG_SET the six gains live, then read every one back; returns the
    readback map (apply.json audit content). Raises on any NACK or
    readback mismatch (partial writes stay live — reported verbatim)."""
    applied: dict[str, float] = {}
    for wheel, (kp_k, ki_k, kd_k) in _WHEEL_KEYS.items():
        names = _GAIN_NAMES[wheel]
        for key, name in zip((kp_k, ki_k, kd_k), names):
            _cfg_set(client, int(key), values[name])
    readback: dict[str, float] = {}
    for wheel, (kp_k, ki_k, kd_k) in _WHEEL_KEYS.items():
        names = _GAIN_NAMES[wheel]
        for key, name in zip((kp_k, ki_k, kd_k), names):
            back = _cfg_get(client, int(key))
            if abs(back - values[name]) > 1e-6:
                raise ApplyRefusal(
                    f"readback mismatch {name}: wrote {values[name]}, read {back}"
                )
            readback[name] = back
    applied.update(readback)
    return applied


def apply_proposal(client, run_dir: Path, *, save: bool, confirm: bool) -> ApplyResult:
    """CFG_SET the proposal's six gains (live); ``--save`` persists with
    CFG_SAVE. Refuses (exit 4) on any out-of-bounds proposal (design (e))."""
    if not confirm:
        return ApplyResult(
            EXIT_PRECONDITION, "apply needs --confirm (proposal reviewed and confirmed)"
        )
    proposal_path = run_dir / artifacts.PROPOSAL_NAME
    if not proposal_path.exists():
        return ApplyResult(
            EXIT_PRECONDITION, f"no proposal.json in {run_dir} (run tune capture first)"
        )
    proposal = artifacts.read_json(proposal_path)
    if proposal.get("schema") != artifacts.PROPOSAL_SCHEMA:
        return ApplyResult(EXIT_PRECONDITION, "proposal.json schema not recognised")
    values = _proposal_values(proposal)
    if values is None:
        return ApplyResult(
            EXIT_REJECTED,
            "proposal contains out-of-bounds gains — apply refused (see tune report)",
        )
    try:
        readback = _write_gains(client, values)
        if save:
            result = client.command(
                int(codec.MsgId.CFG_SAVE),
                codec.cfg_save_encode(codec.CfgSaveFields(magic=codec.CFG_SAVE_MAGIC)),
            )
            if not result.ok:
                return ApplyResult(
                    EXIT_REJECTED, f"CFG_SAVE NACKed (err {result.nack_code})"
                )
    except ApplyRefusal as exc:
        return ApplyResult(EXIT_REJECTED, str(exc))
    artifacts.write_json(
        run_dir / artifacts.APPLY_NAME,
        {
            "schema": artifacts.APPLY_SCHEMA,
            "mode": "proposal",
            "utc": artifacts.utc_stamp(),
            "proposal_sha256": artifacts.sha256_file(proposal_path),
            "applied": readback,
            "saved": save,
        },
    )
    return ApplyResult(
        EXIT_OK,
        f"gains applied live{' and saved' if save else ' (not persisted — no --save)'}",
    )


def rollback_from_snapshot(client, run_dir: Path, *, confirm: bool) -> ApplyResult:
    """CFG_SET the capture header's snapshot gains back (design (e)
    rollback path). The snapshot is the pre-capture store state."""
    if not confirm:
        return ApplyResult(EXIT_PRECONDITION, "rollback needs --confirm")
    try:
        header = artifacts.load_capture_header(run_dir)
    except (OSError, ValueError) as exc:
        return ApplyResult(EXIT_PRECONDITION, f"cannot read capture header: {exc}")
    snap = header.get("config_snapshot")
    if not isinstance(snap, dict):
        return ApplyResult(EXIT_PRECONDITION, "capture header has no config snapshot")
    names = [n for pair in _GAIN_NAMES.values() for n in pair]
    missing = [n for n in names if n not in snap]
    if missing:
        return ApplyResult(
            EXIT_PRECONDITION, f"snapshot missing gain keys: {', '.join(missing)}"
        )
    values = {n: float(snap[n]) for n in names}
    try:
        readback = _write_gains(client, values)
    except ApplyRefusal as exc:
        return ApplyResult(EXIT_REJECTED, str(exc))
    artifacts.write_json(
        run_dir / artifacts.APPLY_NAME,
        {
            "schema": artifacts.APPLY_SCHEMA,
            "mode": "rollback",
            "utc": artifacts.utc_stamp(),
            "source": artifacts.CAPTURE_NAME,
            "applied": readback,
            "saved": False,
        },
    )
    return ApplyResult(
        EXIT_OK, "gains rolled back to capture snapshot (live, not saved)"
    )


def _proposal_values(proposal: dict) -> dict[str, float] | None:
    """Flatten the proposal to {config-name: value}; None when any wheel's
    proposal is out of bounds (the capture already ran the bounds check;
    re-check the arithmetic here so a hand-edited file cannot slip
    through)."""
    from .fit import GAIN_BOUNDS

    lo, hi = GAIN_BOUNDS
    values: dict[str, float] = {}
    for wheel, data in proposal.get("wheels", {}).items():
        p = data["proposal"]
        names = dict(zip(("kp", "ki", "kd"), _GAIN_NAMES[wheel]))
        for term in ("kp", "ki", "kd"):
            v = float(p[term])
            if not lo <= v <= hi:
                return None
            values[names[term]] = v
    if not values:
        return None
    return values
