/*
 * Copyright (C) 2019 Intel Corporation. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#include <algorithm>

#include "module_bytes.h"
#include "test_helper.h"
#include "gtest/gtest.h"

/* A module that exports `run`, a function with no params, a local of the
   type local_type and the result of local_type; body is its code before the
   end */
static Bytes
module_with(uint8_t local_type, const Bytes &body)
{
    return module_with({}, { local_type }, { local_type }, body);
}

/* local.get 0, then local.set 0 to `one` while the first value is still an
   operand, and drop it: the operand needs a copy of the local */
static Bytes
copies(uint8_t local_type, uint32_t times)
{
    uint8_t const_op = local_type == 0x7f ? 0x41 : 0x42;
    Bytes body;

    append(body, { 0x20, 0x00, const_op, 0x01, 0x21, 0x00, 0x1a }, times);
    return body;
}

/* block (result i32) i32.const 0 br 0 br_if 0 i32.const 1 local.set 0 end
   drop: after the br, the validation pushes the i32 of the label again, and
   the local.set 0 finds it on the stack */
static Bytes
dead_copies(uint32_t times)
{
    Bytes body;

    append(body,
           { 0x02, 0x7f, 0x41, 0x00, 0x0c, 0x00, 0x0d, 0x00, 0x41, 0x01, 0x21,
             0x00, 0x0b, 0x1a },
           times);
    return body;
}

/* Call `run` of the module with args, which are i32, loaded so that its
   function is translated at load or on the call; return whether the load and
   the call succeeded, with its i32 result, or the low half of its i64, in
   result, and else the error */
static bool
call_run(Bytes bytes, bool translate_at_load, uint32_t *result,
         WASMError *error, const std::vector<uint32_t> &args_of_run)
{
    LoadArgs args = {};
    std::vector<uint32_t> argv = args_of_run;
    bool ok = false;

    /* room for an i64, the largest result */
    argv.resize(std::max<size_t>(argv.size(), 2));
    args.wasm_binary_freeable = translate_at_load;
    wasm_module_t module = wasm_runtime_load_ex(
        bytes.data(), (uint32_t)bytes.size(), &args, error);
    if (!module)
        return false;
    wasm_module_inst_t inst =
        wasm_runtime_instantiate(module, 1024 * 1024, 0, error);
    if (inst) {
        wasm_exec_env_t exec_env =
            wasm_runtime_create_exec_env(inst, 1024 * 1024);

        ok = wasm_runtime_call_wasm(
            exec_env, wasm_runtime_lookup_function(inst, wasm_name_of("run")),
            (uint32_t)args_of_run.size(), argv.data());
        if (!ok)
            snprintf(error->text, sizeof(error->text), "%s",
                     wasm_runtime_get_exception(inst));
        wasm_runtime_destroy_exec_env(exec_env);
        wasm_runtime_deinstantiate(inst);
    }
    wasm_runtime_unload(module);
    *result = argv[0];
    return ok;
}

/* The result of `run`, which must succeed */
static uint32_t
run(Bytes bytes, bool translate_at_load, const std::vector<uint32_t> &args = {})
{
    WASMError error = {};
    uint32_t result = 0;

    EXPECT_TRUE(call_run(bytes, translate_at_load, &result, &error, args))
        << error.text;
    return result;
}

class ManyLocalCopiesTest : public testing::TestWithParam<bool>
{
  protected:
    WasmRuntimeRAII<64 * 1024 * 1024> runtime;
};

/* More copies than an int16 addresses, of an i32 and of an i64 local.  */
TEST_P(ManyLocalCopiesTest, MoreCopiesThanOffsets)
{
    Bytes i32_body = copies(0x7f, 33000);
    Bytes i64_body = copies(0x7e, 17000);

    append(i32_body, { 0x20, 0x00 });
    append(i64_body, { 0x20, 0x00 });
    EXPECT_EQ(run(module_with(0x7f, i32_body), GetParam()), 1u);
    EXPECT_EQ(run(module_with(0x7e, i64_body), GetParam()), 1u);
}

/* The copies first, then more operands than fit between them and the locals.
 */
TEST_P(ManyLocalCopiesTest, OperandsReachTheCopies)
{
    Bytes body = copies(0x7f, 20000);

    append(body, { 0x20, 0x00, 0x45 }, 13000); /* local.get 0, i32.eqz */
    append(body, { 0x1a }, 12999);             /* drop */
    EXPECT_EQ(run(module_with(0x7f, body), GetParam()), 0u);
}

/* The operands reach the copies while an operand has the last one, and more
   come after it is dropped.  */
TEST_P(ManyLocalCopiesTest, DropOfACopyThatTheOperandsReached)
{
    Bytes body = copies(0x7f, 100);

    body.pop_back();                           /* keep the last operand */
    append(body, { 0x20, 0x00, 0x45 }, 32690); /* local.get 0, i32.eqz */
    append(body, { 0x1a }, 32691);             /* drop, the copy too */
    append(body, { 0x20, 0x00, 0x45 }, 200);
    append(body, { 0x1a }, 199);
    append(body, { 0x45 });
    EXPECT_EQ(run(module_with(0x7f, body), GetParam()), 1u);
}

/* After a branch the validation pushes the values of the label again, in
   code that never runs, and that needs no copy. */
TEST_P(ManyLocalCopiesTest, CopiesInDeadCode)
{
    Bytes body = dead_copies(33000);

    append(body, { 0x20, 0x00 });
    EXPECT_EQ(run(module_with(0x7f, body), GetParam()), 0u);
}

/* The dead code of CopiesInDeadCode, then more operands that read local 0
   than an int16 addresses. No operand needs a
   cell. */
TEST_P(ManyLocalCopiesTest, DeadCopiesDontCopyEveryLocalGet)
{
    Bytes body = dead_copies(33000);

    append(body, { 0x41, 0x01, 0x21, 0x00 }); /* i32.const 1 local.set 0 */
    append(body, { 0x20, 0x00 }, 32800);      /* local.get 0 */
    append(body, { 0x6a }, 32799);            /* i32.add */
    EXPECT_EQ(run(module_with(0x7f, body), GetParam()), 32800u);
}

/* An i32 and 16382 i64 locals, 32765 cells, which leave the fast interpreter
   room for one operand of 4 bytes: no cell is left empty to align the i64
   ones, as the function would not load */
TEST_P(ManyLocalCopiesTest, LocalsUpToTheOffsets)
{
    const uint32_t count = 16382;
    Bytes locals = { 0x7f }, body = { 0x42, 0x05, 0x21 };

    append(locals, { 0x7e }, count);
    append_leb(body, count); /* i64.const 5, local.set */
    append(body, { 0x20 });
    append_leb(body, count);
    append(body, { 0x50, 0x45 }); /* local.get, i64.eqz, i32.eqz */
    EXPECT_EQ(run(module_with({}, { 0x7f }, locals, body), GetParam()), 1u);
}

/* 27000 cells of operands, which would be 36000 with one left empty for each
   i64: the fast interpreter translates the function again without them */
TEST_P(ManyLocalCopiesTest, OperandsThatFitOnlyUnaligned)
{
    const uint32_t count = 9000;

    EXPECT_EQ(
        run(module_with({}, { 0x7f }, { 0x7f, 0x7f }, pairs_of_operands(count)),
            GetParam()),
        count);
}

/* The same after so many i32.eqz that the code fills the buffer of the only
   traverse of the fast interpreter, which goes on as the first of two */
TEST_P(ManyLocalCopiesTest, LongFunctionThatFitsOnlyUnaligned)
{
    const uint32_t count = 9000;
    Bytes body = { 0x20, 0x00 };

    append(body, { 0x45 }, 3600000);
    append(body, { 0x21, 0x00 });
    append(body, pairs_of_operands(count));
    EXPECT_EQ(run(module_with({}, { 0x7f }, { 0x7f, 0x7f }, body), GetParam()),
              count);
}

/* (func $run (param $n i32) (param $a i32) (param $b i32) (result i32)
     (local i32)
     the code of each_turn
     (if (i32.eqz (local.get $n))
       (then (return (i32.add (i32.mul (local.get $a) (i32.const 10))
                              (local.get $b)))))
     (return_call $run (i32.sub (local.get $n) (i32.const 1))
       (local.get $b) (local.get $a))) */
static Bytes
self_tail_call(const Bytes &each_turn)
{
    Bytes body = each_turn;

    append(body, { 0x20, 0x00, 0x45, 0x04, 0x40, 0x20, 0x01, 0x41, 0x0a,
                   0x6c, 0x20, 0x02, 0x6a, 0x0f, 0x0b, 0x20, 0x00, 0x41,
                   0x01, 0x6b, 0x20, 0x02, 0x20, 0x01, 0x12, 0x00 });
    return module_with({ 0x7f, 0x7f, 0x7f }, { 0x7f }, { 0x7f }, body);
}

/* More copies of local 3 than an int16 addresses, so each argument of the tail
   call has cells of its own */
TEST_P(ManyLocalCopiesTest, SelfTailCallWithEachLocalGetCopied)
{
    Bytes each_turn;

    append(each_turn, { 0x20, 0x03, 0x41, 0x01, 0x21, 0x03, 0x1a }, 33000);
    Bytes m = self_tail_call(each_turn);
    EXPECT_EQ(run(m, GetParam(), { 2, 1, 2 }), 12u);
    EXPECT_EQ(run(m, GetParam(), { 3, 1, 2 }), 21u);
}

/* The targets of a br_table take more code than the buffer of the only traverse
   of the fast interpreter has, so the function is traversed twice */
TEST_P(ManyLocalCopiesTest, SelfTailCallInCodeThatIsMeasured)
{
    const uint32_t targets = 5000;
    Bytes each_turn = { 0x02, 0x40, 0x20, 0x00, 0x0e };

    append_leb(each_turn, targets);
    append(each_turn, { 0x00 }, targets + 1);
    append(each_turn, { 0x0b });
    Bytes m = self_tail_call(each_turn);
    EXPECT_EQ(run(m, GetParam(), { 2, 1, 2 }), 12u);
    EXPECT_EQ(run(m, GetParam(), { 3, 1, 2 }), 21u);
}

INSTANTIATE_TEST_SUITE_P(Translation, ManyLocalCopiesTest, testing::Bool(),
                         [](const testing::TestParamInfo<bool> &info) {
                             return info.param ? "AtLoad" : "OnCall";
                         });
