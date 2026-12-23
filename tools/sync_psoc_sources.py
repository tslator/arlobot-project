#!/usr/bin/env python3
"""sync_psoc_sources.py — manifest-driven PSoC source vendoring (D2).

Repo-plan-v0 §3.2 / §3.3 step 2 / §7 F1: the PSoC Creator project
(firmware/adapters/psoc5/firmware.cydsn, Windows-only) may reference only
the synced tree firmware/adapters/psoc5/src/, so Creator never reaches
outside the .cydsn neighborhood. This script maintains that tree:

  plain mode   copy sources into src/ per sync-manifest.json so src/
               exactly mirrors the manifest sources (adds, updates,
               deletes stray files). Idempotent: a second run changes
               nothing.
  --check      compare src/ against the manifest without writing; exit
               nonzero on ANY drift (missing / extra / modified files).
               This is CI gate step 2.

Manifest schema (firmware/adapters/psoc5/sync-manifest.json):

  { "version": 1,
    "copies": [ { "from": "<repo-root-relative dir>",
                  "to": "<repo-root-relative dir under psoc5/src>" }, ... ] }

Safety rules enforced on every manifest load (exit 2 on violation):
paths are repo-root-relative, contain no ``..`` segments, are not
absolute; every ``to`` resolves inside the manifest directory's ``src/``
(the "psoc5 neighborhood"); every ``from`` resolves inside the repo; and
destinations never overlap each other.

Hidden files and directories (any name starting with ``.``, e.g.
``.gitkeep``) are ignored on both sides of the comparison.

Exit codes: 0 = in sync / sync completed; 1 = drift found (--check);
2 = manifest or configuration error.

Dependencies: Python 3.10+ stdlib only.

Usage (from anywhere):
    tools/sync_psoc_sources.py [--check] [--manifest PATH] [--repo-root PATH]
"""

from __future__ import annotations

import argparse
import json
import shutil
import sys
from pathlib import Path

DEFAULT_REPO_ROOT = Path(__file__).resolve().parents[1]
DEFAULT_MANIFEST = Path("firmware/adapters/psoc5/sync-manifest.json")

EXIT_OK = 0
EXIT_DRIFT = 1
EXIT_CONFIG = 2


class ManifestError(Exception):
    """Manifest is malformed, unsafe (path escape), or points at nothing."""


def _is_hidden(rel: Path) -> bool:
    """True if any path component starts with '.' (e.g. .gitkeep, .deps)."""
    return any(part.startswith(".") for part in rel.parts)


def _clean_relpath(raw: object, field: str, repo_root: Path) -> Path:
    """Validate one manifest path field and resolve it under repo_root."""
    if not isinstance(raw, str) or not raw:
        raise ManifestError(f"manifest field '{field}' must be a non-empty string")
    candidate = Path(raw.replace("\\", "/"))
    if candidate.is_absolute():
        raise ManifestError(f"manifest path must be repo-relative: {raw!r}")
    if ".." in candidate.parts:
        raise ManifestError(f"manifest path must not contain '..': {raw!r}")
    resolved = (repo_root / candidate).resolve()
    root = repo_root.resolve()
    if resolved != root and root not in resolved.parents:
        raise ManifestError(f"manifest path escapes the repo: {raw!r}")
    return candidate


def load_manifest(manifest_path: Path, repo_root: Path) -> list[tuple[Path, Path]]:
    """Parse and validate the manifest; return (src_dir, dst_dir) pairs.

    Raises ManifestError on any schema violation, path escape, overlapping
    destination, or missing source directory.
    """
    try:
        data = json.loads(manifest_path.read_text(encoding="utf-8"))
    except FileNotFoundError as exc:
        raise ManifestError(f"manifest not found: {manifest_path}") from exc
    except json.JSONDecodeError as exc:
        raise ManifestError(
            f"manifest is not valid JSON: {manifest_path}: {exc}"
        ) from exc

    if not isinstance(data, dict) or not isinstance(data.get("copies"), list):
        raise ManifestError("manifest must be an object with a 'copies' list")

    # The psoc5 neighborhood: src/ is a sibling of the manifest file.
    src_root = (manifest_path.parent / "src").resolve()

    entries: list[tuple[Path, Path]] = []
    seen_dst: list[Path] = []
    for i, entry in enumerate(data["copies"]):
        if not isinstance(entry, dict):
            raise ManifestError(f"copies[{i}] must be an object")
        src_rel = _clean_relpath(entry.get("from"), f"copies[{i}].from", repo_root)
        dst_rel = _clean_relpath(entry.get("to"), f"copies[{i}].to", repo_root)
        src_dir = (repo_root / src_rel).resolve()
        dst_dir = (repo_root / dst_rel).resolve()
        if src_dir == repo_root.resolve() or repo_root.resolve() not in src_dir.parents:
            raise ManifestError(
                f"copies[{i}].from must name a directory inside the repo"
            )
        if src_root not in dst_dir.parents and dst_dir != src_root:
            raise ManifestError(
                f"copies[{i}].to must live inside {src_root} (the psoc5 src/ tree)"
            )
        if not src_dir.is_dir():
            raise ManifestError(f"copies[{i}].from is not a directory: {src_rel}")
        for other in seen_dst:
            if other == dst_dir or other in dst_dir.parents or dst_dir in other.parents:
                raise ManifestError(f"copies[{i}].to overlaps an earlier destination")
        seen_dst.append(dst_dir)
        entries.append((src_dir, dst_dir))

    if not entries:
        raise ManifestError("manifest declares no copies")
    return entries


def _walk_files(root: Path) -> dict[Path, Path]:
    """Map every non-hidden file under root to itself, keyed by relpath."""
    files: dict[Path, Path] = {}
    for path in sorted(root.rglob("*")):
        if not path.is_file():
            continue
        rel = path.relative_to(root)
        if _is_hidden(rel):
            continue
        files[rel] = path
    return files


def build_expected(
    entries: list[tuple[Path, Path]], src_root: Path
) -> dict[Path, Path]:
    """Map src/-relative destination paths to their source files.

    Key = path of the synced file relative to the psoc5 src/ root (i.e.
    the entry destination plus the file's path inside its source dir);
    value = the authoritative source file. Raises ManifestError if two
    sources would land on the same destination.
    """
    expected: dict[Path, Path] = {}
    for src_dir, dst_dir in entries:
        for rel, src_file in _walk_files(src_dir).items():
            dst_rel = (dst_dir / rel).relative_to(src_root)
            if dst_rel in expected:
                raise ManifestError(
                    f"two manifest sources map to the same file: src/{dst_rel}"
                )
            expected[dst_rel] = src_file
    return expected


def collect_actual(src_root: Path) -> dict[Path, Path]:
    """Map the current contents of the synced src/ tree, keyed relpath."""
    if not src_root.is_dir():
        return {}
    return _walk_files(src_root)


def _diff(
    expected: dict[Path, Path], actual: dict[Path, Path]
) -> dict[str, list[Path]]:
    """Classify drift into missing / extra / modified relpath lists."""
    missing = sorted(p for p in expected if p not in actual)
    extra = sorted(p for p in actual if p not in expected)
    modified = sorted(
        p
        for p, src in expected.items()
        if p in actual and src.read_bytes() != actual[p].read_bytes()
    )
    return {"missing": missing, "extra": extra, "modified": modified}


def _prune_empty_dirs(root: Path) -> None:
    """Remove empty directories under root (bottom-up), never root itself."""
    if not root.is_dir():
        return
    for path in sorted((p for p in root.rglob("*") if p.is_dir()), reverse=True):
        try:
            path.rmdir()
        except OSError:
            pass  # still contains hidden files or lost the race


def sync(entries: list[tuple[Path, Path]], src_root: Path) -> dict[str, list[Path]]:
    """Make src/ exactly mirror the manifest sources; return the actions."""
    expected = build_expected(entries, src_root)
    actual = collect_actual(src_root)
    drift = _diff(expected, actual)
    for rel in drift["missing"] + drift["modified"]:
        dst = src_root / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(expected[rel], dst)
    for rel in drift["extra"]:
        actual[rel].unlink()
    _prune_empty_dirs(src_root)
    return drift


def check(entries: list[tuple[Path, Path]], src_root: Path) -> dict[str, list[Path]]:
    """Return the drift classification without touching the tree."""
    return _diff(build_expected(entries, src_root), collect_actual(src_root))


def _report(drift: dict[str, list[Path]], verb: str) -> None:
    for kind in ("missing", "modified", "extra"):
        for rel in drift[kind]:
            print(f"{verb}: {kind}: src/{rel.as_posix()}")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Vendor firmware sources into the PSoC Creator src/ tree (D2)."
    )
    parser.add_argument(
        "--check",
        action="store_true",
        help="exit nonzero on any drift between src/ and the manifest (CI mode)",
    )
    parser.add_argument(
        "--manifest",
        type=Path,
        default=None,
        help="manifest path (default: <repo-root>/" + DEFAULT_MANIFEST.as_posix() + ")",
    )
    parser.add_argument(
        "--repo-root",
        type=Path,
        default=DEFAULT_REPO_ROOT,
        help="repository root (default: parent of tools/)",
    )
    args = parser.parse_args(argv)

    repo_root = args.repo_root.resolve()
    manifest_path = (args.manifest or repo_root / DEFAULT_MANIFEST).resolve()
    src_root = manifest_path.parent / "src"

    try:
        entries = load_manifest(manifest_path, repo_root)
    except ManifestError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return EXIT_CONFIG

    if args.check:
        drift = check(entries, src_root)
        total = sum(len(v) for v in drift.values())
        if total:
            _report(drift, "drift")
            print(f"sync-check FAILED: {total} drifted file(s) under {src_root}")
            return EXIT_DRIFT
        print("sync-check OK: src/ matches sync-manifest.json")
        return EXIT_OK

    drift = sync(entries, src_root)
    _report(drift, "sync")
    total = sum(len(v) for v in drift.values())
    print(f"sync complete: {total} file(s) changed under {src_root}")
    return EXIT_OK


if __name__ == "__main__":
    sys.exit(main())
