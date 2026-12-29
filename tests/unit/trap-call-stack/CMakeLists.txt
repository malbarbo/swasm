# Copyright (C) 2019 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

# The call stack a trap leaves, which only exists with call-stack dumping.
# On a 64-bit target the memory bounds are checked by the hardware by
# default, and an access out of bounds leaves the interpreter by a signal.

unit_test_suite_run_modes(trap-call-stack
                               MODES classic-interp fast-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

set(SWASM_BUILD_DUMP_CALL_STACK 1)
set(SWASM_BUILD_COPY_CALL_STACK 1)
set(SWASM_BUILD_TAIL_CALL 1)

include(../unit_common.cmake)

include_directories(${CMAKE_CURRENT_SOURCE_DIR})

add_executable(trap_call_stack_test
  trap_call_stack_test.cc
  ${SWASM_SOURCES}
  ${UNCOMMON_SHARED_SOURCE}
)
target_link_libraries(trap_call_stack_test gtest_main)

gtest_discover_tests(trap_call_stack_test)
