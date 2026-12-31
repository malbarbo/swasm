/*
 * Copyright (C) 2026 The swasm authors.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#include "thread_test_common.h"

/* Threads that the host makes over an instance, with the C API */
class HostThreadTest : public ThreadModuleFixture
{};

struct Seen {
    wasm_exec_env_t exec_env;
    uint32 flag;
};

static void *
read_flag(wasm_exec_env_t exec_env, void *arg)
{
    Seen *seen = (Seen *)arg;
    wasm_module_inst_t inst = wasm_runtime_get_module_inst(exec_env);
    wasm_function_inst_t flag =
        wasm_runtime_lookup_function(inst, wasm_name_of("flag"));

    if (!wasm_runtime_init_thread_env())
        return NULL;
    seen->exec_env = exec_env;
    bool called = wasm_runtime_call_wasm(exec_env, flag, 0, &seen->flag);
    wasm_runtime_destroy_thread_env();
    return called ? seen : NULL;
}

TEST_F(HostThreadTest, AThreadSharesTheMemory)
{
    ASSERT_TRUE(Instantiate("running"));
    *(uint32 *)wasm_runtime_addr_app_to_native(module_inst, 28) = 7;

    Seen seen = {};
    wasm_thread_t tid;
    void *result = NULL;
    ASSERT_EQ(wasm_runtime_spawn_thread(exec_env, &tid, read_flag, &seen), 0);
    ASSERT_EQ(wasm_runtime_join_thread(tid, &result), 0);
    EXPECT_EQ(result, &seen);
    EXPECT_NE(seen.exec_env, exec_env);
    EXPECT_EQ(seen.flag, 7u);
}

TEST_F(HostThreadTest, WhatIsSpreadReachesEachThread)
{
    int a, b;
    void *key = wasm_runtime_create_context_key(NULL);
    ASSERT_NE(key, nullptr);
    ASSERT_TRUE(Instantiate("running"));

    wasm_exec_env_t other = wasm_runtime_spawn_exec_env(exec_env);
    ASSERT_NE(other, nullptr);
    wasm_module_inst_t other_inst = wasm_runtime_get_module_inst(other);
    ASSERT_NE(other_inst, module_inst);

    wasm_runtime_set_context(module_inst, key, &a);
    EXPECT_EQ(wasm_runtime_get_context(module_inst, key), &a);
    EXPECT_EQ(wasm_runtime_get_context(other_inst, key), nullptr);
    wasm_runtime_set_context_spread(module_inst, key, &b);
    EXPECT_EQ(wasm_runtime_get_context(module_inst, key), &b);
    EXPECT_EQ(wasm_runtime_get_context(other_inst, key), &b);

    wasm_runtime_set_custom_data(module_inst, &a);
    EXPECT_EQ(wasm_runtime_get_custom_data(module_inst), &a);
    EXPECT_EQ(wasm_runtime_get_custom_data(other_inst), &a);
    wasm_runtime_destroy_spawned_exec_env(other);

    /* with no thread there is only the instance */
    wasm_runtime_destroy_exec_env(exec_env);
    exec_env = NULL;
    wasm_runtime_set_context_spread(module_inst, key, &a);
    EXPECT_EQ(wasm_runtime_get_context(module_inst, key), &a);
    wasm_runtime_set_custom_data(module_inst, &b);
    EXPECT_EQ(wasm_runtime_get_custom_data(module_inst), &b);

    wasm_runtime_deinstantiate(module_inst);
    module_inst = NULL;
    wasm_runtime_destroy_context_key(key);
}
