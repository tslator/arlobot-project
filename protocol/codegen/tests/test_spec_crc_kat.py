"""test_spec_crc_kat.py — the §1.4 CRC conformance gate must bite (bead
arlobot-24h1).

Before this gate, codegen only checked that the crc16 KAT keys were present,
so a typo such as init: 0x0000 propagated self-consistently into both
codecs and every golden vector — the regen-diff and codec self-check gates
stayed green despite a protocol-breaking change. These tests pin the two
layers that now catch it:

  * spec.load_spec recomputes the KAT from the spec's own parameters and
    raises SpecError on mismatch (so codegen and check_codegen fail);
  * audit_spec.py grounds every §1.4 pinned value (parameters, KAT input,
    KAT expected) against the frozen doc, closing the double-tamper hole
    where parameters and expected value are edited together.

protocol/codegen/ is not an importable package for audit_spec.py (it sits
beside src/), so the auditor is loaded from its file path with importlib,
like test_check_codegen.py does for tools/check_codegen.py.

Run from the repo root: pytest protocol/codegen/tests/
Deps: stdlib + PyYAML (via arlobot_codegen).
"""

from __future__ import annotations

import importlib.util
import shutil
from pathlib import Path
from types import ModuleType

import pytest
from arlobot_codegen.__main__ import main as codegen_main
from arlobot_codegen.spec import SpecError, crc16_reference, load_spec

REPO_ROOT = Path(__file__).resolve().parents[3]
SPEC_PATH = REPO_ROOT / "protocol" / "spec.yaml"


def _load_auditor() -> ModuleType:
    """Load protocol/codegen/audit_spec.py as a module."""
    path = REPO_ROOT / "protocol" / "codegen" / "audit_spec.py"
    spec = importlib.util.spec_from_file_location("audit_spec", path)
    assert spec is not None and spec.loader is not None
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def _tampered_spec(tmp_path: Path, old: str, new: str) -> Path:
    """Copy of the real spec.yaml with one exact string replaced."""
    text = SPEC_PATH.read_text(encoding="utf-8")
    assert text.count(old) == 1, f"fixture drift: {old!r} not unique in spec"
    path = tmp_path / "spec.yaml"
    path.write_text(text.replace(old, new), encoding="utf-8")
    return path


def test_crc16_reference_reproduces_frozen_kat():
    """The independent bitwise reference computes CCITT-FALSE correctly."""
    assert (
        crc16_reference(
            width=16,
            poly=0x1021,
            init=0xFFFF,
            refin=False,
            refout=False,
            xorout=0x0000,
            data=b"123456789",
        )
        == 0x29B1
    )


def test_pristine_spec_passes_kat_gate():
    spec = load_spec(SPEC_PATH)
    assert int(spec.crc16["known_answer_test"]["expected"]) == 0x29B1


# Each tampered value alone breaks the KAT: the recomputed CRC no longer
# matches the spec's expected 0x29B1 (or vice versa). The XModem init and
# the 0x1D0F expected are exactly what §1.4 forbids / its KAT value.
TAMPERINGS = [
    ("init: 0xFFFF", "init: 0x0000"),
    ("poly: 0x1021", "poly: 0x8005"),
    ("xorout: 0x0000", "xorout: 0xFFFF"),
    ("expected: 0x29B1", "expected: 0x1D0F"),
]


@pytest.mark.parametrize("old,new", TAMPERINGS)
def test_tampered_crc_params_fail_load(tmp_path, old, new):
    path = _tampered_spec(tmp_path, old, new)
    with pytest.raises(SpecError, match="known_answer_test"):
        load_spec(path)


@pytest.mark.parametrize("old,new", TAMPERINGS)
def test_tampered_crc_params_fail_codegen(tmp_path, old, new):
    """Generation itself must fail, not just validation (bead AC)."""
    root = tmp_path / "repo"
    (root / "protocol").mkdir(parents=True)
    shutil.copyfile(_tampered_spec(tmp_path, old, new), root / "protocol" / "spec.yaml")
    assert codegen_main([str(root)]) == 1


@pytest.mark.parametrize("old,new", TAMPERINGS)
def test_tampered_crc_params_fail_audit(tmp_path, old, new):
    auditor = _load_auditor()
    path = _tampered_spec(tmp_path, old, new)
    assert auditor.main(["--spec", str(path)]) == 1


def test_double_tampered_spec_fails_audit(tmp_path):
    """Parameters and expected edited consistently: spec.py's self-check is
    satisfied, but the doc grounding in audit_spec.py must still fail."""
    text = SPEC_PATH.read_text(encoding="utf-8")
    text = text.replace("init: 0xFFFF", "init: 0x0000").replace(
        "expected: 0x29B1", "expected: 0x1D0F"
    )
    path = tmp_path / "spec.yaml"
    path.write_text(text, encoding="utf-8")
    auditor = _load_auditor()
    assert auditor.main(["--spec", str(path)]) == 1


def test_pristine_spec_passes_audit():
    auditor = _load_auditor()
    assert auditor.main(["--spec", str(SPEC_PATH)]) == 0
