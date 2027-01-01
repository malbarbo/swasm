# Copyright (C) 2026 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# Changed by the authors of swasm from the file of WAMR

unit_test_suite_run_modes(wasm-c-api/base
  MODES classic-interp fast-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

# No SWASM_BUILD_* switch is set: the suite covers wasm_c_api.c with the default
# feature set (no GC, ref types, SIMD, memory64 or libc-wasi).  The variants
# that need one of them belong to separate suites.

include(../../unit_common.cmake)

include_directories(${CMAKE_CURRENT_SOURCE_DIR})

file(GLOB_RECURSE source_all ${CMAKE_CURRENT_SOURCE_DIR}/*.cc)

set(unit_test_sources
  ${source_all}
  ${SWASM_SOURCES}
)

add_executable(wasm_c_api_base_test ${unit_test_sources})
target_link_libraries(wasm_c_api_base_test gtest_main)

# The cases load a fixture through one file name; the extension selects the
# format of the current run mode.
# The fixtures a case loads are addressed by name only; the binary sits next to
# the generated .wasm/.aot files in ${CMAKE_CURRENT_BINARY_DIR}.  Both sources
# stay inside the instruction set of the default feature set, so the helper's
# default --enable-all is enough.
foreach(_fixture simple empty global_import host_start
                 start_calls_host start_with_imports)
  unit_test_compile_wat_to_wasm(
    TARGET wasm_c_api_base_test
    SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/${_fixture}.wat
    OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/${_fixture}.wasm
  )
endforeach()
unset(_fixture)

gtest_discover_tests(wasm_c_api_base_test)
