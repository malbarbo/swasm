# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

# The names of a module: of its imports, exports, functions and custom sections.

unit_test_suite_run_modes(names MODES classic-interp fast-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

set(SWASM_BUILD_GC 1)
set(SWASM_BUILD_MULTI_MODULE 1)
set(SWASM_BUILD_CUSTOM_NAME_SECTION 1)
set(SWASM_BUILD_LOAD_CUSTOM_SECTION 1)

include(../unit_common.cmake)

add_executable(names_test
  ${CMAKE_CURRENT_SOURCE_DIR}/names_test.cc
  ${SWASM_SOURCES}
  ${UNCOMMON_SHARED_SOURCE}
)
target_link_libraries(names_test gtest_main)

gtest_discover_tests(names_test)
