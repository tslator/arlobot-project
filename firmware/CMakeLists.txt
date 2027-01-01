# firmware/CMakeLists.txt — single CMake root (repo-plan-v0 §3.1)
#
# Graph skeleton (bead workspace-6zf.1.2, V0b):
#   arlobot_core   STATIC  ← core/*.c (+ gen/*.c once codegen lands) ; ports/ include-only
#   arlobot_sim    EXE     ← added by a later bead (adapters/sim/*, links pthread)
#   arlobot_tests  EXEs    ← one per test_*.c, registered with add_test() (bead C1+)
#
# Build on a real machine (gcc/clang CI matrix, repo-plan-v0 §3.3):
#   cmake -B build -S firmware            # then: cmake --build build && ctest --test-dir build
#   CC=clang cmake -B build-clang -S firmware   # ... same for the clang leg
#
# Everywhere else (no system C compiler), build in the tools container —
# the sanctioned toolchain (ADR-0027; the old zig cc sandbox recipe was
# retired by ADR-0042):
#   ./tools/make.sh build
#   ./tools/make.sh test

cmake_minimum_required(VERSION 3.28)
project(arlobot LANGUAGES C)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Vendored test frameworks (unity, cmock targets) — see vendor/VENDORS.md.
add_subdirectory(vendor)

# ---- arlobot_core -----------------------------------------------------------
# C11, warnings-as-errors (§3.1). The core links nothing beyond libc and
# deliberately does NOT link libm (decision A6): trig for odometry comes from
# a core-internal arlo_sincos() approximation; libm may only ever be linked
# into host test binaries. Do not add "m" to any target_link_libraries here.
add_library(arlobot_core STATIC
    core/framing.c     # core framing reader: COBS + CRC16, desync flush (bead workspace-x85.2.1, E1a)
    core/session.c     # session state + HELLO handshake (bead workspace-x85.3.1, E2a)
    core/modectl.c     # mode FSM + estop latch (bead workspace-x85.4.1, E3a)
    core/caltab.c      # CAL_WRITE_TABLE validator + mirror-reverse lookup (bead arlobot-x85.4.3.2, E3c-ii)
    core/odom.c        # core-internal float trig arlo_sincos, no libm (bead arlobot-x85.5.2, E4-i)
    core/pid.c         # 2-wheel PID + accel limiter, fixed 20 ms tick (bead arlobot-x85.5.5, E4-iii)
    core/config.c      # 19-key RAM config store + ROM bounds (bead arlobot-x85.6.1, E5-i)
    core/nvmcore.c     # NVRAM blob core: header/slots/commit (bead arlobot-dvz.1, N1)
    core/safety.c      # fault latch + loop-overrun + encoder sanity + cmd guard (bead arlobot-x85.7.1, E6-i)
    core/app.c         # superloop policy: boot table, tick, dispatch, telemetry (bead arlobot-8yy)
    gen/arlobot_codec.c # generated protocol codec (bead workspace-x85.1.1, C1a)
)
target_include_directories(arlobot_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/ports
    ${CMAKE_CURRENT_SOURCE_DIR}/core
    ${CMAKE_CURRENT_SOURCE_DIR}/gen
)
target_compile_features(arlobot_core PUBLIC c_std_11)
target_compile_options(arlobot_core PRIVATE -std=c11 -Wall -Wextra -Werror)

# ---- CTest suites -------------------------------------------------------------
enable_testing()

# ---- arlobot_sim -------------------------------------------------------------
# Linux sim binary (bead arlobot-v71.1.1, S1-i; repo-plan §3.1): CLI
# contract + single-client TCP link + framed superloop over the core
# framing/session modules. Adapters may use libc/POSIX and link pthread —
# the core libm-free / minimal-libc discipline (A6) applies to
# arlobot_core only, and this target does not link "m".
add_executable(arlobot_sim
    adapters/sim/main.c
    adapters/sim/link_tcp.c
    adapters/sim/nvm_file.c # nvm port over the 2048 B file, nvram §9 policy (bead arlobot-v71.1.2, S1-ii)
    adapters/sim/wdt.c      # WDT monitor thread, safety §3/S5 (bead arlobot-v71.1.3, S1-iii)
    adapters/sim/plant.c    # motor plant: first-order lag + encoder quantization, cal-capture §10 (bead arlobot-v71.1.4.1, S1-iv-a)
    adapters/sim/sim_ports.c # port adapters: plant behind motor/encoder, link socket, clock (bead arlobot-8yy)
    adapters/sim/dbc_sim.c  # sim DbC fault handler: stderr + abort (bead arlobot-4bh.4)
)
target_link_libraries(arlobot_sim PRIVATE arlobot_core pthread)
target_compile_options(arlobot_sim PRIVATE -std=c11 -Wall -Wextra -Werror)

# ---- arlobot_sim_fi ----------------------------------------------------------
# Fault-injection sim twin (bead arlobot-v71.1.4.2, S1-iv-b): identical to
# arlobot_sim plus adapters/sim/faultinj.c under -DARLO_FAULT_INJECTION=1
# (seeded plant stall for the cal-capture §10 fault case, env-armed through
# ARLO_SIM_STALL_SEED like the S5 hook). The default arlobot_sim target
# above never compiles faultinj.c — the faultinj_symbol_check test below
# gates that claim.
add_executable(arlobot_sim_fi
    adapters/sim/main.c
    adapters/sim/link_tcp.c
    adapters/sim/nvm_file.c
    adapters/sim/wdt.c
    adapters/sim/plant.c
    adapters/sim/sim_ports.c # port adapters: plant behind motor/encoder, link socket, clock (bead arlobot-8yy)
    adapters/sim/faultinj.c # fault-injection hooks, -DARLO_FAULT_INJECTION only
    adapters/sim/dbc_sim.c  # sim DbC fault handler, stderr + abort (bead arlobot-4bh.4)
)
target_link_libraries(arlobot_sim_fi PRIVATE arlobot_core pthread)
target_compile_options(arlobot_sim_fi PRIVATE -std=c11 -Wall -Wextra -Werror)
target_compile_definitions(arlobot_sim_fi PRIVATE ARLO_FAULT_INJECTION=1)

# sim_smoke — loopback smoke test (bead arlobot-v71.1.1, S1-i): launches
# the built binary on loopback, sends framed HELLO/PING over a raw socket,
# asserts well-formed HELLO_ACK/PONG replies (CRC valid) + the bad-CLI
# nonzero-exit contract. Uses the generated Python codec for framing, so
# it needs a python3 that can import arlobot (the repo venv; ci.sh puts
# .venv/bin on PATH when configuring). The full gate runs this in its sim
# step rather than the normal CTest leg; sanitizer runs still include it.
find_program(ARLO_SMOKE_PYTHON NAMES python3 python)
if(ARLO_SMOKE_PYTHON)
    add_test(NAME sim_smoke
        COMMAND ${ARLO_SMOKE_PYTHON} ${CMAKE_CURRENT_SOURCE_DIR}/test/sim_smoke.py
                $<TARGET_FILE:arlobot_sim>)
    # The S18 erase cases run a 64-row × 20 ms injected erase (~1.3 s)
    # twice, so the suite budget is 120 s.
    set_tests_properties(sim_smoke PROPERTIES TIMEOUT 120)
    # fi_stall_pin (bead arlobot-za9): the plant-stall-only env pins must
    # freeze the wheel without arming the S5 hang; registered here so the
    # step-3 ctest gate covers it (bead arlobot-jk6.2 scope amendment).
    add_test(NAME fi_stall_pin
        COMMAND ${ARLO_SMOKE_PYTHON} ${CMAKE_CURRENT_SOURCE_DIR}/test/test_fi_stall_pin.py
                $<TARGET_FILE:arlobot_sim_fi>)
else()
    message(STATUS "sim_smoke and fi_stall_pin: no python3 found on PATH — tests not registered")
endif()

# test_nvm_file — Unity suite for the sim file-NVRAM adapter (bead
# arlobot-v71.1.2, S1-ii): nvram §9 file policy (T15: missing -> created
# 0x00-filled; wrong size -> refuse start untouched; 2048 B used as-is)
# plus row read/write/erase bounds and the ports/nvm.h global delegation.
add_executable(test_nvm_file test/test_nvm_file.c adapters/sim/nvm_file.c adapters/sim/wdt.c)
target_include_directories(test_nvm_file PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/ports
    ${CMAKE_CURRENT_SOURCE_DIR}/adapters/sim
)
# wdt.c joins nvm_file.c's nvm_wdt_feed (ports/nvm.h feed binding,
# arlobot-thlj.2); the monitor is never started by this suite.
target_link_libraries(test_nvm_file PRIVATE unity pthread)
target_compile_options(test_nvm_file PRIVATE -std=c11 -Wall -Wextra -Werror)
add_test(NAME test_nvm_file COMMAND test_nvm_file)

# test_wdt — Unity suite for the sim WDT monitor (bead arlobot-v71.1.3,
# S1-iii): feed prevents expiry, silence expires exactly once with the
# callback, restart re-arms. Links the sim wdt module + pthread directly.
add_executable(test_wdt test/test_wdt.c adapters/sim/wdt.c)
target_include_directories(test_wdt PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/adapters/sim)
target_link_libraries(test_wdt PRIVATE unity pthread)
target_compile_options(test_wdt PRIVATE -std=c11 -Wall -Wextra -Werror)
add_test(NAME test_wdt COMMAND test_wdt)

# test_wdt_seam — same source compiled with the ARLO_WDT_TEST_SEAM build
# variant (bead arlobot-pry.5): deterministic strict-window boundary,
# stop-vs-expiry, and callback-lifetime cases driven by the injectable
# clock + park handshake in wdt.h — no wall-clock sleeps in the timing.
add_executable(test_wdt_seam test/test_wdt.c adapters/sim/wdt.c)
target_include_directories(test_wdt_seam PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/adapters/sim)
target_link_libraries(test_wdt_seam PRIVATE unity pthread)
target_compile_options(test_wdt_seam PRIVATE -std=c11 -Wall -Wextra -Werror)
target_compile_definitions(test_wdt_seam PRIVATE ARLO_WDT_TEST_SEAM)
add_test(NAME test_wdt_seam COMMAND test_wdt_seam)

# test_dbc — Unity suite for the core design-by-contract header (bead
# arlobot-4bh.2): each macro class reports its own kind + label + module
# through the port handler (captured via longjmp from the test's handler).
# Header-only, so the target needs only the core include dir + unity.
add_executable(test_dbc test/test_dbc.c)
target_include_directories(test_dbc PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/core)
target_link_libraries(test_dbc PRIVATE unity)
target_compile_options(test_dbc PRIVATE -std=c11 -Wall -Wextra -Werror)
add_test(NAME test_dbc COMMAND test_dbc)

# test_dbc_disabled — dbc.h under -DDBC_DISABLE (bead arlobot-4bh.2): the
# TU defines NO fault handler, so any leaked handler reference fails the
# link; at runtime the contracts evaluate nothing and only ALLEGE keeps
# evaluating its expression.
add_executable(test_dbc_disabled test/test_dbc_disabled.c)
target_include_directories(test_dbc_disabled PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/core)
target_link_libraries(test_dbc_disabled PRIVATE unity)
target_compile_options(test_dbc_disabled PRIVATE -std=c11 -Wall -Wextra -Werror)
target_compile_definitions(test_dbc_disabled PRIVATE DBC_DISABLE)
add_test(NAME test_dbc_disabled COMMAND test_dbc_disabled)

# test_dbc_host — Unity suite for the shared host-test DbC handler (bead
# arlobot-5ud7.1): a violation is captured with its (module, kind, label)
# triple and returns control to the arm point, and an unexpected violation
# fails the test (each failure path runs in a forked child that must exit
# nonzero, so the parent suite itself keeps passing).
add_executable(test_dbc_host test/test_dbc_host.c test/dbc_test_handler.c)
target_include_directories(test_dbc_host PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/core)
target_link_libraries(test_dbc_host PRIVATE unity)
target_compile_options(test_dbc_host PRIVATE -std=c11 -Wall -Wextra -Werror)
add_test(NAME test_dbc_host COMMAND test_dbc_host)

# test_plant — Unity suite for the sim motor plant (bead arlobot-v71.1.4.1,
# S1-iv-a): first-order step response converges to the ground-truth
# PWM->CPS curve within the cal-capture §10 tolerance, and the 30-cps
# absolute quantization floor gates the integer encoder counts.
add_executable(test_plant test/test_plant.c adapters/sim/plant.c)
target_include_directories(test_plant PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/adapters/sim)
target_link_libraries(test_plant PRIVATE unity)
target_compile_options(test_plant PRIVATE -std=c11 -Wall -Wextra -Werror)
add_test(NAME test_plant COMMAND test_plant)

# test_faultinj — Unity suite for the fault-injection hooks (bead
# arlobot-v71.1.4.2, S1-iv-b): same seed → identical derived stall
# schedule and bit-identical plant replay; the stall window freezes the
# stalled wheel (omega/cps/enc) while the PWM stays applied and releases
# after the window; the disarmed hook is a plant no-op. Built with the
# define — the hooks exist only in fault-injection builds.
add_executable(test_faultinj test/test_faultinj.c adapters/sim/faultinj.c adapters/sim/plant.c)
target_include_directories(test_faultinj PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/adapters/sim)
target_link_libraries(test_faultinj PRIVATE unity)
target_compile_options(test_faultinj PRIVATE -std=c11 -Wall -Wextra -Werror)
target_compile_definitions(test_faultinj PRIVATE ARLO_FAULT_INJECTION=1)
add_test(NAME test_faultinj COMMAND test_faultinj)

# faultinj_symbol_check — S1-iv-b AC2: the default arlobot_sim binary is
# free of faultinj hooks. nm-based when nm/llvm-nm exists (with a positive
# control on the fi binary so a silent no-match cannot pass); where no nm is
# available (pilot sandbox), a raw byte search stands in — external symbol
# names live in .strtab, so a hook-free binary cannot contain the name.
find_program(ARLO_NM NAMES nm llvm-nm)
if(ARLO_NM)
    add_test(NAME faultinj_symbol_check COMMAND sh -c
        "! ${ARLO_NM} \"$<TARGET_FILE:arlobot_sim>\" | grep -q arlo_faultinj && ${ARLO_NM} \"$<TARGET_FILE:arlobot_sim_fi>\" | grep -q arlo_faultinj")
else()
    add_test(NAME faultinj_symbol_check COMMAND sh -c
        "! grep -aq arlo_faultinj \"$<TARGET_FILE:arlobot_sim>\" && grep -aq arlo_faultinj \"$<TARGET_FILE:arlobot_sim_fi>\"")
endif()

# Shared DbC test handler (bead arlobot-5ud7.1): only the sim provides
# arlo_dbc_fault (adapters/sim/dbc_sim.c), so every host test target that
# links arlobot_core also compiles test/dbc_test_handler.c — the longjmp
# capture handler dbc.h's contract needs (see test_dbc.c for the pattern).
# Without it, the first DBC_ macro added to a core module breaks the link
# of every core-linked test binary.

# test_vectors — replays the protocol/vectors golden corpus in C (bead
# workspace-x85.1.2, C1b). One Unity case per vector / negative case.
add_executable(test_vectors test/test_vectors.c test/dbc_test_handler.c)
target_link_libraries(test_vectors PRIVATE arlobot_core unity)
target_compile_options(test_vectors PRIVATE -std=c11 -Wall -Wextra -Werror)
target_compile_definitions(test_vectors PRIVATE
    ARLO_VECTORS_DIR="${CMAKE_SOURCE_DIR}/../protocol/vectors"
)
add_test(NAME test_vectors COMMAND test_vectors)

# test_framing — Unity suite for the core framing reader (bead
# workspace-x85.2.1, E1a): delimiter close, CRC validation, resync rules.
add_executable(test_framing test/test_framing.c test/dbc_test_handler.c)
target_link_libraries(test_framing PRIVATE arlobot_core unity)
target_compile_options(test_framing PRIVATE -std=c11 -Wall -Wextra -Werror)
add_test(NAME test_framing COMMAND test_framing)

# test_session — Unity suite for the core session module (bead
# workspace-x85.3.1, E2a): §2/§2.1 session state, HELLO handshake, the
# major gate, minor policy, HELLO_ACK fields, pre-HELLO PING/PONG.
add_executable(test_session test/test_session.c test/dbc_test_handler.c)
target_link_libraries(test_session PRIVATE arlobot_core unity)
target_compile_options(test_session PRIVATE -std=c11 -Wall -Wextra -Werror)
add_test(NAME test_session COMMAND test_session)

# test_modectl — Unity suite for the core mode FSM module (bead
# workspace-x85.4.1, E3a): §5.2 mode transitions, the WRONG_MODE gate, the
# ESTOP_ACTIVE/NVM_ERROR/FW_FAULT entry blocking, ESTOP from every state
# (incl. the IDLE latch), and the ESTOP_CLEAR magic gate.
add_executable(test_modectl test/test_modectl.c test/dbc_test_handler.c)
target_link_libraries(test_modectl PRIVATE arlobot_core unity)
target_compile_options(test_modectl PRIVATE -std=c11 -Wall -Wextra -Werror)
add_test(NAME test_modectl COMMAND test_modectl)

# test_caltab — Unity suite for the cal table module (bead arlobot-x85.4.3.2,
# E3c-ii): §6/B4 CAL_WRITE_TABLE validation (B4 [1500, 2000] pwm domain,
# monotonicity, cps range, table_crc) and the cal-capture §2 mirror-reverse
# lookup (symmetry incl. zero and extremes), plus the session.c wiring that
# NACKs a rejected table with NACK(BAD_PAYLOAD).
add_executable(test_caltab test/test_caltab.c test/dbc_test_handler.c)
target_link_libraries(test_caltab PRIVATE arlobot_core unity)
target_compile_options(test_caltab PRIVATE -std=c11 -Wall -Wextra -Werror)
add_test(NAME test_caltab COMMAND test_caltab)

# test_odom — Unity suite for the core odom module (bead arlobot-x85.5.2,
# E4-i): ADR-0013 arlo_sincos accuracy bound enforced against libm — dense
# sweep of [-pi, pi] at 0.0005 rad plus 100k seeded random angles over
# [-2pi, 2pi], max abs error <= 5e-7 per component — plus edge cases (exact
# 0, +-pi/2, +-pi, +-2pi, just-past-+-pi wrap), quadrant monotonicity, and
# odd/even symmetry. This is the ONLY target that links libm ("m"): libm may
# be linked in host test binaries only (decision A6); arlobot_core itself
# never links it.
add_executable(test_odom test/test_odom.c test/dbc_test_handler.c)
target_link_libraries(test_odom PRIVATE arlobot_core unity m)
target_compile_options(test_odom PRIVATE -std=c11 -Wall -Wextra -Werror)
add_test(NAME test_odom COMMAND test_odom)
# Explicit timeout: the arlo_sincos wrap-stall regression (bead
# arlobot-bd4) must fail as a CMake timeout, not hang the suite.
set_tests_properties(test_odom PROPERTIES TIMEOUT 60)

# test_pid — Unity suite for the core PID + accel limiter module (bead
# arlobot-x85.5.5, E4-iii): §7 gain config applied live, §5.2 CMD_VEL
# clamping at lim.v_max/lim.w_max, per-20 ms-sample ramp bounds (B10)
# incl. the CMD_VEL-timeout ramp-to-zero through the real limiter behind
# the arlo_modectl_set_ramp_to_zero seam, integral-clamp anti-windup, and
# the tick-based CFG_SAVE stall case (no PID/odom jump beyond one tick).
add_executable(test_pid test/test_pid.c test/dbc_test_handler.c)
target_link_libraries(test_pid PRIVATE arlobot_core unity)
target_compile_options(test_pid PRIVATE -std=c11 -Wall -Wextra -Werror)
add_test(NAME test_pid COMMAND test_pid)

# test_config — Unity suite for the core config store (bead arlobot-x85.6.1,
# E5-i): S14 store-level cases driven off the generated arlo_config_keys[]
# table — bound-edge in/out per key (min/max accepted, nextafter-outside
# rejected), unknown key BAD_PAYLOAD, telem.* bound violations RATE_LIMIT,
# atomic reject, reset-to-defaults. Links "m" for nextafterf only — host
# test binaries may link libm (decision A6); arlobot_core never does.
add_executable(test_config test/test_config.c test/dbc_test_handler.c)
target_link_libraries(test_config PRIVATE arlobot_core unity m)
target_compile_options(test_config PRIVATE -std=c11 -Wall -Wextra -Werror)
add_test(NAME test_config COMMAND test_config)

# test_safety — Unity suite for the core safety monitor (bead
# arlobot-x85.7.1, E6-i): safety-v0 §5 latch semantics (RESET-only
# recovery), §4 5-consecutive-missed-tick loop_overrun + near-miss
# counter incl. the sanctioned-blocker suspend rule, §6 encoder
# substitute-previous + spike counter + 5-consecutive fault (incl.
# 64-bit-safe extreme deltas), §7 cmd_reject bookkeeping, and the
# since-boot counter accumulation. Integer math only — no libm.
add_executable(test_safety test/test_safety.c test/dbc_test_handler.c)
target_link_libraries(test_safety PRIVATE arlobot_core unity)
target_compile_options(test_safety PRIVATE -std=c11 -Wall -Wextra -Werror)
add_test(NAME test_safety COMMAND test_safety)

# test_app — Unity suite for the extracted superloop policy (bead
# arlobot-8yy): core/app.c driven through fake ports (controllable clock,
# RAM nvm medium with injectable time cost, link byte-capture). Covers the
# dispatch reply ordering behind the framing sink, the fixed-dt skipped-
# tick rule (no burst replay after a blocking commit), and the
# suspend/resume pairing around every CFG_SAVE commit outcome.
add_executable(test_app test/test_app.c test/dbc_test_handler.c)
target_link_libraries(test_app PRIVATE arlobot_core unity)
target_compile_options(test_app PRIVATE -std=c11 -Wall -Wextra -Werror)
add_test(NAME test_app COMMAND test_app)

# test_nvram — Unity suite for the NVRAM blob core (nvram-blob-v0 §12
# T1-T13/T15/T17; bead arlobot-dvz.1, N1). Links the sim file adapter for
# its §9 backing-file policy (T15); the blob core binds an injected
# arlo_nvm_ops_t, so the rig injects torn/corrupt writes for T7/T9/T10.
add_executable(test_nvram test/test_nvram.c adapters/sim/nvm_file.c adapters/sim/wdt.c
    test/dbc_test_handler.c)
target_include_directories(test_nvram PRIVATE adapters/sim)
# wdt.c joins nvm_file.c's nvm_wdt_feed (ports/nvm.h feed binding,
# arlobot-thlj.2); the monitor is never started by this suite.
target_link_libraries(test_nvram PRIVATE arlobot_core unity pthread)
target_compile_options(test_nvram PRIVATE -std=c11 -Wall -Wextra -Werror)
add_test(NAME test_nvram COMMAND test_nvram)

# test_nvm_boot — Unity suite for boot classification read-failure
# reporting (nvram-blob-v0 §5 Amendment A6, ADR-0037; bead arlobot-54n.10):
# a failed slot read (header or payload) alongside a VALID sibling sets the
# blob fault instead of being swallowed. RAM-medium ops rig injects one-shot
# read failures at one slot's header/payload offset.
add_executable(test_nvm_boot test/test_nvm_boot.c test/dbc_test_handler.c)
target_link_libraries(test_nvm_boot PRIVATE arlobot_core unity)
target_compile_options(test_nvm_boot PRIVATE -std=c11 -Wall -Wextra -Werror)
add_test(NAME test_nvm_boot COMMAND test_nvm_boot)

# test_motor_hw — Unity suite for the PSoC 5LP motor adapter (bead
# arlobot-v1o.2.1): adapters/psoc5/adapters/motor_hw.c compiled on the
# host against the mocked Creator APIs in test/mocks/psoc5/ (L2 layer,
# psoc5-adapter-mapping §12.6). Covers boot order (Start then explicit
# center compare, both wheels), identity µs→compare mapping with L/R
# isolation, the saturating clamp to [MOTOR_PWM_MIN_US, MOTOR_PWM_MAX_US],
# and relay pin tracking/idempotence.
add_executable(test_motor_hw
    test/test_motor_hw.c
    adapters/psoc5/adapters/motor_hw.c
    test/mocks/psoc5/mock_psoc5.c
)
target_include_directories(test_motor_hw PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/ports
    ${CMAKE_CURRENT_SOURCE_DIR}/adapters/psoc5/adapters
    ${CMAKE_CURRENT_SOURCE_DIR}/test/mocks/psoc5
)
target_link_libraries(test_motor_hw PRIVATE unity)
target_compile_options(test_motor_hw PRIVATE -std=c11 -Wall -Wextra -Werror)
add_test(NAME test_motor_hw COMMAND test_motor_hw)

# test_fault_wdt — Unity suite for the PSoC 5LP fault/watchdog adapter
# (bead arlobot-b8eo.2): adapters/psoc5/adapters/fault_wdt.c compiled on
# the host against test/mocks/psoc5/ (L2 layer). Pins the marker-first
# boot-code priority (WDT cause + hard-fault marker → code 3, the §2
# hard-fault pattern) and marker take-once semantics.
add_executable(test_fault_wdt
    test/test_fault_wdt.c
    adapters/psoc5/adapters/fault_wdt.c
    test/mocks/psoc5/mock_psoc5.c
)
target_include_directories(test_fault_wdt PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/ports
    ${CMAKE_CURRENT_SOURCE_DIR}/core
    ${CMAKE_CURRENT_SOURCE_DIR}/adapters/psoc5/adapters
    ${CMAKE_CURRENT_SOURCE_DIR}/test/mocks/psoc5
)
target_link_libraries(test_fault_wdt PRIVATE unity)
target_compile_options(test_fault_wdt PRIVATE -std=c11 -Wall -Wextra -Werror)
add_test(NAME test_fault_wdt COMMAND test_fault_wdt)

# test_dbc_psoc5 — Unity suite for the PSoC 5LP DbC fault handler (bead
# arlobot-5ud7.2): adapters/psoc5/adapters/dbc_psoc5.c compiled on the
# host against test/mocks/psoc5/ (L2 layer), plus the real fault_wdt.c
# marker channel. fault_marker_set is linker-wrapped only to log the call
# in the mock's ordered event log (and to make it an abort boundary); the
# wrap delegates to the real implementation. Pins the contractual order
# (interrupts off → relay open → record saved → marker set → spin with no
# WDT feed) and the record channel's take-once round-trip.
add_executable(test_dbc_psoc5
    test/test_dbc_psoc5.c
    adapters/psoc5/adapters/dbc_psoc5.c
    adapters/psoc5/adapters/fault_wdt.c
    test/mocks/psoc5/mock_psoc5.c
)
target_include_directories(test_dbc_psoc5 PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/ports
    ${CMAKE_CURRENT_SOURCE_DIR}/core
    ${CMAKE_CURRENT_SOURCE_DIR}/adapters/psoc5/adapters
    ${CMAKE_CURRENT_SOURCE_DIR}/test/mocks/psoc5
)
target_link_libraries(test_dbc_psoc5 PRIVATE unity)
target_compile_options(test_dbc_psoc5 PRIVATE -std=c11 -Wall -Wextra -Werror)
target_link_options(test_dbc_psoc5 PRIVATE -Wl,--wrap=fault_marker_set)
add_test(NAME test_dbc_psoc5 COMMAND test_dbc_psoc5)

# test_encoder_hw — Unity suite for the PSoC 5LP encoder adapter (bead
# arlobot-v1o.2.2): adapters/psoc5/adapters/encoder_hw.c compiled on the
# host against the mocked Creator APIs in test/mocks/psoc5/ (L2 layer,
# psoc5-adapter-mapping §10). Covers boot order (Encoder_Clock once,
# both QuadDec starts, both INVALID_IN masks), per-wheel sign
# application with L/R isolation and negative/extreme pass-through,
# clear touching only the selected wheel, and the ISR-marker INVALID_IN
# counter rules (encoder_hw_isr_note).
add_executable(test_encoder_hw
    test/test_encoder_hw.c
    adapters/psoc5/adapters/encoder_hw.c
    test/mocks/psoc5/mock_psoc5.c
)
target_include_directories(test_encoder_hw PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/ports
    ${CMAKE_CURRENT_SOURCE_DIR}/adapters/psoc5/adapters
    ${CMAKE_CURRENT_SOURCE_DIR}/test/mocks/psoc5
)
target_link_libraries(test_encoder_hw PRIVATE unity)
target_compile_options(test_encoder_hw PRIVATE -std=c11 -Wall -Wextra -Werror)
add_test(NAME test_encoder_hw COMMAND test_encoder_hw)

# test_nvm_eeprom — Unity suite for the PSoC 5LP NVRAM adapter (bead
# arlobot-v1o.2.3.1): adapters/psoc5/adapters/nvm_eeprom.c compiled on the
# host against the mocked SPC/Flash APIs in test/mocks/cyspc/ (L2 layer,
# psoc5-adapter-mapping §9.2/§9.5.6). Discharges the §9.2 matrix / §9.3
# checklist C1–C6, C8: command selection, alignment/bounds rejection with
# zero SPC calls, row iteration + addressing, feed absence (the adapter
# never feeds — arlobot-kalu.1) and the nvm_wdt_feed → fault_wdt_feed
# forwarding seam, dieTemperature ordering, per-call-site error
# propagation with SPC unlock and fail-stop, and durability (read-back
# equals the image after true; erase state 0x00).
add_executable(test_nvm_eeprom
    test/test_nvm_eeprom.c
    adapters/psoc5/adapters/nvm_eeprom.c
    test/mocks/cyspc/mock_cyspc.c
)
target_include_directories(test_nvm_eeprom PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/ports
    ${CMAKE_CURRENT_SOURCE_DIR}/adapters/psoc5/adapters
    ${CMAKE_CURRENT_SOURCE_DIR}/test/mocks/cyspc
)
target_link_libraries(test_nvm_eeprom PRIVATE unity)
target_compile_options(test_nvm_eeprom PRIVATE -std=c11 -Wall -Wextra -Werror)
add_test(NAME test_nvm_eeprom COMMAND test_nvm_eeprom)

# test_nvm_feed_compose — composed-path watchdog-feed proof (bead
# arlobot-kalu.1, ADR-0031 addendum): the blob core booted with ops == NULL
# (the production default composition, as in psoc_main.c) over the real
# PSoC adapter and the mocked SPC medium. Pins the end-to-end feed
# invariant: exactly one fault-seam feed per successfully completed row of
# a commit or erase-all, none after a failed row, none inside a row
# (lock/unlock pair). The adapter-side absence of feeding is pinned by
# test_nvm_eeprom; the mid-loop failed-row schedule by test_nvram.
add_executable(test_nvm_feed_compose
    test/test_nvm_feed_compose.c
    adapters/psoc5/adapters/nvm_eeprom.c
    test/mocks/cyspc/mock_cyspc.c
    test/dbc_test_handler.c
)
target_include_directories(test_nvm_feed_compose PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/ports
    ${CMAKE_CURRENT_SOURCE_DIR}/adapters/psoc5/adapters
    ${CMAKE_CURRENT_SOURCE_DIR}/test/mocks/cyspc
)
target_link_libraries(test_nvm_feed_compose PRIVATE arlobot_core unity)
target_compile_options(test_nvm_feed_compose PRIVATE -std=c11 -Wall -Wextra -Werror)
add_test(NAME test_nvm_feed_compose COMMAND test_nvm_feed_compose)

# test_link_usbuart — Unity suite for the PSoC 5LP USB CDC link adapter
# (bead arlobot-v1o.2.4.1): adapters/psoc5/adapters/link_usbuart.c compiled
# on the host against the mocked USBUART CDC surface in test/mocks/psoc5usb/
# (L2 layer, psoc5-adapter-mapping §11). Discharges the §11.3 matrix: boot
# nonblocking with one Start, config-edge UP/DOWN sequencing (rings cleared
# on UP, TX discarded on DOWN, CDC_Init once per configured edge), RX pump
# byte-exactness and ring-full drop with endpoint drain, TX <=64 B chunking
# and stall, link_write_all all-or-nothing, link_flush completion vs the
# 50 ms cap on a steppable clock, RX survival across link_down, no ZLP,
# and GetChar never called.
add_executable(test_link_usbuart
    test/test_link_usbuart.c
    adapters/psoc5/adapters/link_usbuart.c
    test/mocks/psoc5usb/mock_usbuart.c
)
target_include_directories(test_link_usbuart PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/ports
    ${CMAKE_CURRENT_SOURCE_DIR}/adapters/psoc5/adapters
    ${CMAKE_CURRENT_SOURCE_DIR}/test/mocks/psoc5usb
    ${CMAKE_CURRENT_SOURCE_DIR}/gen
)
target_link_libraries(test_link_usbuart PRIVATE unity)
target_compile_options(test_link_usbuart PRIVATE -std=c11 -Wall -Wextra -Werror)
add_test(NAME test_link_usbuart COMMAND test_link_usbuart)

# Apply a default to every registered test without replacing explicit budgets.
get_property(arlobot_tests DIRECTORY PROPERTY TESTS)
foreach(test_name IN LISTS arlobot_tests)
    get_property(has_timeout TEST ${test_name} PROPERTY TIMEOUT SET)
    if(NOT has_timeout)
        set_tests_properties(${test_name} PROPERTIES TIMEOUT 60)
    endif()
endforeach()

# ---- CTest label axes (beads arlobot-rz4.2, arlobot-rz4.5) --------------------
# Two orthogonal label axes for targeted runs:
#   layer — `ctest -L unit` is the fast inner loop (in-process Unity binaries,
#           no launched processes); `ctest -L system` covers the tests that
#           launch a sim binary over loopback.
#   area  — functional slice (protocol/control/nvm/cal/tune/link/bridge/tui/
#           cli) mirroring the pytest area markers in host/tests/conftest.py,
#           so `ctest -L cal` + `pytest -m cal` is one selection (make
#           test-area). LABELS is a list property, so `-L` selection composes
#           across both axes; each test carries exactly one layer and one area.
# Selection entry points live in tools/make.sh. Labels do not change what
# the full gate runs; sim_smoke is scheduled separately by ci.sh.
if(ARLO_SMOKE_PYTHON)
    # sim_smoke drives HELLO/PING framing over loopback -> protocol;
    # fi_stall_pin pins the plant-stall env -> control.
    set_tests_properties(sim_smoke PROPERTIES LABELS "system;protocol")
    set_tests_properties(fi_stall_pin PROPERTIES LABELS "system;control")
endif()
# protocol: wire format, session state machine, golden vector corpus.
set_tests_properties(
    test_vectors test_framing test_session
    PROPERTIES LABELS "unit;protocol")
# control: motion and control core — plant model, fault injection, mode FSM,
# odometry, PID, safety monitor, superloop policy, and the sim watchdog and
# core design-by-contract suites that guard the firmware control build.
# test_fault_wdt joins this group here (gap G8 of the acceptance inventory:
# it was registered with add_test but carried no LABELS at all, so label
# selection silently omitted it).
set_tests_properties(
    test_wdt test_wdt_seam test_dbc test_dbc_disabled test_dbc_host test_plant test_faultinj
    faultinj_symbol_check test_modectl test_odom test_pid test_safety test_app test_fault_wdt
    test_motor_hw test_encoder_hw test_dbc_psoc5
    PROPERTIES LABELS "unit;control")
# nvm: NVRAM blob core, file-backed adapter, boot classification, PSoC
# EEPROM adapter host tests.
set_tests_properties(
    test_nvm_file test_nvram test_nvm_boot test_nvm_eeprom test_nvm_feed_compose
    PROPERTIES LABELS "unit;nvm")
# cal: calibration table validation and lookup.
set_tests_properties(test_caltab PROPERTIES LABELS "unit;cal")
# tune: runtime config store (tunable key/value persistence).
set_tests_properties(test_config PROPERTIES LABELS "unit;tune")
# link: byte-stream link seam — PSoC USB CDC adapter host tests.
set_tests_properties(test_link_usbuart PROPERTIES LABELS "unit;link")
# No C tests exist for the bridge/tui/cli areas (host-side Python only);
# tools/test_select.sh tolerates an empty ctest label set.

# ---- acceptance label (bead arlobot-ourl.2) --------------------------------
# Third, orthogonal label axis: the C suites the acceptance inventory
# (docs/architecture/arlo-acceptance-inventory.md) cites as evidence for a
# numbered requirement. Appended to the layer;area labels above, so
# `ctest -L acceptance` runs exactly the inventoried C evidence without
# changing what any layer or area selection runs. To add or change a mapping,
# find the requirement row in the inventory and edit the list below; the
# pytest-side mapping lives in host/tests/conftest.py (ACCEPTANCE_* maps).
set(ARLO_ACCEPTANCE_TESTS
    test_vectors test_framing test_session test_modectl test_caltab test_odom
    test_pid test_config test_safety test_nvram test_nvm_file test_nvm_boot
    test_nvm_eeprom test_faultinj test_wdt test_wdt_seam test_motor_hw
    test_encoder_hw)
foreach(test_name IN LISTS ARLO_ACCEPTANCE_TESTS)
    set_property(TEST ${test_name} APPEND PROPERTY LABELS acceptance)
endforeach()
if(ARLO_SMOKE_PYTHON)
    # sim_smoke is the scripted loopback session the inventory cites for the
    # safety matrix and the M1 slice; it is also invoked directly (not through
    # ctest) by the acceptance runner, mirroring ci.sh.
    set_property(TEST sim_smoke APPEND PROPERTY LABELS acceptance)
endif()

