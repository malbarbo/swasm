/*
 * Copyright (C) 2019 Intel Corporation. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 * Changed by the authors of swasm from the file of WAMR
 */

#include <limits.h>
#include "gtest/gtest.h"
#include "wasm_loader.h"
#include "wasm_runtime_common.h"
#include "wasm_runtime.h"
#include "bh_platform.h"
#include "module_bytes.h"

// To use a test fixture, derive a class from testing::Test.
class InterpreterTest : public testing::Test
{
  protected:
    // You should make the members protected s.t. they can be
    // accessed from sub-classes.

    // virtual void SetUp() will be called before each test is run.  You
    // should define it if you need to initialize the variables.
    // Otherwise, this can be skipped.
    virtual void SetUp()
    {
        memset(&init_args, 0, sizeof(RuntimeInitArgs));

        init_args.mem_alloc_type = Alloc_With_Pool;
        init_args.mem_alloc_option.pool.heap_buf = global_heap_buf;
        init_args.mem_alloc_option.pool.heap_size = sizeof(global_heap_buf);

        ASSERT_EQ(wasm_runtime_full_init(&init_args), true);
    }

    // virtual void TearDown() will be called after each test is run.
    // You should define it if there is cleanup work to do.  Otherwise,
    // you don't have to provide it.
    //
    virtual void TearDown() { wasm_runtime_destroy(); }

  public:
    char global_heap_buf[512 * 1024];
    RuntimeInitArgs init_args;
};

TEST_F(InterpreterTest, wasm_runtime_is_built_in_module)
{
    bool ret = wasm_runtime_is_built_in_module("env");
    ASSERT_TRUE(ret);

    ret = wasm_runtime_is_built_in_module("env1");
    ASSERT_FALSE(ret);
}

// The tables come after the data of the globals: the 4 bytes of one i32 must
// not leave the pointers of a table out of alignment
TEST_F(InterpreterTest, tables_are_aligned)
{
    // (module (table 1 funcref) (global i32 (i32.const 0)))
    uint8_t wasm[] = { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00,
                       0x04, 0x04, 0x01, 0x70, 0x00, 0x01, 0x06, 0x06,
                       0x01, 0x7f, 0x00, 0x41, 0x00, 0x0b };
    char error_buf[128] = { 0 };

    wasm_module_t module =
        wasm_runtime_load(wasm, sizeof(wasm), error_buf, sizeof(error_buf));
    ASSERT_NE(module, nullptr) << error_buf;
    wasm_module_inst_t inst =
        wasm_runtime_instantiate(module, 8192, 0, error_buf, sizeof(error_buf));
    ASSERT_NE(inst, nullptr) << error_buf;

    WASMTableInstance *table = ((WASMModuleInstance *)inst)->tables[0];
    EXPECT_EQ((uintptr_t)table % 8, 0u);

    wasm_runtime_deinstantiate(inst);
    wasm_runtime_unload(module);
}

// The names of a module are UTF-8 as the spec defines it: no overlong form,
// no surrogate, nothing above U+10FFFF, no sequence cut short. swasm also
// refuses a NUL, which the spec allows (PENDING.md).
TEST(Utf8Test, wasm_check_utf8_str)
{
    struct {
        const char *bytes;
        uint32 len;
        bool valid;
    } cases[] = {
        { "", 0, true },
        { "a", 1, true },
        { "\x00", 1, false },
        { "\xC3\xA9", 2, true },
        { "\xC0\x80", 2, false },
        { "\xC2\x41", 2, false },
        { "\xC2", 1, false },
        { "\xE0\xA0\x80", 3, true },
        { "\xE0\x9F\xBF", 3, false },
        { "\xE0\xA0\x7F", 3, false },
        { "\xED\x9F\xBF", 3, true },
        { "\xED\xA0\x80", 3, false },
        { "\xED\x80\x7F", 3, false },
        { "\xE1\x80\x80", 3, true },
        { "\xE1\x7F\x80", 3, false },
        { "\xE1\x80", 2, false },
        { "\xF0\x90\x80\x80", 4, true },
        { "\xF0\x8F\xBF\xBF", 4, false },
        { "\xF0\x90\x80", 3, false },
        { "\xF1\x80\x80\x80", 4, true },
        { "\xF1\xC0\x80\x80", 4, false },
        { "\xF1\x80\x80\x7F", 4, false },
        { "\xF4\x8F\xBF\xBF", 4, true },
        { "\xF4\x90\x80\x80", 4, false },
        { "\xF4\x80\x80\x7F", 4, false },
        { "\xF5\x80\x80\x80", 4, false },
    };
    for (const auto &c : cases) {
        EXPECT_EQ(wasm_check_utf8_str((const uint8 *)c.bytes, c.len), c.valid)
            << testing::PrintToString(std::string(c.bytes, c.len));
    }
}

// The loader checks the names of an import and of a custom section
TEST_F(InterpreterTest, names_that_are_not_utf8_are_refused)
{
    // an import of a memory of 1 page, (import "<module>" "<field>" (memory 1))
    auto import = [](const char *module, const char *field) {
        Bytes m = { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00 }, entry;

        append(entry, name(module));
        append(entry, name(field));
        append(entry, { 0x02, 0x00, 0x01 });
        append_section(m, 0x02, vec(1, entry));
        return m;
    };
    Bytes custom = { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00 };
    append_section(custom, 0x00, name("\xff"));
    Bytes modules[] = { import("\xff", "f"), import("m", "\xff"), custom };

    for (auto &m : modules) {
        char error_buf[128] = { 0 };
        wasm_module_t module = wasm_runtime_load(m.data(), (uint32)m.size(),
                                                 error_buf, sizeof(error_buf));
        EXPECT_EQ(module, nullptr);
        // the prefix of an import's message says "instantiate" (PENDING.md)
        EXPECT_NE(strstr(error_buf, "invalid UTF-8 encoding"), nullptr)
            << error_buf;
        if (module) {
            wasm_runtime_unload(module);
        }
    }
}

// A label of br_table deeper than 255 does not fit the byte that classic
// keeps in the bytecode, so the loader puts the labels in a cache that the
// interpreter looks up, with the labels before it copied from the bytecode
TEST_F(InterpreterTest, br_table_to_a_label_deeper_than_255)
{
    // (func (param i32) (result i32)
    //   (block                                  ;; label 256
    //     (block                                ;; label 255
    //       (block ... (block                   ;; 254 blocks, labels 254 to 1
    //         (block                            ;; label 0
    //           (br_table 255 256 0 (local.get 0)))
    //         (return (i32.const 10)))))
    //     (return (i32.const 11)))
    //   (i32.const 2))
    Bytes body = { 0x02, 0x40 };
    append(body, { 0x02, 0x40 }, 256);
    append(body, { 0x20, 0x00, 0x0e, 0x02 });
    append_leb(body, 255);
    append_leb(body, 256);
    body.push_back(0x00);
    append(body, { 0x0b, 0x41, 0x0a, 0x0f });
    append(body, { 0x0b }, 254);
    append(body, { 0x0b, 0x41, 0x0b, 0x0f, 0x0b, 0x41, 0x02 });
    Bytes bytes = module_with({ 0x7f }, { 0x7f }, {}, body);
    char error_buf[128] = { 0 };

    wasm_module_t module = wasm_runtime_load(bytes.data(), (uint32)bytes.size(),
                                             error_buf, sizeof(error_buf));
    ASSERT_NE(module, nullptr) << error_buf;
    wasm_module_inst_t inst =
        wasm_runtime_instantiate(module, 8192, 0, error_buf, sizeof(error_buf));
    ASSERT_NE(inst, nullptr) << error_buf;
    // a frame of 257 blocks
    wasm_exec_env_t exec_env = wasm_runtime_create_exec_env(inst, 64 * 1024);
    ASSERT_NE(exec_env, nullptr);
    wasm_function_inst_t run = wasm_runtime_lookup_function(inst, "run");

    // index 0 is the label 255, 1 the label 256, and past the end the default
    struct {
        uint32 index, result;
    } cases[] = { { 0, 11 }, { 1, 2 }, { 5, 10 } };
    for (const auto &c : cases) {
        uint32 argv[1] = { c.index };
        EXPECT_TRUE(wasm_runtime_call_wasm(exec_env, run, 1, argv))
            << wasm_runtime_get_exception(inst);
        EXPECT_EQ(argv[0], c.result) << "index " << c.index;
    }

    wasm_runtime_destroy_exec_env(exec_env);
    wasm_runtime_deinstantiate(inst);
    wasm_runtime_unload(module);
}
