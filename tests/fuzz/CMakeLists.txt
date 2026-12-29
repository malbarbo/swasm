# The fuzzer of the loader, with the C of the crate. run.py builds it, with clang.
cmake_minimum_required(VERSION 3.14)
project(fuzz C ASM)

# FUZZ_CLASSIC: the classic interpreter in the place of the fast one
# FUZZ_REFERENCE: the library of reference/

get_filename_component(SWASM_C_DIR ${CMAKE_CURRENT_LIST_DIR}/../../c ABSOLUTE)
include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/target.cmake)
if(NOT SWASM_BUILD_TARGET STREQUAL "X86_64")
  message(FATAL_ERROR "the fuzzer is only for x86-64")
endif()

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  ${SWASM_C_DIR}/crate.txt ${SWASM_C_DIR}/sources.txt)
file(STRINGS ${SWASM_C_DIR}/crate.txt _definitions REGEX "^[^#]")
# With the assertions
list(REMOVE_ITEM _definitions NDEBUG)
list(APPEND _definitions BH_DEBUG=1 BUILD_TARGET_X86_64)
if(FUZZ_CLASSIC)
  list(REMOVE_ITEM _definitions WASM_ENABLE_FAST_INTERP=1)
  list(APPEND _definitions WASM_ENABLE_CLASSIC_INTERP=1)
endif()

set(_sources ${SWASM_C_DIR}/runtime/arch/invokeNative_em64.s)
file(STRINGS ${SWASM_C_DIR}/sources.txt _lines REGEX "^[^#]")
foreach(_line IN LISTS _lines)
  separate_arguments(_words UNIX_COMMAND "${_line}")
  list(GET _words 0 _file)
  list(LENGTH _words _length)
  if(_length EQUAL 2)
    list(GET _words 1 _feature)
    if(NOT WASM_ENABLE_${_feature}=1 IN_LIST _definitions)
      continue()
    endif()
  endif()
  list(APPEND _sources ${SWASM_C_DIR}/${_file})
endforeach()

add_executable(fuzz_loader fuzz_loader.c ${_sources})
target_include_directories(fuzz_loader PRIVATE ${SWASM_C_DIR})
target_compile_definitions(fuzz_loader PRIVATE
  $<$<COMPILE_LANGUAGE:C>:${_definitions}>)
target_compile_options(fuzz_loader PRIVATE $<$<COMPILE_LANGUAGE:C>:
  -std=gnu99 -g -O1 -fno-omit-frame-pointer -Wall
  -fsanitize=fuzzer,address,undefined -fno-sanitize=alignment
  -fno-sanitize-recover=all>)
target_link_options(fuzz_loader PRIVATE -fsanitize=fuzzer,address,undefined)
target_link_libraries(fuzz_loader PRIVATE ${FUZZ_REFERENCE} m dl pthread)
