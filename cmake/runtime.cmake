# The runtime for the unit tests and the runner, which build it with many sets
# of features. build.rs builds it for the crate.
#
# In: SWASM_BUILD_<feature>, 1 or 0, and the variables named below.
# Out: SWASM_SOURCES, the files to compile, and the definitions, options and
# include directories of the directory that includes this file.

get_filename_component(SWASM_ROOT_DIR ${CMAKE_CURRENT_LIST_DIR}/.. ABSOLUTE)
set(SWASM_C_DIR ${SWASM_ROOT_DIR}/c)
set(SWASM_LIBS_DIR ${SWASM_ROOT_DIR}/tests/libs)
enable_language(ASM)

include(${CMAKE_CURRENT_LIST_DIR}/target.cmake)

# What a feature turns on
if(NOT DEFINED SWASM_BUILD_BULK_MEMORY)
  set(SWASM_BUILD_BULK_MEMORY 1)
endif()
if(SWASM_BUILD_GC EQUAL 1)
  set(SWASM_BUILD_REF_TYPES 1)
  if(NOT DEFINED SWASM_BUILD_STRINGREF)
    set(SWASM_BUILD_STRINGREF 1)
  endif()
elseif(SWASM_BUILD_STRINGREF EQUAL 1)
  message(FATAL_ERROR "SWASM_BUILD_STRINGREF needs SWASM_BUILD_GC")
endif()
if(SWASM_BUILD_LIB_PTHREAD_SEMAPHORE EQUAL 1)
  set(SWASM_BUILD_LIB_PTHREAD 1)
endif()
if(SWASM_BUILD_LIB_WASI_THREADS EQUAL 1)
  set(SWASM_BUILD_HEAP_AUX_STACK_ALLOCATION 1)
endif()
if(SWASM_BUILD_LIB_PTHREAD EQUAL 1 OR SWASM_BUILD_LIB_WASI_THREADS EQUAL 1)
  set(SWASM_BUILD_THREAD_MGR 1)
  set(SWASM_BUILD_BULK_MEMORY 1)
  set(SWASM_BUILD_SHARED_MEMORY 1)
endif()
if(SWASM_BUILD_LIBC_WASI EQUAL 1)
  set(SWASM_BUILD_MODULE_INST_CONTEXT 1)
endif()
if(SWASM_BUILD_BULK_MEMORY EQUAL 1)
  set(SWASM_BUILD_BULK_MEMORY_OPT 1)
endif()
if(SWASM_BUILD_REF_TYPES EQUAL 1)
  set(SWASM_BUILD_CALL_INDIRECT_OVERLONG 1)
endif()
if(SWASM_BUILD_EXCE_HANDLING EQUAL 1)
  set(SWASM_BUILD_TAGS 1)
endif()
if(SWASM_BUILD_MEMORY64 EQUAL 1)
  set(SWASM_DISABLE_HW_BOUND_CHECK 1)
endif()
if(SWASM_DISABLE_HW_BOUND_CHECK EQUAL 1)
  set(SWASM_DISABLE_STACK_HW_BOUND_CHECK 1)
endif()
if(SWASM_BUILD_FAST_INTERP EQUAL 1)
  set(SWASM_BUILD_CLASSIC_INTERP 0)
else()
  set(SWASM_BUILD_CLASSIC_INTERP 1)
endif()

# What an interpreter does not have
if(SWASM_BUILD_FAST_INTERP EQUAL 1 AND SWASM_BUILD_MEMORY64 EQUAL 1)
  message(FATAL_ERROR "the fast interpreter has no memory64")
endif()
if(SWASM_BUILD_CLASSIC_INTERP EQUAL 1 AND SWASM_BUILD_SIMD EQUAL 1)
  message(FATAL_ERROR "the classic interpreter has no SIMD")
endif()

# The features that are off in c/config.h
foreach(_feature
    BRANCH_HINTS BULK_MEMORY BULK_MEMORY_OPT CALL_INDIRECT_OVERLONG
    COPY_CALL_STACK CUSTOM_NAME_SECTION DUMP_CALL_STACK EXCE_HANDLING
    EXTENDED_CONST_EXPR FAST_INTERP FUZZ_TEST GC GC_PERF_PROFILING
    GLOBAL_HEAP_POOL HEAP_AUX_STACK_ALLOCATION INSTRUCTION_METERING
    LIBC_BUILTIN LIBC_WASI LIB_PTHREAD LIB_PTHREAD_SEMAPHORE LIB_WASI_THREADS
    LOAD_CUSTOM_SECTION MEMORY64 MEMORY_PROFILING MEMORY_TRACING
    MODULE_INST_CONTEXT MULTI_MEMORY MULTI_MODULE OPCODE_COUNTER
    PERF_PROFILING REF_TYPES SHARED_MEMORY SIMD SPEC_TEST STRINGREF TAGS
    TAIL_CALL THREAD_MGR WASI_TEST WORD_ALIGN_READ)
  if(SWASM_BUILD_${_feature} EQUAL 1)
    add_definitions(-DWASM_ENABLE_${_feature}=1)
  endif()
endforeach()
# The ones that are on
foreach(_feature GC_HEAP_RESERVE LAZY_TRANSLATION LOG SHRUNK_MEMORY)
  if(DEFINED SWASM_BUILD_${_feature} AND NOT SWASM_BUILD_${_feature})
    add_definitions(-DWASM_ENABLE_${_feature}=0)
  endif()
endforeach()
foreach(_feature
    HW_BOUND_CHECK STACK_HW_BOUND_CHECK WAKEUP_BLOCKING_OP)
  if(SWASM_DISABLE_${_feature} EQUAL 1)
    add_definitions(-DWASM_DISABLE_${_feature}=1)
  endif()
endforeach()
if(SWASM_CONFIGURABLE_BOUNDS_CHECKS EQUAL 1)
  add_definitions(-DWASM_CONFIGURABLE_BOUNDS_CHECKS=1)
endif()
if(SWASM_BUILD_ALLOC_WITH_USER_DATA EQUAL 1)
  add_definitions(-DWASM_MEM_ALLOC_WITH_USER_DATA=1)
endif()
if(SWASM_BUILD_ALLOC_WITH_USAGE EQUAL 1)
  add_definitions(-DWASM_MEM_ALLOC_WITH_USAGE=1)
endif()
if(SWASM_BUILD_GC_HEAP_VERIFY EQUAL 1)
  add_definitions(-DBH_ENABLE_GC_VERIFY=1)
endif()
if(SWASM_BUILD_GC_CORRUPTION_CHECK EQUAL 1)
  add_definitions(-DBH_ENABLE_GC_CORRUPTION_CHECK=1)
endif()
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
  add_definitions(-DBH_DEBUG=1)
endif()
# A collection at each allocation, or at each SWASM_TEST_GC_INTERVAL ones
if(SWASM_BUILD_GC EQUAL 1 AND SWASM_TEST_GC EQUAL 1)
  if(NOT DEFINED SWASM_TEST_GC_INTERVAL)
    set(SWASM_TEST_GC_INTERVAL 1)
  elseif(NOT SWASM_TEST_GC_INTERVAL MATCHES "^[1-9][0-9]*$")
    message(FATAL_ERROR "SWASM_TEST_GC_INTERVAL must be a positive integer")
  endif()
  add_definitions(-DGC_IN_EVERY_ALLOCATION=${SWASM_TEST_GC_INTERVAL})
endif()

# The sizes
if(DEFINED SWASM_APP_THREAD_STACK_SIZE_MAX)
  add_definitions(-DAPP_THREAD_STACK_SIZE_MAX=${SWASM_APP_THREAD_STACK_SIZE_MAX})
endif()
if(DEFINED SWASM_BUILD_GC_HEAP_SIZE_DEFAULT)
  add_definitions(-DGC_HEAP_SIZE_DEFAULT=${SWASM_BUILD_GC_HEAP_SIZE_DEFAULT})
endif()
if(SWASM_BUILD_GLOBAL_HEAP_SIZE GREATER 0)
  add_definitions(-DWASM_GLOBAL_HEAP_SIZE=${SWASM_BUILD_GLOBAL_HEAP_SIZE})
elseif(SWASM_BUILD_SPEC_TEST EQUAL 1)
  # 300 MiB: the suites have modules with large memories
  add_definitions(-DWASM_GLOBAL_HEAP_SIZE=314572800)
endif()
if(SWASM_BUILD_STACK_GUARD_SIZE GREATER 0)
  add_definitions(-DWASM_STACK_GUARD_SIZE=${SWASM_BUILD_STACK_GUARD_SIZE})
endif()

# The target and the platform
add_definitions(
  -DBUILD_TARGET_${SWASM_BUILD_TARGET} -D_GNU_SOURCE -DWASM_HAVE_MREMAP=1
  -DBH_MALLOC=wasm_runtime_malloc -DBH_FREE=wasm_runtime_free)
if(SWASM_BUILD_TARGET MATCHES "AARCH64|ARM|THUMB")
  add_definitions(-DBUILD_TARGET="${SWASM_BUILD_TARGET}")
endif()
if(NOT SWASM_DISABLE_WRITE_GS_BASE EQUAL 0)
  add_definitions(-DWASM_DISABLE_WRITE_GS_BASE=1)
endif()

add_compile_options(
  -ffunction-sections -fdata-sections -fPIC
  -Wall -Wextra -Wformat -Wformat-security -Wundef -Wdouble-promotion
  -Wno-unused-parameter
  $<$<COMPILE_LANGUAGE:C>:-std=gnu99>
  $<$<COMPILE_LANGUAGE:C>:-Wshadow>
  $<$<COMPILE_LANGUAGE:C>:-Wimplicit-function-declaration>
  $<$<COMPILE_LANGUAGE:C>:-Wincompatible-pointer-types>)
if(SWASM_BUILD_TARGET MATCHES "X86" AND CMAKE_C_COMPILER_ID STREQUAL "GNU")
  add_compile_options(-mindirect-branch-register)
endif()

# SWASM_BUILD_SANITIZER: asan, ubsan and tsan, as a list
if(SWASM_BUILD_SANITIZER)
  string(REPLACE "," ";" _sanitizers "${SWASM_BUILD_SANITIZER}")
  set(_flags "")
  foreach(_sanitizer IN LISTS _sanitizers)
    if(_sanitizer STREQUAL "asan")
      list(APPEND _flags address)
    elseif(_sanitizer STREQUAL "ubsan")
      list(APPEND _flags undefined)
    elseif(_sanitizer STREQUAL "tsan")
      list(APPEND _flags thread)
    else()
      message(FATAL_ERROR "unknown sanitizer ${_sanitizer}")
    endif()
  endforeach()
  list(JOIN _flags "," _flags)
  set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -g -O1 -fno-omit-frame-pointer -fno-sanitize-recover=all -fsanitize=${_flags} -fno-sanitize=alignment")
  set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -fsanitize=${_flags}")
endif()
if(COLLECT_CODE_COVERAGE)
  add_compile_options(--coverage -O0 -g)
  link_libraries(gcov)
  add_definitions(-DCOLLECT_CODE_COVERAGE)
endif()

include_directories(${SWASM_C_DIR})

# SWASM_STRINGREF_IMPL_SOURCE: a file with another implementation of stringref
if(SWASM_BUILD_STRINGREF EQUAL 1 AND NOT DEFINED SWASM_STRINGREF_IMPL_SOURCE)
  set(SWASM_BUILD_STRINGREF_STUB 1)
endif()

set(SWASM_SOURCES ${SWASM_STRINGREF_IMPL_SOURCE})
file(STRINGS ${SWASM_C_DIR}/sources.txt _lines REGEX "^[^#]")
foreach(_line IN LISTS _lines)
  separate_arguments(_words UNIX_COMMAND "${_line}")
  list(GET _words 0 _file)
  list(LENGTH _words _length)
  if(_length EQUAL 2)
    list(GET _words 1 _feature)
    if(NOT SWASM_BUILD_${_feature} EQUAL 1)
      continue()
    endif()
  endif()
  list(APPEND SWASM_SOURCES ${SWASM_C_DIR}/${_file})
endforeach()

if(SWASM_BUILD_INVOKE_NATIVE_GENERAL EQUAL 1)
  set(_arch general.c)
elseif(SWASM_BUILD_TARGET MATCHES "^(X86_64|AMD_64)$")
  set(_arch em64)
elseif(SWASM_BUILD_TARGET STREQUAL "X86_32")
  set(_arch ia32.s)
elseif(SWASM_BUILD_TARGET MATCHES "AARCH64")
  set(_arch aarch64)
elseif(SWASM_BUILD_TARGET MATCHES "RISCV")
  set(_arch riscv.S)
elseif(SWASM_BUILD_TARGET MATCHES "^(ARM|THUMB)(_VFP)?$")
  string(TOLOWER ${SWASM_BUILD_TARGET}.s _arch)
elseif(SWASM_BUILD_TARGET STREQUAL "MIPS")
  set(_arch mips.s)
else()
  message(FATAL_ERROR "unknown target ${SWASM_BUILD_TARGET}")
endif()
if(NOT _arch MATCHES "\\.")
  if(SWASM_BUILD_SIMD EQUAL 1)
    string(APPEND _arch _simd)
  endif()
  string(APPEND _arch .s)
endif()
list(APPEND SWASM_SOURCES ${SWASM_C_DIR}/runtime/arch/invokeNative_${_arch})

# The libraries that only the tests use
if(SWASM_BUILD_LIBC_BUILTIN EQUAL 1)
  list(APPEND SWASM_SOURCES ${SWASM_LIBS_DIR}/libc_builtin_wrapper.c)
endif()
if(SWASM_BUILD_LIB_PTHREAD EQUAL 1)
  list(APPEND SWASM_SOURCES ${SWASM_LIBS_DIR}/lib_pthread_wrapper.c)
endif()
if(SWASM_BUILD_LIB_WASI_THREADS EQUAL 1)
  list(APPEND SWASM_SOURCES ${SWASM_LIBS_DIR}/lib_wasi_threads_wrapper.c
       ${SWASM_LIBS_DIR}/tid_allocator.c)
endif()

if(SWASM_BUILD_SIMD EQUAL 1)
  # The fast interpreter runs the SIMD instructions with SIMDe
  add_definitions(-DWASM_ENABLE_SIMDE=1)
  include(FetchContent)
  set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
  FetchContent_Declare(simde
    GIT_REPOSITORY https://github.com/simd-everywhere/simde
    GIT_TAG v0.8.2)
  FetchContent_MakeAvailable(simde)
  include_directories(SYSTEM ${simde_SOURCE_DIR})
endif()
