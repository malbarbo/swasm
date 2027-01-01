# Copyright (C) 2019 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# Changed by the authors of swasm from the file of WAMR

unit_test_suite_run_modes(wasm-memory MODES classic-interp fast-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

include(../unit_common.cmake)

include_directories(${CMAKE_CURRENT_SOURCE_DIR})

file(GLOB_RECURSE source_all ${CMAKE_CURRENT_SOURCE_DIR}/*.cc)

set(unit_test_sources
  ${source_all}
  ${SWASM_SOURCES}
  ${UNCOMMON_SHARED_SOURCE}
)

add_executable(wasm_memory_test ${unit_test_sources})
target_link_libraries(wasm_memory_test gtest_main)

unit_test_compile_wat_to_wasm(
  TARGET wasm_memory_test
  SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/memory.wat
  OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/memory.wasm
)
unit_test_compile_wat_to_wasm(
  TARGET wasm_memory_test
  SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/grow_after_host.wat
  OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/grow_after_host.wasm
)
unit_test_compile_wat_to_wasm(
  TARGET wasm_memory_test
  SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/heap_base.wat
  OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/heap_base.wasm
)
unit_test_compile_wat_to_wasm(
  TARGET wasm_memory_test
  SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/heap_base_at_end.wat
  OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/heap_base_at_end.wasm
)
unit_test_compile_wat_to_wasm(
  TARGET wasm_memory_test
  SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/heap_base_no_growth.wat
  OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/heap_base_no_growth.wasm
)

gtest_discover_tests(wasm_memory_test)
