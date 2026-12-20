# firmware/vendor/CMakeLists.txt — vendored test-framework targets (bead workspace-6zf.1.4, V0d)
#
# Pinned upstream sources live beside this file; see VENDORS.md for tag/commit/URL
# provenance and the pruning record (minimal test-support subset). Keep the
# retained trees pristine (upstream files unmodified).

# ---- unity ------------------------------------------------------------------
# Unity test framework as a static library: one TU (src/unity.c) plus its
# include dir. Test executables (bead C1+) link this target.
add_library(unity STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/unity/src/unity.c
)
target_include_directories(unity PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/unity/src)
target_compile_features(unity PUBLIC c_std_11)

# ---- cmock ------------------------------------------------------------------
# CMock runtime headers (cmock.h, cmock_internals.h) as an interface target.
#
# Notes for bead C1+ (first real test bodies):
#   * Mock *generation* is a Ruby script (vendor/cmock/lib/cmock.rb) run at
#     codegen time; this sandbox has no Ruby, so generation happens on a real
#     CI machine, not here. This target only exposes the C headers the
#     generated mocks compile against.
#   * Generated mocks also need the CMock runtime TU
#     (vendor/cmock/src/cmock.c) compiled into each test executable; C1 should
#     add it to the test targets (kept out of this INTERFACE target so vendored
#     C sources are not silently built with the core's -Werror policy).
add_library(cmock INTERFACE)
target_include_directories(cmock INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/cmock/src)
target_link_libraries(cmock INTERFACE unity)
