unit_test_suite_run_modes(stop MODES classic-interp fast-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

# What the crate has that goes back or calls
set(SWASM_BUILD_STOP 1)
set(SWASM_BUILD_GC 1)
set(SWASM_BUILD_EXCE_HANDLING 1)
set(SWASM_BUILD_TAIL_CALL 1)
set(SWASM_BUILD_MULTI_MODULE 1)

include(../unit_common.cmake)

add_executable(stop_test
  ${CMAKE_CURRENT_SOURCE_DIR}/stop_test.cc
  ${SWASM_SOURCES}
  ${UNCOMMON_SHARED_SOURCE}
)
target_link_libraries(stop_test gtest_main)

unit_test_copy_wasm_files(stop_test
  FILES ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/ways_back.wasm
        ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/other.wasm)

gtest_discover_tests(stop_test PROPERTIES TIMEOUT 30)
