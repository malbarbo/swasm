/*
 * Copyright (C) 2019 Intel Corporation. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#include "gtest/gtest.h"
#include "wasm_runtime_common.h"
#include "bh_platform.h"
#include "bh_read_file.h"
#include "thread_manager.h"
#include "trapping_start.h"

#include <atomic>
#include <thread>

class ExceptionHandlingThreadsTest : public testing::Test
{
  protected:
    virtual void SetUp()
    {
        memset(&init_args, 0, sizeof(RuntimeInitArgs));
        init_args.mem_alloc_type = Alloc_With_Pool;
        init_args.mem_alloc_option.pool.heap_buf = global_heap_buf;
        init_args.mem_alloc_option.pool.heap_size = sizeof(global_heap_buf);
        ASSERT_EQ(wasm_runtime_full_init(&init_args), true);
    }

    virtual void TearDown() { wasm_runtime_destroy(); }

  public:
    char global_heap_buf[512 * 1024];
    RuntimeInitArgs init_args;
    char error_buf[256];
};

/* the instance of another thread of the cluster, and whether it had an
   exception while pass_on ran */
static wasm_module_inst_t sibling_inst;
static bool sibling_saw_exception;

/* The native function of catch_through_native.wat: a call into wasm that
   ends with an uncaught exception, passed on to the wasm function that
   called this one */
static void
pass_on(wasm_exec_env_t exec_env)
{
    wasm_module_inst_t inst = wasm_runtime_get_module_inst(exec_env);

    wasm_runtime_call_wasm(
        exec_env,
        wasm_runtime_lookup_function(inst, wasm_name_of("throw_inner")), 0,
        NULL);
    if (wasm_runtime_get_exception(sibling_inst))
        sibling_saw_exception = true;
}

/*
 * An exception on its way to a catch is no trap: the other threads of the
 * cluster, which a trap stops, must not see it.
 */
TEST_F(ExceptionHandlingThreadsTest, caught_exception_leaves_other_threads)
{
    static NativeSymbol natives[] = {
        { WASM_NAME("pass_on"), (void *)pass_on, "()", NULL },
    };
    uint32 size;
    uint8 *buf;

    ASSERT_TRUE(wasm_runtime_register_natives(wasm_name_of("env"), natives, 1));
    buf = (uint8 *)bh_read_file_to_buffer("catch_through_native.wasm", &size);
    ASSERT_NE(buf, nullptr);

    wasm_module_t module =
        wasm_runtime_load(buf, size, error_buf, sizeof(error_buf));
    ASSERT_NE(module, nullptr) << error_buf;
    wasm_module_inst_t inst = wasm_runtime_instantiate(
        module, 8192, 8192, error_buf, sizeof(error_buf));
    ASSERT_NE(inst, nullptr) << error_buf;
    wasm_exec_env_t exec_env = wasm_runtime_create_exec_env(inst, 8192);
    ASSERT_NE(exec_env, nullptr);

    /* a second thread of the cluster, one that never runs */
    sibling_inst = wasm_runtime_instantiate(module, 8192, 8192, error_buf,
                                            sizeof(error_buf));
    ASSERT_NE(sibling_inst, nullptr) << error_buf;
    WASMExecEnv *sibling = wasm_exec_env_create_internal(sibling_inst, 8192);
    ASSERT_NE(sibling, nullptr);
    WASMCluster *cluster = wasm_exec_env_get_cluster(exec_env);
    sibling->cluster = cluster;
    ASSERT_EQ(bh_list_insert(&cluster->exec_env_list, sibling),
              BH_LIST_SUCCESS);
    sibling_saw_exception = false;

    uint32_t argv[1] = { 0 };
    EXPECT_TRUE(wasm_runtime_call_wasm(
        exec_env,
        wasm_runtime_lookup_function(inst, wasm_name_of("catch_many")), 0,
        argv))
        << wasm_runtime_get_exception(inst);
    EXPECT_EQ(argv[0], 10000u);
    EXPECT_FALSE(sibling_saw_exception);

    wasm_cluster_del_exec_env(cluster, sibling);
    wasm_exec_env_destroy_internal(sibling);
    wasm_runtime_deinstantiate(sibling_inst);
    wasm_runtime_destroy_exec_env(exec_env);
    wasm_runtime_deinstantiate(inst);
    wasm_runtime_unload(module);
    wasm_runtime_free(buf);
}

static std::atomic<bool> loop_started;

static void
started(wasm_exec_env_t exec_env)
{
    loop_started = true;
}

/* A loop whose only way back is a catch clause can be terminated */
TEST_F(ExceptionHandlingThreadsTest, terminate_a_loop_of_throws)
{
    static NativeSymbol natives[] = {
        { WASM_NAME("started"), (void *)started, "()", NULL },
    };
    uint32 size;
    uint8 *buf;

    ASSERT_TRUE(wasm_runtime_register_natives(wasm_name_of("env"), natives, 1));
    buf = (uint8 *)bh_read_file_to_buffer("throw_loop.wasm", &size);
    ASSERT_NE(buf, nullptr);
    wasm_module_t module =
        wasm_runtime_load(buf, size, error_buf, sizeof(error_buf));
    ASSERT_NE(module, nullptr) << error_buf;
    wasm_module_inst_t inst = wasm_runtime_instantiate(
        module, 8192, 8192, error_buf, sizeof(error_buf));
    ASSERT_NE(inst, nullptr) << error_buf;
    wasm_exec_env_t exec_env = wasm_runtime_create_exec_env(inst, 8192);
    ASSERT_NE(exec_env, nullptr);

    loop_started = false;
    std::thread terminator([&] {
        while (!loop_started)
            std::this_thread::yield();
        wasm_runtime_terminate(inst);
    });
    EXPECT_FALSE(wasm_runtime_call_wasm(
        exec_env, wasm_runtime_lookup_function(inst, wasm_name_of("f")), 0,
        NULL));
    terminator.join();

    wasm_runtime_destroy_exec_env(exec_env);
    wasm_runtime_deinstantiate(inst);
    wasm_runtime_unload(module);
    wasm_runtime_free(buf);
}

/*
 * The trap of the start function of a module instantiated from a native
 * function fails that instantiation only: the call that reached the native
 * function and the other threads of its cluster go on.
 */
TEST_F(ExceptionHandlingThreadsTest, start_function_trap_leaves_the_cluster)
{
    static NativeSymbol natives[] = {
        { WASM_NAME("instantiate"), (void *)instantiate_trapping_start, "()i",
          NULL },
    };
    /* (module
         (import "env" "instantiate" (func $i (result i32)))
         (func (export "go") (result i32) (call $i))) */
    static uint8_t host[] = { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00,
                              0x01, 0x05, 0x01, 0x60, 0x00, 0x01, 0x7f, 0x02,
                              0x13, 0x01, 0x03, 'e',  'n',  'v',  0x0b, 'i',
                              'n',  's',  't',  'a',  'n',  't',  'i',  'a',
                              't',  'e',  0x00, 0x00, 0x03, 0x02, 0x01, 0x00,
                              0x07, 0x06, 0x01, 0x02, 'g',  'o',  0x00, 0x01,
                              0x0a, 0x06, 0x01, 0x04, 0x00, 0x10, 0x00, 0x0b };

    ASSERT_TRUE(wasm_runtime_register_natives(wasm_name_of("env"), natives, 1));
    wasm_module_t module =
        wasm_runtime_load(host, sizeof(host), error_buf, sizeof(error_buf));
    ASSERT_NE(module, nullptr) << error_buf;
    wasm_module_inst_t inst =
        wasm_runtime_instantiate(module, 8192, 0, error_buf, sizeof(error_buf));
    ASSERT_NE(inst, nullptr) << error_buf;
    wasm_exec_env_t exec_env = wasm_runtime_create_exec_env(inst, 8192);
    ASSERT_NE(exec_env, nullptr);

    /* a second thread of the cluster, one that never runs */
    wasm_module_inst_t sibling_inst =
        wasm_runtime_instantiate(module, 8192, 0, error_buf, sizeof(error_buf));
    ASSERT_NE(sibling_inst, nullptr) << error_buf;
    WASMExecEnv *sibling = wasm_exec_env_create_internal(sibling_inst, 8192);
    ASSERT_NE(sibling, nullptr);
    WASMCluster *cluster = wasm_exec_env_get_cluster(exec_env);
    sibling->cluster = cluster;
    ASSERT_EQ(bh_list_insert(&cluster->exec_env_list, sibling),
              BH_LIST_SUCCESS);

    uint32_t argv[1] = { 0 };
    EXPECT_TRUE(wasm_runtime_call_wasm(
        exec_env, wasm_runtime_lookup_function(inst, wasm_name_of("go")), 0,
        argv))
        << wasm_runtime_get_exception(inst);
    EXPECT_EQ(argv[0], 7u);
    EXPECT_EQ(wasm_runtime_get_exception(sibling_inst), nullptr);

    wasm_cluster_del_exec_env(cluster, sibling);
    wasm_exec_env_destroy_internal(sibling);
    wasm_runtime_deinstantiate(sibling_inst);
    wasm_runtime_destroy_exec_env(exec_env);
    wasm_runtime_deinstantiate(inst);
    wasm_runtime_unload(module);
}
