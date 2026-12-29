# Copyright (C) 2026 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

# Modules that the loader must refuse, with the message, or load

unit_test_suite_run_modes(loader-checks MODES classic-interp fast-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

set(SWASM_BUILD_GC 1)
set(SWASM_BUILD_STRINGREF 1)
set(SWASM_BUILD_EXCE_HANDLING 1)
set(SWASM_BUILD_BULK_MEMORY 1)
set(SWASM_BUILD_EXTENDED_CONST_EXPR 1)
if(SWASM_BUILD_FAST_INTERP)
  # the classic interpreter does not support it
  set(SWASM_BUILD_SIMD 1)
endif()

include(../unit_common.cmake)

add_executable(loader_checks_test
  loader_checks_test.cc
  allocator_exports_test.cc
  block_params_test.cc
  ${SWASM_SOURCES}
  ${UNCOMMON_SHARED_SOURCE}
)
target_link_libraries(loader_checks_test gtest_main)

gtest_discover_tests(loader_checks_test)
