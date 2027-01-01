# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

# The globals of the C API in a build in which the loader links modules too

unit_test_suite_run_modes(wasm-c-api/multi-module
  MODES classic-interp fast-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

set(SWASM_BUILD_MULTI_MODULE 1)

include(../../unit_common.cmake)

set(_base ${CMAKE_CURRENT_SOURCE_DIR}/../base)
include_directories(${_base})

add_executable(wasm_c_api_multi_module_test
  ${CMAKE_CURRENT_SOURCE_DIR}/linked_global_test.cc
  ${_base}/wasm_c_api_global_test.cc
  ${SWASM_SOURCES}
)
target_link_libraries(wasm_c_api_multi_module_test gtest_main)

unit_test_compile_wat_to_wasm(
  TARGET wasm_c_api_multi_module_test
  SOURCE ${_base}/wasm-apps/global_import.wat
  OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/global_import.wasm
)
unset(_base)

gtest_discover_tests(wasm_c_api_multi_module_test)
