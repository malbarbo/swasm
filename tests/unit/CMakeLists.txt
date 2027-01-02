# Changed by the authors of swasm from the file of WAMR
# The unit tests of the C. They run on the classic interpreter, or on the fast
# one with -DSWASM_BUILD_FAST_INTERP=1.
cmake_minimum_required(VERSION 3.24)
project(unit-test)

option(SWASM_BUILD_FAST_INTERP "Run the tests on the fast interpreter" OFF)
# The suites do not test the log
set(SWASM_BUILD_LOG 0)

# googletest and cmocka ask for a version that cmake 4 does not have
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
set(CMAKE_BUILD_TYPE Debug)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_STANDARD 17)

include(FetchContent)
FetchContent_Declare(
  googletest
  URL https://github.com/google/googletest/archive/03597a01ee50ed33e9dfd640b249b4be3799d395.zip
  DOWNLOAD_EXTRACT_TIMESTAMP ON)
FetchContent_Declare(
  cmocka
  URL https://gitlab.com/cmocka/cmocka/-/archive/cmocka-2.0.1/cmocka-cmocka-2.0.1.tar.gz
  URL_HASH SHA256=44a229d3f599a593606d895b175504a642078bec8e8d8a9c30ca49c6605b621d
  DOWNLOAD_EXTRACT_TIMESTAMP ON)
FetchContent_MakeAvailable(googletest cmocka)

# Some suites ask for the target before they include unit_common.cmake
include(../../cmake/target.cmake)

include(GoogleTest)
enable_testing()

set(UNIT_COMMON_HELPERS_ONLY TRUE)
include(unit_common.cmake)
unset(UNIT_COMMON_HELPERS_ONLY)

foreach(_suite
    block-ends
    eager-translation
    exception-handling
    exception-handling-threads
    exceptions
    frame-alignment
    gc
    gc-every-allocation
    gc-heap-growth
    instruction-metering
    interpreter
    lazy-translation
    libc-builtin
    libc-wasi/double-fetch
    libc-wasi/fd-readdir
    libc-wasi/fd-renumber
    libc-wasi/files
    libc-wasi/poll-single
    libc-wasi/sockets
    limits
    limits/no-gc
    linear-memory-wasm
    linear-memory/memory32-hw
    linear-memory/memory32-sw
    linear-memory/memory64-sw
    link-by-value
    loader-checks
    loader-trace
    many-local-copies
    mem-alloc/base
    mem-alloc/corruption-check
    mem-alloc/gc
    memory64/atomic
    memory64/base
    multi-memory
    multi-module
    names
    posix-thread/base
    posix-thread/hw-bound-check
    profiling
    running-modes
    runtime-common/base
    runtime-common/multi-module
    runtime-common/references
    shared-utils
    stop
    stop/legacy
    stop/threads
    stop/threads-software-checks
    table/general-32
    table/general-64
    thread/pthread
    thread/wasi-thread
    trap-call-stack
    wasm-application/base
    wasm-c-api/base
    wasm-c-api/dump-call-stack
    wasm-c-api/gc
    wasm-c-api/multi-module
    wasm-c-api/references
    wasm-memory
    wasm-vm)
  add_subdirectory(${_suite})
endforeach()
