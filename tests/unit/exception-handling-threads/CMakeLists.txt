# Copyright (C) 2019 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

# Exception handling with the thread manager, apart from exception-handling,
# which needs GC: the GC does not run with the thread manager yet.
unit_test_suite_run_modes(exception-handling-threads MODES classic-interp fast-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

set (SWASM_BUILD_LIBC_WASI 0)
set (SWASM_BUILD_EXCE_HANDLING 1)
set (SWASM_BUILD_THREAD_MGR 1)

include (../unit_common.cmake)

include_directories (${CMAKE_CURRENT_SOURCE_DIR})

file (GLOB_RECURSE source_all ${CMAKE_CURRENT_SOURCE_DIR}/*.cc)

set (unit_test_sources
  ${source_all}
  ${SWASM_SOURCES}
  ${UNCOMMON_SHARED_SOURCE}
)

add_executable (exception_handling_threads_test ${unit_test_sources})

target_link_libraries (exception_handling_threads_test gtest_main)

unit_test_copy_wasm_files(exception_handling_threads_test
  FILES ${CMAKE_CURRENT_SOURCE_DIR}/../exception-handling/wasm-apps/catch_through_native.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/../exception-handling/wasm-apps/throw_loop.wasm)

gtest_discover_tests(exception_handling_threads_test)
