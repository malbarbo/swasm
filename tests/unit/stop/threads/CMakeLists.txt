# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

# The stop of code in a build with the thread manager

unit_test_suite_run_modes(stop/threads MODES classic-interp fast-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

set(SWASM_BUILD_THREAD_MGR 1)
set(SWASM_BUILD_MULTI_MODULE 1)
set(SWASM_BUILD_SHARED_MEMORY 1)
set(SWASM_BUILD_DUMP_CALL_STACK 1)
set(SWASM_BUILD_MODULE_INST_CONTEXT 1)

include(../../unit_common.cmake)

add_executable(stop_threads_test
  ${CMAKE_CURRENT_SOURCE_DIR}/stop_threads_test.cc
  ${SWASM_SOURCES}
  ${UNCOMMON_SHARED_SOURCE}
)
target_link_libraries(stop_threads_test gtest_main)

gtest_discover_tests(stop_threads_test PROPERTIES TIMEOUT 30)
