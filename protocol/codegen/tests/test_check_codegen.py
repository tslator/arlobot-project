"""test_check_codegen.py — the regen-diff checker gates obsolete files too.

tools/check_codegen.py compares every generator-produced file against the
working tree (missing-file / byte-diff) and asserts double-run determinism,
but a stale extra file committed inside a declared multi-file output set
(protocol/vectors/) must also fail the gate, while files outside every
declared output set stay unmanaged and must never be flagged. These tests
run the checker against a fully generated fixture repo in tmp_path (the
real tree is never touched).

tools/ is not an importable package, so the checker module is loaded from
its file path with importlib.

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

REPO_ROOT = Path(__file__).resolve().parents[3]


def _load_checker() -> ModuleType:
    """Load tools/check_codegen.py as a module (tools/ is not a package)."""
    path = REPO_ROOT / "tools" / "check_codegen.py"
    spec = importlib.util.spec_from_file_location("check_codegen", path)
    assert spec is not None and spec.loader is not None
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def _generated_repo(tmp_path: Path) -> Path:
    """Fixture repo: spec.yaml copy + every declared output fully generated."""
    root = tmp_path / "repo"
    (root / "protocol").mkdir(parents=True)
    shutil.copyfile(
        REPO_ROOT / "protocol" / "spec.yaml", root / "protocol" / "spec.yaml"
    )
    assert codegen_main([str(root)]) == 0
    return root


def test_clean_generated_set_passes(tmp_path: Path) -> None:
    root = _generated_repo(tmp_path)
    assert _load_checker().main(["--repo-root", str(root)]) == 0


def test_extra_obsolete_file_in_vectors_fails(
    tmp_path: Path, capsys: pytest.CaptureFixture[str]
) -> None:
    root = _generated_repo(tmp_path)
    obsolete = root / "protocol" / "vectors" / "obsolete_gone.json"
    obsolete.write_text("{}\n", encoding="utf-8")
    status = _load_checker().main(["--repo-root", str(root)])
    assert status != 0
    err = capsys.readouterr().err
    assert "protocol/vectors/obsolete_gone.json" in err
    assert "OBSOLETE" in err


def test_unmanaged_file_outside_output_sets_passes(tmp_path: Path) -> None:
    root = _generated_repo(tmp_path)
    notes = root / "notes"
    notes.mkdir()
    (notes / "readme.md").write_text("hand-written notes\n", encoding="utf-8")
    assert _load_checker().main(["--repo-root", str(root)]) == 0


def test_gitkeep_inside_vectors_passes(tmp_path: Path) -> None:
    # The real repo keeps protocol/vectors/ tracked with a .gitkeep; a
    # hidden placeholder is unmanaged metadata, not an obsolete vector.
    root = _generated_repo(tmp_path)
    (root / "protocol" / "vectors" / ".gitkeep").touch()
    assert _load_checker().main(["--repo-root", str(root)]) == 0


def test_missing_vector_file_fails(
    tmp_path: Path, capsys: pytest.CaptureFixture[str]
) -> None:
    root = _generated_repo(tmp_path)
    victim = min((root / "protocol" / "vectors").glob("*.json"))
    victim.unlink()
    status = _load_checker().main(["--repo-root", str(root)])
    assert status != 0
    assert victim.name in capsys.readouterr().err


def test_byte_edited_vector_fails(
    tmp_path: Path, capsys: pytest.CaptureFixture[str]
) -> None:
    root = _generated_repo(tmp_path)
    victim = min((root / "protocol" / "vectors").glob("*.json"))
    victim.write_bytes(victim.read_bytes() + b"\n")
    status = _load_checker().main(["--repo-root", str(root)])
    assert status != 0
    err = capsys.readouterr().err
    assert f"{victim.relative_to(root)}: OUT OF SYNC" in err
