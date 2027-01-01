# Root Makefile — thin wrappers around tools/make.sh, which owns the command
# definitions (ADR-0027 + ADR-0028). Every command runs inside the tools
# container; from environments without make (opencode-container), call the
# same script directly: ./tools/make.sh <target>.
#
# NOTE: recipe lines below must be indented with TABs, not spaces.

.PHONY: ci container-ci build test test-ctest test-pytest test-unit test-integration test-system test-area test-acceptance test-ros test-changed quick test-times coverage valgrind plt-scan sanitize tsan codegen sim sim-smoke tui cal validate bench format docs build-clean toolchain-manifest image bridge shell help
.DEFAULT_GOAL := ci

# `make bench <platform> [device]` (bead arlobot-vi1x, renamed by bead
# arlobot-ofpj): the goals after `bench` are arguments to the bench
# command, not targets, so register them as no-op goals instead of letting
# make fail with "No rule to make target". Scoped to bench-first
# invocations: every other command keeps make's normal unknown-target error.
ifeq ($(firstword $(MAKECMDGOALS)),bench)
BENCH_ARGS := $(wordlist 2,$(words $(MAKECMDGOALS)),$(MAKECMDGOALS))
ifneq ($(BENCH_ARGS),)
$(eval $(BENCH_ARGS):;@:)
endif
endif

## ci: full §3.3 gate in the tools container — every step, no step-selection args
# `ci` always runs the whole gate; it takes no step arguments. For one step or a
# subset, use the aliases below (build, test, codegen, format, valgrind, sanitize,
# tsan, plt-scan, sim-smoke, cal) or call tools/ci.sh directly through
# tools/run.sh — see the "The gate" section of README.md.
ci:
	./tools/make.sh ci

## container-ci: alias for ci (kept for compatibility)
container-ci:
	./tools/make.sh ci

## build: configure + compile in the tools container
build:
	./tools/make.sh build

## test: build + ctest + pytest in the tools container
test:
	./tools/make.sh test

## test-ctest: build + ctest -R subset (make test-ctest TEST=test_pid)
test-ctest:
	./tools/make.sh test-ctest $(TEST)

## test-pytest: build + pytest with args (make test-pytest ARGS="host/tests/test_cal_ladder.py -k ladder")
test-pytest:
	./tools/make.sh test-pytest $(ARGS)

## test-unit: build + unit layer only (ctest -L unit + pytest -m unit)
test-unit:
	./tools/make.sh test-unit

## test-integration: build + integration layer only (loopback sockets, pty, Textual pilot)
test-integration:
	./tools/make.sh test-integration

## test-system: build + system layer only (tests that launch arlobot_sim / CLIs / Docker)
test-system:
	./tools/make.sh test-system

## test-area: build + one functional area across C + Python (make test-area AREA=cal;
## areas: protocol control nvm cal tune link bridge tui cli)
test-area:
	./tools/make.sh test-area $(AREA)

## test-acceptance: build + the inventoried acceptance evidence across all runners
## (ctest -L acceptance + pytest -m acceptance + cal + sim-smoke legs; exit 3 =
## incomplete run, never a false pass — see docs/architecture/arlo-acceptance-inventory.md §9)
test-acceptance:
	./tools/make.sh test-acceptance

## test-ros: daemon-host ROS acceptance gate (live T1-T10 in the bridge image +
## compose smoke; needs a reachable docker daemon and `make bridge`; exit 0 pass
## / 1 fail / 3 incomplete — report under reports/ros-acceptance/, see docker/README.md)
test-ros:
	./tools/make.sh test-ros

## test-changed: build + tests mapped from the git diff (tracked edits vs HEAD
## + untracked files) via the selector table in tools/test_select.sh; unmapped
## paths fall back to the unit layer
test-changed:
	./tools/make.sh test-changed

## quick: build + unit layer + format — the fast subagent inner loop
quick:
	./tools/make.sh quick

## test-times: full ctest + pytest --durations=20 (timing baseline)
test-times:
	./tools/make.sh test-times

## coverage: generate C and Python HTML reports in the tools container
coverage:
	./tools/make.sh coverage

## valgrind: build + memcheck leg over the Unity test binaries
valgrind:
	./tools/make.sh valgrind

## plt-scan: build + PLT over-read scan (T15 pattern) over the test binaries
plt-scan:
	./tools/make.sh plt-scan

## sanitize: ASan+UBSan tree build + ctest in the tools container
sanitize:
	./tools/make.sh sanitize

## tsan: TSan tree build + ctest in the tools container (opt-in leg; see
## the runner diagnosis in tools/ci.sh step_tsan)
tsan:
	./tools/make.sh tsan

## codegen: codegen regen-diff check in the tools container
codegen:
	./tools/make.sh codegen

## sim: foreground operator simulator on 127.0.0.1:5760 (Ctrl+C stops it cleanly)
sim:
	./tools/make.sh sim

## sim-smoke: sim smoke gate leg in the tools container (needs build artifacts)
sim-smoke:
	./tools/make.sh sim-smoke

## tui: arlo-tui console against `make sim` (run in a separate terminal)
tui:
	./tools/make.sh tui

## validate: one-command sim motion validation (bootstraps + builds; extra args go to `arlo validate run`, e.g. make validate PROFILE=straight-fwd)
validate:
	./tools/make.sh validate $(PROFILE)

## bench: bench suite against a platform: make bench psoc5 /dev/ttyACM1 or make bench sim (extra goals are bench args: <platform> [device])
bench:
	./tools/make.sh bench $(BENCH_ARGS)

## cal: cal-capture headless acceptance in the tools container
cal:
	./tools/make.sh cal

## format: ruff + black + clang-format in the tools container
format:
	./tools/make.sh format

## docs: doxygen API docs in the tools container (output: build/doxygen)
docs:
	./tools/make.sh docs

## build-clean: remove leftover build and build-* directories (host-side, no container)
build-clean:
	./tools/make.sh build-clean

## toolchain-manifest: regenerate tools/toolchain.json from the tools image
toolchain-manifest:
	./tools/make.sh toolchain-manifest

## image: build the tools container image (daemon or socket mode required)
image:
	./tools/make.sh image

## bridge: build the ROS bridge image (daemon or socket mode required)
bridge:
	./tools/make.sh bridge

## shell: interactive shell inside the tools container
shell:
	./tools/make.sh shell

## help: list the available targets (from the ## doc-comments below)
help:
	@grep -E '^## ' '$(firstword $(MAKEFILE_LIST))' | sed 's/^## //'
