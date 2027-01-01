/*
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#include <utility>
#include <vector>

#include "loaded_module.h"

/* The index and the size of a memory that did not grow */
typedef std::vector<std::pair<uint32_t, uint64_t>> Seen;

static void
record(uint32_t, uint64_t size, uint32_t index, enlarge_memory_error_reason_t,
       wasm_module_inst_t, wasm_exec_env_t, void *user_data)
{
    ((Seen *)user_data)->push_back({ index, size });
}

TEST(MultiMemoryTest, the_callback_of_a_growth_gets_the_index_of_the_memory)
{
    const uint64_t PAGE = 64 * 1024;
    WasmRuntimeRAII<4 * 1024 * 1024> runtime;
    LoadedModule module("two_memories");
    Seen seen;

    ASSERT_TRUE(module.instantiate());
    wasm_runtime_set_enlarge_mem_error_callback(record, &seen);
    expect_calls(module, { { "grow_second", {}, { i32(-1) } },
                           { "grow_first", {}, { i32(-1) } } });
    EXPECT_FALSE(wasm_runtime_enlarge_memory(module.inst, 1));
    wasm_runtime_set_enlarge_mem_error_callback(nullptr, nullptr);
    EXPECT_EQ((Seen{ { 1, 2 * PAGE }, { 0, PAGE }, { 0, PAGE } }), seen);
}
