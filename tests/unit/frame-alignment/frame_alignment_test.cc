/*
 * Copyright (C) 2019 Intel Corporation. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/* Where the frames of the interpreters are, and their locals, operands and
   labels.
   Nothing needs these places to run right: they keep a value of 8 bytes from
   crossing the end of a page. */

#include "loaded_module.h"

#include <algorithm>

#include "wasm_exec_env.h"
#include "wasm_interp.h"
#include "wasm_runtime.h"

/* The addresses of the cells of a frame */
struct FrameCells {
    uintptr_t lp;
#if WASM_ENABLE_FAST_INTERP != 0
    uintptr_t constants;
#else
    /* 0 in a frame with no labels, as that of a native function */
    uintptr_t labels;
#endif
};

/* The frames that probe saw in its last call, its own one first */
static std::vector<FrameCells> frames;
#if WASM_ENABLE_FAST_INTERP != 0
/* The cells from lp on of the caller of probe, and where it wants the result of
   probe_i64 */
static std::vector<uint32_t> caller_cells;
static uint32_t caller_ret_offset;
#endif

#define BLOCK_RESULT 0x123456789abcdef0

static void
probe(wasm_exec_env_t exec_env)
{
    frames.clear();
    for (WASMInterpFrame *frame = exec_env->cur_frame; frame;
         frame = frame->prev_frame) {
        FrameCells cells;

        cells.lp = (uintptr_t)frame->lp;
#if WASM_ENABLE_FAST_INTERP != 0
        cells.constants = (uintptr_t)frame->operand;
#else
        cells.labels = frame->function && !frame->function->is_import_func
                           ? (uintptr_t)frame->csp_bottom
                           : 0;
#endif
        frames.push_back(cells);
    }
#if WASM_ENABLE_FAST_INTERP != 0
    const WASMInterpFrame *caller = exec_env->cur_frame->prev_frame;
    const WASMFunction *func = caller->function->u.func;

    caller_cells.assign((const uint32_t *)caller->lp,
                        caller->operand + func->frame_cell_num);
    caller_ret_offset = caller->ret_offset;
#endif
}

static int64_t
probe_i64(wasm_exec_env_t exec_env)
{
    probe(exec_env);
    return 0;
}

class FrameAlignmentTest : public testing::Test
{
  protected:
    void SetUp() override
    {
        ASSERT_TRUE(
            wasm_runtime_register_natives(wasm_name_of("env"), natives, 2));
    }

    WasmRuntimeRAII<4 * 1024 * 1024> runtime;
    NativeSymbol natives[2] = {
        { WASM_NAME("probe"), (void *)probe, "()", nullptr },
        { WASM_NAME("probe_i64"), (void *)probe_i64, "()I", nullptr },
    };
};

/* The frame of the native function, the one of its caller and the one of the
   host's call. The fast interpreter writes the constants 16 bytes at a
   time, and the classic one has pointers in the labels. */
TEST_F(FrameAlignmentTest, FramesStartAligned)
{
    LoadedModule module("frames");
    std::vector<Call> calls;

    ASSERT_TRUE(module.instantiate());
    for (const char *name : { "locals_1", "locals_2", "locals_3", "locals_4",
                              "locals_5", "locals_6", "locals_7", "locals_8" })
        calls.push_back({ name, {}, {} });
    calls.push_back({ "constants",
                      { i32(1) },
                      { i64(((1 + 1001) * 1002 ^ 1003) + 1004) } });
    for (const Call &call : calls) {
        SCOPED_TRACE(call.name);
        frames.clear();
        expect_calls(module, { call });
        ASSERT_EQ(frames.size(), 3u);
        for (const FrameCells &cells : frames) {
            EXPECT_EQ(cells.lp % 8, 0u);
#if WASM_ENABLE_FAST_INTERP != 0
            EXPECT_EQ(cells.constants % 16, 0u);
#else
            EXPECT_EQ(cells.labels % 8, 0u);
#endif
        }
#if WASM_ENABLE_FAST_INTERP == 0
        EXPECT_NE(frames[1].labels, 0u);
#endif
    }
}

/* Each local of a module that is a wide one is at an even cell, and no two
   share a cell */
static void
expect_aligned_locals(LoadedModule &loaded)
{
    const WASMModule *module = (const WASMModule *)loaded.module;

    ASSERT_NE(module, nullptr);
    for (uint32_t i = 0; i < module->function_count; i++) {
        const WASMFunction *func = module->functions[i];
        uint32_t param_count = func->func_type->param_count;
        uint32_t cell_num = func->param_cell_num + func->local_cell_num;
        std::vector<bool> taken(cell_num);

        for (uint32_t j = 0; j < param_count + func->local_count; j++) {
            uint8_t type = j < param_count ? func->func_type->types[j]
                                           : func->local_types[j - param_count];
            uint32_t offset = func->local_offsets[j];
            uint32_t end = offset + wasm_value_type_cell_num(type);

            SCOPED_TRACE(testing::Message() << "function " << i << " local "
                                            << j << " at " << offset);
            if (j >= param_count && end - offset > 1) {
                EXPECT_EQ(offset % 2, 0u);
            }
            ASSERT_LE(end, cell_num);
            for (uint32_t cell = offset; cell < end; cell++) {
                EXPECT_FALSE(taken[cell]);
                taken[cell] = true;
            }
        }
        EXPECT_LE(std::count(taken.begin(), taken.end(), false), 1);
    }
}

/* Each function counts the locals that start as 0 or null, and those that
   keep the value it gives them: with n locals and p params, 2n + p. The
   counts are those of wasmtime. */
TEST_F(FrameAlignmentTest, LocalsOf8BytesAtAnEvenCell)
{
    LoadedModule module("locals");

    expect_aligned_locals(module);
    ASSERT_TRUE(module.instantiate());
    expect_calls(
        module,
        {
            { "taken", { i32(9) }, { i32(7) } },
            { "lost", { i32(9) }, { i32(5) } },
            { "taken_and_lost", {}, { i32(16) } },
            { "params_unaligned", { i32(9), i64(9) }, { i32(8) } },
            { "params_aligned", { i32(9), i64(9), i32(9) }, { i32(11) } },
        });
}

#if WASM_ENABLE_REF_TYPES != 0
TEST_F(FrameAlignmentTest, ReferencesAmongTheLocals)
{
    LoadedModule module("locals_refs");

    expect_aligned_locals(module);
    ASSERT_TRUE(module.instantiate());
    expect_calls(module, {
                             { "ref_taken", { i32(9) }, { i32(9) } },
                             { "ref_lost", { i32(9) }, { i32(9) } },
                             { "ref_after", { i32(9) }, { i32(13) } },
                         });
}
#endif

#if WASM_ENABLE_SIMD != 0
TEST_F(FrameAlignmentTest, LocalsOf16BytesAtAnEvenCell)
{
    LoadedModule module("locals_v128");

    expect_aligned_locals(module);
    ASSERT_TRUE(module.instantiate());
    expect_calls(module, {
                             { "v128_taken", { i32(9) }, { i32(7) } },
                             { "v128_lost", { i32(9) }, { i32(5) } },
                             { "v128_mixed", { i64(9), i32(9) }, { i32(16) } },
                         });
}
#endif

/* The full loader only: the mini loader does not align the operands */
#if WASM_ENABLE_FAST_INTERP != 0
/* The most cells of operands of `run`, [i32] -> [], whose code is body, 1000
   times; type 1 is [i32] -> [i64] */
static uint32_t
max_operand_cells(const Bytes &body)
{
    Bytes m = { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00 };
    Bytes code, entry = { 0x01 };

    append(code, body, 1000);
    append(entry, code_entry({ 0x00 }, code));
    append_section(
        m, 0x01,
        { 0x02, 0x60, 0x01, 0x7f, 0x00, 0x60, 0x01, 0x7f, 0x01, 0x7e });
    append_section(m, 0x03, { 0x01, 0x00 });
    append_section(m, 0x07, { 0x01, 0x03, 'r', 'u', 'n', 0x00, 0x00 });
    append_section(m, 0x0a, entry);

    LoadedModule module(m, true);

    if (!module.instantiate())
        return UINT32_MAX;
    expect_calls(module, { { "run", { i32(1) }, {} } });
    return ((const WASMModule *)module.module)
        ->functions[0]
        ->max_stack_cell_num;
}

/* i32.eqz of local 0, an operand with a cell of its own, twice; block (param
   i32) (result i64) i64.extend_i32_s end; drop, drop. The result is over the
   cell of the param, which the drops have to give back. Then the same without
   the first i32, so that nothing is under the block. */
TEST_F(FrameAlignmentTest, BlockGivesBackTheCellsOfItsParams)
{
    EXPECT_LT(max_operand_cells({ 0x20, 0x00, 0x45, 0x20, 0x00, 0x45, 0x02,
                                  0x01, 0xac, 0x0b, 0x1a, 0x1a }),
              10u);
    EXPECT_LT(
        max_operand_cells({ 0x20, 0x00, 0x45, 0x02, 0x01, 0xac, 0x0b, 0x1a }),
        10u);
}

/* Pairs of i32.eqz of local 0 with an i64.extend_i32_s of it above, dropped,
   and then the i64 alone. The cell left empty under each i64 comes back. */
TEST_F(FrameAlignmentTest, PopGivesBackTheEmptyCell)
{
    EXPECT_LT(max_operand_cells({ 0x20, 0x00, 0x45, 0x20, 0x00, 0xac, 0x1a,
                                  0x1a, 0x20, 0x00, 0xac, 0x1a }),
              10u);
}

/* An i64 over an i32, with the cells of the operands starting at an odd one
   and at an even one, as one with no alignment is right in one of the two */
TEST_F(FrameAlignmentTest, OperandsOf8BytesAtAnEvenCell)
{
    LoadedModule module("places");

    ASSERT_TRUE(module.instantiate());
    for (const Call &call : std::vector<Call>{
             { "call_odd", { i32(0) }, { i64(1) } },
             { "call_even", { i32(0), i32(0) }, { i64(1) } },
         }) {
        SCOPED_TRACE(call.name);
        expect_calls(module, { call });
        EXPECT_EQ(caller_ret_offset % 2, 0u);
    }
    for (const Call &call : std::vector<Call>{
             { "block_odd", { i32(0) }, { i64(1) } },
             { "block_even", { i32(0), i32(0) }, { i64(1) } },
         }) {
        uint32_t found = 0;

        SCOPED_TRACE(call.name);
        expect_calls(module, { call });
        for (size_t i = 0; i + 1 < caller_cells.size(); i++) {
            int64_t value;

            memcpy(&value, &caller_cells[i], sizeof(value));
            if (value == BLOCK_RESULT) {
                EXPECT_EQ(i % 2, 0u);
                found++;
            }
        }
        EXPECT_GT(found, 0u);
    }
}
#endif

/* Values of mixed sizes that calls, blocks and branches put in the cells of the
   operands, over none and over an i32. Each result, from wasmtime, folds all
   the values. */
TEST_F(FrameAlignmentTest, OperandsOfMixedSizes)
{
    const struct {
        const char *name;
        /* for the params 0, 1 and 2 */
        uint64_t results[3];
    } functions[] = {
        { "call",
          { 0xa061f4c8728db379, 0x731ab3ab956a8298, 0xe367728eb84751b7 } },
        { "call_over_i32",
          { 0x927d744c07722ac0, 0x895d03ab37735dde, 0xe5f8930a677490fc } },
        { "call_indirect",
          { 0xa061f4c8728db379, 0x731ab3ab956a8298, 0xe367728eb84751b7 } },
        { "call_indirect_over_i32",
          { 0x927d744c07722ac0, 0x895d03ab37735dde, 0xe5f8930a677490fc } },
        { "block",
          { 0xc9a9aaaa7e7f36ba, 0x99e1f8ecd14df6b3, 0x6a1a472f241cb6ac } },
        { "block_over_i32",
          { 0x856508b01c4d46c3, 0x1e317782557eb6ef, 0xb6fde6548eb0271b } },
        { "block_wide_first",
          { 0x3fef2b6bcd25f67b, 0x3fef2c54a235d648, 0x3fef2d3d7745b615 } },
        { "block_wide_first_over_i32",
          { 0xf01b2d53ebb03846, 0xfdfbed1fe38da4ee, 0x0bdcacebdb6b1196 } },
        { "loop",
          { 0x59040c3dfe9e0fb0, 0x3cc6120687ed5580, 0x208817cf113c9b50 } },
        { "loop_over_i32",
          { 0x0ed91b214eb97b25, 0x06de5da8c5a86096, 0xfee3a0303c974607 } },
        { "loop_wide_first",
          { 0xa213db97fe23fd91, 0x85d5e16087734361, 0x6997e72910c28931 } },
        { "loop_wide_first_over_i32",
          { 0x67b78c68a649bf08, 0x5fbccef01d38a479, 0x57c21177942789ea } },
        { "if",
          { 0x007a218e25383ce7, 0x006adf4b25383ce7, 0x007a218e2556c16f } },
        { "if_over_i32",
          { 0x93f19c17cef47e8a, 0xbef0fe8ecef47e8b, 0x93f19de979143e24 } },
        { "br_table",
          { 0x979c7da3ceb2bd03, 0x948a339ea3c75543, 0x007a218e25383cef } },
        { "br_table_over_i32",
          { 0x62f239a240af3dde, 0x87c6016c4013969f, 0x93f19c17cf6e90a4 } },
        { "br_if",
          { 0xb77f15fe916a2e48, 0xe7f4115dfa7d3549, 0xe917f3a303cd0ea0 } },
        { "br_if_over_i32",
          { 0x13d8e85624f0aced, 0xa5dc7382f5c8c431, 0x74a203a8b7d013f7 } },
        { "set_and_tee",
          { 0x9ce20039cb77900d, 0xaac2c1d76d74bc4f, 0xb8a37fd1bb6f7269 } },
        { "set_and_tee_over_i32",
          { 0x5697e19684310d7c, 0x4291af70c6baa6c3, 0xf70881be7dd10392 } },
        { "dead_code",
          { 0x010375e92519b86c, 0x010375e92528fab0, 0x010375e925383cf4 } },
        { "dead_code_over_i32",
          { 0x10f72417259b1c59, 0x10f724fffaaafc26, 0x10f725e8cfbadbf3 } },
    };
    LoadedModule module("operands");

    ASSERT_TRUE(module.instantiate());
    for (const auto &function : functions)
        for (int32_t i = 0; i < 3; i++)
            expect_calls(module, { { function.name,
                                     { i32(i) },
                                     { i64((int64_t)function.results[i]) } } });
}
