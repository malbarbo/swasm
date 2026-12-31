/* The stop of code from another thread, in a build with no thread manager */

#include "gtest/gtest.h"

#include <atomic>
#include <chrono>
#include <cstring>
#include <memory>
#include <string>
#include <thread>

#include "linked_modules.h"
#include "loaded_module.h"
#include "wasm_exec_env.h"
#include "wasm_export.h"

static const uint32_t STACK_SIZE = 64 * 1024;
/* What is where a call leaves its result, if it leaves none */
static const uint32_t UNTOUCHED = 1234;

/* The module, and its exports that only a stop ends */
#if WASM_ENABLE_GC != 0
static const char MODULE[] = "ways_back";
static const char *const EXPORTS[] = { "br",
                                       "br_i32",
                                       "br_i64",
                                       "br_two",
                                       "br_if",
                                       "br_if_eqz",
                                       "br_if_i32",
                                       "br_if_i64",
                                       "br_if_and",
                                       "br_if_value",
                                       "br_if_value_i32",
                                       "br_if_ref_test",
                                       "br_table",
                                       "br_table_deep",
                                       "br_on_null",
                                       "br_on_non_null",
                                       "br_on_cast_abstract",
                                       "br_on_cast_struct",
                                       "br_on_cast_fail_abstract",
                                       "br_on_cast_fail_struct",
                                       "throw",
                                       "throw_ref",
                                       "throw_of_callee",
                                       "throw_under_host",
                                       "call",
                                       "call_indirect",
                                       "call_ref",
                                       "return_call",
                                       "return_call_indirect",
                                       "return_call_ref",
                                       "other_br",
                                       "other_calls",
                                       "other_return_call",
                                       "under_host" };
#else
static const char MODULE[] = "legacy";
static const char *const EXPORTS[] = { "catch", "rethrow", "delegate" };
#endif

/* The code that has to end is running */
static std::atomic<bool> running;
/* What the last call of the host gave */
static bool nested_returned;
static uint32_t nested_result;

static void
started(wasm_exec_env_t exec_env)
{
    running = true;
}

/* Calls the wasm code again, which spins or throws */
static int32_t
nested(wasm_exec_env_t exec_env, int32_t throws)
{
    wasm_module_inst_t inst = wasm_runtime_get_module_inst(exec_env);
    uint32_t cells[1] = { UNTOUCHED };

    nested_returned = wasm_runtime_call_wasm(
        exec_env,
        wasm_runtime_lookup_function(inst,
                                     wasm_name_of(throws ? "throws" : "spin")),
        0, cells);
    nested_result = cells[0];
    return 0;
}

class StopTest : public testing::TestWithParam<const char *>
{
  protected:
    void SetUp() override
    {
        static NativeSymbol symbols[] = {
            { WASM_NAME("started"), (void *)started, "()", nullptr },
            { WASM_NAME("nested"), (void *)nested, "(i)i", nullptr },
        };
        RuntimeInitArgs init_args;

        memset(&init_args, 0, sizeof(init_args));
        init_args.mem_alloc_type = Alloc_With_System_Allocator;
        ASSERT_TRUE(wasm_runtime_full_init(&init_args));
        ASSERT_TRUE(
            wasm_runtime_register_natives(wasm_name_of("env"), symbols, 2));
#if WASM_ENABLE_MULTI_MODULE != 0
        linked.reset(new LinkedModules(
            { { "other",
                LoadedModule::read("other") } }));
#endif
        loaded.reset(new LoadedModule(MODULE));
        ASSERT_TRUE(loaded->instantiate(STACK_SIZE));
        inst = loaded->inst;
    }

    void TearDown() override
    {
        loaded.reset();
        /* It releases the bytes of the modules that linked read */
        wasm_runtime_destroy();
#if WASM_ENABLE_MULTI_MODULE != 0
        linked.reset();
#endif
    }

    /* Calls the export name, and gives its exception, or an empty text */
    std::string call(wasm_exec_env_t exec_env, const char *name)
    {
        wasm_function_inst_t func =
            wasm_runtime_lookup_function(inst, wasm_name_of(name));

        result = UNTOUCHED;
        if (!func)
            return "no function";
        if (wasm_runtime_call_wasm(exec_env, func, 0, &result))
            return "";
        const char *exception = wasm_runtime_get_exception(inst);
        std::string text = exception ? exception : "no exception";
        wasm_runtime_clear_exception(inst);
        return text;
    }

    /* The next call, in an exec_env of its own, runs */
    void expect_that_code_runs()
    {
        wasm_exec_env_t exec_env =
            wasm_runtime_create_exec_env(inst, STACK_SIZE);
        ASSERT_NE(nullptr, exec_env);
        EXPECT_EQ("", call(exec_env, "seven"));
        EXPECT_EQ(7u, result);
        wasm_runtime_destroy_exec_env(exec_env);
    }

#if WASM_ENABLE_MULTI_MODULE != 0
    std::unique_ptr<LinkedModules> linked;
#endif
    std::unique_ptr<LoadedModule> loaded;
    wasm_module_inst_t inst = nullptr;
    uint32_t result = 0;
};

/* A stop that is lost makes this test run to its time limit */
TEST_P(StopTest, OneStopEndsTheCode)
{
    for (int round = 0; round < 20; round++) {
        wasm_exec_env_t exec_env =
            wasm_runtime_create_exec_env(inst, STACK_SIZE);
        ASSERT_NE(nullptr, exec_env);
        running = false;
        nested_returned = false;
        nested_result = UNTOUCHED;
        std::thread other([exec_env, round] {
            while (!running)
                std::this_thread::yield();
            std::this_thread::sleep_for(
                std::chrono::microseconds(round % 5 * 50));
            wasm_exec_env_stop(exec_env);
        });
        EXPECT_EQ("Exception: stopped", call(exec_env, GetParam()));
        EXPECT_EQ(UNTOUCHED, result);
        EXPECT_FALSE(nested_returned);
        EXPECT_EQ(UNTOUCHED, nested_result);
        other.join();
        wasm_runtime_destroy_exec_env(exec_env);
        ASSERT_NO_FATAL_FAILURE(expect_that_code_runs());
    }
}

INSTANTIATE_TEST_SUITE_P(Exports, StopTest, testing::ValuesIn(EXPORTS),
                         [](const testing::TestParamInfo<const char *> &info) {
                             return std::string(info.param);
                         });

TEST_F(StopTest, AStopIsForAllTheCallsOfAnExecEnv)
{
    wasm_exec_env_t exec_env = wasm_runtime_create_exec_env(inst, STACK_SIZE);
    ASSERT_NE(nullptr, exec_env);
    EXPECT_EQ("", call(exec_env, "seven"));
    wasm_exec_env_stop(exec_env);
    for (int round = 0; round < 2; round++) {
        EXPECT_EQ("Exception: stopped", call(exec_env, "seven"));
        EXPECT_EQ(UNTOUCHED, result);
    }
    wasm_runtime_destroy_exec_env(exec_env);
    expect_that_code_runs();
}
