# Copyright (C) 2019 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# Changed by the authors of swasm from the file of WAMR

unit_test_suite_run_modes(gc MODES classic-interp fast-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

set(SWASM_BUILD_GC 1)

include(../unit_common.cmake)

include_directories(${CMAKE_CURRENT_SOURCE_DIR})

file(GLOB_RECURSE source_all ${CMAKE_CURRENT_SOURCE_DIR}/*.cc)

set(unit_test_sources
  ${source_all}
  ${SWASM_SOURCES}
  ${UNCOMMON_SHARED_SOURCE}
)

add_executable(gc_test ${unit_test_sources})
target_link_libraries(gc_test gtest_main)

# The .wast files next to these fixtures use the GC text format (struct.new,
# sub, packed field types), which WABT 1.0.37's wat2wasm cannot parse yet, so
# the .wasm files cannot be regenerated during the build and are copied as-is.
unit_test_copy_wasm_files(gc_test
  FILES
    ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/array_init.wasm
    ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/array_new_elem.wasm
    ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/array_new_fixed.wasm
    ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/elem_seg_once.wasm
    ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/empty_rec_group.wasm
    ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/extern_convert_const.wasm
    ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/func1.wasm
    ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/func2.wasm
    ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/func_finalizers.wasm
    ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/global1.wasm
    ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/heap_base_copy.wasm
    ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/nested_array_elem_any.wasm
    ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/nested_struct_field_any.wasm
    ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/object_api.wasm
    ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/only_empty_rec_groups.wasm
    ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/passive_elem_seg_other_table.wasm
    ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/reuse_holes.wasm
    ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/struct1.wasm
    ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/struct2.wasm
    ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/struct3.wasm
    ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/table1.wasm
    ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/table_anyref_i31.wasm
    ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/table_funcref.wasm
    ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/test1.wasm
    ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/test2.wasm
    ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/test3.wasm
    ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/test4.wasm
    ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/test5.wasm
    ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/test6.wasm
  DEST_DIR ${CMAKE_CURRENT_BINARY_DIR}
)

gtest_discover_tests(gc_test)
