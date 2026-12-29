# Copyright (C) 2019 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

# Branches out of large blocks, whose ends the classic interpreter looks up.

unit_test_suite_run_modes(block-ends
                               MODES classic-interp fast-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

include(../unit_common.cmake)

include_directories(${CMAKE_CURRENT_SOURCE_DIR})

add_executable(block_ends_test
  block_ends_test.cc
  ${SWASM_SOURCES}
  ${UNCOMMON_SHARED_SOURCE}
)
target_link_libraries(block_ends_test gtest_main)

gtest_discover_tests(block_ends_test)
