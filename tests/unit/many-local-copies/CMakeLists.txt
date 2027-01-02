# Copyright (C) 2019 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

# Functions whose operands need more copies of locals than the fast
# interpreter's int16 offsets reach.

unit_test_suite_run_modes(many-local-copies
                               MODES classic-interp fast-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

set(SWASM_BUILD_TAIL_CALL 1)

include(../unit_common.cmake)

include_directories(${CMAKE_CURRENT_SOURCE_DIR})

add_executable(many_local_copies_test
  many_local_copies_test.cc
  ${SWASM_SOURCES}
  ${UNCOMMON_SHARED_SOURCE}
)
target_link_libraries(many_local_copies_test gtest_main)

gtest_discover_tests(many_local_copies_test)
