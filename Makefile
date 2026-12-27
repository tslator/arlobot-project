# Root Makefile — thin wrappers around tools/make.sh, which owns the command
# definitions (ADR-0027 + ADR-0028). Every command runs inside the tools
# container; from environments without make (opencode-container), call the
# same script directly: ./tools/make.sh <target>.
#
# NOTE: recipe lines below must be indented with TABs, not spaces.

.PHONY: ci container-ci build test valgrind plt-scan sanitize tsan codegen sim cal format docs build-clean toolchain-manifest image bridge shell help
.DEFAULT_GOAL := ci

## ci: full §3.3 gate in the tools container (tools/make.sh)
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

## sim: sim smoke in the tools container
sim:
	./tools/make.sh sim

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
