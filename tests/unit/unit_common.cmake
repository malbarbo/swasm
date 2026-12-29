# Changed by the authors of swasm from the file of WAMR
# What the suites share. A suite calls unit_test_suite_run_modes, sets the
# features it needs, and includes this file, which gives it SWASM_SOURCES.

# Tell whether the suite runs with the interpreter of this build, in
# UNIT_TEST_SUITE_ENABLED.
function(unit_test_suite_run_modes suite_name)
  cmake_parse_arguments(ARG "" "" "MODES" ${ARGN})
  foreach(_mode IN LISTS ARG_MODES)
    if(NOT _mode MATCHES "^(classic|fast)-interp$")
      message(FATAL_ERROR "${suite_name}: unknown mode ${_mode}")
    endif()
  endforeach()
  if(SWASM_BUILD_FAST_INTERP)
    set(_current fast-interp)
  else()
    set(_current classic-interp)
  endif()
  if(_current IN_LIST ARG_MODES)
    set(UNIT_TEST_SUITE_ENABLED TRUE PARENT_SCOPE)
  else()
    message(STATUS "Skipping ${suite_name}: it does not run in ${_current}")
    set(UNIT_TEST_SUITE_ENABLED FALSE PARENT_SCOPE)
  endif()
endfunction()

# Copy wasm files that a suite *cannot* generate from source into the build
# tree.
#
# Only suites whose fixture exists solely as a .wasm file (no .wat/.c source to
# compile) should call this, and they should list those files explicitly with
# FILES: a SOURCE_DIR copy would also drag in the .wat sources next to them.
# Everything else must use unit_test_compile_wat_to_wasm() /
# unit_test_compile_c_to_wasm() / unit_test_compile_wasm_to_aot(),
# which keep the fixtures reproducible.  See tests/unit/README.md.
function(unit_test_copy_wasm_files target_name)
  cmake_parse_arguments(ARG "" "SOURCE_DIR;DEST_DIR;COMMENT" "FILES" ${ARGN})
  if(NOT ARG_DEST_DIR)
    set(ARG_DEST_DIR ${CMAKE_CURRENT_BINARY_DIR})
  endif()
  if(ARG_SOURCE_DIR AND ARG_FILES)
    message(FATAL_ERROR
            "unit_test_copy_wasm_files(${target_name}) accepts SOURCE_DIR or FILES, not both")
  endif()
  if(NOT ARG_COMMENT)
    set(ARG_COMMENT "Copy wasm files for ${target_name}")
  endif()

  if(ARG_SOURCE_DIR)
    add_custom_command(TARGET ${target_name} POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_directory
              ${ARG_SOURCE_DIR}
              ${ARG_DEST_DIR}
      COMMENT "${ARG_COMMENT}"
    )
  elseif(ARG_FILES)
    add_custom_command(TARGET ${target_name} POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E make_directory ${ARG_DEST_DIR}
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
              ${ARG_FILES}
              ${ARG_DEST_DIR}
      COMMENT "${ARG_COMMENT}"
    )
  else()
    message(FATAL_ERROR
            "unit_test_copy_wasm_files(${target_name}) requires SOURCE_DIR or FILES")
  endif()
endfunction()

# Compile one WAT/WAST fixture into a WASM file in the build tree.
function(unit_test_compile_wat_to_wasm)
  cmake_parse_arguments(ARG "" "TARGET;SOURCE;OUTPUT;COMMENT" "FLAGS" ${ARGN})
  if(NOT ARG_TARGET OR NOT ARG_SOURCE OR NOT ARG_OUTPUT)
    message(FATAL_ERROR
            "unit_test_compile_wat_to_wasm requires TARGET, SOURCE, and OUTPUT")
  endif()

  list(APPEND CMAKE_MODULE_PATH "${UNIT_TEST_CMAKE_DIR}")
  find_package(WABT REQUIRED COMPONENTS wat2wasm)

  if(ARG_FLAGS)
    set(_wat2wasm_flags ${ARG_FLAGS})
  else()
    # Not --enable-all: a newer wabt turns on proposals that change the
    # encoding, such as compact imports, which the runtime does not read.
    set(_wat2wasm_flags
        --enable-exceptions --enable-threads --enable-function-references
        --enable-tail-call --enable-annotations --enable-code-metadata
        --enable-gc --enable-memory64 --enable-multi-memory
        --enable-extended-const --enable-relaxed-simd
        --enable-custom-page-sizes)
  endif()
  if(NOT ARG_COMMENT)
    set(ARG_COMMENT "Compiling ${ARG_SOURCE} to ${ARG_OUTPUT}")
  endif()

  get_filename_component(_wasm_output_dir "${ARG_OUTPUT}" DIRECTORY)
  string(MD5 _fixture_target_hash "${ARG_OUTPUT}")
  set(_fixture_target "unit_test_wat2wasm_${_fixture_target_hash}")

  if(NOT TARGET ${_fixture_target})
    add_custom_command(
      OUTPUT ${ARG_OUTPUT}
      COMMAND ${CMAKE_COMMAND} -E make_directory ${_wasm_output_dir}
      COMMAND WABT::wat2wasm ${_wat2wasm_flags} ${ARG_SOURCE} -o ${ARG_OUTPUT}
      DEPENDS ${ARG_SOURCE}
      COMMENT "${ARG_COMMENT}"
      VERBATIM
    )
    add_custom_target(${_fixture_target} DEPENDS ${ARG_OUTPUT})
  endif()
  add_dependencies(${ARG_TARGET} ${_fixture_target})
endfunction()

# Build a C-based wasm fixture subproject with wasi-sdk.
function(unit_test_compile_c_to_wasm)
  cmake_parse_arguments(ARG "" "TARGET;SOURCE_DIR;DEST_DIR;TOOLCHAIN;COMMENT" "CMAKE_ARGS;OUTPUTS" ${ARGN})
  if(NOT ARG_TARGET OR NOT ARG_SOURCE_DIR OR NOT ARG_DEST_DIR)
    message(FATAL_ERROR
            "unit_test_compile_c_to_wasm requires TARGET, SOURCE_DIR, and DEST_DIR")
  endif()

  list(APPEND CMAKE_MODULE_PATH "${UNIT_TEST_CMAKE_DIR}")
  find_package(WASISDK REQUIRED)
  include(ExternalProject)

  if(ARG_TOOLCHAIN STREQUAL "pthread")
    set(_wasi_toolchain "${WASISDK_PTHREAD_TOOLCHAIN}")
  else()
    set(_wasi_toolchain "${WASISDK_TOOLCHAIN}")
  endif()
  if(NOT ARG_COMMENT)
    set(ARG_COMMENT "Building C wasm fixtures for ${ARG_TARGET}")
  endif()

  string(MD5 _fixture_target_hash "${ARG_TARGET}:${ARG_SOURCE_DIR}:${ARG_DEST_DIR}")
  set(_fixture_target "${ARG_TARGET}_c2wasm_${_fixture_target_hash}")
  set(_fixture_build_dir "${CMAKE_CURRENT_BINARY_DIR}/${_fixture_target}-build")

  ExternalProject_Add(
    ${_fixture_target}
    SOURCE_DIR ${ARG_SOURCE_DIR}
    BUILD_ALWAYS YES
    CONFIGURE_COMMAND ${CMAKE_COMMAND} -S ${ARG_SOURCE_DIR} -B ${_fixture_build_dir}
                      -DWASI_SDK_PREFIX=${WASISDK_HOME}
                      -DCMAKE_TOOLCHAIN_FILE=${_wasi_toolchain}
                      ${ARG_CMAKE_ARGS}
    BUILD_COMMAND ${CMAKE_COMMAND} --build ${_fixture_build_dir}
    INSTALL_COMMAND ${CMAKE_COMMAND} --install ${_fixture_build_dir} --prefix ${ARG_DEST_DIR}
  )
  add_dependencies(${ARG_TARGET} ${_fixture_target})
endfunction()

set(UNIT_TEST_CMAKE_DIR ${CMAKE_CURRENT_LIST_DIR}/../../cmake)

if(UNIT_COMMON_HELPERS_ONLY)
  return()
endif()

include(${UNIT_TEST_CMAKE_DIR}/runtime.cmake)

# The suites include the private headers by name
include_directories(
  ${CMAKE_CURRENT_LIST_DIR}/common ${SWASM_LIBS_DIR} ${SWASM_C_DIR}/include
  ${SWASM_C_DIR}/runtime ${SWASM_C_DIR}/gc ${SWASM_C_DIR}/capi
  ${SWASM_C_DIR}/interp ${SWASM_C_DIR}/platform ${SWASM_C_DIR}/util
  ${SWASM_C_DIR}/threads)
if(SWASM_BUILD_LIBC_WASI EQUAL 1)
  include_directories(${SWASM_C_DIR}/wasi ${SWASM_C_DIR}/wasi/include
                      ${SWASM_C_DIR}/wasi/src)
endif()

set(UNCOMMON_SHARED_SOURCE ${SWASM_LIBS_DIR}/bh_read_file.c
                           ${SWASM_LIBS_DIR}/bh_getopt.c)
