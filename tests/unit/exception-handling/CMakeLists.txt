# Copyright (C) 2024 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# Changed by the authors of swasm from the file of WAMR

unit_test_suite_run_modes(exception-handling MODES classic-interp fast-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

# The cases exercise the exception-handling proposal instructions.
set(SWASM_BUILD_EXCE_HANDLING 1)

# and the references an exception holds
set(SWASM_BUILD_GC 1)

# and __cxa_throw
set(SWASM_BUILD_LIBC_BUILTIN 1)

include(../unit_common.cmake)

include_directories(${CMAKE_CURRENT_SOURCE_DIR})

file(GLOB_RECURSE source_all ${CMAKE_CURRENT_SOURCE_DIR}/*.cc)

set(unit_test_sources
  ${source_all}
  ${SWASM_SOURCES}
  ${UNCOMMON_SHARED_SOURCE}
)

add_executable(exception_handling_test ${unit_test_sources})
target_link_libraries(exception_handling_test gtest_main)

unit_test_copy_wasm_files(exception_handling_test
  FILES ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/pending_exception_gc.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/held_after_trap.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/catch_all_no_values.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/catch_mixed_values.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/catch_typed_refs.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/catch_typed_refs_mistyped.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/tag_per_instance.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/exnref_other_heap.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/legacy_rethrow_other.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/legacy_deep_handlers.wasm)

gtest_discover_tests(exception_handling_test)
