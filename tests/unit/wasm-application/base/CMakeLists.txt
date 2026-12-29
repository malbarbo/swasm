# Copyright (C) 2026 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# Changed by the authors of swasm from the file of WAMR

# wasm_application.c behaves differently depending on the feature switches
# (the libc-wasi entry point, memory64, GC ref types), so its cases are
# grouped by feature set: this directory covers the default one, and later
# variants get their own subdirectory.
unit_test_suite_run_modes(wasm-application/base
  MODES classic-interp fast-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

# No SWASM_BUILD_* switch is set: the suite covers wasm_application.c with the
# default feature set (no GC, ref types, SIMD, memory64 or libc-wasi).  The
# variants that need one of them belong to separate suites.

include(../../unit_common.cmake)

include_directories(${CMAKE_CURRENT_SOURCE_DIR})

file(GLOB_RECURSE source_all ${CMAKE_CURRENT_SOURCE_DIR}/*.cc)

set(unit_test_sources
  ${source_all}
  ${SWASM_SOURCES}
)

add_executable(wasm_application_base_test ${unit_test_sources})
target_link_libraries(wasm_application_base_test gtest_main)

# The cases load a fixture through one file name; the extension selects the
# format of the current run mode.
set(_wasm_application_fixtures
  main_no_params
  main_returns_i32
  main_argc_argv
  main_argc_argv_void
  main_argc_argv_symbol
  main_both_symbols
  main_underscore
  main_missing
  main_import
  main_bad_param_count
  main_bad_param_types_lo
  main_bad_param_types_hi
  main_bad_result_type
  main_too_many_results
  main_trap
  funcs
  funcs_import
)

foreach(_fixture IN LISTS _wasm_application_fixtures)
  unit_test_compile_wat_to_wasm(
    TARGET wasm_application_base_test
    SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/${_fixture}.wat
    OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/${_fixture}.wasm
    FLAGS --disable-simd --disable-bulk-memory --disable-reference-types
  )
endforeach()
unset(_wasm_application_fixtures)
unset(_fixture)

gtest_discover_tests(wasm_application_base_test)
