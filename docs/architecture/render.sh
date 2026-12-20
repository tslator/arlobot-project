#!/bin/sh
# Render gate for the arlo-* architecture set (arch-validate-syntax-rendering).
#
# Requires: plantuml 1.2026.10 (local CLI). Layout: smetana via src/style.puml
# (no Graphviz installed). Reproduce: `sh render.sh` from this directory.
set -eu
cd "$(dirname "$0")"

echo "plantuml: $(plantuml -version 2>/dev/null | head -1)"

# Parse gate — fails non-zero on any syntax error.
plantuml -checkonly src/arlo-*.puml

# Render SVGs (plantuml writes them beside the sources), then co-locate with docs.
plantuml -tsvg src/arlo-*.puml
mv -f src/arlo-*.svg ./

# Every expected render must exist and be nonempty.
fail=0
for src in src/arlo-*.puml; do
  svg="$(basename "$src" .puml).svg"
  if [ ! -s "$svg" ]; then
    echo "MISSING/EMPTY: $svg"
    fail=1
  fi
done
[ "$fail" -eq 0 ] || exit 1

echo "OK: $(ls arlo-*.svg | wc -l) diagrams parsed and rendered nonempty"
