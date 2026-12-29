# Copyright (C) 2019 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

# fast-interp without the lazy translation: every function is validated and
# translated in the same traverse at load.

unit_test_suite_run_modes(eager-translation MODES fast-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

set(SWASM_BUILD_LAZY_TRANSLATION 0)

include(../unit_common.cmake)

include_directories(${CMAKE_CURRENT_SOURCE_DIR})

add_executable(eager_translation_test
  eager_translation_test.cc
  ${SWASM_SOURCES}
  ${UNCOMMON_SHARED_SOURCE}
)
target_link_libraries(eager_translation_test gtest_main)

gtest_discover_tests(eager_translation_test)
