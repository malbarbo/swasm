# Copyright (C) 2019 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

# The runtime of this suite collects the GC heap on every allocation
# (SWASM_TEST_GC).

unit_test_suite_run_modes(gc-every-allocation
                               MODES classic-interp fast-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

set(SWASM_BUILD_GC 1)
set(SWASM_TEST_GC 1)

include(../unit_common.cmake)

include_directories(${CMAKE_CURRENT_SOURCE_DIR})

add_executable(gc_every_allocation_test
  gc_every_allocation_test.cc
  ${SWASM_SOURCES}
  ${UNCOMMON_SHARED_SOURCE}
)
target_link_libraries(gc_every_allocation_test gtest_main)

gtest_discover_tests(gc_every_allocation_test)
