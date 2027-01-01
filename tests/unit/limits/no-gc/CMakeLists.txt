# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

# The limits of the loader without the GC, which reads the types apart

unit_test_suite_run_modes(limits/no-gc MODES classic-interp fast-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

include(../../unit_common.cmake)

add_executable(limits_no_gc_test
  ${CMAKE_CURRENT_SOURCE_DIR}/../limits_test.cc
  ${SWASM_SOURCES}
  ${UNCOMMON_SHARED_SOURCE}
)
target_link_libraries(limits_no_gc_test gtest_main)

gtest_discover_tests(limits_no_gc_test)
