# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

# What a build with the profiling of the memory and of the GC says

unit_test_suite_run_modes(profiling MODES classic-interp fast-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

set(SWASM_BUILD_GC 1)
set(SWASM_BUILD_MEMORY_PROFILING 1)
set(SWASM_BUILD_GC_PERF_PROFILING 1)

include(../unit_common.cmake)

add_executable(profiling_test
  ${CMAKE_CURRENT_SOURCE_DIR}/profiling_test.cc
  ${SWASM_SOURCES}
  ${UNCOMMON_SHARED_SOURCE}
)
target_link_libraries(profiling_test gtest_main)

gtest_discover_tests(profiling_test)
