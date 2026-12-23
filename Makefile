# Root Makefile (repo-plan-v0 §2, bead workspace-6zf.1.5) — thin wrappers
# around tools/ci.sh, which owns the §3.3 gate order and fail-fast behavior.
# `make ci` is the only entry point anyone needs (§3.3). The pilot sandbox
# has no make; ci.sh is the authoritative gate and runs without make.
#
# NOTE: recipe lines below must be indented with TABs, not spaces.

.PHONY: test codegen sim ci sync-check
.DEFAULT_GOAL := ci

## ci: run the full gate — §3.3 steps 1–7 + the B3 image build (tools/ci.sh)
ci:
	./tools/ci.sh

## test: build + ctest + pytest host/ (ci.sh steps 3 and 4)
test:
	./tools/ci.sh build test

## codegen: codegen regen check (ci.sh step 1; SKIPPED until P1/D10)
codegen:
	./tools/ci.sh codegen

## sim: sim smoke (ci.sh step 5; needs the step-3 build in build/)
sim:
	./tools/ci.sh sim

## sync-check: psoc source sync check (ci.sh step 2; SKIPPED until B1/D2)
sync-check:
	./tools/ci.sh sync-check
