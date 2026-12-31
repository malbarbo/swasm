# Copyright (C) 2026 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

unit_test_suite_run_modes(wasm-c-api/references
  MODES classic-interp fast-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

# The C API only passes an externref without GC
set(SWASM_BUILD_GC 0)
set(SWASM_BUILD_REF_TYPES 1)
# The instance of a thread takes the globals that the host gave to its parent
set(SWASM_BUILD_THREAD_MGR 1)
set(SWASM_BUILD_DUMP_CALL_STACK 1)
# It has the globals of the runtime, which a module may import with them
set(SWASM_BUILD_LIBC_BUILTIN 1)

include(../../unit_common.cmake)

# For c_api_test_fixture.h
include_directories(${CMAKE_CURRENT_SOURCE_DIR}/../base)

add_executable(wasm_c_api_references_test
  ${CMAKE_CURRENT_SOURCE_DIR}/wasm_c_api_references_test.cc
  ${SWASM_SOURCES}
)
target_link_libraries(wasm_c_api_references_test gtest_main)

foreach(name every_kind thread_globals)
  unit_test_compile_wat_to_wasm(
    TARGET wasm_c_api_references_test
    SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/${name}.wat
    OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/${name}.wasm
  )
endforeach()

gtest_discover_tests(wasm_c_api_references_test)
