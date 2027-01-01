"""Arlobot Core protocol code generator (repo-plan-v0 §4, bead workspace-vbx.3.1).

Loads and validates protocol/spec.yaml, then deterministically regenerates
the committed outputs (P2a: protocol/DESIGN.md; codec emitters land in P2b,
the regen-diff checker in P2c). Run with `python -m arlobot_codegen`.

Dependencies: Python >= 3.11 + PyYAML only (D3) — no template engines.
"""

__version__ = "0.0.0"
