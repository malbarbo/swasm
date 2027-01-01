/*
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#include <cstdio>

#include "loaded_module.h"

TEST(LoaderTraceTest, each_type_is_printed_in_the_text_format)
{
    WasmRuntimeRAII<512 * 1024> runtime;

    testing::internal::CaptureStdout();
    LoadedModule module("types");
    fflush(stdout);
    EXPECT_EQ("type 0 = struct (field i32) (field (mut i64))\n"
              "type 1 = array (mut i8)\n"
              "type 2 = func [i32] -> [(ref null 0)]\n"
              "type 3 = sub final 0 struct (field i32) (field (mut i64))\n"
              "import table type: funcref\n"
              "import global type: (ref null 0)\n"
              "func 0, local types: [i64 (ref null 1)]\n"
              "table type: (ref null 0)\n"
              "global type: f64\n"
              "global type: (ref null 1)\n",
              testing::internal::GetCapturedStdout());
}
