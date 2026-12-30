# Copyright (C) 2026 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# Changed by the authors of swasm from the file of WAMR

unit_test_suite_run_modes(linear-memory-memory32-sw MODES classic-interp fast-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()
set(SWASM_BUILD_MEMORY64 0)
set(SWASM_DISABLE_HW_BOUND_CHECK 1)

include(../../unit_common.cmake)

set(LINEAR_MEMORY_TEST_SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/../linear_memory_test.cc)

set(unit_test_sources
  ${LINEAR_MEMORY_TEST_SOURCE}
  ${SWASM_SOURCES}
  ${UNCOMMON_SHARED_SOURCE}
)

add_executable(linear_memory_test_memory32-sw ${unit_test_sources})
target_link_libraries(linear_memory_test_memory32-sw gtest_main)
gtest_discover_tests(linear_memory_test_memory32-sw TEST_PREFIX linear_memory_test_memory32-sw.)

foreach(name access_mem32 no_pages)
  unit_test_compile_wat_to_wasm(
    TARGET linear_memory_test_memory32-sw
    SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/../wasm-apps/${name}.wat
    OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/${name}.wasm
  )
endforeach()
