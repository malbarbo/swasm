# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

# The C API in a build with the GC, whose reference types it does not have

unit_test_suite_run_modes(wasm-c-api/gc MODES classic-interp fast-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

set(SWASM_BUILD_GC 1)

include(../../unit_common.cmake)

# For c_api_test_fixture.h
include_directories(${CMAKE_CURRENT_SOURCE_DIR}/../base)

add_executable(wasm_c_api_gc_test
  ${CMAKE_CURRENT_SOURCE_DIR}/wasm_c_api_gc_test.cc
  ${SWASM_SOURCES}
  ${UNCOMMON_SHARED_SOURCE}
)
target_link_libraries(wasm_c_api_gc_test gtest_main)

gtest_discover_tests(wasm_c_api_gc_test)
