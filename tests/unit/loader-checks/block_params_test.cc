/*
 * Copyright (C) 2026 Intel Corporation. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#include "bh_platform.h"
#include "module_bytes.h"
#include "test_helper.h"
#include "gtest/gtest.h"

/* Blocks with params and results, which the fast interpreter copies from one
   place of the frame to another. It works out the copies at the first call of
   the function, so each case calls it. */
class BlockParamsTest : public testing::Test
{
  protected:
    void SetUp() override
    {
        RuntimeInitArgs init_args;

        memset(&init_args, 0, sizeof(init_args));
        init_args.mem_alloc_type = Alloc_With_System_Allocator;
        ASSERT_TRUE(wasm_runtime_full_init(&init_args));
    }

    void TearDown() override { wasm_runtime_destroy(); }

    /* A module that exports "run", with the first of the types, and the body
       given */
    static Bytes module(uint32_t type_count, const Bytes &types,
                        const Bytes &body)
    {
        Bytes m = { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00 };

        append_section(m, 0x01, vec(type_count, types));
        append_section(m, 0x03, { 0x01, 0x00 });
        append_section(m, 0x07, { 0x01, 0x03, 'r', 'u', 'n', 0x00, 0x00 });
        append_section(m, 0x0a, vec(1, code_entry({ 0x00 }, body)));
        return m;
    }

    /* Call run with the param. Return its result, or the trap. */
    static std::string run(Bytes bytes, uint32_t param)
    {
        char error_buf[128] = { 0 };
        std::string result;
        wasm_module_t module = wasm_runtime_load(
            bytes.data(), (uint32_t)bytes.size(), error_buf, sizeof(error_buf));
        if (!module)
            return error_buf;

        wasm_module_inst_t inst = wasm_runtime_instantiate(
            module, 8192, 0, error_buf, sizeof(error_buf));
        wasm_exec_env_t exec_env =
            inst ? wasm_runtime_create_exec_env(inst, 8192) : nullptr;
        if (!exec_env)
            result = error_buf;
        else if (wasm_runtime_call_wasm(
                     exec_env,
                     wasm_runtime_lookup_function(inst, wasm_name_of("run")), 1,
                     &param))
            result = std::to_string(param);
        else
            result = wasm_runtime_get_exception(inst);
        if (exec_env)
            wasm_runtime_destroy_exec_env(exec_env);
        if (inst)
            wasm_runtime_deinstantiate(inst);
        wasm_runtime_unload(module);
        return result;
    }
};

/* (i32) -> i32 */
static const Bytes run_type = { 0x60, 0x01, 0x7f, 0x01, 0x7f };

/* An odd count of params, and then of results, which the loader keeps in arrays
   of 1 and of 2 bytes. Only -fsanitize=alignment sees the second ones at an odd
   address. */
TEST_F(BlockParamsTest, OddCounts)
{
    Bytes types = run_type;

    append(types, { 0x60, 0x00, 0x03, 0x7f, 0x7f, 0x7f });
    /* (block (type $run) (i32.add (i32.const 1))), then
       (block (result i32 i32 i32) (local.get 0) x3) and two i32.add */
    EXPECT_EQ(run(module(2, types, { 0x20, 0x00, 0x02, 0x00, 0x41, 0x01, 0x6a,
                                     0x0b, 0x1a, 0x02, 0x01, 0x20, 0x00, 0x20,
                                     0x00, 0x20, 0x00, 0x0b, 0x6a, 0x6a }),
                  5),
              "15");
}

#if WASM_ENABLE_SIMD != 0
/* A block with the results v128 and i32, whose v128 is made 3 cells after its
   place. The operands before it leave, in the offsets of its other cells, the
   ones of its place in the reverse order. */
TEST_F(BlockParamsTest, VectorNextToItsPlace)
{
    Bytes types = run_type;

    append(types, { 0x60, 0x00, 0x02, 0x7b, 0x7f });
    append(types, { 0x60, 0x01, 0x7f, 0x01, 0x7b });

    /* the last cell gets the place of the first
       (i32.const 1) (i32.const 1) (i32.const 1) (i32.eqz (local.get 0))
       drop drop drop drop */
    Bytes body = { 0x02, 0x01, 0x41, 0x01, 0x41, 0x01, 0x41, 0x01,
                   0x20, 0x00, 0x45, 0x1a, 0x1a, 0x1a, 0x1a };
    /* the third gets that of the second
       (i32.const 1) (i32.eqz (local.get 0)) (i32.eqz (local.get 0))
       drop drop drop */
    append(body, { 0x41, 0x01, 0x20, 0x00, 0x45, 0x20, 0x00, 0x45, 0x1a, 0x1a,
                   0x1a });
    /* the second gets that of the third
       (i32.eqz (local.get 0)) (i32.eqz (local.get 0))
       (block (param i32) (result i32)) drop drop */
    append(body, { 0x20, 0x00, 0x45, 0x20, 0x00, 0x45, 0x02, 0x00, 0x0b, 0x1a,
                   0x1a });
    /* (i32.eqz (local.get 0)) (block (param i32) (result i32))
       (block (param i32) (result v128) drop (v128.const i32x4 1 2 3 4))
       (i32.const 7) */
    append(body,
           { 0x20, 0x00, 0x45, 0x02, 0x00, 0x0b, 0x02, 0x02, 0x1a, 0xfd, 0x0c,
             0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00,
             0x00, 0x04, 0x00, 0x00, 0x00, 0x0b, 0x41, 0x07, 0x0b });
    /* drop (i32x4.extract_lane 0) */
    append(body, { 0x1a, 0xfd, 0x1b, 0x00 });
    EXPECT_EQ(run(module(3, types, body), 5), "1");
}
#endif
