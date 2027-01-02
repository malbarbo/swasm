/*
 * Copyright (C) 2019 Intel Corporation. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#include <algorithm>
#include <atomic>
#include <pthread.h>
#include <string>
#include <vector>

#include "gtest/gtest.h"
#include "wasm_runtime_common.h"
#include "bh_platform.h"
#include "bh_read_file.h"
#include "wasm.h"
#include "wasm_loader.h"
#include "wasm_opcode.h"
#include "wasm_runtime.h"
#include "module_bytes.h"

/* The allocator of the runtime: it counts the blocks alive, and fails every
   allocation while fail_alloc is set, the next fail_next ones, and the one
   that comes after fail_after others, when it is not negative */
static std::atomic<int64> live_blocks;
static std::atomic<bool> fail_alloc;
static std::atomic<int> fail_next;
static std::atomic<int> fail_after(-1);
/* what fail_after is after that one */
static std::atomic<int> fail_again_after(-1);

static bool
should_fail()
{
    if (fail_alloc)
        return true;
    if (fail_next > 0) {
        fail_next--;
        return true;
    }
    if (fail_after == 0) {
        fail_after = fail_again_after.exchange(-1);
        return true;
    }
    if (fail_after > 0)
        fail_after--;
    return false;
}

static void *
counting_malloc(unsigned int size)
{
    void *p = should_fail() ? NULL : malloc(size);
    if (p)
        live_blocks++;
    return p;
}

static void *
counting_realloc(void *ptr, unsigned int size)
{
    if (should_fail())
        return NULL;
    void *p = realloc(ptr, size);
    if (p && !ptr)
        live_blocks++;
    return p;
}

static void
counting_free(void *ptr)
{
    if (!ptr)
        return;
    live_blocks--;
    free(ptr);
}

class LazyTranslationTest : public testing::Test
{
  protected:
    virtual void SetUp()
    {
        memset(&init_args, 0, sizeof(RuntimeInitArgs));
        init_args.mem_alloc_type = Alloc_With_Allocator;
        init_args.mem_alloc_option.allocator.malloc_func =
            (void *)counting_malloc;
        init_args.mem_alloc_option.allocator.realloc_func =
            (void *)counting_realloc;
        init_args.mem_alloc_option.allocator.free_func = (void *)counting_free;
        fail_alloc = false;
        fail_next = 0;
        fail_again_after = -1;
        fail_after = -1;
        ASSERT_TRUE(wasm_runtime_full_init(&init_args));
    }

    virtual void TearDown()
    {
        if (buf)
            wasm_runtime_free(buf);
        wasm_runtime_destroy();
    }

    wasm_module_t load(const char *file, bool binary_freeable = false,
                       bool lazy_validation = false)
    {
        LoadArgs args;

        memset(&args, 0, sizeof(args));

        buf = (uint8 *)bh_read_file_to_buffer(file, &size);
        EXPECT_NE(buf, nullptr);
        if (!buf)
            return NULL;
        args.name = (char *)"";
        args.wasm_binary_freeable = binary_freeable;
        args.lazy_validation = lazy_validation;
        wasm_module_t module = wasm_runtime_load_ex(buf, size, &args, &error);
        EXPECT_NE(module, nullptr) << error.text;
        return module;
    }

    /* loads a copy of wasm, since a load writes to the binary; the copy lasts
       until the next one. NULL if the module is refused. */
    wasm_module_t load_bytes(const std::vector<uint8> &wasm,
                             bool lazy_validation)
    {
        LoadArgs args;

        loaded = wasm;

        memset(&args, 0, sizeof(args));
        args.name = (char *)"";
        args.lazy_validation = lazy_validation;
        error.text[0] = '\0';
        return wasm_runtime_load_ex(loaded.data(), (uint32)loaded.size(), &args,
                                    &error);
    }

    void refuses_the_same(const char *file);

    struct Call {
        const char *name;
        uint32 arg;
        int64 result;
    };
    /* the exports return what the calls say, whether the load translates
       the functions or their first call does */
    void returns(const char *file, const std::vector<Call> &calls);

    static WASMFunction *function(wasm_module_t module, uint32 index)
    {
        return ((WASMModule *)module)->functions[index];
    }

    /* calls an export (i32) -> i64 */
    bool call(wasm_exec_env_t exec_env, const char *name, uint32 arg,
              uint64 *result)
    {
        wasm_module_inst_t inst = wasm_runtime_get_module_inst(exec_env);
        wasm_function_inst_t func =
            wasm_runtime_lookup_function(inst, wasm_name_of(name));
        uint32 argv[2] = { arg, 0 };

        EXPECT_NE(func, nullptr) << name;
        if (!func || !wasm_runtime_call_wasm(exec_env, func, 1, argv))
            return false;
        memcpy(result, argv, sizeof(uint64));
        return true;
    }

  public:
    RuntimeInitArgs init_args;
    WASMError error = {};
    uint8 *buf = NULL;
    uint32 size = 0;
    std::vector<uint8> loaded;
};

/* A function is translated on its first call, and only then */
TEST_F(LazyTranslationTest, a_function_is_translated_on_its_first_call)
{
    wasm_module_t module = load("lazy.wasm");
    ASSERT_NE(module, nullptr);

    for (uint32 i = 0; i < 3; i++)
        EXPECT_EQ(function(module, i)->code_compiled, nullptr) << i;
    /* the validation at load collects no constants: the translation does */
    EXPECT_EQ(function(module, 0)->const_cell_num, 0u);
    EXPECT_EQ(function(module, 1)->const_cell_num, 0u);

    wasm_module_inst_t inst =
        wasm_runtime_instantiate(module, 8192, 8192, &error);
    ASSERT_NE(inst, nullptr) << error.text;
    wasm_exec_env_t exec_env = wasm_runtime_create_exec_env(inst, 8192);
    ASSERT_NE(exec_env, nullptr);

    uint64 result;
    ASSERT_TRUE(call(exec_env, "add_via_call", 5, &result))
        << wasm_runtime_get_exception(inst);
    EXPECT_EQ(result, 5 + 0x123456789ull + 7);
    EXPECT_NE(function(module, 0)->code_compiled, nullptr);
    EXPECT_EQ(function(module, 0)->const_cell_num, 2u);
    EXPECT_EQ(function(module, 1)->code_compiled, nullptr);
    EXPECT_NE(function(module, 2)->code_compiled, nullptr);

    /* a second instance runs the code the first one translated */
    wasm_module_inst_t inst2 =
        wasm_runtime_instantiate(module, 8192, 8192, &error);
    ASSERT_NE(inst2, nullptr) << error.text;
    wasm_exec_env_t exec_env2 = wasm_runtime_create_exec_env(inst2, 8192);
    ASSERT_NE(exec_env2, nullptr);
    ASSERT_TRUE(call(exec_env2, "add", 1, &result));
    EXPECT_EQ(result, 1 + 0x123456789ull);
    ASSERT_TRUE(call(exec_env2, "mul", 2, &result));
    EXPECT_EQ(result, 2 * 0x987654321ull);
    EXPECT_NE(function(module, 1)->code_compiled, nullptr);

    wasm_runtime_destroy_exec_env(exec_env2);
    wasm_runtime_deinstantiate(inst2);
    wasm_runtime_destroy_exec_env(exec_env);
    wasm_runtime_deinstantiate(inst);
    wasm_runtime_unload(module);
}

/* When the binary may go away after the load, nothing is left for later */
TEST_F(LazyTranslationTest, a_freeable_binary_is_translated_at_load)
{
    wasm_module_t module = load("lazy.wasm", true);
    ASSERT_NE(module, nullptr);

    for (uint32 i = 0; i < 3; i++)
        EXPECT_NE(function(module, i)->code_compiled, nullptr) << i;
    wasm_runtime_unload(module);
}

/* The functions the start function is sure to call are translated at load,
   in one traverse with their validation. How a function is translated doesn't
   depend on when, nor does its hot memory. */
TEST_F(LazyTranslationTest, what_the_start_function_calls_is_translated_at_load)
{
    /* $add, $hot, $start, $outer, $inner, $in_block, $dead, $wide, "get" */
    const bool is_called[] = { true,  true,  true, true, true,
                               false, false, true, false };
    const uint32 hot_memories[] = { 0, 1, 0, 0, 0, 0, 0, 1, 0 };
    const uint32 count = sizeof(is_called) / sizeof(is_called[0]);
    uint32 code_sizes[count];

    wasm_module_t module = load("start_callees.wasm", true);
    ASSERT_NE(module, nullptr);
    ASSERT_EQ(((WASMModule *)module)->function_count, count);
    for (uint32 i = 0; i < count; i++) {
        code_sizes[i] = function(module, i)->code_compiled_size;
        EXPECT_EQ(function(module, i)->hot_memidx, hot_memories[i]) << i;
    }
    wasm_runtime_unload(module);
    wasm_runtime_free(buf);

    module = load("start_callees.wasm");
    ASSERT_NE(module, nullptr);
    for (uint32 i = 0; i < count; i++) {
        EXPECT_EQ(function(module, i)->code_compiled != NULL, is_called[i])
            << i;
        EXPECT_TRUE(
            wasm_loader_translate_function((WASMModule *)module, i, &error));
        EXPECT_EQ(function(module, i)->code_compiled_size, code_sizes[i]) << i;
        EXPECT_EQ(function(module, i)->hot_memidx, hot_memories[i]) << i;
    }
    wasm_runtime_unload(module);
    wasm_runtime_free(buf);
    buf = NULL;

    returns("start_callees.wasm", { { "get", 0, 243 } });
}

/* The load reports the first invalid function, not the first that the start
   function calls */
TEST_F(LazyTranslationTest, the_start_function_is_not_refused_first)
{
    /* two functions () -> (), 1 is the start function: "i32.const 0" leaves a
       value, and "local.get 9" reads no local */
    const std::vector<uint8> wasm = {
        0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, /* header */
        0x01, 0x04, 0x01, 0x60, 0x00, 0x00,             /* types */
        0x03, 0x03, 0x02, 0x00, 0x00,                   /* functions */
        0x08, 0x01, 0x01,                               /* start */
        0x0a, 0x0c, 0x02,                               /* code */
        0x04, 0x00, 0x41, 0x00, 0x0b,                   /* 0 */
        0x05, 0x00, 0x20, 0x09, 0x1a, 0x0b,             /* 1 */
    };
    int64 blocks = live_blocks;

    EXPECT_EQ(load_bytes(wasm, false), nullptr);
    EXPECT_NE(strstr(error.text, "type mismatch"), nullptr) << error.text;
    EXPECT_EQ(live_blocks, blocks);
}

/* Whichever allocation of the load fails, it is refused or does without it,
   and nothing leaks */
TEST_F(LazyTranslationTest, any_allocation_of_a_load_may_fail)
{
    uint8 *bytes = (uint8 *)bh_read_file_to_buffer("start_callees.wasm", &size);
    ASSERT_NE(bytes, nullptr);
    const std::vector<uint8> wasm(bytes, bytes + size);
    wasm_runtime_free(bytes);

    int64 blocks = live_blocks;
    uint32 loads = 0;
    bool failed = true;
    for (int n = 0; failed; n++) {
        fail_after = n;
        wasm_module_t module = load_bytes(wasm, false);
        failed = fail_after < 0;
        fail_after = -1;
        if (module) {
            wasm_module_inst_t inst =
                wasm_runtime_instantiate(module, 8192, 8192, &error);
            ASSERT_NE(inst, nullptr) << n << ": " << error.text;
            wasm_runtime_deinstantiate(inst);
            wasm_runtime_unload(module);
            loads++;
        }
        EXPECT_EQ(live_blocks, blocks) << n;
    }
    /* the list of the functions to translate, and the buffers of those */
    EXPECT_GT(loads, 1u);
}

/* A translation that runs out of memory traps, leaves nothing behind, and
   the next call translates the function again */
TEST_F(LazyTranslationTest, a_failed_translation_traps_and_is_retried)
{
    wasm_module_t module = load("lazy.wasm");
    ASSERT_NE(module, nullptr);
    wasm_module_inst_t inst =
        wasm_runtime_instantiate(module, 8192, 8192, &error);
    ASSERT_NE(inst, nullptr) << error.text;
    wasm_exec_env_t exec_env = wasm_runtime_create_exec_env(inst, 8192);
    ASSERT_NE(exec_env, nullptr);
    wasm_function_inst_t add =
        wasm_runtime_lookup_function(inst, wasm_name_of("add"));
    ASSERT_NE(add, nullptr);

    int64 blocks = live_blocks;
    uint32 argv[2] = { 1, 0 };
    fail_alloc = true;
    bool ok = wasm_runtime_call_wasm(exec_env, add, 1, argv);
    fail_alloc = false;
    EXPECT_FALSE(ok);
    const char *exception = wasm_runtime_get_exception(inst);
    ASSERT_NE(exception, nullptr);
    EXPECT_EQ(wasm_runtime_get_exception_id(inst), WASM_EXCE_OUT_OF_MEMORY)
        << exception;
    EXPECT_EQ(function(module, 0)->code_compiled, nullptr);
    EXPECT_EQ(live_blocks, blocks);

    wasm_runtime_clear_exception(inst);
    uint64 result;
    ASSERT_TRUE(call(exec_env, "add", 1, &result))
        << wasm_runtime_get_exception(inst);
    EXPECT_EQ(result, 1 + 0x123456789ull);

    wasm_runtime_destroy_exec_env(exec_env);
    wasm_runtime_deinstantiate(inst);
    wasm_runtime_unload(module);
}

/* A tail call whose callee fails to translate traps in the function that
   makes it, whose frame is still there */
TEST_F(LazyTranslationTest, a_failed_translation_in_a_tail_call)
{
    wasm_module_t module = load("tail.wasm");
    ASSERT_NE(module, nullptr);
    wasm_module_inst_t inst =
        wasm_runtime_instantiate(module, 8192, 8192, &error);
    ASSERT_NE(inst, nullptr) << error.text;
    wasm_exec_env_t exec_env = wasm_runtime_create_exec_env(inst, 8192);
    ASSERT_NE(exec_env, nullptr);

    /* translates f and g, but not h */
    uint64 result;
    ASSERT_TRUE(call(exec_env, "f", 0, &result));
    EXPECT_NE(function(module, 1)->code_compiled, nullptr);
    EXPECT_EQ(function(module, 2)->code_compiled, nullptr);

    wasm_function_inst_t f =
        wasm_runtime_lookup_function(inst, wasm_name_of("f"));
    uint32 argv[2] = { 1, 0 };
    /* the translation of h, not the dump of the call stack */
    fail_next = 1;
    EXPECT_FALSE(wasm_runtime_call_wasm(exec_env, f, 1, argv));
    EXPECT_NE(strstr(wasm_runtime_get_exception(inst), "allocate memory"),
              nullptr)
        << wasm_runtime_get_exception(inst);

    /* the dumped call stack holds g over f, each stopped inside its own
       code */
    Vector *frames = ((WASMModuleInstance *)inst)->frames;
    ASSERT_NE(frames, nullptr);
    ASSERT_EQ(bh_vector_size(frames), 2u);
    for (uint32 i = 0; i < 2; i++) {
        WASMCApiFrame frame;
        ASSERT_TRUE(bh_vector_get(frames, i, &frame));
        EXPECT_EQ(frame.func_index, 1u - i);
        EXPECT_LE(frame.func_offset,
                  function(module, 1 - i)->code_compiled_size);
    }

    wasm_runtime_destroy_exec_env(exec_env);
    wasm_runtime_deinstantiate(inst);
    wasm_runtime_unload(module);
}

/* Once its functions are translated, a tail call allocates nothing, and its
   parameters arrive whole wherever the callee's frame puts them */
TEST_F(LazyTranslationTest, a_tail_call_allocates_nothing)
{
    wasm_module_t module = load("tail_args.wasm");
    ASSERT_NE(module, nullptr);
    wasm_module_inst_t inst =
        wasm_runtime_instantiate(module, 8192, 8192, &error);
    ASSERT_NE(inst, nullptr) << error.text;
    wasm_exec_env_t exec_env = wasm_runtime_create_exec_env(inst, 8192);
    ASSERT_NE(exec_env, nullptr);

    for (int i = 0; i < 2; i++) {
        uint64 even = 0, odd = 0, consts = 0;

        /* the first round translates the functions */
        fail_alloc = i > 0;
        bool ok = call(exec_env, "loop", 1000, &even)
                  && call(exec_env, "loop", 1001, &odd)
                  && call(exec_env, "small", 7, &consts);
        fail_alloc = false;
        ASSERT_TRUE(ok) << wasm_runtime_get_exception(inst);
        EXPECT_EQ((int64)even, 1 - 100);
        EXPECT_EQ((int64)odd, 100 - 1 + 1);
        EXPECT_EQ(consts, 0x1111111111000ull + 777);
    }

    wasm_runtime_destroy_exec_env(exec_env);
    wasm_runtime_deinstantiate(inst);
    wasm_runtime_unload(module);
}

/* The call stack of a trap in the translation of the function the host calls
   has none of the frames an earlier trap left */
TEST_F(LazyTranslationTest, a_failed_translation_leaves_no_old_frames)
{
    wasm_module_t module = load("tail.wasm");
    ASSERT_NE(module, nullptr);
    wasm_module_inst_t inst =
        wasm_runtime_instantiate(module, 8192, 8192, &error);
    ASSERT_NE(inst, nullptr) << error.text;
    wasm_exec_env_t exec_env = wasm_runtime_create_exec_env(inst, 8192);
    ASSERT_NE(exec_env, nullptr);
    wasm_function_inst_t f =
        wasm_runtime_lookup_function(inst, wasm_name_of("f"));
    ASSERT_NE(f, nullptr);

    /* the host's call fails to translate f, after a trap with frames */
    Vector *frames = ((WASMModuleInstance *)inst)->frames;
    ASSERT_NE(frames, nullptr);
    WASMCApiFrame old_frame;
    memset(&old_frame, 0, sizeof(old_frame));
    ASSERT_TRUE(bh_vector_init(frames, 1, sizeof(WASMCApiFrame), false));
    ASSERT_TRUE(bh_vector_append(frames, &old_frame));

    uint32 argv[2] = { 1, 0 };
    fail_next = 1;
    EXPECT_FALSE(wasm_runtime_call_wasm(exec_env, f, 1, argv));
    EXPECT_EQ(function(module, 0)->code_compiled, nullptr);
    EXPECT_EQ(bh_vector_size(frames), 0u);

    wasm_runtime_destroy_exec_env(exec_env);
    wasm_runtime_deinstantiate(inst);
    wasm_runtime_unload(module);
}

/* A module of one function (i32) -> (), which pushes count operands, each by
   the code in push, and drops them */
static std::vector<uint8>
deep_function(uint32 count, const std::vector<uint8> &push)
{
    Bytes body;

    append(body, push, count);
    append(body, { 0x1a /* drop */ }, count);
    return module_with({ 0x7f }, {}, {}, body);
}

/* A function whose operands don't fit in the offsets of fast-interp is
   refused at load, not on its first call */
TEST_F(LazyTranslationTest, a_function_too_deep_is_refused_at_load)
{
    const std::vector<uint8> computed = { 0x20, 0, 0x45 }; /* !local 0 */
    const std::vector<uint8> local = { 0x20, 0 };

    std::vector<uint8> wasm = deep_function(33000, computed);
    wasm_module_t module =
        wasm_runtime_load(wasm.data(), (uint32)wasm.size(), &error);
    EXPECT_EQ(module, nullptr);
    EXPECT_NE(strstr(error.text, "fast interpreter offset overflow"), nullptr)
        << error.text;
    if (module)
        wasm_runtime_unload(module);

    /* as deep, but the operands are the local itself and take no cells */
    wasm = deep_function(33000, local);
    module = wasm_runtime_load(wasm.data(), (uint32)wasm.size(), &error);
    ASSERT_NE(module, nullptr) << error.text;
    wasm_runtime_unload(module);
}

/* What the exports of one_traverse.wasm return */
static const struct {
    const char *name;
    uint32 arg;
    uint64 result;
} one_traverse_calls[] = {
    { "wide", 0, 100 },
    { "wide", 1, 3 },
    { "wide", 61, 283 },
    { "wide", 62, 186 },
    { "preserve", 0, 5 },
    { "preserve", 2, 42 },
    { "consts", 9, 0x982008001278f9d0ull },
    { "loop", 5, 32 },
    { "catch", 0, 1 },
    { "catch", 7, 27 },
    { "catches", 0, 2001 },
    { "catches", 1, 1001 },
    { "catches", 2, 520 },
    { "catches", (uint32)-1, 21 },
};

/* The translation on the first call, in one traverse, gives what the one at
   load gives in two, also when it has to go on in two */
TEST_F(LazyTranslationTest, one_traverse_translates_as_two)
{
    wasm_module_t modules[2];
    uint8 *bufs[2];

    for (uint32 m = 0; m < 2; m++) {
        modules[m] = load("one_traverse.wasm", m == 1);
        bufs[m] = buf;
        buf = NULL;
        ASSERT_NE(modules[m], nullptr);
        wasm_module_inst_t inst =
            wasm_runtime_instantiate(modules[m], 8192, 8192, &error);
        ASSERT_NE(inst, nullptr) << error.text;
        wasm_exec_env_t exec_env = wasm_runtime_create_exec_env(inst, 8192);
        ASSERT_NE(exec_env, nullptr);

        for (const auto &c : one_traverse_calls) {
            uint64 result = 0;
            EXPECT_TRUE(call(exec_env, c.name, c.arg, &result))
                << c.name << ": " << wasm_runtime_get_exception(inst);
            EXPECT_EQ(result, c.result) << c.name << " " << c.arg;
        }
        wasm_runtime_destroy_exec_env(exec_env);
        wasm_runtime_deinstantiate(inst);
    }

    for (uint32 i = 0; i < ((WASMModule *)modules[0])->function_count; i++) {
        WASMFunction *lazy = function(modules[0], i);
        WASMFunction *eager = function(modules[1], i);
        EXPECT_EQ(lazy->code_compiled_size, eager->code_compiled_size) << i;
        EXPECT_EQ(lazy->const_cell_num, eager->const_cell_num) << i;
        EXPECT_EQ(lazy->max_stack_cell_num, eager->max_stack_cell_num) << i;
    }
    for (uint32 m = 0; m < 2; m++) {
        wasm_runtime_unload(modules[m]);
        wasm_runtime_free(bufs[m]);
    }
}

/* An if reads a condition that is a local from the local: no copy of it is
   made, as for a constant */
TEST_F(LazyTranslationTest, the_condition_of_an_if_is_not_copied)
{
    returns("if_local.wasm", {
                                 { "const", 0, 3 },
                                 { "local", 0, 4 },
                                 { "local", 1, 3 },
                                 { "under", 0, 0 },
                                 { "under", 7, 57 },
                                 { "param", 0, -70 },
                                 { "param", 5, 65 },
                             });

    /* binary_freeable: the load translates the functions */
    wasm_module_t module = load("if_local.wasm", true);
    ASSERT_NE(module, nullptr);
    EXPECT_EQ(function(module, 0)->code_compiled_size,
              function(module, 1)->code_compiled_size);
    wasm_runtime_unload(module);
}

/* Each parameter arrives whole, whatever the cells the others take */
TEST_F(LazyTranslationTest, calls_pass_parameters_of_both_sizes)
{
    wasm_module_t module = load("params.wasm");
    ASSERT_NE(module, nullptr);
    wasm_module_inst_t inst =
        wasm_runtime_instantiate(module, 8192, 8192, &error);
    ASSERT_NE(inst, nullptr) << error.text;
    wasm_exec_env_t exec_env = wasm_runtime_create_exec_env(inst, 8192);
    ASSERT_NE(exec_env, nullptr);

    for (uint32 n : { 1, 16, 17 }) {
        uint64 expected = 0, result = 0;
        for (uint32 i = 0; i < n; i++)
            expected += (i + 1) * (1000 + i);
        for (const char *kind : { "call", "tail" }) {
            std::string name = kind + std::to_string(n);
            EXPECT_TRUE(call(exec_env, name.c_str(), 1000, &result));
            EXPECT_EQ(result, expected) << name;
        }
    }

    wasm_runtime_destroy_exec_env(exec_env);
    wasm_runtime_deinstantiate(inst);
    wasm_runtime_unload(module);
}

/* An if or br_if right after a test is one instruction with it */
TEST_F(LazyTranslationTest, a_branch_takes_in_the_test_before_it)
{
    returns("test_branch.wasm", {
                                    { "i32", 0, 0 },
                                    { "i64", 0, 0 },
                                    { "refs", 0, 0 },
                                    { "under", 5, 10 },
                                    { "under", 6, 56 },
                                    { "param", 5, -65 },
                                    { "param", 6, 66 },
                                    { "dead", 3, 3 },
                                });

    /* binary_freeable: the load translates the functions */
    wasm_module_t module = load("test_branch.wasm", true);
    ASSERT_NE(module, nullptr);
#if WASM_HAS_WIDE_OPCODES != 0
    EXPECT_EQ(function(module, 1)->code_compiled_size,
              function(module, 0)->code_compiled_size + sizeof(int16));
#endif
    wasm_runtime_unload(module);
}

void
LazyTranslationTest::returns(const char *file, const std::vector<Call> &calls)
{
    for (bool eager : { false, true }) {
        wasm_module_t module = load(file, eager);
        ASSERT_NE(module, nullptr);
        wasm_module_inst_t inst =
            wasm_runtime_instantiate(module, 8192, 8192, &error);
        ASSERT_NE(inst, nullptr) << error.text;
        wasm_exec_env_t exec_env = wasm_runtime_create_exec_env(inst, 8192);
        ASSERT_NE(exec_env, nullptr);

        for (const auto &c : calls) {
            uint64 result = 0;
            EXPECT_TRUE(call(exec_env, c.name, c.arg, &result))
                << c.name << ": " << wasm_runtime_get_exception(inst);
            EXPECT_EQ((int64)result, c.result) << c.name << " " << c.arg;
        }

        wasm_runtime_destroy_exec_env(exec_env);
        wasm_runtime_deinstantiate(inst);
        wasm_runtime_unload(module);
        wasm_runtime_free(buf);
        buf = NULL;
    }
}

/* Both traverses write a load to a local or both don't */
TEST_F(LazyTranslationTest, a_load_goes_to_a_local_with_two_memories)
{
    /* 1 + 3 * clz(7), 7 + 9 * clz(1), (7 + 3) * 100 + 7 + 7 */
    returns("multi_memory.wasm", { { "tee", 1, 88 },
                                   { "set", 1, 88 },
                                   { "results", 1, 286 },
                                   { "wrapped", 0, 1014 } });
}

TEST_F(LazyTranslationTest, a_block_keeps_the_types_of_its_references)
{
    returns("block_refs.wasm", { { "else", 0, 5 },
                                 { "else", 1, 6 },
                                 { "end", 1, 3 },
                                 { "br", 1, 4 } });
}

#if WASM_ENABLE_SIMDE != 0
TEST_F(LazyTranslationTest, a_v128_is_copied_whole)
{
    returns("v128.wasm",
            { { "block", 0, 2 }, { "select", 0, 4 }, { "select", 1, 2 } });
}

TEST_F(LazyTranslationTest, a_self_tail_call_exchanges_v128_parameters)
{
    returns("self_tail_v128.wasm", { { "low", 1, 542311 },
                                     { "high", 1, 546754 },
                                     { "high", 2, 457564 },
                                     { "low", 1000000, 452311 } });
}
#endif

/* The load leaves no EH table to a function that may never be called */
TEST_F(LazyTranslationTest, the_translation_makes_the_eh_tables)
{
    wasm_module_t module = load("one_traverse.wasm");
    ASSERT_NE(module, nullptr);
    for (uint32 i = 0; i < ((WASMModule *)module)->function_count; i++) {
        EXPECT_EQ(function(module, i)->eh_handlers, nullptr) << i;
        EXPECT_EQ(function(module, i)->eh_clauses, nullptr) << i;
    }
    wasm_runtime_unload(module);
}

/* Whichever allocation of a translation fails, the call traps or does
   without it, and nothing leaks */
TEST_F(LazyTranslationTest, any_allocation_of_a_translation_may_fail)
{
    int64 blocks = live_blocks;

    for (const auto &c : one_traverse_calls) {
        bool failed = true;
        uint32 trapped = 0;

        for (int n = 0; failed; n++) {
            wasm_module_t module = load("one_traverse.wasm");
            ASSERT_NE(module, nullptr);
            wasm_module_inst_t inst =
                wasm_runtime_instantiate(module, 8192, 8192, &error);
            ASSERT_NE(inst, nullptr) << error.text;
            wasm_exec_env_t exec_env = wasm_runtime_create_exec_env(inst, 8192);
            ASSERT_NE(exec_env, nullptr);

            uint64 result = 0;
            fail_after = n;
            bool ok = call(exec_env, c.name, c.arg, &result);
            failed = fail_after < 0;
            fail_after = -1;
            if (!ok) {
                trapped++;
                WASMExceptionId id = wasm_runtime_get_exception_id(inst);
                /* of the translation, or of the exception that is thrown */
                EXPECT_TRUE(id == WASM_EXCE_OUT_OF_MEMORY
                            || id == WASM_EXCE_ALLOCATE_MEMORY)
                    << wasm_runtime_get_exception(inst);
                wasm_runtime_clear_exception(inst);
                EXPECT_TRUE(call(exec_env, c.name, c.arg, &result));
            }
            EXPECT_EQ(result, c.result) << c.name << " " << n;

            wasm_runtime_destroy_exec_env(exec_env);
            wasm_runtime_deinstantiate(inst);
            wasm_runtime_unload(module);
            wasm_runtime_free(buf);
            buf = NULL;
            EXPECT_EQ(live_blocks, blocks) << c.name << " " << n;
        }
        EXPECT_GT(trapped, 0u) << c.name;
    }
}

/* With lazy_validation an invalid function doesn't stop the load, nor the
   calls of the others, and each of its own calls traps */
TEST_F(LazyTranslationTest, an_invalid_function_traps_when_called)
{
    /* two functions (i32) -> i64: "f" extends its param, "g" returns it */
    std::vector<uint8> wasm = {
        0,  'a', 's',  'm',  1,   0,    0, 0,                /* header */
        1,  6,   1,    0x60, 1,   0x7f, 1, 0x7e,             /* type */
        3,  3,   2,    0,    0,                              /* function */
        7,  9,   2,    1,    'f', 0,    0, 1,    'g',  0, 1, /* export */
        10, 12,  2,    5,    0,   0x20, 0, 0xad, 0x0b,       /* code: f */
        4,  0,   0x20, 0,    0x0b                            /* g */
    };
    int64 blocks = live_blocks;

    ASSERT_EQ(load_bytes(wasm, false), nullptr);
    EXPECT_NE(strstr(error.text, "type mismatch"), nullptr) << error.text;

    wasm_module_t module = load_bytes(wasm, true);
    ASSERT_NE(module, nullptr) << error.text;
    wasm_module_inst_t inst =
        wasm_runtime_instantiate(module, 8192, 8192, &error);
    ASSERT_NE(inst, nullptr) << error.text;
    wasm_exec_env_t exec_env = wasm_runtime_create_exec_env(inst, 8192);
    ASSERT_NE(exec_env, nullptr);

    for (uint32 i = 0; i < 2; i++) {
        uint64 result = 0;
        EXPECT_FALSE(call(exec_env, "g", 5, &result));
        EXPECT_NE(strstr(wasm_runtime_get_exception(inst), "type mismatch"),
                  nullptr)
            << wasm_runtime_get_exception(inst);
        wasm_runtime_clear_exception(inst);
        EXPECT_TRUE(call(exec_env, "f", 5, &result));
        EXPECT_EQ(result, 5u);
    }
    EXPECT_EQ(function(module, 1)->code_compiled, nullptr);

    wasm_runtime_destroy_exec_env(exec_env);
    wasm_runtime_deinstantiate(inst);
    wasm_runtime_unload(module);
    EXPECT_EQ(live_blocks, blocks);
}

/* With lazy_validation the first call finds that the operands fit only with no
   cell left empty to align them, when the instance has the function already.
   The locals lose theirs too. */
TEST_F(LazyTranslationTest, a_function_that_fits_only_unaligned)
{
    const uint32 count = 9000;
    /* (param i32) (local i32 i32 i64) */
    std::vector<uint8> wasm = module_with(
        { 0x7f }, { 0x7f }, { 0x7f, 0x7f, 0x7e }, pairs_of_operands(count));

    for (bool lazy_validation : { false, true }) {
        wasm_module_t module = load_bytes(wasm, lazy_validation);
        ASSERT_NE(module, nullptr) << error.text;
        wasm_module_inst_t inst =
            wasm_runtime_instantiate(module, 8192, 0, &error);
        ASSERT_NE(inst, nullptr) << error.text;
        wasm_exec_env_t exec_env =
            wasm_runtime_create_exec_env(inst, 1024 * 1024);
        ASSERT_NE(exec_env, nullptr);
        uint32 argv[1] = { 0 };

        EXPECT_TRUE(wasm_runtime_call_wasm(
            exec_env, wasm_runtime_lookup_function(inst, wasm_name_of("run")),
            1, argv))
            << wasm_runtime_get_exception(inst);
        EXPECT_EQ(argv[0], count);
        wasm_runtime_destroy_exec_env(exec_env);
        wasm_runtime_deinstantiate(inst);
        wasm_runtime_unload(module);
    }
}

/* What the validation at load finds out for the rest of the runtime is right
   without it too */
TEST_F(LazyTranslationTest, a_module_runs_the_same_without_validation_at_load)
{
    for (bool lazy_validation : { false, true }) {
        wasm_module_t module =
            load("lazy_validation.wasm", false, lazy_validation);
        ASSERT_NE(module, nullptr);
        wasm_module_inst_t inst =
            wasm_runtime_instantiate(module, 8192, 0, &error);
        ASSERT_NE(inst, nullptr) << error.text;
        wasm_exec_env_t exec_env = wasm_runtime_create_exec_env(inst, 8192);
        ASSERT_NE(exec_env, nullptr);

        uint64 result = 0;
        EXPECT_TRUE(call(exec_env, "grow", 1, &result))
            << wasm_runtime_get_exception(inst);
        EXPECT_EQ(result, 42u);
        EXPECT_TRUE(call(exec_env, "second", 7, &result));
        EXPECT_EQ(result, 107u);
        EXPECT_TRUE(call(exec_env, "types", 9, &result));
        EXPECT_EQ(result, 9u);
        EXPECT_TRUE(call(exec_env, "results", 0, &result));
        EXPECT_EQ(result, 33u);
        /* the size before, and the one after */
        EXPECT_TRUE(call(exec_env, "grow_table", 2, &result))
            << wasm_runtime_get_exception(inst);
        EXPECT_EQ(result, 1u + 3u);

        wasm_runtime_destroy_exec_env(exec_env);
        wasm_runtime_deinstantiate(inst);
        wasm_runtime_unload(module);
        wasm_runtime_free(buf);
        buf = NULL;
    }
}

/* Change each byte of a module's function bodies: the translation of a
   function that nothing has validated refuses what the load refuses, with
   the same message, and leaves nothing behind */
void
LazyTranslationTest::refuses_the_same(const char *file)
{
    buf = (uint8 *)bh_read_file_to_buffer(file, &size);
    ASSERT_NE(buf, nullptr);
    const std::vector<uint8> original(buf, buf + size);
    wasm_module_t module = load_bytes(original, false);
    ASSERT_NE(module, nullptr) << error.text;
    WASMModule *m = (WASMModule *)module;
    WASMFunction *last = m->functions[m->function_count - 1];
    size_t begin = m->functions[0]->code - loaded.data();
    size_t end = last->code + last->code_size - loaded.data();
    wasm_runtime_unload(module);

    int64 blocks = live_blocks;
    uint32 refused = 0, accepted = 0;
    for (size_t at = begin; at < end; at++) {
        for (uint8 change : { 0x01, 0x02, 0x03, 0x10, 0x40, 0x7f, 0x80 }) {
            std::vector<uint8> wasm = original;
            wasm[at] ^= change;

            module = load_bytes(wasm, false);
            std::string at_load = error.text, at_call;
            if (module)
                wasm_runtime_unload(module);

            if ((module = load_bytes(wasm, true))) {
                m = (WASMModule *)module;
                for (uint32 i = 0; i < m->function_count; i++) {
                    if (!wasm_loader_translate_function(m, i, &error)) {
                        at_call = error.text;
                        break;
                    }
                }
                wasm_runtime_unload(module);
            }
            else {
                at_call = error.text;
            }
            ASSERT_EQ(at_load, at_call) << at << " ^ " << (uint32)change;
            ASSERT_EQ(live_blocks, blocks)
                << at << " ^ " << (uint32)change << ": " << at_load;
            at_load.empty() ? accepted++ : refused++;
        }
    }
    EXPECT_GT(accepted, 0u);
    EXPECT_GT(refused, 0u);
}

TEST_F(LazyTranslationTest, a_translation_refuses_what_the_load_refuses)
{
    refuses_the_same("one_traverse.wasm");
    wasm_runtime_free(buf);
    refuses_the_same("lazy_validation.wasm");
    wasm_runtime_free(buf);
    refuses_the_same("multi_memory.wasm");
}

/* A module unloaded with some of its functions translated */
TEST_F(LazyTranslationTest, a_partly_translated_module_is_unloaded)
{
    int64 blocks = live_blocks;
    wasm_module_t module = load("lazy.wasm");
    ASSERT_NE(module, nullptr);
    wasm_module_inst_t inst =
        wasm_runtime_instantiate(module, 8192, 8192, &error);
    ASSERT_NE(inst, nullptr) << error.text;
    wasm_exec_env_t exec_env = wasm_runtime_create_exec_env(inst, 8192);
    ASSERT_NE(exec_env, nullptr);

    uint64 result;
    ASSERT_TRUE(call(exec_env, "add", 1, &result));
    wasm_runtime_destroy_exec_env(exec_env);
    wasm_runtime_deinstantiate(inst);
    wasm_runtime_unload(module);
    wasm_runtime_free(buf);
    buf = NULL;
    EXPECT_EQ(live_blocks, blocks);
}

struct ChainThread {
    wasm_module_inst_t inst;
    pthread_barrier_t *barrier;
    bool ok;
    uint64 result;
};

/* wasm_runtime_init_thread_env of two threads at once races on the signal
   handlers it saves, which is not what the test is about */
static pthread_mutex_t thread_env_lock = PTHREAD_MUTEX_INITIALIZER;

static void *
run_chain(void *arg)
{
    ChainThread *t = (ChainThread *)arg;
    uint32 argv[2] = { 0, 0 };

    t->ok = false;
    pthread_mutex_lock(&thread_env_lock);
    bool thread_env = wasm_runtime_init_thread_env();
    pthread_mutex_unlock(&thread_env_lock);
    if (!thread_env)
        return NULL;
    wasm_exec_env_t exec_env = wasm_runtime_create_exec_env(t->inst, 8192);
    wasm_function_inst_t run =
        wasm_runtime_lookup_function(t->inst, wasm_name_of("run"));
    pthread_barrier_wait(t->barrier);
    if (exec_env && run && wasm_runtime_call_wasm(exec_env, run, 1, argv)) {
        memcpy(&t->result, argv, sizeof(uint64));
        t->ok = true;
    }
    if (exec_env)
        wasm_runtime_destroy_exec_env(exec_env);
    pthread_mutex_lock(&thread_env_lock);
    wasm_runtime_destroy_thread_env();
    pthread_mutex_unlock(&thread_env_lock);
    return NULL;
}

/* Two threads of the OS, each with an instance of one module, call the same
   functions for the first time at once */
TEST_F(LazyTranslationTest, two_threads_translate_at_once)
{
    const uint32 thread_count = 2;
    wasm_module_t module = load("chain.wasm");
    ASSERT_NE(module, nullptr);

    pthread_barrier_t barrier;
    pthread_barrier_init(&barrier, NULL, thread_count);
    ChainThread threads[thread_count];
    pthread_t tids[thread_count];
    for (uint32 i = 0; i < thread_count; i++) {
        threads[i].inst = wasm_runtime_instantiate(module, 8192, 8192, &error);
        ASSERT_NE(threads[i].inst, nullptr) << error.text;
        threads[i].barrier = &barrier;
    }
    for (uint32 i = 0; i < thread_count; i++)
        ASSERT_EQ(pthread_create(&tids[i], NULL, run_chain, &threads[i]), 0);
    for (uint32 i = 0; i < thread_count; i++)
        pthread_join(tids[i], NULL);
    pthread_barrier_destroy(&barrier);

    for (uint32 i = 0; i < thread_count; i++) {
        EXPECT_TRUE(threads[i].ok)
            << wasm_runtime_get_exception(threads[i].inst);
        EXPECT_EQ(threads[i].result, 1000003ull * 2080 + 63);
        wasm_runtime_deinstantiate(threads[i].inst);
    }
    wasm_runtime_unload(module);
}

/* A translation that fails is tried again, so only a second failure ends the
   call: whichever it is, there was no memory */
TEST_F(LazyTranslationTest, two_failures_of_a_translation_are_no_memory)
{
    /* (type $s (struct)) and a function that makes one */
    Bytes wasm = { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00 };
    append_section(wasm, 0x01, { 0x02, 0x5f, 0x00, 0x60, 0x00, 0x00 });
    append_section(wasm, 0x03, { 0x01, 0x01 });
    append_section(wasm, 0x07, { 0x01, 0x03, 'r', 'u', 'n', 0x00, 0x00 });
    append_section(wasm, 0x0a,
                   vec(1, code_entry({ 0x00 }, { 0xfb, 0x00, 0x00, 0x1a })));
    bool failed = true;
    uint32 trapped = 0;

    for (int first = 0; failed; first++) {
        bool failed_again = true;

        for (int second = 0; failed_again; second++) {
            Bytes bytes = wasm;
            wasm_module_t module =
                wasm_runtime_load(bytes.data(), (uint32)bytes.size(), &error);
            ASSERT_NE(module, nullptr) << error.text;
            wasm_module_inst_t inst =
                wasm_runtime_instantiate(module, 8192, 8192, &error);
            ASSERT_NE(inst, nullptr) << error.text;
            wasm_exec_env_t exec_env = wasm_runtime_create_exec_env(inst, 8192);
            ASSERT_NE(exec_env, nullptr);
            wasm_function_inst_t run =
                wasm_runtime_lookup_function(inst, wasm_name_of("run"));

            fail_again_after = second;
            fail_after = first;
            bool ok = wasm_runtime_call_wasm(exec_env, run, 0, nullptr);
            failed_again = fail_after < 0;
            failed = fail_again_after < 0;
            fail_after = fail_again_after = -1;
            if (!ok) {
                trapped++;
                EXPECT_EQ(wasm_runtime_get_exception_id(inst),
                          WASM_EXCE_OUT_OF_MEMORY)
                    << first << " " << second << ": "
                    << wasm_runtime_get_exception(inst);
            }
            wasm_runtime_destroy_exec_env(exec_env);
            wasm_runtime_deinstantiate(inst);
            wasm_runtime_unload(module);
            if (!failed)
                break;
        }
    }
    EXPECT_GT(trapped, 0u);
}
