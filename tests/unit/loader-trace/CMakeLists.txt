# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

# What the loader prints in a build with TRACE_WASM_LOADER.

unit_test_suite_run_modes(loader-trace MODES classic-interp fast-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

set(SWASM_BUILD_GC 1)

include(../unit_common.cmake)

add_definitions(-DTRACE_WASM_LOADER=1)

add_executable(loader_trace_test
  ${CMAKE_CURRENT_SOURCE_DIR}/loader_trace_test.cc
  ${SWASM_SOURCES}
  ${UNCOMMON_SHARED_SOURCE}
)
target_link_libraries(loader_trace_test gtest_main)

unit_test_copy_wasm_files(loader_trace_test
  FILES ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/types.wasm
  DEST_DIR ${CMAKE_CURRENT_BINARY_DIR}
)

gtest_discover_tests(loader_trace_test)
