# Only the classic interpreter has the legacy exceptions, and not with GC
unit_test_suite_run_modes(stop/legacy MODES classic-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

set(SWASM_BUILD_STOP 1)
set(SWASM_BUILD_EXCE_HANDLING 1)

include(../../unit_common.cmake)

add_executable(stop_legacy_test
  ${CMAKE_CURRENT_SOURCE_DIR}/../stop_test.cc
  ${SWASM_SOURCES}
  ${UNCOMMON_SHARED_SOURCE}
)
target_link_libraries(stop_legacy_test gtest_main)

unit_test_compile_wat_to_wasm(
  TARGET stop_legacy_test
  SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/../wasm-apps/legacy.wat
  OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/legacy.wasm
)

gtest_discover_tests(stop_legacy_test PROPERTIES TIMEOUT 30)
