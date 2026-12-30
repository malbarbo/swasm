# Copyright (C) 2026 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

unit_test_suite_run_modes(libc-wasi/poll-single MODES classic-interp fast-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

# The tests of poll_oneoff of ../files, without the thread manager
set(SWASM_BUILD_STOP 1)
set(SWASM_BUILD_LIBC_WASI 1)
# The bounds are checked by the code, and not by guard pages
set(SWASM_DISABLE_HW_BOUND_CHECK 1)

include(../../unit_common.cmake)

add_executable(libc_wasi_poll_test
  ${CMAKE_CURRENT_SOURCE_DIR}/../files/wasi_poll_test.cc
  ${SWASM_SOURCES}
  ${UNCOMMON_SHARED_SOURCE}
)
target_link_libraries(libc_wasi_poll_test gtest_main)

unit_test_compile_wat_to_wasm(
  TARGET libc_wasi_poll_test
  SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/../files/wasm-apps/api.wat
  OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/api.wasm
)

gtest_discover_tests(libc_wasi_poll_test PROPERTIES TIMEOUT 60)
