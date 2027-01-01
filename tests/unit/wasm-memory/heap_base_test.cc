/*
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/* The __heap_base of a module whose memory has the heap of the host */

#include "gtest/gtest.h"

#include "bh_read_file.h"
#include "test_helper.h"
#include "wasm_export.h"

static const uint32_t STACK_SIZE = 16 * 1024;
static const uint32_t HEAP_SIZE = 16 * 1024;
/* the one in heap_base.wat */
static const uint32_t HEAP_BASE = 2048;

class HeapBaseTest : public testing::Test
{
  protected:
    void load(const char *name)
    {
        WASMError error = {};
        std::string path = get_test_binary_dir() + "/" + name;

        bytes = (uint8_t *)bh_read_file_to_buffer(path.c_str(), &size);
        ASSERT_NE(nullptr, bytes);
        module = wasm_runtime_load(bytes, size, &error);
        ASSERT_NE(nullptr, module) << error.text;
    }

    void TearDown() override
    {
        if (exec_env)
            wasm_runtime_destroy_exec_env(exec_env);
        if (inst)
            wasm_runtime_deinstantiate(inst);
        if (module)
            wasm_runtime_unload(module);
        if (bytes)
            wasm_runtime_free(bytes);
    }

    void instantiate(uint32_t heap_size)
    {
        WASMError error = {};

        inst = wasm_runtime_instantiate(module, STACK_SIZE, heap_size, &error);
        ASSERT_NE(nullptr, inst) << error.text;
        exec_env = wasm_runtime_create_exec_env(inst, STACK_SIZE);
        ASSERT_NE(nullptr, exec_env);
    }

    uint32_t call(const char *name)
    {
        uint32_t result = 0;

        EXPECT_TRUE(wasm_runtime_call_wasm(
            exec_env, wasm_runtime_lookup_function(inst, wasm_name_of(name)), 0,
            &result));
        return result;
    }

    WasmRuntimeRAII<4 * 1024 * 1024> runtime;
    uint8_t *bytes = nullptr;
    uint32_t size = 0;
    wasm_module_t module = nullptr;
    wasm_module_inst_t inst = nullptr;
    wasm_exec_env_t exec_env = nullptr;
};

TEST_F(HeapBaseTest, ItIsPastTheHeapOfTheHost)
{
    load("heap_base.wasm");
    instantiate(HEAP_SIZE);

    uint64_t address = wasm_runtime_module_malloc(inst, 64, nullptr);
    EXPECT_GE(address, HEAP_BASE);
    EXPECT_LT(address, HEAP_BASE + HEAP_SIZE);
    EXPECT_GE(call("heap_base"), HEAP_BASE + HEAP_SIZE);
    /* and the global after it keeps its value */
    EXPECT_EQ(7u, call("next"));
    wasm_runtime_module_free(inst, address);
}

/* where the memory has no room after __heap_base */
TEST_F(HeapBaseTest, ItIsPastAHeapThatComesAfterTheMemory)
{
    load("heap_base_at_end.wasm");
    instantiate(HEAP_SIZE);

    uint64_t address = wasm_runtime_module_malloc(inst, 64, nullptr);
    EXPECT_GE(address, 65536u);
    EXPECT_GT(call("heap_base"), address + 64);
    wasm_runtime_module_free(inst, address);
}

TEST_F(HeapBaseTest, AMemoryThatNeverGrowsGoesPastIt)
{
    load("heap_base_no_growth.wasm");
    instantiate(0);

    EXPECT_EQ(42u, call("last_word"));
}

TEST_F(HeapBaseTest, TheHeapIsPastAMemoryThatNeverGrows)
{
    load("heap_base_no_growth.wasm");
    instantiate(HEAP_SIZE);

    uint64_t address = wasm_runtime_module_malloc(inst, 64, nullptr);
    EXPECT_GE(address, 65536u);
    EXPECT_EQ(2044u, call("heap_base"));
    EXPECT_EQ(42u, call("last_word"));
    wasm_runtime_module_free(inst, address);
}

TEST_F(HeapBaseTest, ItIsTheOneOfTheModuleWithNoHeap)
{
    load("heap_base.wasm");
    instantiate(0);

    EXPECT_EQ(HEAP_BASE, call("heap_base"));
}
