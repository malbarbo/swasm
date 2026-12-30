# The fuzzers, with the C of the crate. run.py builds it, with clang.
cmake_minimum_required(VERSION 3.14)
project(fuzz C ASM)

# FUZZ_PROGRAM: loader-fast, loader-classic, run, or run-gc, which collects at each
# allocation
# FUZZ_REFERENCE: the library of reference/

get_filename_component(SWASM_C_DIR ${CMAKE_CURRENT_LIST_DIR}/../../c ABSOLUTE)
include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/target.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/sources.cmake)
if(NOT SWASM_BUILD_TARGET STREQUAL "X86_64")
  message(FATAL_ERROR "the fuzzer is only for x86-64")
endif()

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  ${SWASM_C_DIR}/crate.txt ${SWASM_C_DIR}/sources.txt)
file(STRINGS ${SWASM_C_DIR}/crate.txt _crate_definitions REGEX "^[^#]")
# With the assertions
list(REMOVE_ITEM _crate_definitions NDEBUG)
list(APPEND _crate_definitions BH_DEBUG=1 BUILD_TARGET_X86_64)

# What each part of a program is checked for. Only the program has the main function
# of libFuzzer.
set(FUZZ_SANITIZERS address,undefined)

function(sanitize target fuzzer)
  target_compile_options(${target} PRIVATE $<$<COMPILE_LANGUAGE:C>:
    -std=gnu99 -g -O1 -fno-omit-frame-pointer -Wall
    -fsanitize=${fuzzer},${FUZZ_SANITIZERS} -fno-sanitize=alignment
    -fno-sanitize-recover=all>)
  target_link_options(${target} PRIVATE -fsanitize=${fuzzer},${FUZZ_SANITIZERS})
endfunction()

# Adds an interpreter, fast or classic, to the target
function(add_interpreter target interpreter)
  set(_definitions ${_crate_definitions})
  if(interpreter STREQUAL "classic")
    list(REMOVE_ITEM _definitions WASM_ENABLE_FAST_INTERP=1)
    list(APPEND _definitions WASM_ENABLE_CLASSIC_INTERP=1)
  endif()
  foreach(_definition IN LISTS _definitions)
    if(_definition MATCHES "^WASM_ENABLE_(.*)=1$")
      set(SWASM_BUILD_${CMAKE_MATCH_1} 1)
    endif()
  endforeach()
  swasm_sources(_sources)
  target_sources(${target} PRIVATE runtime.c ${_sources}
    ${SWASM_C_DIR}/runtime/arch/invokeNative_em64.s)
  target_include_directories(${target} PRIVATE ${SWASM_C_DIR})
  target_compile_definitions(${target} PRIVATE
    $<$<COMPILE_LANGUAGE:C>:${_definitions}>)
  target_link_libraries(${target} PRIVATE m dl pthread)
endfunction()

if(FUZZ_PROGRAM MATCHES "^loader-(fast|classic)$")
  add_executable(fuzz fuzz_loader.c reference.c)
  add_interpreter(fuzz ${CMAKE_MATCH_1})
elseif(FUZZ_PROGRAM MATCHES "^run(-gc)?$")
  if(CMAKE_MATCH_1)
    list(APPEND _crate_definitions GC_IN_EVERY_ALLOCATION=1)
  endif()
  add_executable(fuzz fuzz_run.c reference.c)
  foreach(_interpreter fast classic)
    add_library(${_interpreter} SHARED engine.c)
    add_interpreter(${_interpreter} ${_interpreter})
    sanitize(${_interpreter} fuzzer-no-link)
    target_compile_definitions(${_interpreter} PRIVATE
      $<$<COMPILE_LANGUAGE:C>:FUZZ_RUN=run_${_interpreter}>)
    target_link_options(${_interpreter} PRIVATE
      -Wl,--version-script=${CMAKE_CURRENT_LIST_DIR}/engine.map)
    set_target_properties(${_interpreter} PROPERTIES
      LINK_DEPENDS ${CMAKE_CURRENT_LIST_DIR}/engine.map)
    target_link_libraries(fuzz PRIVATE ${_interpreter})
  endforeach()
else()
  message(FATAL_ERROR "no FUZZ_PROGRAM ${FUZZ_PROGRAM}")
endif()
sanitize(fuzz fuzzer)
target_link_libraries(fuzz PRIVATE ${FUZZ_REFERENCE} m dl pthread)
