/*
 * Copyright (C) 2019 Intel Corporation. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 * Changed by the authors of swasm from the file of WAMR
 */

#include <atomic>
#include <chrono>
#include <thread>

#include "thread_test_common.h"

/* One fixture: the table index given to spawn, and whether the routine at
   table index 0 has the signature that pthread_create must accept */
struct SpawnCase {
    const char *fixture;
    uint32 elem_index;
    bool accepted;
};

class PthreadSpawnTest
  : public ThreadModuleFixture
  , public testing::WithParamInterface<SpawnCase>
{};

TEST_P(PthreadSpawnTest, SpawnChecksRoutineSignature)
{
    SpawnCase c = GetParam();

    ASSERT_TRUE(Instantiate(c.fixture));

    int32 ret = CallI32("spawn", { c.elem_index });
    if (c.accepted) {
        /* The routine returns its argument, join must succeed */
        EXPECT_EQ(ret, 0);
        EXPECT_EQ(CallI32("join", {}), 0);
    }
    else {
        EXPECT_EQ(ret, -1);
    }
}

INSTANTIATE_TEST_SUITE_P(
    Signature, PthreadSpawnTest,
    testing::Values(SpawnCase{ "routine_valid", 0, true },
                    SpawnCase{ "routine_no_result", 0, false },
                    SpawnCase{ "routine_multi_result", 0, false },
                    SpawnCase{ "routine_i64_result", 0, false },
                    SpawnCase{ "routine_f32_result", 0, false },
                    SpawnCase{ "routine_two_params", 0, false },
                    SpawnCase{ "routine_i64_param", 0, false },
                    SpawnCase{ "routine_no_params", 0, false },
                    SpawnCase{ "table_out_of_range", 1, false },
                    SpawnCase{ "table_null_element", 1, false },
                    SpawnCase{ "table_no_table", 1, false }),
    [](const testing::TestParamInfo<SpawnCase> &info) {
        return std::string(info.param.fixture);
    });

/* One fixture: the table index given to pthread_key_create as the destructor,
   and whether the destructor at that index must be accepted */
struct KeyCreateCase {
    const char *fixture;
    uint32 elem_index;
    bool accepted;
};

class PthreadKeyCreateTest
  : public ThreadModuleFixture
  , public testing::WithParamInterface<KeyCreateCase>
{};

TEST_P(PthreadKeyCreateTest, KeyCreateChecksDestructorSignature)
{
    KeyCreateCase c = GetParam();

    ASSERT_TRUE(Instantiate(c.fixture));

    int32 ret = CallI32("create_key", { c.elem_index });
    if (c.accepted)
        EXPECT_EQ(ret, 0);
    else
        EXPECT_EQ(ret, -1);
}

INSTANTIATE_TEST_SUITE_P(
    KeyCreate, PthreadKeyCreateTest,
    testing::Values(KeyCreateCase{ "destructor_valid", 1, true },
                    KeyCreateCase{ "destructor_result_i32", 1, false },
                    KeyCreateCase{ "destructor_multi_result", 1, false },
                    KeyCreateCase{ "destructor_no_params", 1, false },
                    KeyCreateCase{ "destructor_two_params", 1, false },
                    KeyCreateCase{ "destructor_i64_param", 1, false },
                    KeyCreateCase{ "destructor_table_out_of_range", 1, false },
                    KeyCreateCase{ "destructor_table_null_element", 1, false },
                    KeyCreateCase{ "destructor_no_table", 1, false }),
    [](const testing::TestParamInfo<KeyCreateCase> &info) {
        return std::string(info.param.fixture);
    });

/* The destructor is resolved from the table again when the thread exits, so
   the slot may be replaced after pthread_key_create accepted it */
class PthreadKeyDestructorTest : public ThreadModuleFixture
{};

TEST_F(PthreadKeyDestructorTest, UnchangedSlotRunsDestructor)
{
    ASSERT_TRUE(Instantiate("destructor_slot"));

    EXPECT_EQ(CallI32("spawn", { 0 }), 0);
    EXPECT_EQ(CallI32("join", {}), 0);
    EXPECT_EQ(CallI32("destructor_ran", {}), 1);
    EXPECT_EQ(CallI32("replacement_ran", {}), 0);
}

TEST_F(PthreadKeyDestructorTest, ReplacedSlotIsRejectedAtExit)
{
    ASSERT_TRUE(Instantiate("destructor_slot"));

    EXPECT_EQ(CallI32("spawn", { 1 }), 0);
    EXPECT_EQ(CallI32("join", {}), 0);
    /* neither the original nor the incompatible replacement may be called */
    EXPECT_EQ(CallI32("destructor_ran", {}), 0);
    EXPECT_EQ(CallI32("replacement_ran", {}), 0);
}

/* Calls on a thread that still runs: running.wat waits for the word at 20 */
class PthreadRunningTest : public ThreadModuleFixture
{
  protected:
    std::atomic<uint32> &Word(uint32 address)
    {
        return *(std::atomic<uint32> *)wasm_runtime_addr_app_to_native(
            module_inst, address);
    }

    /* Whether the word gets a value in 5 seconds */
    bool IsSet(uint32 address)
    {
        for (int i = 0; i < 500 && Word(address) == 0; i++)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return Word(address) != 0;
    }
};

TEST_F(PthreadRunningTest, JoinWaitsForTheResult)
{
    ASSERT_TRUE(Instantiate("running"));

    ASSERT_EQ(CallI32("spawn", { 41 }), 0);
    std::thread release([this] {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        Word(20) = 1;
    });
    EXPECT_EQ(CallI32("join", {}), 42);
    release.join();
}

TEST_F(PthreadRunningTest, ADetachedThreadEndsByItself)
{
    ASSERT_TRUE(Instantiate("running"));

    ASSERT_EQ(CallI32("spawn", { 41 }), 0);
    EXPECT_EQ(CallI32("detach", {}), 0);
    /* nothing to wait for, and no result */
    EXPECT_EQ(CallI32("join", {}), 0);
    EXPECT_EQ(Word(28), 0u);
    Word(20) = 1;
    EXPECT_TRUE(IsSet(28));
}

/* What the thread uses is there until it ends */
TEST_F(PthreadRunningTest, TheEndOfAnExecEnvWaitsForADetachedThread)
{
    ASSERT_TRUE(Instantiate("running"));

    ASSERT_EQ(CallI32("spawn", { 41 }), 0);
    EXPECT_EQ(CallI32("detach", {}), 0);
    std::thread release([this] {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        Word(20) = 1;
    });
    wasm_runtime_destroy_exec_env(exec_env);
    exec_env = NULL;
    EXPECT_EQ(Word(28), 1u);
    release.join();
}

TEST_F(PthreadRunningTest, ACancelledThreadStops)
{
    ASSERT_TRUE(Instantiate("running"));

    ASSERT_EQ(CallI32("spawn", { 41 }), 0);
    EXPECT_EQ(CallI32("cancel", {}), 0);
    /* waits for the thread, which nothing releases */
    wasm_runtime_destroy_exec_env(exec_env);
    exec_env = NULL;
    EXPECT_EQ(Word(28), 0u);
}

/* A thread has globals of its own, and the memory with the heap of the host */
TEST_F(PthreadRunningTest, AThreadHasTheHeapBaseOfTheFirstOne)
{
    ASSERT_TRUE(Instantiate("heap_base"));

    /* the one of the module and the heap of Instantiate */
    EXPECT_GE(CallI32("heap_base", {}), 64 * 1024 + 16 * 1024);
    ASSERT_EQ(CallI32("spawn", {}), 0);
    EXPECT_EQ(CallI32("join", {}), CallI32("heap_base", {}));
}
