# Copyright (C) 2019 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

# Where the interpreters put the frames and their values of 8 bytes: one that
# crosses the end of a page makes a loop much slower. With reference types and
# no GC, as the null of a reference is then not 0.

unit_test_suite_run_modes(frame-alignment
                               MODES classic-interp fast-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

set(SWASM_BUILD_REF_TYPES 1)
# only the fast interpreter has it
if(SWASM_BUILD_FAST_INTERP)
  set(SWASM_BUILD_SIMD 1)
endif()

include(../unit_common.cmake)

include_directories(${CMAKE_CURRENT_SOURCE_DIR})

add_executable(frame_alignment_test
  frame_alignment_test.cc
  ${SWASM_SOURCES}
  ${UNCOMMON_SHARED_SOURCE}
)
target_link_libraries(frame_alignment_test gtest_main)

foreach(name frames locals locals_refs locals_v128 operands places)
  unit_test_compile_wat_to_wasm(
    TARGET frame_alignment_test
    SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/${name}.wat
    OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/${name}.wasm
  )
endforeach()

gtest_discover_tests(frame_alignment_test)
