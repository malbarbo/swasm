# Copyright (C) 2026 Intel Corporation.  All rights reserved.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

# The modules of linked_tests.h and linked_wasi_tests.h
set(LINKED_TEST_MODULES)
foreach(name
        first
        second
        third
        lib
        bad_segment
        bad_data
        bad_both
        bad_start
        after_bad
        wasi_first
        wasi_reader
        wasi_user
        wasi_exit
        wasi_writer
        wasi_main)
  list(APPEND LINKED_TEST_MODULES
       ${CMAKE_CURRENT_LIST_DIR}/wasm-apps/linked_${name}.wasm)
endforeach()
