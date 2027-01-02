# Copyright (C) 2019 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

# fast-interp translates a function on its first call
unit_test_suite_run_modes(lazy-translation MODES fast-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

set (SWASM_BUILD_LIBC_WASI 0)
# what jwonder's modules need, so the translation's checks of the EH tables
# and of the hot memory run too
set (SWASM_BUILD_GC 1)
set (SWASM_BUILD_EXCE_HANDLING 1)
set (SWASM_BUILD_MULTI_MEMORY 1)
# a tail call to a function not translated yet, and the call stack a
# failure leaves
set (SWASM_BUILD_TAIL_CALL 1)
set (SWASM_BUILD_DUMP_CALL_STACK 1)
# the copies of a v128
set (SWASM_BUILD_SIMD 1)

include (../unit_common.cmake)

include_directories (${CMAKE_CURRENT_SOURCE_DIR})

file (GLOB_RECURSE source_all ${CMAKE_CURRENT_SOURCE_DIR}/*.cc)

set (unit_test_sources
  ${source_all}
  ${SWASM_SOURCES}
  ${UNCOMMON_SHARED_SOURCE}
)

add_executable (lazy_translation_test ${unit_test_sources})

target_link_libraries (lazy_translation_test gtest_main)

unit_test_copy_wasm_files(lazy_translation_test
  FILES ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/if_local.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/lazy.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/lazy_validation.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/chain.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/one_traverse.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/params.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/self_tail_v128.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/start_callees.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/tail.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/tail_args.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/test_branch.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/multi_memory.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/block_refs.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/v128.wasm)

gtest_discover_tests(lazy_translation_test)
