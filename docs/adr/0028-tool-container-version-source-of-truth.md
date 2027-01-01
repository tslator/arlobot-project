# ADR-0028 — Tools container is the source of truth for toolchain versions

**Status:** Accepted (2026-12-23)
**Amends:** [ADR-0027](0027-tools-container.md) decision 1 (version ownership)
**Related:** [tools-container design](../design/tools-container.md) · ADR-0006 (ci.sh substrate)

## Context

Three environments run the gate (host terminal, opencode-container, tools
container), each with its own `.venv` and (on the host) system tools. Nothing
enforced that they agree on versions, and drift appeared in practice: a host
`.venv` was created outside the project (Python 3.14.4, pinned deps missing),
so `make ci` died on `ModuleNotFoundError: No module named 'yaml'` with no
pointer to the cause. The sandbox and host additionally share one `.venv`
directory through the bind mount, so one side's `uv` operations silently
change the other's tool versions. ADR-0027 decision 1 assigned version
ownership to the pinned `.venv`, but the `.venv` itself is created per
environment and was the thing drifting.

## Decision

1. **The tools container image defines the canonical versions.** The image's
   interpreter (Python 3.12.x), its pinned `uv`, and its system toolchain
   (gcc/clang/cmake/ninja/doxygen) are the reference. The Python-side tool
   pins (pytest, ruff, black, clang-format, cmake/ninja wheels) stay in
   `pyproject.toml`/`uv.lock`, which are resolved under the container's
   Python line and therefore also container-defined.

2. **`.python-version` pins the interpreter line** (currently `3.12`) so
   `uv sync` creates the same Python line in every environment's `.venv`.

3. **`tools/toolchain.json` is a committed manifest generated from the
   image**, never hand-edited:

   ```sh
   make toolchain-manifest   # = ./tools/run.sh python3 tools/gen_toolchain_manifest.py
   ```

4. **Drift is a hard gate error.** `tools/check_toolchain.py` runs at
   `tools/ci.sh` startup and at the end of `tools/bootstrap.sh`, and fails
   when:
   * the venv interpreter's Python line differs from the manifest
     (patch-level differences warn only — uv may provide a newer patch);
   * `uv` is missing or not the pinned version;
   * a system tool listed in the manifest is on PATH at a different version
     (absent is fine — the container provides it).

   `ARLOBOT_SKIP_TOOLCHAIN_CHECK=1` exists solely to bootstrap a broken
   environment; it is not a supported way to run the gate.

5. **Changing a version means changing the container.** Bump the tool in
   `tools/Dockerfile` (or the pin in `pyproject.toml` + `uv lock`), rebuild
   the image, run `make toolchain-manifest`, and commit the manifest diff.
   No environment may carry a version the manifest does not record.

## Consequences

- The host-venv drift class of failures becomes a one-line actionable error
  at gate startup instead of a mid-step traceback.
- Hosts whose system tools differ from the image (e.g. a newer system cmake)
  must either keep them off PATH or run the gate via `make container-ci`;
  this is the intended pressure toward container parity.
- The manifest is generated, so it cannot silently rot — but it must be
  regenerated whenever `tools/Dockerfile` changes; the `toolchain-manifest`
  Make target and this ADR are the reminder. Reviewers should expect a
  `toolchain.json` diff alongside any Dockerfile diff.
- The sanctioned entry point is `tools/make.sh` (wrapped by the root
  Makefile): every gate command runs inside the tools container, from both
  the host terminal and opencode-container (socket mode). Host/sandbox uv
  and Python versions are therefore not gate inputs at all; the startup
  check remains as a guard for direct `tools/ci.sh` use.
- ADR-0027 decision 1's *omission* policy (image ships no ruff/black/pytest/
  clang-format) still stands; what changes is that "the pinned `.venv` owns
  versions" is re-expressed as "the container's Python line + the lock
  resolved under it own versions."
