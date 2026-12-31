/*
 * Copyright (C) 2019 Intel Corporation. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#include "test_helper.h"
#include "gtest/gtest.h"

#include "module_bytes.h"

/*
 * (module
 *   (type $inner (struct (field i32)))
 *   (type $outer (struct (field (ref $inner))))
 *   (func (export "run") (result i32)
 *     (local $o (ref null $outer)) (local $i i32)
 *     (local.set $o (struct.new $outer (struct.new $inner (i32.const 42))))
 *     (loop $l
 *       (drop (struct.new $inner (local.get $i)))
 *       (local.set $i (i32.add (local.get $i) (i32.const 1)))
 *       (br_if $l (i32.lt_u (local.get $i) (i32.const 100))))
 *     (struct.get $inner 0 (struct.get $outer 0 (local.get $o)))))
 */
static uint8_t nested_struct_wasm[] = {
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x0e, 0x03, 0x5f,
    0x01, 0x7f, 0x00, 0x5f, 0x01, 0x64, 0x00, 0x00, 0x60, 0x00, 0x01, 0x7f,
    0x03, 0x02, 0x01, 0x02, 0x07, 0x07, 0x01, 0x03, 0x72, 0x75, 0x6e, 0x00,
    0x00, 0x0a, 0x35, 0x01, 0x33, 0x02, 0x01, 0x63, 0x01, 0x01, 0x7f, 0x41,
    0x2a, 0xfb, 0x00, 0x00, 0xfb, 0x00, 0x01, 0x21, 0x00, 0x03, 0x40, 0x20,
    0x01, 0xfb, 0x00, 0x00, 0x1a, 0x20, 0x01, 0x41, 0x01, 0x6a, 0x21, 0x01,
    0x20, 0x01, 0x41, 0xe4, 0x00, 0x49, 0x0d, 0x00, 0x0b, 0x20, 0x00, 0xfb,
    0x02, 0x01, 0x00, 0xfb, 0x02, 0x00, 0x00, 0x0b,
};

/* An object that is reachable only from a newer object must survive the
   collections that follow. */
TEST(GCEveryAllocationTest, NestedStructSurvives)
{
    WasmRuntimeRAII<512 * 1024> runtime;
    WasmModule module(nested_struct_wasm, sizeof(nested_struct_wasm));
    ASSERT_NE(module.get(), nullptr);
    WasmInstance inst(module, 16 * 1024, 16 * 1024);
    ASSERT_NE(inst.get(), nullptr);
    WasmExecEnv exec_env(inst, 16 * 1024);
    ASSERT_NE(exec_env.get(), nullptr);
    wasm_function_inst_t func =
        wasm_runtime_lookup_function(inst.get(), wasm_name_of("run"));
    ASSERT_NE(func, nullptr);
    uint32_t argv[1] = { 0 };

    EXPECT_TRUE(wasm_runtime_call_wasm(exec_env.get(), func, 0, argv))
        << wasm_runtime_get_exception(inst.get());
    EXPECT_EQ(argv[0], 42u);
}

static const Bytes module_header = { 0x00, 0x61, 0x73, 0x6d,
                                     0x01, 0x00, 0x00, 0x00 };

/*
 * (module
 *   (type $s (struct (field i32))) (type (func (result i32)))
 *   (func (export "run") (type 1)
 *     (local i32 (ref null $s) i32 i64 (ref null $s))
 *     (local.set 1 (struct.new $s (i32.const 42)))
 *     (local.set 4 (struct.new $s (i32.const 5)))
 *     (drop (struct.new $s (i32.const 1))) ;; 8 times
 *     (i32.add (struct.get $s 0 (local.get 1))
 *              (struct.get $s 0 (local.get 4)))))
 *
 * The i32 before a reference leaves an odd cell, which the next i32 takes: the
 * marks of the references follow the cells, not the order of the locals.
 */
TEST(GCEveryAllocationTest, ReferencesAmongLocalsOfOtherSizes)
{
    Bytes m = module_header, code = { 0x01 }, body;
    const Bytes locals = { 0x05, 0x01, 0x7f, 0x01, 0x63, 0x00, 0x01,
                           0x7f, 0x01, 0x7e, 0x01, 0x63, 0x00 };

    append(body, { 0x41, 0x2a, 0xfb, 0x00, 0x00, 0x21, 0x01 });
    append(body, { 0x41, 0x05, 0xfb, 0x00, 0x00, 0x21, 0x04 });
    append(body, { 0x41, 0x01, 0xfb, 0x00, 0x00, 0x1a }, 8);
    append(body, { 0x20, 0x01, 0xfb, 0x02, 0x00, 0x00, 0x20, 0x04, 0xfb, 0x02,
                   0x00, 0x00, 0x6a });
    append(code, code_entry(locals, body));
    append_section(m, 0x01,
                   { 0x02, 0x5f, 0x01, 0x7f, 0x00, 0x60, 0x00, 0x01, 0x7f });
    append_section(m, 0x03, { 0x01, 0x01 });
    append_section(m, 0x07, { 0x01, 0x03, 'r', 'u', 'n', 0x00, 0x00 });
    append_section(m, 0x0a, code);

    WasmRuntimeRAII<512 * 1024> runtime;
    WasmModule module(m.data(), (uint32_t)m.size());
    ASSERT_NE(module.get(), nullptr);
    WasmInstance inst(module, 16 * 1024, 0);
    ASSERT_NE(inst.get(), nullptr);
    WasmExecEnv exec_env(inst, 16 * 1024);
    uint32_t argv[1] = { 0 };

    EXPECT_TRUE(wasm_runtime_call_wasm(
        exec_env.get(),
        wasm_runtime_lookup_function(inst.get(), wasm_name_of("run")), 0, argv))
        << wasm_runtime_get_exception(inst.get());
    EXPECT_EQ(argv[0], 47u);
}
