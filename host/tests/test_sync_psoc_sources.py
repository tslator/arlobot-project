"""Tests for the PSoC source sync (bead arlobot-v1o.1, repo-plan §3.2/D2).

Covers tools/sync_psoc_sources.py (manifest copy, idempotence, --check
drift detection, manifest path-safety) and the firmware.cydsn scaffold
rule that Creator project files reference only the synced src/ tree —
verified by parsing the project XML, since Creator itself is Windows-only.
"""

from __future__ import annotations

import json
import subprocess
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

import pytest

REPO_ROOT = Path(__file__).resolve().parents[2]
SCRIPT = REPO_ROOT / "tools" / "sync_psoc_sources.py"
PSOC5 = REPO_ROOT / "firmware" / "adapters" / "psoc5"
CYDSN = PSOC5 / "firmware.cydsn"

MANIFEST_COPIES = [
    {"from": "firmware/core", "to": "firmware/adapters/psoc5/src/core"},
    {"from": "firmware/ports", "to": "firmware/adapters/psoc5/src/ports"},
    {"from": "firmware/gen", "to": "firmware/adapters/psoc5/src/gen"},
    {
        "from": "firmware/adapters/psoc5/adapters",
        "to": "firmware/adapters/psoc5/src/adapters",
    },
]


def run_script(*argv: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [sys.executable, str(SCRIPT), *argv],
        capture_output=True,
        text=True,
        check=False,
    )


def write_manifest(root: Path, copies: list[dict[str, str]]) -> Path:
    path = root / "firmware/adapters/psoc5/sync-manifest.json"
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps({"version": 1, "copies": copies}), encoding="utf-8")
    return path


def snapshot(root: Path) -> dict[str, bytes]:
    return {
        str(p.relative_to(root)): p.read_bytes()
        for p in sorted(root.rglob("*"))
        if p.is_file()
    }


@pytest.fixture
def fake_repo(tmp_path: Path) -> Path:
    """Minimal repo clone with one file per synced tree."""
    files = {
        "firmware/core/a.c": "int a(void) { return 1; }\n",
        "firmware/ports/p.h": "/* port */\n",
        "firmware/gen/g.c": "int g(void) { return 2; }\n",
        "firmware/adapters/psoc5/adapters/m.c": "int m(void) { return 3; }\n",
    }
    for rel, text in files.items():
        path = tmp_path / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")
    write_manifest(tmp_path, MANIFEST_COPIES)
    return tmp_path


def fake_args(root: Path) -> list[str]:
    return [
        "--repo-root",
        str(root),
        "--manifest",
        str(root / "firmware/adapters/psoc5/sync-manifest.json"),
    ]


# --- sync semantics on a throwaway repo ---------------------------------------


def test_sync_creates_expected_tree(fake_repo: Path) -> None:
    proc = run_script(*fake_args(fake_repo))
    assert proc.returncode == 0, proc.stdout + proc.stderr
    src = fake_repo / "firmware/adapters/psoc5/src"
    assert (src / "core/a.c").read_text(encoding="utf-8").startswith("int a")
    assert (src / "ports/p.h").is_file()
    assert (src / "gen/g.c").is_file()
    assert (src / "adapters/m.c").is_file()


def test_sync_is_idempotent(fake_repo: Path) -> None:
    first = run_script(*fake_args(fake_repo))
    assert first.returncode == 0
    after_first = snapshot(fake_repo)
    second = run_script(*fake_args(fake_repo))
    assert second.returncode == 0
    assert "0 file(s) changed" in second.stdout
    assert snapshot(fake_repo) == after_first


def test_check_passes_after_sync(fake_repo: Path) -> None:
    assert run_script(*fake_args(fake_repo)).returncode == 0
    proc = run_script("--check", *fake_args(fake_repo))
    assert proc.returncode == 0
    assert "sync-check OK" in proc.stdout


def test_check_fails_before_first_sync(fake_repo: Path) -> None:
    proc = run_script("--check", *fake_args(fake_repo))
    assert proc.returncode == 1
    assert "missing" in proc.stdout


def test_check_fails_on_modified_file(fake_repo: Path) -> None:
    run_script(*fake_args(fake_repo))
    victim = fake_repo / "firmware/adapters/psoc5/src/core/a.c"
    victim.write_text("// hand-edited\n", encoding="utf-8")
    proc = run_script("--check", *fake_args(fake_repo))
    assert proc.returncode == 1
    assert "modified: src/core/a.c" in proc.stdout


def test_check_fails_on_missing_file(fake_repo: Path) -> None:
    run_script(*fake_args(fake_repo))
    (fake_repo / "firmware/adapters/psoc5/src/gen/g.c").unlink()
    proc = run_script("--check", *fake_args(fake_repo))
    assert proc.returncode == 1
    assert "missing: src/gen/g.c" in proc.stdout


def test_check_fails_on_extra_file(fake_repo: Path) -> None:
    run_script(*fake_args(fake_repo))
    stray = fake_repo / "firmware/adapters/psoc5/src/stray.c"
    stray.write_text("// stray\n", encoding="utf-8")
    proc = run_script("--check", *fake_args(fake_repo))
    assert proc.returncode == 1
    assert "extra: src/stray.c" in proc.stdout


def test_sync_repairs_all_drift_kinds(fake_repo: Path) -> None:
    run_script(*fake_args(fake_repo))
    src = fake_repo / "firmware/adapters/psoc5/src"
    (src / "core/a.c").write_text("// tampered\n", encoding="utf-8")
    (src / "gen/g.c").unlink()
    (src / "stray.c").write_text("// stray\n", encoding="utf-8")
    assert run_script("--check", *fake_args(fake_repo)).returncode == 1
    assert run_script(*fake_args(fake_repo)).returncode == 0
    assert run_script("--check", *fake_args(fake_repo)).returncode == 0
    assert not (src / "stray.c").exists()


def test_hidden_files_are_never_synced(fake_repo: Path) -> None:
    (fake_repo / "firmware/core/.gitkeep").write_text("x", encoding="utf-8")
    src = fake_repo / "firmware/adapters/psoc5/src"
    src.mkdir(parents=True)
    (src / ".gitkeep").write_text("", encoding="utf-8")
    assert run_script(*fake_args(fake_repo)).returncode == 0
    # source-side hidden files are not copied; dest-side hidden files
    # (e.g. the committed src/.gitkeep) are not counted as drift.
    assert not (src / "core/.gitkeep").exists()
    assert run_script("--check", *fake_args(fake_repo)).returncode == 0


# --- manifest path safety ------------------------------------------------------


def test_manifest_rejects_parent_escape(fake_repo: Path) -> None:
    write_manifest(
        fake_repo, [{"from": "../../outside", "to": "firmware/adapters/psoc5/src/x"}]
    )
    proc = run_script(*fake_args(fake_repo))
    assert proc.returncode == 2
    assert "error:" in proc.stderr


def test_manifest_rejects_absolute_paths(fake_repo: Path) -> None:
    write_manifest(fake_repo, [{"from": "/etc", "to": "firmware/adapters/psoc5/src/x"}])
    proc = run_script(*fake_args(fake_repo))
    assert proc.returncode == 2


def test_manifest_rejects_dest_outside_src_neighborhood(fake_repo: Path) -> None:
    write_manifest(
        fake_repo,
        [{"from": "firmware/core", "to": "firmware/adapters/psoc5/notsrc/x"}],
    )
    proc = run_script(*fake_args(fake_repo))
    assert proc.returncode == 2
    assert "src/" in proc.stderr


def test_manifest_rejects_overlapping_destinations(fake_repo: Path) -> None:
    write_manifest(
        fake_repo,
        [
            {"from": "firmware/core", "to": "firmware/adapters/psoc5/src"},
            {"from": "firmware/gen", "to": "firmware/adapters/psoc5/src/gen"},
        ],
    )
    proc = run_script(*fake_args(fake_repo))
    assert proc.returncode == 2


def test_manifest_rejects_missing_source(fake_repo: Path) -> None:
    write_manifest(
        fake_repo,
        [{"from": "firmware/nope", "to": "firmware/adapters/psoc5/src/nope"}],
    )
    proc = run_script(*fake_args(fake_repo))
    assert proc.returncode == 2


# --- the real repo: committed src/ and manifest hygiene ------------------------


def test_repo_sync_check_green() -> None:
    """CI step 2 contract: --check is green on the committed tree."""
    proc = run_script("--check")
    assert proc.returncode == 0, proc.stdout + proc.stderr


def test_repo_manifest_paths_stay_in_psoc5_neighborhood() -> None:
    data = json.loads((PSOC5 / "sync-manifest.json").read_text(encoding="utf-8"))
    for entry in data["copies"]:
        for field in ("from", "to"):
            parts = Path(entry[field]).parts
            assert not Path(entry[field]).is_absolute(), entry
            assert ".." not in parts, entry
        assert Path(entry["to"]).is_relative_to("firmware/adapters/psoc5/src"), entry
        src_dir = REPO_ROOT / entry["from"]
        assert src_dir.is_dir(), entry


def test_repo_src_contains_expected_roots() -> None:
    src = PSOC5 / "src"
    for root in ("core", "ports", "gen", "adapters"):
        assert (src / root).is_dir(), root
    assert (src / "adapters/psoc_main.c").is_file()


# --- .cydsn scaffold: references only the synced src/ tree ----------------------


def _path_tokens(root: ET.Element) -> list[str]:
    """Every attribute/text value that looks like a filesystem path."""
    tokens: list[str] = []
    for elem in root.iter():
        values = [elem.text or "", *elem.attrib.values()]
        for value in values:
            for token in value.split(";"):
                token = token.strip()
                if ("\\" in token or "/" in token) and not token.startswith("http"):
                    tokens.append(token)
    return tokens


def test_cydsn_project_files_exist_and_parse() -> None:
    for name in ("firmware.cyprj", "firmware.cydwr"):
        path = CYDSN / name
        assert path.is_file(), name
        ET.parse(path)  # raises on malformed XML


def test_cydsn_references_only_synced_src() -> None:
    """The §3.2 hard rule, checked without Creator.

    Every path token in every project file must resolve inside
    firmware/adapters/psoc5/src/ — Creator never reaches outside the
    .cydsn neighborhood, and never into firmware/core|ports|gen or
    adapters/ directly.
    """
    src_root = (PSOC5 / "src").resolve()
    project_files = [p for p in CYDSN.iterdir() if p.suffix in {".cyprj", ".cydwr"}]
    assert project_files
    found = 0
    for path in project_files:
        for token in _path_tokens(ET.parse(path).getroot()):
            normalized = Path(token.replace("\\", "/"))
            # Wildcard patterns (e.g. ..\src\*.c) gate on their directory.
            if "*" in token:
                normalized = normalized.parent
            resolved = (path.parent / normalized).resolve()
            assert (
                resolved == src_root or src_root in resolved.parents
            ), f"{path.name}: {token!r} resolves outside src/"
            found += 1
    assert found > 0, "no path references found in the project files"
