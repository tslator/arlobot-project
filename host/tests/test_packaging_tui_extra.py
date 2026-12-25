"""test_packaging_tui_extra.py — packaging gate for the ``[tui]`` extra (a4u.10).

Two acceptance properties, both headless:

1. **Base dist has no textual import path.** A subprocess imports every
   module of the ``arlobot`` base distribution (everything except the
   ``arlobot.tui`` subtree) with ``textual`` blocked in ``sys.modules``;
   any import of textual then fails loudly. A clean exit proves a fresh
   install without the extra never reaches textual.
2. **``arlo-tui`` console-script wiring.** ``importlib.metadata`` shows
   the entry point ``arlo-tui = arlobot.tui:main`` from the installed
   dist, and the loaded callable passes a parser-level smoke
   (``--help`` → ``SystemExit``) without starting a Textual app event
   loop. The real-terminal sim smoke is manual and documented in
   docs/architecture/arlo-console.md.

Also pins the documented no-extra failure mode: importing
``arlobot.tui`` without textual raises
``ModuleNotFoundError: No module named 'textual'`` (verified here by
neutralizing ``PathFinder`` for textual, so the import machinery itself
raises exactly as on a machine where the extra was never installed).
"""

from __future__ import annotations

import subprocess
import sys
from importlib.metadata import distribution

import pytest

# Neutralize textual the way the import system reports an absent module:
# PathFinder returns no spec for it, so `import textual` raises
# ModuleNotFoundError("No module named 'textual'") at the failing line.
_HIDE_TEXTUAL = """
from importlib.machinery import PathFinder
_orig = PathFinder.find_spec
def _find_spec(fullname, path=None, target=None):
    if fullname == "textual" or fullname.startswith("textual."):
        return None
    return _orig(fullname, path, target)
PathFinder.find_spec = staticmethod(_find_spec)
"""

# Block textual by poisoning sys.modules: any `import textual` then raises
# ImportError("import of textual halted; None in sys.modules").
_POISON_TEXTUAL = """
import sys
sys.modules["textual"] = None
"""


def test_base_dist_imports_without_textual() -> None:
    """Every base-dist module imports cleanly with textual blocked."""
    script = _POISON_TEXTUAL + """
import importlib
import pkgutil

import arlobot

names = ["arlobot"]

def walk(pkg):
    for mod in pkgutil.iter_modules(pkg.__path__):
        full = pkg.__name__ + "." + mod.name
        if full == "arlobot.tui" or full.startswith("arlobot.tui."):
            continue  # the optional extra — not part of the base dist
        names.append(full)
        if mod.ispkg:
            walk(importlib.import_module(full))

walk(arlobot)
for name in names:
    importlib.import_module(name)

# sys.modules["textual"] is still the poison sentinel: nothing imported
# textual, and nothing pulled in the tui subtree either.
assert sys.modules["textual"] is None
assert not [k for k in sys.modules if k == "arlobot.tui" or k.startswith("arlobot.tui.")]
print(" ".join(sorted(names)))
"""
    proc = subprocess.run(
        [sys.executable, "-c", script],
        check=False,
        capture_output=True,
        text=True,
    )
    assert proc.returncode == 0, proc.stderr
    imported = proc.stdout.split()
    # Sanity: the walk actually covered the base subpackages, not just the top.
    for pkg in ("arlobot.cli", "arlobot.console", "arlobot.link", "arlobot.bridge"):
        assert pkg in imported
    assert "arlobot.tui" not in imported


def test_tui_import_without_extra_fails_clearly() -> None:
    """``import arlobot.tui`` without textual fails with the documented hint."""
    script = _HIDE_TEXTUAL + """
try:
    import arlobot.tui
except ModuleNotFoundError as exc:
    assert str(exc) == "No module named 'textual'", str(exc)
    print("clean ModuleNotFoundError")
else:
    raise AssertionError("arlobot.tui imported without textual")
"""
    proc = subprocess.run(
        [sys.executable, "-c", script],
        check=False,
        capture_output=True,
        text=True,
    )
    assert proc.returncode == 0, proc.stderr
    assert "clean ModuleNotFoundError" in proc.stdout


def test_arlo_tui_entry_point_wired() -> None:
    """The installed dist exposes ``arlo-tui = arlobot.tui:main``."""
    dist = distribution("arlobot")
    entry_points = [
        ep
        for ep in dist.entry_points.select(group="console_scripts")
        if ep.name == "arlo-tui"
    ]
    assert len(entry_points) == 1
    assert entry_points[0].value == "arlobot.tui:main"


def test_arlo_tui_entry_point_smoke(capsys: pytest.CaptureFixture[str]) -> None:
    """The loaded entry point parses ``--help`` without starting the app loop."""
    dist = distribution("arlobot")
    ep = next(
        ep
        for ep in dist.entry_points.select(group="console_scripts")
        if ep.name == "arlo-tui"
    )
    main = ep.load()
    assert callable(main)
    with pytest.raises(SystemExit) as excinfo:
        main(["--help"])
    assert excinfo.value.code == 0
    out = capsys.readouterr().out
    assert "usage: arlo-tui" in out
    assert "--tcp" in out and "--port" in out
