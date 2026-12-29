# Copyright (C) 2019 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

unit_test_suite_run_modes(mem-alloc/corruption-check MODES classic-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

# The allocator checks each link it follows: a heap whose links were
# overwritten is marked corrupted, and nothing is written outside it.
set(SWASM_BUILD_GC_CORRUPTION_CHECK 1)

include(../../unit_common.cmake)

set(TEST_SOURCES
  ../test_runner.c
  ${SWASM_SOURCES}
)

add_executable(mem-alloc-corruption-check-test ${TEST_SOURCES})

# Add include directories for mem-alloc internals
target_include_directories(mem-alloc-corruption-check-test PRIVATE
  ${SWASM_C_DIR}/util
)

target_link_libraries(mem-alloc-corruption-check-test cmocka::cmocka m)

add_test(NAME mem-alloc-corruption-check-test
         COMMAND mem-alloc-corruption-check-test)
set_tests_properties(mem-alloc-corruption-check-test PROPERTIES TIMEOUT 60)
