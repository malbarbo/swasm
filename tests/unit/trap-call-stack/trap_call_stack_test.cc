/*
 * Copyright (C) 2019 Intel Corporation. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <vector>

#include "module_bytes.h"
#include "test_helper.h"
#include "gtest/gtest.h"
#include "wasm_exec_env.h"

/*
 * (module
 *   (memory 1)
 *   (func (export "run") (param $early i32) (param $addr i32) (result i32)
 *     (if (local.get $early) (then unreachable))
 *     (drop (i32.load (local.get $addr)))
 *     unreachable))
 */
static const Bytes three_traps_wasm = {
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x07, 0x01,
    0x60, 0x02, 0x7f, 0x7f, 0x01, 0x7f, 0x03, 0x02, 0x01, 0x00, 0x05,
    0x03, 0x01, 0x00, 0x01, 0x07, 0x07, 0x01, 0x03, 0x72, 0x75, 0x6e,
    0x00, 0x00, 0x0a, 0x11, 0x01, 0x0f, 0x00, 0x20, 0x00, 0x04, 0x40,
    0x00, 0x0b, 0x20, 0x01, 0x28, 0x02, 0x00, 0x1a, 0x00, 0x0b,
};

class TrapCallStackTest : public testing::Test
{
  protected:
    WasmRuntimeRAII<512 * 1024> runtime;
    /* the loader changes the bytes it reads: each test loads its own, once */
    Bytes bytes = three_traps_wasm;
    WasmModule module{ bytes.data(), (uint32_t)bytes.size() };

    /* Call run(early, addr), which must trap, and return the offset of the
       top frame in the dump of the call stack the trap left */
    uint32_t top_offset(uint32_t early, uint32_t addr)
    {
        EXPECT_NE(module.get(), nullptr);
        WasmInstance inst(module, 16 * 1024, 16 * 1024);
        EXPECT_NE(inst.get(), nullptr);
        WasmExecEnv exec_env(inst, 16 * 1024);
        EXPECT_NE(exec_env.get(), nullptr);
        wasm_function_inst_t func =
            wasm_runtime_lookup_function(inst.get(), wasm_name_of("run"));
        EXPECT_NE(func, nullptr);
        uint32_t argv[2] = { early, addr };

        EXPECT_FALSE(wasm_runtime_call_wasm(exec_env.get(), func, 2, argv));

        char buf[256] = { 0 };
        uint32_t n, offset = 0;
        wasm_runtime_dump_call_stack_to_buf(exec_env.get(), buf, sizeof(buf));
        EXPECT_EQ(sscanf(buf, " #%" SCNu32 ": 0x%" SCNx32, &n, &offset), 2)
            << buf;
        EXPECT_EQ(n, 0u) << buf;
        return offset;
    }
};

/* An access out of bounds is reported at its instruction, between a trap
   before it and one after it.  */
TEST_F(TrapCallStackTest, OutOfBoundsAtItsInstruction)
{
    uint32_t before = top_offset(1, 0);
    uint32_t out_of_bounds = top_offset(0, 0x80000000);
    uint32_t after = top_offset(0, 0);

    EXPECT_GT(before, 0u);
    EXPECT_LT(before, out_of_bounds);
    EXPECT_LT(out_of_bounds, after);
}

static uint32_t failed_calls;
static uint32_t frames_of_the_last;

static void
count_failed_call(wasm_exec_env_t exec_env)
{
    WASMCApiFrame frames[4];
    WASMError error = {};

    failed_calls++;
    frames_of_the_last = wasm_copy_callstack(exec_env, frames, 4, 0, &error);
}

/* The callback gets the frames, and nothing is printed. With no callback they
   are printed, and kept for the dump. */
TEST_F(TrapCallStackTest, TheCallbackGetsTheFailedCall)
{
    WasmInstance inst(module, 16 * 1024, 16 * 1024);
    ASSERT_NE(inst.get(), nullptr);
    WasmExecEnv exec_env(inst, 16 * 1024);
    wasm_function_inst_t func =
        wasm_runtime_lookup_function(inst.get(), wasm_name_of("run"));

    for (bool with_callback : { true, false }) {
        uint32_t argv[2] = { 1, 0 };

        failed_calls = frames_of_the_last = 0;
        wasm_runtime_set_failed_call_callback(with_callback ? count_failed_call
                                                            : nullptr);
        testing::internal::CaptureStdout();
        EXPECT_FALSE(wasm_runtime_call_wasm(exec_env.get(), func, 2, argv));
        wasm_runtime_set_failed_call_callback(nullptr);
        std::string printed = testing::internal::GetCapturedStdout();

        EXPECT_EQ(failed_calls, with_callback ? 1u : 0u);
        EXPECT_EQ(frames_of_the_last, with_callback ? 1u : 0u);
        EXPECT_EQ(printed.empty(), with_callback) << printed;
        /* the size that a dump takes, or 0 if there are no frames */
        uint32_t size = wasm_runtime_get_call_stack_buf_size(exec_env.get());
        EXPECT_EQ(size == 0, with_callback);
        wasm_runtime_clear_exception(inst.get());
    }
}

/* f calls g, which traps, or makes a tail call of h, whose frame does not fit
   in the stack. The frame of f is at the same call in both. */
TEST_F(TrapCallStackTest, CallerOfATailCallThatDoesNotFit)
{
    Bytes m = { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00 };
    Bytes code = { 0x03 }, h_locals = { 0x01 };

    /* (func (param i32)), of f, g and h */
    append_section(m, 0x01, { 0x01, 0x60, 0x01, 0x7f, 0x00 });
    append_section(m, 0x03, { 0x03, 0x00, 0x00, 0x00 });
    append_section(m, 0x07, { 0x01, 0x03, 'r', 'u', 'n', 0x00, 0x00 });
    /* f: (call $g (local.get 0)) */
    append(code, code_entry({ 0x00 }, { 0x20, 0x00, 0x10, 0x01 }));
    /* g: nops, so that an offset in g is not one in f, and
       (if (local.get 0) (then (return_call $h (local.get 0)))) unreachable */
    Bytes g(64, 0x01);
    append(g, { 0x20, 0x00, 0x04, 0x40, 0x20, 0x00, 0x12, 0x02, 0x0b, 0x00 });
    append(code, code_entry({ 0x00 }, g));
    /* h: 10000 locals of i32 */
    append_leb(h_locals, 10000);
    append(h_locals, { 0x7f });
    append(code, code_entry(h_locals, {}));
    append_section(m, 0x0a, code);

    WasmModule tail_call(m.data(), (uint32_t)m.size());
    ASSERT_NE(tail_call.get(), nullptr);
    uint32_t offset_of_f[2] = { 0, 1 };
    for (uint32_t tail = 0; tail < 2; tail++) {
        WasmInstance inst(tail_call, 16 * 1024, 0);
        ASSERT_NE(inst.get(), nullptr);
        WasmExecEnv exec_env(inst, 16 * 1024);
        uint32_t argv[1] = { tail };

        EXPECT_FALSE(wasm_runtime_call_wasm(
            exec_env.get(),
            wasm_runtime_lookup_function(inst.get(), wasm_name_of("run")), 1,
            argv));
        EXPECT_STREQ(wasm_runtime_get_exception(inst.get()),
                     tail ? "Exception: wasm operand stack overflow"
                          : "Exception: unreachable");

        /* f is the last frame of the dump: the first after g, or the only */
        char buf[256] = { 0 };
        wasm_runtime_dump_call_stack_to_buf(exec_env.get(), buf, sizeof(buf));
        const char *last = strrchr(buf, '#');
        ASSERT_NE(last, nullptr) << buf;
        uint32_t n;
        ASSERT_EQ(
            sscanf(last, "#%" SCNu32 ": 0x%" SCNx32, &n, &offset_of_f[tail]), 2)
            << buf;
        EXPECT_EQ(n, tail ? 0u : 1u) << buf;
    }
    EXPECT_EQ(offset_of_f[0], offset_of_f[1]);
}

static std::vector<WASMCApiFrame> copied;

static void
copy_frames(wasm_exec_env_t exec_env)
{
    WASMError error = {};

    for (uint32_t skip = 0; skip < 2; skip++) {
        WASMCApiFrame frames[4];
        uint32_t count = wasm_copy_callstack(exec_env, frames, 4, skip, &error);
        copied.insert(copied.end(), frames, frames + count);
    }
}

/* A module with run(trap), which calls a function with 0 and then with trap,
   and the function traps if it does not get 0 */
struct TwoCalls {
    /* the id and the contents of each section */
    std::vector<std::pair<uint8_t, Bytes>> sections;
    Bytes bytes = { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00 };
    /* the offset of the second call */
    uint32_t second_call;

    TwoCalls()
    {
        const Bytes trap_if = { 0x20, 0x00, 0x04, 0x40, 0x00, 0x0b };
        /* (call $g (i32.const 0)) (call $g (local.get 0)) */
        const Bytes calls = { 0x41, 0x00, 0x10, 0x01, 0x20, 0x00, 0x10, 0x01 };
        Bytes code = { 0x02 };

        append(code, code_entry({ 0x00 }, calls));
        append(code, code_entry({ 0x00 }, trap_if));
        sections = { { 0x01, { 0x01, 0x60, 0x01, 0x7f, 0x00 } },
                     { 0x03, { 0x02, 0x00, 0x00 } },
                     { 0x07, { 0x01, 0x03, 'r', 'u', 'n', 0x00, 0x00 } },
                     { 0x0a, code } };
        for (const auto &section : sections)
            append_section(bytes, section.first, section.second);
        auto found =
            std::search(bytes.begin(), bytes.end(), calls.begin(), calls.end());
        second_call = (uint32_t)(found - bytes.begin()) + 6;
    }
};

/* The second call of run traps, and the frames that are copied are the ones of
   the function and of run, whose offset is of_run, and then the one of run */
static void
check_copy_of_two_calls(wasm_module_t module, uint32_t of_run)
{
    WASMError error = {};
    wasm_module_inst_t inst =
        wasm_runtime_instantiate(module, 16 * 1024, 0, &error);
    ASSERT_NE(inst, nullptr) << error.text;
    wasm_exec_env_t exec_env = wasm_runtime_create_exec_env(inst, 16 * 1024);
    uint32_t argv[1] = { 1 };

    copied.clear();
    wasm_runtime_set_failed_call_callback(copy_frames);
    EXPECT_FALSE(wasm_runtime_call_wasm(
        exec_env, wasm_runtime_lookup_function(inst, wasm_name_of("run")), 1,
        argv));
    wasm_runtime_set_failed_call_callback(nullptr);
    wasm_runtime_destroy_exec_env(exec_env);
    wasm_runtime_deinstantiate(inst);

    ASSERT_EQ(copied.size(), 3u);
    EXPECT_EQ(copied[0].module_offset, WASM_NO_OFFSET);
    EXPECT_EQ(copied[1].module_offset, of_run);
    EXPECT_EQ(copied[2].module_offset, of_run);
    for (const WASMCApiFrame &frame : copied)
        EXPECT_EQ(frame.func_offset, WASM_NO_OFFSET);
}

/* Each frame but the innermost says where its call is in the module. The
   classic interpreter does not know. */
TEST_F(TrapCallStackTest, TheCopyHasTheOffsetOfEachCall)
{
    TwoCalls calls;
    WasmModule two_calls(calls.bytes.data(), (uint32_t)calls.bytes.size());

    ASSERT_NE(two_calls.get(), nullptr);
    check_copy_of_two_calls(two_calls.get(), WASM_ENABLE_FAST_INTERP
                                                 ? calls.second_call
                                                 : WASM_NO_OFFSET);
}

TEST_F(TrapCallStackTest, TheCopyHasTheOffsetsWithTheBytesFreed)
{
    TwoCalls calls;
    LoadArgs args = {};
    WASMError error = {};

    args.name = (char *)"";
    args.wasm_binary_freeable = true;
    wasm_module_t two_calls = wasm_runtime_load_ex(
        calls.bytes.data(), (uint32_t)calls.bytes.size(), &args, &error);
    ASSERT_NE(two_calls, nullptr) << error.text;
    if (wasm_runtime_is_underlying_binary_freeable(two_calls))
        std::fill(calls.bytes.begin(), calls.bytes.end(), 0xee);
    check_copy_of_two_calls(two_calls, WASM_ENABLE_FAST_INTERP
                                           ? calls.second_call
                                           : WASM_NO_OFFSET);
    wasm_runtime_unload(two_calls);
}

/* Sections that are apart have no offset in a module */
TEST_F(TrapCallStackTest, TheCopyHasNoOffsetInALoadFromSections)
{
    TwoCalls calls;
    WASMError error = {};
    std::vector<wasm_section_t> sections(calls.sections.size());

    for (size_t i = 0; i < sections.size(); i++) {
        Bytes &contents = calls.sections[i].second;
        sections[i].next = i + 1 < sections.size() ? &sections[i + 1] : nullptr;
        sections[i].section_type = calls.sections[i].first;
        sections[i].section_body = contents.data();
        sections[i].section_body_size = (uint32_t)contents.size();
    }
    wasm_module_t two_calls =
        wasm_runtime_load_from_sections(sections.data(), false, &error);
    ASSERT_NE(two_calls, nullptr) << error.text;
    check_copy_of_two_calls(two_calls, WASM_NO_OFFSET);
    wasm_runtime_unload(two_calls);
}

/* A call whose arguments do not fit in the stack leaves nothing on it */
TEST_F(TrapCallStackTest, ArgumentsThatDoNotFit)
{
    const uint32_t param_count = 5000;
    Bytes bytes = module_with(Bytes(param_count, 0x7f), {}, {}, {});
    WasmModule many_params(bytes.data(), (uint32_t)bytes.size());
    ASSERT_NE(many_params.get(), nullptr);
    WasmInstance inst(many_params, 16 * 1024, 0);
    ASSERT_NE(inst.get(), nullptr);
    WasmExecEnv exec_env(inst, 16 * 1024);
    std::vector<uint32_t> argv(param_count);
    uint8 *top = exec_env.get()->wasm_stack.top;

    for (int i = 0; i < 2; i++) {
        EXPECT_FALSE(wasm_runtime_call_wasm(
            exec_env.get(),
            wasm_runtime_lookup_function(inst.get(), wasm_name_of("run")),
            param_count, argv.data()));
        EXPECT_STREQ(wasm_runtime_get_exception(inst.get()),
                     "Exception: wasm operand stack overflow");
        EXPECT_EQ(exec_env.get()->wasm_stack.top, top);
        wasm_runtime_clear_exception(inst.get());
    }
}
