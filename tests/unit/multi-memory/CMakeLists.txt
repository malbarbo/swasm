# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

# The functions of the host in an instance with more than one memory.

unit_test_suite_run_modes(multi-memory MODES classic-interp fast-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

set(SWASM_BUILD_MULTI_MEMORY 1)

include(../unit_common.cmake)

add_executable(multi_memory_test
  ${CMAKE_CURRENT_SOURCE_DIR}/multi_memory_test.cc
  ${SWASM_SOURCES}
  ${UNCOMMON_SHARED_SOURCE}
)
target_link_libraries(multi_memory_test gtest_main)

unit_test_compile_wat_to_wasm(
  TARGET multi_memory_test
  SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/two_memories.wat
  OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/two_memories.wasm
)

gtest_discover_tests(multi_memory_test)
