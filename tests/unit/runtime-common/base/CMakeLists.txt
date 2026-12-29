# Copyright (C) 2019 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# Changed by the authors of swasm from the file of WAMR

unit_test_suite_run_modes(runtime-common/base MODES classic-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

include(../../unit_common.cmake)

include_directories(${CMAKE_CURRENT_SOURCE_DIR})

file(GLOB_RECURSE source_all ${CMAKE_CURRENT_SOURCE_DIR}/*.cc)

set(unit_test_sources
  ${source_all}
  ${SWASM_SOURCES}
  ${UNCOMMON_SHARED_SOURCE}
)

add_executable(runtime_common_test ${unit_test_sources})
target_link_libraries(runtime_common_test gtest_main)

# core/version.h: the API cases compare wasm_runtime_get_version() with it.
target_include_directories(runtime_common_test PRIVATE ${SWASM_C_DIR})

# main.wasm has no source to compile it from.
unit_test_copy_wasm_files(runtime_common_test
  FILES ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/main.wasm
  DEST_DIR ${CMAKE_CURRENT_BINARY_DIR}
)

# module_malloc.wasm exports malloc/free for the wasm_runtime_module_malloc()
# and wasm_runtime_module_free() guest-offset tests.
unit_test_compile_wat_to_wasm(
  TARGET runtime_common_test
  SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/module_malloc.wat
  OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/module_malloc.wasm
)

# module_malloc_offset.wasm takes its offset from guest memory instead of the
# size argument, and can grow the memory inside malloc.
unit_test_compile_wat_to_wasm(
  TARGET runtime_common_test
  SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/module_malloc_offset.wat
  OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/module_malloc_offset.wasm
)

# api.wasm is the fixture of the wasm_runtime_common.c API cases: an import, one
# of every export kind and a populated table.
unit_test_compile_wat_to_wasm(
  TARGET runtime_common_test
  SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/api.wat
  OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/api.wasm
)

gtest_discover_tests(runtime_common_test)
