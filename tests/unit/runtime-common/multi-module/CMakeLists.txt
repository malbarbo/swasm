# Copyright (C) 2019 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# Changed by the authors of swasm from the file of WAMR

unit_test_suite_run_modes(runtime-common/multi-module
  MODES classic-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

# The module registry, the module reader/destroyer and the loading-module list
# of wasm_runtime_common.c only exist in a multi-module runtime.
set(SWASM_BUILD_MULTI_MODULE 1)

include(../../unit_common.cmake)

include_directories(${CMAKE_CURRENT_SOURCE_DIR})

file(GLOB_RECURSE source_all ${CMAKE_CURRENT_SOURCE_DIR}/*.cc)

set(unit_test_sources
  ${source_all}
  ${SWASM_SOURCES}
  ${UNCOMMON_SHARED_SOURCE}
)

add_executable(runtime_common_multi_module_test ${unit_test_sources})
target_link_libraries(runtime_common_multi_module_test
  gtest_main)

# main.wasm has no source to compile it from.
unit_test_copy_wasm_files(runtime_common_multi_module_test
  FILES ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/main.wasm
  DEST_DIR ${CMAKE_CURRENT_BINARY_DIR}
)

gtest_discover_tests(runtime_common_multi_module_test)
