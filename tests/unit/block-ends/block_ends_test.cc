/*
 * Copyright (C) 2019 Intel Corporation. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#include <chrono>

#include "module_bytes.h"
#include "test_helper.h"
#include "gtest/gtest.h"

class BlockEndsTest : public testing::Test
{
  protected:
    WasmRuntimeRAII<64 * 1024 * 1024> runtime;
};

/* Each turn of a loop leaves three large blocks with a br, and goes through
   a large if or its else. The blocks start 64 KB apart, so their addresses
   fall in one set of the classic interpreter's cache of block ends, which
   has room for two: no br may read its block to
   the end to find it. The limit leaves room for a slow build. */
TEST_F(BlockEndsTest, BranchesOutOfLargeBlocks)
{
    const uint32_t nops = 64 * 1024 - 5, turns = 100000;
    Bytes body = { 0x03, 0x40 };              /* loop */
    Bytes block = { 0x02, 0x40, 0x0c, 0x00 }; /* block br 0 */

    append(block, { 0x01 }, nops);
    block.push_back(0x0b); /* end */
    append(body, block, 3);
    /* local.get 0 i32.const 1 i32.and if (result i32) i32.const 1 br 0 nops
       else i32.const 2 br 0 nops end */
    append(body, { 0x20, 0x00, 0x41, 0x01, 0x71, 0x04, 0x7f, 0x41, 0x01, 0x0c,
                   0x00 });
    append(body, { 0x01 }, nops);
    append(body, { 0x05, 0x41, 0x02, 0x0c, 0x00 });
    append(body, { 0x01 }, nops);
    body.push_back(0x0b);
    /* local.get 1 i32.add local.set 1, then local.get 0 i32.const 1 i32.sub
       local.tee 0 br_if 0 end local.get 1 */
    append(body, { 0x20, 0x01, 0x6a, 0x21, 0x01, 0x20, 0x00, 0x41, 0x01, 0x6b,
                   0x22, 0x00, 0x0d, 0x00, 0x0b, 0x20, 0x01 });

    Bytes bytes = module_with({ 0x7f }, { 0x7f }, { 0x7f }, body);
    char error[128] = { 0 };
    wasm_module_t module = wasm_runtime_load(
        bytes.data(), (uint32_t)bytes.size(), error, sizeof(error));
    ASSERT_NE(module, nullptr) << error;
    wasm_module_inst_t inst =
        wasm_runtime_instantiate(module, 64 * 1024, 0, error, sizeof(error));
    ASSERT_NE(inst, nullptr) << error;
    wasm_function_inst_t func =
        wasm_runtime_lookup_function(inst, wasm_name_of("run"));
    wasm_exec_env_t exec_env = wasm_runtime_create_exec_env(inst, 64 * 1024);
    uint32_t argv[1] = { turns };

    auto start = std::chrono::steady_clock::now();
    EXPECT_TRUE(wasm_runtime_call_wasm(exec_env, func, 1, argv))
        << wasm_runtime_get_exception(inst);
    auto elapsed = std::chrono::steady_clock::now() - start;

    /* the odd turns add 1, the even ones 2 */
    EXPECT_EQ(argv[0], turns / 2 * 3);
    EXPECT_LT(
        std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count(),
        2000);
    wasm_runtime_destroy_exec_env(exec_env);
    wasm_runtime_deinstantiate(inst);
    wasm_runtime_unload(module);
}
