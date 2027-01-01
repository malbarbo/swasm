# Copyright (C) 2026 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

unit_test_suite_run_modes(multi-module MODES classic-interp fast-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

set(SWASM_BUILD_GC 0)
set(SWASM_BUILD_REF_TYPES 1)
set(SWASM_BUILD_MULTI_MODULE 1)
set(SWASM_BUILD_MODULE_INST_CONTEXT 1)
set(SWASM_BUILD_LIBC_WASI 1)
set(SWASM_BUILD_TAIL_CALL 1)
set(SWASM_BUILD_CALL_INDIRECT_OVERLONG 1)
set(SWASM_BUILD_DUMP_CALL_STACK 1)

include(../unit_common.cmake)
include(linked_tests.cmake)

add_executable(multi_module_test
  ${CMAKE_CURRENT_SOURCE_DIR}/multi_module_test.cc
  ${SWASM_SOURCES}
  ${UNCOMMON_SHARED_SOURCE}
)
target_link_libraries(multi_module_test gtest_main)

unit_test_copy_wasm_files(multi_module_test
  FILES ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/counter.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/left.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/right.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/diamond.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/trap.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/half_diamond.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/shared_global.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/module_start.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/module_start_trap.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/native_start.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/reexport_lib.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/reexport_mid.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/reexport.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/reexport_wrong_type.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/late_lib.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/late.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/cycle_a.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/cycle_b.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/command.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/command_user.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/externref_lib.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/externref.wasm
        ${LINKED_TEST_MODULES}
  DEST_DIR ${CMAKE_CURRENT_BINARY_DIR}
)

gtest_discover_tests(multi_module_test)
