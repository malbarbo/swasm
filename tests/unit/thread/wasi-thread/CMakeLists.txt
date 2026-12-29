# Copyright (C) 2019 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# Changed by the authors of swasm from the file of WAMR

unit_test_suite_run_modes(memory64 MODES classic-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

set(SWASM_BUILD_LIB_WASI_THREADS 1)
set(SWASM_BUILD_SHARED_MEMORY 1)

include(../../unit_common.cmake)

include_directories(${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/..)

file(GLOB_RECURSE source_all ${CMAKE_CURRENT_SOURCE_DIR}/*.cc)

set(unit_test_sources
  ${source_all}
  ${SWASM_SOURCES}
  ${UNCOMMON_SHARED_SOURCE}
)

add_executable(wasi_thread_test ${unit_test_sources})

target_link_libraries(wasi_thread_test gtest_main)

gtest_discover_tests(wasi_thread_test)

target_compile_definitions(wasi_thread_test PRIVATE
  THREAD_TEST_FIXTURE_DIR="${CMAKE_CURRENT_BINARY_DIR}")

file(GLOB wasi_thread_wat_files ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/*.wat)
foreach(wat_file IN LISTS wasi_thread_wat_files)
  get_filename_component(fixture_name ${wat_file} NAME_WE)
  set(wasm_file ${CMAKE_CURRENT_BINARY_DIR}/${fixture_name}.wasm)
  unit_test_compile_wat_to_wasm(
    TARGET wasi_thread_test
    SOURCE ${wat_file}
    OUTPUT ${wasm_file}
  )
endforeach()
