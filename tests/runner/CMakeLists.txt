# The program that runs a module for the spec harness and for the programs of
# tests/programs. It is not a product: swasm is a library.
cmake_minimum_required(VERSION 3.14)
project(runner C)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
if(NOT DEFINED SWASM_BUILD_FAST_INTERP)
  set(SWASM_BUILD_FAST_INTERP 1)
endif()
if(NOT DEFINED SWASM_BUILD_LIBC_BUILTIN)
  set(SWASM_BUILD_LIBC_BUILTIN 1)
endif()
if(NOT DEFINED SWASM_BUILD_LIBC_WASI)
  set(SWASM_BUILD_LIBC_WASI 1)
endif()
if(NOT DEFINED SWASM_BUILD_REF_TYPES)
  set(SWASM_BUILD_REF_TYPES 1)
endif()
if(NOT DEFINED SWASM_BUILD_SIMD)
  set(SWASM_BUILD_SIMD ${SWASM_BUILD_FAST_INTERP})
endif()

if(SWASM_LIBRARY)
  # The one of tests/crate_library.py, in the place of the features above
  get_filename_component(SWASM_ROOT_DIR ${CMAKE_CURRENT_LIST_DIR}/../.. ABSOLUTE)
  set(SWASM_C_DIR ${SWASM_ROOT_DIR}/c)
  set(SWASM_LIBS_DIR ${SWASM_ROOT_DIR}/tests/libs)
  file(STRINGS ${SWASM_C_DIR}/crate.txt _definitions REGEX "^[^#]")
  list(TRANSFORM _definitions PREPEND "-D")
  add_definitions(${_definitions})
  include_directories(${SWASM_C_DIR})
else()
  include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/runtime.cmake)
endif()
include_directories(${SWASM_LIBS_DIR} ${SWASM_C_DIR}/include
                    ${SWASM_C_DIR}/platform ${SWASM_C_DIR}/util)

add_executable(runner main.c ${SWASM_LIBS_DIR}/bh_read_file.c ${SWASM_SOURCES})
# The library of --native-lib calls the functions of the runtime
set_target_properties(runner PROPERTIES ENABLE_EXPORTS ON)
target_link_libraries(runner ${SWASM_LIBRARY} m dl pthread)
