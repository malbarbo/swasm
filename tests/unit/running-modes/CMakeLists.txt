# Copyright (C) 2019 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# Changed by the authors of swasm from the file of WAMR

unit_test_suite_run_modes(running-modes
  MODES classic-interp fast-interp
)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

# The behavior of the fast interpreter is only exercised on X86_64
# unit-test builds (see .github/workflows/unit_test.yml); skip the suite
# on other targets for these modes to avoid untested combinations.
if(NOT SWASM_BUILD_TARGET STREQUAL "X86_64")
  if(SWASM_BUILD_FAST_INTERP)
    return()
  endif()
endif()

# The wasm-apps fixtures (mytest.c/hello.c) call printf/malloc/snprintf/
# free, which resolve to the libc-builtin native functions, so the suite
# needs LIBC_BUILTIN (dropping it fails
# wasm_runtime_set_and_get_running_mode_complex).
set(SWASM_BUILD_LIBC_BUILTIN 1)

include(../unit_common.cmake)

include_directories(${CMAKE_CURRENT_SOURCE_DIR})

file(GLOB_RECURSE source_all ${CMAKE_CURRENT_SOURCE_DIR}/*.cc)

set(unit_test_sources
  ${SWASM_SOURCES}
  ${UNCOMMON_SHARED_SOURCE}
  ${source_all}
)

add_executable(wasm_running_modes_test ${unit_test_sources})
target_link_libraries(wasm_running_modes_test gtest_main)

unit_test_compile_c_to_wasm(
  TARGET wasm_running_modes_test
  SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps
  DEST_DIR ${CMAKE_CURRENT_BINARY_DIR}
)

gtest_discover_tests(wasm_running_modes_test)
