# Copyright (C) 2019 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

# A GC heap that grows on demand, up to the size the embedder asked for.

unit_test_suite_run_modes(gc-heap-growth
                               MODES classic-interp fast-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

set(SWASM_BUILD_GC 1)
set(SWASM_BUILD_MULTI_MODULE 1)

include(../unit_common.cmake)

add_executable(gc_heap_growth_test
  ${CMAKE_CURRENT_SOURCE_DIR}/gc_heap_growth_test.cc
  ${SWASM_SOURCES}
  ${UNCOMMON_SHARED_SOURCE}
)
target_link_libraries(gc_heap_growth_test gtest_main)
# count the times the heap asks the runtime for its roots
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_compile_definitions(gc_heap_growth_test PRIVATE COUNT_ROOTSET_WALKS=1)
  target_link_options(gc_heap_growth_test PRIVATE
                      -Wl,--wrap=wasm_runtime_traverse_gc_rootset)
endif()

gtest_discover_tests(gc_heap_growth_test)
