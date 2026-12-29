# Copyright (C) 2026 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

unit_test_suite_run_modes(runtime-common/references
  MODES classic-interp fast-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

# The map from externref to the objects of the host only exists without GC
set(SWASM_BUILD_GC 0)
set(SWASM_BUILD_REF_TYPES 1)
# The bounds are checked by the code, and not by guard pages
set(SWASM_DISABLE_HW_BOUND_CHECK 1)

include(../../unit_common.cmake)

add_executable(runtime_common_references_test
  ${CMAKE_CURRENT_SOURCE_DIR}/wasm_runtime_reference_test.cc
  ${SWASM_SOURCES}
  ${UNCOMMON_SHARED_SOURCE}
)
target_link_libraries(runtime_common_references_test gtest_main)

foreach(name references imports natives)
  unit_test_compile_wat_to_wasm(
    TARGET runtime_common_references_test
    SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/${name}.wat
    OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/${name}.wasm
  )
endforeach()

gtest_discover_tests(runtime_common_references_test)
