# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

# The load of a module whose imports get the values that the host gives.

unit_test_suite_run_modes(link-by-value MODES classic-interp fast-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

# As the crate, but with the libraries that give a meaning to more names
set(SWASM_BUILD_GC 1)
set(SWASM_BUILD_MULTI_MODULE 1)
set(SWASM_BUILD_EXCE_HANDLING 1)
set(SWASM_BUILD_LIBC_WASI 1)
set(SWASM_BUILD_LIBC_BUILTIN 1)
set(SWASM_BUILD_SPEC_TEST 1)

include(../unit_common.cmake)

add_executable(link_by_value_test
  ${CMAKE_CURRENT_SOURCE_DIR}/link_by_value_test.cc
  ${SWASM_SOURCES}
  ${UNCOMMON_SHARED_SOURCE}
)
target_link_libraries(link_by_value_test gtest_main)

foreach(name lib again user env names wasi wasi_start)
  unit_test_compile_wat_to_wasm(
    TARGET link_by_value_test
    SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/${name}.wat
    OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/${name}.wasm
  )
endforeach()

# wat2wasm does not read the types of the GC
unit_test_copy_wasm_files(link_by_value_test
  FILES ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/object_owner.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/object_user.wasm
  DEST_DIR ${CMAKE_CURRENT_BINARY_DIR}
)

gtest_discover_tests(link_by_value_test)
