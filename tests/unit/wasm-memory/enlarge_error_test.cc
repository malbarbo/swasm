/*
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/* The exec_env that the callback of a growth that fails gets */

#include "gtest/gtest.h"

#include <functional>
#include <thread>
#include <vector>

#include "bh_read_file.h"
#include "test_helper.h"
#include "wasm_export.h"

static const uint32_t STACK_SIZE = 16 * 1024;

/* What the function of the host does */
static std::function<void()> on_host;

static void
host(wasm_exec_env_t)
{
    on_host();
}

static void
record(uint32_t, uint64_t, uint32_t, enlarge_memory_error_reason_t,
       wasm_module_inst_t, wasm_exec_env_t exec_env, void *user_data)
{
    ((std::vector<wasm_exec_env_t> *)user_data)->push_back(exec_env);
}

class EnlargeErrorTest : public testing::Test
{
  protected:
    void SetUp() override
    {
        static NativeSymbol symbols[] = {
            { WASM_NAME("host"), (void *)host, "()", nullptr },
        };
        WASMError error = {};
        std::string path = get_test_binary_dir() + "/grow_after_host.wasm";

        ASSERT_TRUE(
            wasm_runtime_register_natives(wasm_name_of("env"), symbols, 1));
        bytes = (uint8_t *)bh_read_file_to_buffer(path.c_str(), &size);
        ASSERT_NE(nullptr, bytes);
        module = wasm_runtime_load(bytes, size, &error);
        ASSERT_NE(nullptr, module) << error.text;
        inst = wasm_runtime_instantiate(module, STACK_SIZE, 0, &error);
        ASSERT_NE(nullptr, inst) << error.text;
        exec_env = wasm_runtime_create_exec_env(inst, STACK_SIZE);
        ASSERT_NE(nullptr, exec_env);
        wasm_runtime_set_enlarge_mem_error_callback(record, &seen);
    }

    void TearDown() override
    {
        wasm_runtime_set_enlarge_mem_error_callback(nullptr, nullptr);
        on_host = nullptr;
        if (exec_env)
            wasm_runtime_destroy_exec_env(exec_env);
        if (inst)
            wasm_runtime_deinstantiate(inst);
        if (module)
            wasm_runtime_unload(module);
        if (bytes)
            wasm_runtime_free(bytes);
    }

    void expect_growth_fails(wasm_exec_env_t env, const char *name)
    {
        uint32_t result = 0;

        ASSERT_TRUE(wasm_runtime_call_wasm(
            env, wasm_runtime_lookup_function(inst, wasm_name_of(name)), 0,
            &result));
        EXPECT_EQ(UINT32_MAX, result);
    }

    WasmRuntimeRAII<4 * 1024 * 1024> runtime;
    uint8_t *bytes = nullptr;
    uint32_t size = 0;
    wasm_module_t module = nullptr;
    wasm_module_inst_t inst = nullptr;
    wasm_exec_env_t exec_env = nullptr;
    std::vector<wasm_exec_env_t> seen;
};

/* and not the one of the last call to the instance, which is gone */
TEST_F(EnlargeErrorTest, ItIsTheOneThatRunsTheGrowth)
{
    wasm_exec_env_t other = wasm_runtime_create_exec_env(inst, STACK_SIZE);

    ASSERT_NE(nullptr, other);
    on_host = [&] {
        std::thread([&] {
            ASSERT_TRUE(wasm_runtime_init_thread_env());
            expect_growth_fails(other, "grow");
            wasm_runtime_destroy_thread_env();
        }).join();
        wasm_runtime_destroy_exec_env(other);
    };
    expect_growth_fails(exec_env, "grow_after_host");
    EXPECT_EQ((std::vector<wasm_exec_env_t>{ other, exec_env }), seen);
}

TEST_F(EnlargeErrorTest, AGrowthOfTheHostHasNone)
{
    expect_growth_fails(exec_env, "grow");
    wasm_runtime_destroy_exec_env(exec_env);
    EXPECT_FALSE(wasm_runtime_enlarge_memory(inst, 1));
    EXPECT_EQ((std::vector<wasm_exec_env_t>{ exec_env, nullptr }), seen);
    exec_env = nullptr;
}
