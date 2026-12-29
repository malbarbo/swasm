/*
 * Copyright (C) 2026 Intel Corporation. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#include "module_bytes.h"
#include "test_helper.h"
#include "wasm.h"
#include "gtest/gtest.h"

/* The functions that a module exports, in order, and those of them that the
   runtime calls to allocate in the memory of the module. "" is none. */
struct AllocatorExports {
    const char *test;
    std::vector<std::string> exports;
    std::string malloc;
    std::string retain;
    std::string free;
};

class AllocatorExportsTest : public testing::TestWithParam<AllocatorExports>
{
  protected:
    WasmRuntimeRAII<> runtime;

    /* the name of the function, each of which is exported once */
    std::string exported(uint32_t index)
    {
        return index == (uint32_t)-1 ? "" : GetParam().exports.at(index);
    }
};

TEST_P(AllocatorExportsTest, Load)
{
    Bytes m = { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00 };
    Bytes functions, exports, codes;
    uint8_t count = 0;
    char error_buf[128] = { 0 };

    for (const std::string &function : GetParam().exports) {
        bool frees = function == "free" || function == "__release"
                     || function == "__unpin";

        functions.push_back(function == "__new" ? 1 : frees ? 2 : 0);
        append(exports, name(function.c_str()));
        append(exports, { 0x00, count++ });
        append(codes,
               code_entry({ 0x00 }, frees ? Bytes{} : Bytes{ 0x41, 0x00 }));
    }
    /* (i32) -> i32, (i32 i32) -> i32 and (i32) -> () */
    append_section(m, 0x01,
                   { 0x03, 0x60, 0x01, 0x7f, 0x01, 0x7f, 0x60, 0x02, 0x7f, 0x7f,
                     0x01, 0x7f, 0x60, 0x01, 0x7f, 0x00 });
    append_section(m, 0x03, vec(count, functions));
    append_section(m, 0x07, vec(count, exports));
    append_section(m, 0x0a, vec(count, codes));

    wasm_module_t loaded = wasm_runtime_load(m.data(), (uint32_t)m.size(),
                                             error_buf, sizeof(error_buf));
    ASSERT_NE(loaded, nullptr) << error_buf;
    WASMModule *module = (WASMModule *)loaded;
    EXPECT_EQ(exported(module->malloc_function), GetParam().malloc);
    EXPECT_EQ(exported(module->retain_function), GetParam().retain);
    EXPECT_EQ(exported(module->free_function), GetParam().free);
    wasm_runtime_unload(loaded);
}

INSTANTIATE_TEST_SUITE_P(
    , AllocatorExportsTest,
    testing::Values(
        AllocatorExports{ "malloc_first",
                          { "malloc", "free", "__new", "__pin", "__unpin" },
                          "malloc",
                          "",
                          "free" },
        AllocatorExports{ "malloc_last",
                          { "__unpin", "__pin", "__new", "free", "malloc" },
                          "malloc",
                          "",
                          "free" },
        AllocatorExports{ "malloc_and_release",
                          { "malloc", "__release" },
                          "malloc",
                          "",
                          "__release" },
        AllocatorExports{ "new_and_free",
                          { "free", "__new", "__pin", "__unpin" },
                          "__new",
                          "__pin",
                          "__unpin" },
        AllocatorExports{ "new_and_retain",
                          { "__new", "__retain", "__release" },
                          "__new",
                          "__retain",
                          "__release" },
        AllocatorExports{ "new_without_pin",
                          { "__new", "free" },
                          "",
                          "",
                          "free" },
        AllocatorExports{ "free_and_unpin",
                          { "free", "__unpin" },
                          "",
                          "",
                          "__unpin" }),
    [](const testing::TestParamInfo<AllocatorExports> &info) {
        return std::string(info.param.test);
    });
