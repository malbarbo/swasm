# Copyright (C) 2026 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# Changed by the authors of swasm from the file of WAMR

unit_test_suite_run_modes(posix-thread/base MODES classic-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

include(../../unit_common.cmake)

# unit_common.cmake sets HW bound check macros for the whole directory;
# this suite picks its own values on the target below.
remove_definitions(-DWASM_DISABLE_HW_BOUND_CHECK=0
                   -DWASM_DISABLE_STACK_HW_BOUND_CHECK=0
                   -DWASM_DISABLE_HW_BOUND_CHECK=1
                   -DWASM_DISABLE_STACK_HW_BOUND_CHECK=1)

set(PLAT ${SWASM_C_DIR}/platform)

add_executable(posix-thread-base-test
  test_runner.c
  ${PLAT}/posix_thread.c
  ${PLAT}/platform_init.c
  ${PLAT}/posix_memmap.c
)

target_include_directories(posix-thread-base-test PRIVATE
  ${PLAT}
)

target_compile_definitions(posix-thread-base-test PRIVATE
  WASM_DISABLE_HW_BOUND_CHECK=1
  WASM_DISABLE_STACK_HW_BOUND_CHECK=1
)

target_link_libraries(posix-thread-base-test cmocka::cmocka pthread m)

add_test(NAME posix-thread-base-test COMMAND posix-thread-base-test)
set_tests_properties(posix-thread-base-test PROPERTIES TIMEOUT 60)
