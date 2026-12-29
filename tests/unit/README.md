# The unit tests of the C

Each directory is a suite, a CMake directory of its own that `CMakeLists.txt`
adds: the suites differ in what they build of the runtime. They use GoogleTest,
and the ones written in C use cmocka.

    cmake -S tests/unit -B build/unit
    cmake --build build/unit -j
    ctest --test-dir build/unit -j 8 --output-on-failure

That runs the classic interpreter; `-DSWASM_BUILD_FAST_INTERP=1` builds the
fast one, which has suites of its own. `tests/check.py` runs both.

## A new suite

```cmake
unit_test_suite_run_modes(new-suite MODES classic-interp fast-interp)
if(NOT UNIT_TEST_SUITE_ENABLED)
  return()
endif()

set(SWASM_BUILD_LIBC_BUILTIN 1)

include(../unit_common.cmake)

add_executable(new_suite_test
  ${CMAKE_CURRENT_SOURCE_DIR}/new_suite_test.cc
  ${SWASM_SOURCES}
)
target_link_libraries(new_suite_test gtest_main)

unit_test_compile_wat_to_wasm(
  TARGET new_suite_test
  SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/wasm-apps/module.wat
  OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/module.wasm
)

gtest_discover_tests(new_suite_test)
```

- The modes come first, so that a build of another interpreter skips the suite.
- The `SWASM_BUILD_*` options come before `unit_common.cmake`, which chooses
  from them the sources (`SWASM_SOURCES`) and the `WASM_ENABLE_*` macros. Set
  only what the suite needs, and never a `WASM_ENABLE_*` by hand. The
  interpreter comes from the command line of cmake, never from a suite.
- What depends on the interpreter looks at `SWASM_BUILD_FAST_INTERP`.
- A suite in C links `cmocka::cmocka` and calls `add_test`.
- `common/` has what the suites share: a runtime, a module and an instance that
  end with their scope (`test_helper.h`), modules written as bytes
  (`module_bytes.h`), and an allocator that fails on demand
  (`failing_allocator.h`).

## The modules

A module is compiled from its source when the tests are built:
`unit_test_compile_wat_to_wasm` calls `wat2wasm`, and
`unit_test_compile_c_to_wasm` the compiler of wasi-sdk. `wat2wasm` does not
read the text of the GC types: those modules are in the repository beside
their `.wat`, made with `wasm-tools parse`, and
`unit_test_copy_wasm_files` copies them. Make the `.wasm` again in the same
commit that changes its `.wat`.
