# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

# The number of each exception

unit_test_suite_run_modes(exceptions MODES classic-interp fast-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

set(SWASM_BUILD_GC 1)
set(SWASM_BUILD_EXCE_HANDLING 1)
set(SWASM_BUILD_MULTI_MODULE 1)

include(../unit_common.cmake)

add_executable(exceptions_test
  ${CMAKE_CURRENT_SOURCE_DIR}/exceptions_test.cc
  ${SWASM_SOURCES}
  ${UNCOMMON_SHARED_SOURCE}
)
target_link_libraries(exceptions_test gtest_main)

unit_test_copy_wasm_files(exceptions_test
  FILES ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/traps.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/calls_traps.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/constants.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/functions.wasm)

gtest_discover_tests(exceptions_test)
