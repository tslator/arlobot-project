"""test_psoc_source_roots.py — PSoC Creator source-root policy + parity gate
(bead arlobot-9r6.3, repo-plan §3.2 as amended by C20 / ADR-0043).

Replaces the retired sync-check (`tools/sync_psoc_sources.py --check`, D2 /
ADR-0002). Under the source-root design the Creator project references the
canonical firmware trees in place, so instead of verifying a vendored copy
this gate verifies the references themselves:

1. Path policy: every file reference (`persistent=` token) and every C/C++
   include directory in `firmware.cyprj` is relative, repo-resident, and
   resolves inside one of the four canonical source roots
   (`firmware/core`, `firmware/ports`, `firmware/gen`,
   `firmware/adapters/psoc5/adapters`) — or is Creator-managed content
   inside the `.cydsn` (Generated_Source/, TopDesign/, the `.cydwr`,
   `cyapicallbacks.h`, nested project files) or a `${CyRoot}` library
   reference (Creator's own install variable, not a per-machine path).
   No absolute paths, no drive-letter paths, no paths escaping the repo.
2. Existence: every repo-resident reference resolves to a file on disk —
   a stale `.cyprj` item pointing at a deleted source is exactly the drift
   the retired sync tree used to hide.
3. Source-set parity: the `.c` files the `.cyprj` references under
   `core`/`gen` equal the set CMake compiles into `arlobot_core`, and the
   production `.c` files under the adapter directory match the set on
   disk there; explicitly optional bench sources may be omitted. Creator
   and the host build must see identical core sources.
4. `.cydwr` hygiene: the Creator wiring document carries no absolute or
   drive-letter paths.

Negative fixtures pin that absolute paths and escaping roots FAIL the
checks, so the gate cannot be silently weakened by a future `.cyprj` edit.
"""

from __future__ import annotations

import posixpath
import re
from dataclasses import dataclass, field
from pathlib import Path

import pytest

REPO_ROOT = Path(__file__).resolve().parents[2]
FIRMWARE = REPO_ROOT / "firmware"
CYDSN = FIRMWARE / "adapters" / "psoc5" / "firmware.cydsn"
CYPRJ = CYDSN / "firmware.cyprj"
CYDWR = CYDSN / "firmware.cydwr"
CMAKELISTS = FIRMWARE / "CMakeLists.txt"

# Canonical source roots (repo-relative) -> the same roots expressed
# `.cydsn`-relative, i.e. normalized persistent= tokens must fall under one
# of these prefixes.
CANONICAL_ROOTS: dict[str, str] = {
    "firmware/core": "firmware/core",
    "firmware/ports": "firmware/ports",
    "firmware/gen": "firmware/gen",
    "firmware/adapters/psoc5/adapters": "firmware/adapters/psoc5/adapters",
}

# The timing harness is added to Creator only when the bench is enabled.
OPTIONAL_ADAPTER_SOURCES = {
    "firmware/adapters/psoc5/adapters/sincos_bench.c",
}

# Creator-managed references, `.cydsn`-relative, that are not user sources.
# `cyapicallbacks.h` is the single whitelisted user-editable file at the
# `.cydsn` root (Creator owns its generation; see the psoc5 README).
CREATOR_MANAGED_DIRS = ("generated_source", "topdesign", "codegentemp")
CREATOR_MANAGED_FILES = (
    "cyapicallbacks.h",
    "firmware.cydwr",
    "firmware.cydsn/firmware.cyprj",
)


def _normalize(token: str) -> str:
    """Backslash-safe posix normalization of a `.cydsn`-relative token."""
    return posixpath.normpath(token.replace("\\", "/")).lower()


def _is_absolute(token: str) -> bool:
    t = token.replace("\\", "/")
    return bool(re.match(r"^[a-zA-Z]:", t)) or t.startswith("/")


def _under(path: str, root: str) -> bool:
    """True if normalized posix `path` is strictly under directory `root`."""
    rel = posixpath.relpath(path, root)
    return not rel.startswith("..") and rel != "."


@dataclass
class PathPolicyResult:
    """Violations found in one reference set (empty list = policy holds)."""

    violations: list[str] = field(default_factory=list)


def check_path_policy(cydsn_dir: Path, tokens: list[str]) -> list[str]:
    """Validate `.cydsn`-relative reference tokens against the policy.

    Empty tokens are ignored: Creator emits `persistent=""` on items that
    carry no file reference (e.g. the `cyapicallbacks.h` hook entry), which
    is not a path and not a violation. Existence is checked only when
    `cydsn_dir` is the real project tree (the negative fixtures run
    against a synthetic token set).
    """
    violations: list[str] = []
    check_existence = cydsn_dir == CYDSN
    for token in tokens:
        if not token:
            continue
        if _is_absolute(token):
            violations.append(f"absolute or drive-letter path: {token!r}")
            continue
        norm = _normalize(token)
        if norm == "${cyroot}" or norm.startswith("${cyroot}/"):
            # Creator install-library reference (e.g. CyAnnotationLibrary):
            # a Creator variable, identical on every machine, not per-machine.
            continue
        # Repo residency: cydsn_dir sits at firmware/adapters/psoc5/
        # firmware.cydsn, so four ".." components reach the repo root.
        repo_norm = posixpath.normpath(
            posixpath.join("firmware/adapters/psoc5/firmware.cydsn", norm)
        )
        if repo_norm.startswith(".."):
            violations.append(f"path escapes the repository: {token!r}")
            continue
        # Creator-managed content inside the .cydsn.
        if repo_norm.startswith("firmware/adapters/psoc5/firmware.cydsn/"):
            inner = repo_norm[len("firmware/adapters/psoc5/firmware.cydsn/") :]
            if inner.split("/", 1)[0] in CREATOR_MANAGED_DIRS:
                continue
            if inner in CREATOR_MANAGED_FILES:
                continue
            violations.append(
                f"user source inside firmware.cydsn (must live under a "
                f"canonical source root): {token!r}"
            )
            continue
        if any(_under(repo_norm, root) for root in CANONICAL_ROOTS.values()):
            if check_existence and not (REPO_ROOT / repo_norm).exists():
                violations.append(f"reference does not resolve on disk: {token!r}")
            continue
        violations.append(
            f"path resolves outside the canonical source roots: {token!r}"
        )
    return violations


def check_include_dirs(include_specs: list[str]) -> list[str]:
    """Every non-empty C/C++ include dir must be relative and name exactly
    one canonical root (the four roots, `.cydsn`-relative)."""
    violations: list[str] = []
    expected = {
        posixpath.normpath(
            posixpath.relpath(root, "firmware/adapters/psoc5/firmware.cydsn")
        )
        for root in CANONICAL_ROOTS.values()
    }
    for spec in include_specs:
        for entry in spec.split(";"):
            if not entry:
                continue
            if _is_absolute(entry):
                violations.append(f"absolute include path: {entry!r}")
                continue
            norm = _normalize(entry)
            if norm not in expected:
                violations.append(
                    f"include dir is not a canonical source root: {entry!r}"
                )
    return violations


# --- parsers -----------------------------------------------------------------


def parse_cyprj_text(text: str) -> tuple[list[str], list[str]]:
    """Extract (persistent= tokens, include-dir specs) from .cyprj source."""
    tokens = re.findall(r'persistent="([^"]*)"', text)
    includes = re.findall(r'Additional Include Directories" v="([^"]*)"', text)
    return tokens, includes


def parse_cmake_core_sources(cmake_text: str) -> set[str]:
    """The .c files CMake compiles into arlobot_core, repo/firmware-relative."""
    m = re.search(
        r"add_library\(\s*arlobot_core\s+STATIC(.*?)^\)",
        cmake_text,
        re.DOTALL | re.MULTILINE,
    )
    assert m, "arlobot_core target not found in firmware/CMakeLists.txt"
    body = m.group(1)
    sources = set()
    for line in body.splitlines():
        line = line.split("#", 1)[0].strip()
        if line.endswith(".c"):
            sources.add(line)
    return sources


def adapter_source_drift(
    cyprj_adapters: set[str], on_disk: set[str]
) -> tuple[set[str], set[str]]:
    """Return Creator-only and missing required adapter sources."""
    return cyprj_adapters - on_disk, on_disk - cyprj_adapters - OPTIONAL_ADAPTER_SOURCES


# --- real-tree tests ----------------------------------------------------------


@pytest.fixture(scope="module")
def cyprj_refs() -> tuple[list[str], list[str]]:
    assert CYPRJ.exists(), f"missing Creator project: {CYPRJ}"
    return parse_cyprj_text(CYPRJ.read_text(encoding="utf-8-sig"))


def test_cyprj_path_policy(cyprj_refs):
    tokens, _ = cyprj_refs
    assert check_path_policy(CYDSN, tokens) == []


def test_cyprj_include_dirs_are_canonical(cyprj_refs):
    _, includes = cyprj_refs
    assert includes, "no Additional Include Directories entries found"
    assert check_include_dirs(includes) == []


def test_cydwr_has_no_per_machine_paths():
    assert CYDWR.exists(), f"missing Creator wiring doc: {CYDWR}"
    text = CYDWR.read_text(encoding="utf-8-sig")
    # Drive-letter paths only: the single-char scheme guard keeps XML
    # namespace URIs ("http://...", "p://...") from matching as "P:" paths.
    offenders = re.findall(r'(?<![A-Za-z0-9])[a-zA-Z]:[\\/][^"<>\s]*', text)
    assert offenders == [], f"drive-letter paths in firmware.cydwr: {offenders}"


def test_source_set_parity(cyprj_refs):
    """Creator's core/gen .c set == CMake arlobot_core's set, and Creator's
    required adapter .c set matches the adapter directory on disk."""
    tokens, _ = cyprj_refs

    def repo_set(tokens: list[str], root: str, ext: str) -> set[str]:
        out = set()
        for t in tokens:
            norm = _normalize(t)
            full = posixpath.normpath(
                posixpath.join("firmware/adapters/psoc5/firmware.cydsn", norm)
            )
            if _under(full, root) and full.endswith(ext):
                out.add(full)
        return out

    cyprj_core = repo_set(tokens, "firmware/core", ".c") | repo_set(
        tokens, "firmware/gen", ".c"
    )
    cmake_core = {
        "firmware/" + s for s in parse_cmake_core_sources(CMAKELISTS.read_text())
    }
    assert cyprj_core == cmake_core, (
        "Creator vs CMake core-source drift: "
        f"Creator-only={sorted(cyprj_core - cmake_core)} "
        f"CMake-only={sorted(cmake_core - cyprj_core)}"
    )

    adapters_dir = FIRMWARE / "adapters" / "psoc5" / "adapters"
    on_disk = {
        "firmware/adapters/psoc5/adapters/" + p.name
        for p in sorted(adapters_dir.glob("*.c"))
    }
    cyprj_adapters = repo_set(tokens, "firmware/adapters/psoc5/adapters", ".c")
    creator_only, missing = adapter_source_drift(cyprj_adapters, on_disk)
    assert not creator_only and not missing, (
        "Creator vs adapter-directory drift: "
        f"Creator-only={sorted(creator_only)} "
        f"on-disk-only={sorted(missing)}"
    )


# --- negative fixtures ---------------------------------------------------------

BENCH_SOURCE = "firmware/adapters/psoc5/adapters/sincos_bench.c"


@pytest.mark.parametrize(
    ("creator", "on_disk", "expected"),
    [
        ({"motor.c"}, {"motor.c", BENCH_SOURCE}, (set(), set())),
        (
            {"motor.c", BENCH_SOURCE},
            {"motor.c", BENCH_SOURCE},
            (set(), set()),
        ),
        (set(), {"motor.c"}, (set(), {"motor.c"})),
        ({BENCH_SOURCE}, set(), ({BENCH_SOURCE}, set())),
    ],
    ids=["bench-omitted", "bench-included", "missing-adapter", "stale-bench"],
)
def test_adapter_source_drift(creator, on_disk, expected):
    assert adapter_source_drift(creator, on_disk) == expected


# (label, token) pairs that MUST be reported as violations.
BAD_TOKENS = [
    ("absolute posix path", "/etc/passwd"),
    ("windows drive path", r"P:\arlobot\firmware\core\app.c"),
    ("repo-escaping path", r"..\..\..\..\outside\evil.c"),
    ("non-canonical repo dir", r"..\..\..\host\evil.c"),
    ("user source in .cydsn", r"firmware.cydsn\sneaky.c"),
    ("stale core reference", r"..\..\..\core\no_such_file.c"),
]


@pytest.mark.parametrize("label,token", BAD_TOKENS, ids=[b[0] for b in BAD_TOKENS])
def test_negative_path_fixtures_rejected(label, token):
    violations = check_path_policy(CYDSN, [token])
    assert violations, f"policy must reject {label}: {token!r}"


def test_negative_include_fixtures_rejected():
    assert check_include_dirs([r"P:\cores"]) != []
    assert check_include_dirs(["..\\..\\..\\host"]) != []
    assert check_include_dirs(["C:\\Users\\dev\\includes"]) != []


def test_synthetic_cyprj_roundtrip_rejects_escape():
    """A .cyprj-shaped document with an escaping reference parses and fails."""
    text = (
        '<Item name="evil.c" persistent="..\\..\\..\\..\\evil.c" />'
        '<Setting name="Additional Include Directories" v="..\\..\\out" />'
    )
    tokens, includes = parse_cyprj_text(text)
    assert tokens == [r"..\..\..\..\evil.c"]
    assert check_path_policy(CYDSN, tokens) != []
    assert check_include_dirs(includes) != []


def test_cmake_core_set_parser_sanity():
    """The CMake parser finds the known core set (guards the regex)."""
    sources = parse_cmake_core_sources(CMAKELISTS.read_text())
    assert "core/app.c" in sources
    assert "gen/arlobot_codec.c" in sources
    assert all(s.endswith(".c") for s in sources)
    assert len(sources) >= 10
