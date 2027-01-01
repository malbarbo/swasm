# Copyright (C) 2026 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

unit_test_suite_run_modes(libc-wasi/files MODES classic-interp fast-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

set(SWASM_BUILD_LIBC_WASI 1)
# A terminated thread leaves poll_oneoff, and proc_exit waits for the other
# threads, only with the thread manager
set(SWASM_BUILD_THREAD_MGR 1)
# The bounds are checked by the code, and not by guard pages
set(SWASM_DISABLE_HW_BOUND_CHECK 1)

include(../../unit_common.cmake)

add_executable(libc_wasi_files_test
  ${CMAKE_CURRENT_SOURCE_DIR}/wasi_fd_test.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/wasi_instance_test.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/wasi_path_test.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/wasi_poll_test.cc
  ${SWASM_SOURCES}
  ${UNCOMMON_SHARED_SOURCE}
)
target_link_libraries(libc_wasi_files_test gtest_main)

foreach(name api exit host_start no_memory no_wasi no_wasi_import no_wasi_param)
  unit_test_compile_wat_to_wasm(
    TARGET libc_wasi_files_test
    SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/${name}.wat
    OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/${name}.wasm
  )
endforeach()

gtest_discover_tests(libc_wasi_files_test PROPERTIES TIMEOUT 60)
