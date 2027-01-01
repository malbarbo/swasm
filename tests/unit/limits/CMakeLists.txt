# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

# The limits of the loader

unit_test_suite_run_modes(limits MODES classic-interp fast-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

set(SWASM_BUILD_GC 1)

include(../unit_common.cmake)

add_executable(limits_test
  ${CMAKE_CURRENT_SOURCE_DIR}/limits_test.cc
  ${SWASM_SOURCES}
  ${UNCOMMON_SHARED_SOURCE}
)
target_link_libraries(limits_test gtest_main)

gtest_discover_tests(limits_test)
