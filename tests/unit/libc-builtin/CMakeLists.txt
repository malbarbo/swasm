# Copyright (C) 2019 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# Changed by the authors of swasm from the file of WAMR

unit_test_suite_run_modes(libc-builtin MODES classic-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

# The cases resolve printf/malloc/snprintf/free through the libc-builtin
# native functions.
set(SWASM_BUILD_LIBC_BUILTIN 1)

include(../unit_common.cmake)

include_directories(${CMAKE_CURRENT_SOURCE_DIR})

file(GLOB_RECURSE source_all ${CMAKE_CURRENT_SOURCE_DIR}/*.cc)

set(unit_test_sources
  ${source_all}
  ${SWASM_SOURCES}
)

add_executable(libc_builtin_test ${unit_test_sources})
target_link_libraries(libc_builtin_test gtest_main)
gtest_discover_tests(libc_builtin_test)
