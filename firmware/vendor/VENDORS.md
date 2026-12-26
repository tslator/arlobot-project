# Vendored third-party sources

Rules for this directory (bead workspace-6zf.1.4, V0d):

- Every tree here is a **plain vendor** (upstream files unmodified, `.git`
  directories stripped after fetch).
- Each entry records upstream URL, tag, full commit hash, and fetch date.
- Re-vendor only by re-cloning at a new pinned tag and updating this file.

## unity

- Path: `firmware/vendor/unity/`
- Upstream: https://github.com/ThrowTheSwitch/Unity
- Tag: `v2.7.0`
- Commit: `b6763fbd9cedfacaa89e2ad9fd00d615a234e355`
- Fetched: 2026-12-20 via `git clone --depth 1 --branch v2.7.0` (`.git` stripped)
- License: MIT (`unity/LICENSE.txt`)
- Used for: C unit-test framework; CMake target `unity` (see `CMakeLists.txt` here).
- Pruned: see "Pruning" below. Retained: `src/unity.c`, `src/unity.h`,
  `src/unity_internals.h`, `auto/type_sanitizer.rb` (restored — see "Pruning"),
  `LICENSE.txt`.

## cmock

- Path: `firmware/vendor/cmock/`
- Upstream: https://github.com/ThrowTheSwitch/CMock
- Tag: `v2.7.0`
- Commit: `6ea503340b1d3fdc0f2bcaf69273ba0160ec83af`
- Fetched: 2026-12-20 via `git clone --depth 1 --branch v2.7.0` (`.git` stripped)
- License: MIT (`cmock/LICENSE.txt`)
- Used for: mock generation from C headers at codegen time (requires Ruby —
  runs on real CI machines, not the pilot sandbox) and its C runtime headers;
  CMake target `cmock` (INTERFACE, headers only).
- Pruned: see "Pruning" below. Retained: `src/` (C runtime: `cmock.c`,
  `cmock.h`, `cmock_internals.h`), `lib/` + `config/` + `scripts/` (Ruby mock
  generator, so generation works on real CI machines), `LICENSE.txt`.

## Pruning

Both trees were trimmed to a minimal test-support subset (Gate 2 feedback on
bead workspace-6zf.1.4): only files required to compile this project's tests
and to run CMock mock-generation on real CI machines are kept in source
control. The full upstream trees are recoverable at any time by re-cloning at
the pinned commits above (`git clone --depth 1 --branch <tag> <url>`).

Removed from `unity/` (upstream v2.7.0):

- `test/`, `examples/`, `docs/`, `extras/`, `auto/` — Unity's own tests,
  examples, docs, and Ruby/throwaway tooling; not needed to build or run our
  tests. **Restored later:** `auto/type_sanitizer.rb` (pristine upstream file
  from the pinned commit, bead arlobot-m09) — CMock's generator hard-requires
  it (`cmock/lib/cmock_generator.rb` requires `../../unity/auto/type_sanitizer`),
  so mock generation from `ports/*.h` fails without it.
- `CMakeLists.txt`, `meson.build`, `meson_options.txt`, `unityConfig.cmake`,
  `src/meson.build`, `platformio-build.py`, `library.json` — upstream build
  and packaging files; we build Unity via our own `CMakeLists.txt`.
- `README.md`, `.editorconfig`, `.gitattributes`, `.gitignore`, `.github/` —
  repo meta not needed in a vendor tree.

Removed from `cmock/` (upstream v2.7.0):

- `vendor/` — CMock's bundled copy of Unity; redundant because we keep the
  top-level `unity/` tree above (CMock's generator can be pointed at it via
  config when C1 wires mock generation).
- `test/`, `examples/`, `docs/` — CMock's own tests, examples, and docs.
- `meson.build`, `src/meson.build`, `Gemfile`, `cmock.gemspec` — upstream
  build/packaging files; the Ruby generator runs from `lib/` directly.
- `README.md`, `.gitattributes`, `.gitignore`, `.gitmodules`, `.github/` —
  repo meta not needed in a vendor tree.
