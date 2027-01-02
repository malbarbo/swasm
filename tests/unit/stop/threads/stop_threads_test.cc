/*
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/* What ends the code with the thread manager: wasm_runtime_terminate and the
   cancel of a thread are for good, and the trap of another thread is not */

#include "gtest/gtest.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <future>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "failing_allocator.h"
#include "linked_modules.h"
#include "loaded_module.h"
#include "thread_manager.h"
#include "wasm_exec_env.h"
#include "wasm_export.h"

static const uint32_t STACK_SIZE = 16 * 1024;
static const uint32_t UNTOUCHED = 1234;
static const char TERMINATED[] = "Exception: terminated by user";

/* What the function of the host does */
static std::function<void(wasm_exec_env_t)> on_host;

static void
host(wasm_exec_env_t exec_env)
{
    on_host(exec_env);
}

/* (module
     (import "env" "host" (func $host))
     (memory 1)
     (func $seven (export "seven") (result i32) (i32.const 7))
     (func (export "after_host") (result i32) (call $host) (call $seven))
     (func (export "malloc") (param i32) (result i32) (i32.const 16))
     (func (export "free") (param i32))
     (func (export "spin") (result i32)
       (call $host) (loop (br 0)) (unreachable))) */
static Bytes
module_bytes(const Bytes &malloc_code = { 0x41, 0x10 },
             const char *seven = "seven")
{
    Bytes m = { 0x00, 'a', 's', 'm', 0x01, 0x00, 0x00, 0x00 };
    Bytes import = name("env"), exports, codes;
    uint8_t function = 1;

    append(import, name("host"));
    append(import, { 0x00, 0x00 });
    for (const char *each : { seven, "after_host", "malloc", "free", "spin" }) {
        append(exports, name(each));
        append(exports, { 0x00, function++ });
    }
    append(codes, code_entry({ 0x00 }, { 0x41, 0x07 }));
    append(codes, code_entry({ 0x00 }, { 0x10, 0x00, 0x10, 0x01 }));
    append(codes, code_entry({ 0x00 }, malloc_code));
    append(codes, code_entry({ 0x00 }, {}));
    append(codes, code_entry({ 0x00 }, { 0x10, 0x00, 0x03, 0x40, 0x0c, 0x00,
                                         0x0b, 0x00 }));
    append_section(m, 0x01,
                   { 0x04, 0x60, 0x00, 0x00, 0x60, 0x00, 0x01, 0x7f, 0x60, 0x01,
                     0x7f, 0x01, 0x7f, 0x60, 0x01, 0x7f, 0x00 });
    append_section(m, 0x02, vec(1, import));
    append_section(m, 0x03, { 0x05, 0x01, 0x01, 0x02, 0x03, 0x01 });
    append_section(m, 0x05, { 0x01, 0x00, 0x01 });
    append_section(m, 0x07, vec(5, exports));
    append_section(m, 0x0a, vec(5, codes));
    return m;
}

/* (module
     (import "lib" function (func $lib (result i32)))
     (func (export "seven") (result i32) (i32.const 7))
     (func (export "calls_lib") (result i32) (call $lib))) */
static Bytes
importing_bytes(const char *function = "after_host")
{
    Bytes m = { 0x00, 'a', 's', 'm', 0x01, 0x00, 0x00, 0x00 };
    Bytes import = name("lib"), exports = name("seven"), codes;

    append(import, name(function));
    append(import, { 0x00, 0x00 });
    append(exports, { 0x00, 0x01 });
    append(exports, name("calls_lib"));
    append(exports, { 0x00, 0x02 });
    append(codes, code_entry({ 0x00 }, { 0x41, 0x07 }));
    append(codes, code_entry({ 0x00 }, { 0x10, 0x00 }));
    append_section(m, 0x01, { 0x01, 0x60, 0x00, 0x01, 0x7f });
    append_section(m, 0x02, vec(1, import));
    append_section(m, 0x03, { 0x02, 0x00, 0x00 });
    append_section(m, 0x07, vec(2, exports));
    append_section(m, 0x0a, vec(2, codes));
    return m;
}

/* (module
     (import "env" "host" (func $host))
     (memory 1 1 shared)
     (func (export "wait") (result i32)
       (call $host)
       (memory.atomic.wait32 (i32.const 0) (i32.const 0) (i64.const -1)))) */
static Bytes
waiting_bytes()
{
    Bytes m = { 0x00, 'a', 's', 'm', 0x01, 0x00, 0x00, 0x00 };
    Bytes import = name("env"), exports = name("wait");

    append(import, name("host"));
    append(import, { 0x00, 0x00 });
    append(exports, { 0x00, 0x01 });
    append_section(m, 0x01, { 0x02, 0x60, 0x00, 0x00, 0x60, 0x00, 0x01, 0x7f });
    append_section(m, 0x02, vec(1, import));
    append_section(m, 0x03, { 0x01, 0x01 });
    append_section(m, 0x05, { 0x01, 0x03, 0x01, 0x01 });
    append_section(m, 0x07, vec(1, exports));
    append_section(
        m, 0x0a,
        vec(1, code_entry({ 0x00 }, { 0x10, 0x00, 0x41, 0x00, 0x41, 0x00, 0x42,
                                      0x7f, 0xfe, 0x01, 0x02, 0x00 })));
    return m;
}

class StopThreadsTest : public testing::Test
{
  protected:
    void SetUp() override
    {
        static NativeSymbol symbols[] = {
            { WASM_NAME("host"), (void *)host, "()", nullptr },
        };

        ASSERT_TRUE(
            wasm_runtime_register_natives(wasm_name_of("env"), symbols, 1));
        linked.reset(new LinkedModules({ { "lib", module_bytes() } }));
        start(module_bytes());
    }

    void start(const Bytes &wasm)
    {
        loaded.reset(new LoadedModule(wasm));
        ASSERT_TRUE(loaded->instantiate(STACK_SIZE));
        inst = loaded->inst;
        exec_env = loaded->exec_env;
    }

    void TearDown() override
    {
        loaded.reset();
        on_host = nullptr;
    }

    /* Calls the export name, and gives its exception, or an empty text */
    std::string call(wasm_exec_env_t env, const char *name)
    {
        bool returned;

        result = UNTOUCHED;
        returned = wasm_runtime_call_wasm(
            env, wasm_runtime_lookup_function(inst, wasm_name_of(name)), 0,
            &result);
        std::string text = loaded->exception();
        /* a cancel gives no exception */
        if (text.empty() && !returned)
            text = "no exception";
        EXPECT_EQ(returned, text.empty());
        wasm_runtime_clear_exception(inst);
        return text;
    }

    void expect_ended(wasm_exec_env_t env)
    {
        for (int round = 0; round < 2; round++) {
            EXPECT_EQ(TERMINATED, call(env, "seven"));
            EXPECT_EQ(UNTOUCHED, result);
        }
    }

    void expect_runs(wasm_exec_env_t env)
    {
        EXPECT_EQ("", call(env, "seven"));
        EXPECT_EQ(7u, result);
    }

    WasmRuntimeRAII<4 * 1024 * 1024> runtime;
    std::unique_ptr<LinkedModules> linked;
    std::unique_ptr<LoadedModule> loaded;
    wasm_module_inst_t inst = nullptr;
    wasm_exec_env_t exec_env = nullptr;
    uint32_t result = 0;
};

TEST_F(StopThreadsTest, ATerminateIsForGood)
{
    expect_runs(exec_env);
    wasm_runtime_terminate(inst);
    EXPECT_EQ(TERMINATED, loaded->exception());
    wasm_runtime_clear_exception(inst);
    expect_ended(exec_env);

    wasm_exec_env_t other = wasm_runtime_create_exec_env(inst, STACK_SIZE);
    ASSERT_NE(nullptr, other);
    expect_runs(other);
    wasm_runtime_destroy_exec_env(other);
}

TEST_F(StopThreadsTest, ATerminateEndsTheCodeThatClearsItsException)
{
    on_host = [this](wasm_exec_env_t) {
        wasm_runtime_terminate(inst);
        wasm_runtime_clear_exception(inst);
    };
    EXPECT_EQ(TERMINATED, call(exec_env, "after_host"));
    EXPECT_EQ(UNTOUCHED, result);
}

TEST_F(StopThreadsTest, ATerminateIsForEachExecEnvOfTheInstance)
{
    wasm_exec_env_t other = wasm_runtime_create_exec_env(inst, STACK_SIZE);

    ASSERT_NE(nullptr, other);
    wasm_runtime_terminate(inst);
    wasm_runtime_clear_exception(inst);
    expect_ended(exec_env);
    expect_ended(other);
    wasm_runtime_destroy_exec_env(other);
}

TEST_F(StopThreadsTest, ACancelStaysAfterAnExceptionIsCleared)
{
    wasm_cluster_cancel_thread(exec_env);
    wasm_runtime_set_exception(inst, "of the host");
    wasm_runtime_clear_exception(inst);
    EXPECT_TRUE(wasm_cluster_is_thread_terminated(exec_env));
    EXPECT_EQ("no exception", call(exec_env, "seven"));
}

/* A call that fails for a stop is no trap of the code that runs elsewhere */
TEST_F(StopThreadsTest, ACallOfAStoppedExecEnvLeavesTheOthers)
{
    bool trapped = true;

    wasm_runtime_terminate(inst);
    wasm_runtime_clear_exception(inst);
    wasm_exec_env_t other = wasm_runtime_create_exec_env(inst, STACK_SIZE);
    ASSERT_NE(nullptr, other);
    on_host = [&](wasm_exec_env_t running) {
        std::thread([this] {
            uint32_t cells[1];

            ASSERT_TRUE(wasm_runtime_init_thread_env());
            EXPECT_FALSE(wasm_runtime_call_wasm(
                exec_env,
                wasm_runtime_lookup_function(inst, wasm_name_of("seven")), 0,
                cells));
            wasm_runtime_destroy_thread_env();
        }).join();
        trapped = wasm_cluster_is_thread_terminated(running);
        wasm_runtime_clear_exception(inst);
    };
    EXPECT_EQ("", call(other, "after_host"));
    EXPECT_EQ(7u, result);
    EXPECT_FALSE(trapped);
    wasm_runtime_destroy_exec_env(other);
}

/* The functions of the module that allocate are its code too */
TEST_F(StopThreadsTest, TheHostAllocatesOnlyWithANewExecEnv)
{
    wasm_runtime_terminate(inst);
    wasm_runtime_clear_exception(inst);
    EXPECT_EQ(0u, wasm_runtime_module_malloc(inst, 8, nullptr));
    EXPECT_EQ(TERMINATED, loaded->exception());
    wasm_runtime_clear_exception(inst);

    wasm_exec_env_t other = wasm_runtime_create_exec_env(inst, STACK_SIZE);
    ASSERT_NE(nullptr, other);
    EXPECT_EQ(16u, wasm_runtime_module_malloc(inst, 8, nullptr));
    wasm_runtime_module_free(inst, 16);
    EXPECT_EQ("", loaded->exception());
    wasm_runtime_destroy_exec_env(other);
}

/* They run on the stack of the thread that calls them, and not on the one of an
   exec_env that runs in another */
TEST_F(StopThreadsTest, TheHostAllocatesWhileAnotherThreadRuns)
{
    /* malloc calls the host, and gives 16 */
    ASSERT_NO_FATAL_FAILURE(start(module_bytes({ 0x10, 0x00, 0x41, 0x10 })));
    const std::thread::id here = std::this_thread::get_id();
    std::promise<void> in_host, go_on;
    wasm_exec_env_t allocates = nullptr;

    on_host = [&](wasm_exec_env_t env) {
        if (std::this_thread::get_id() == here) {
            allocates = env;
            return;
        }
        in_host.set_value();
        go_on.get_future().wait();
    };
    std::thread thread([this] {
        ASSERT_TRUE(wasm_runtime_init_thread_env());
        EXPECT_EQ("", call(exec_env, "after_host"));
        EXPECT_EQ(7u, result);
        wasm_runtime_destroy_thread_env();
    });
    in_host.get_future().wait();
    const WASMInterpFrame *frame = wasm_exec_env_get_cur_frame(exec_env);

    EXPECT_EQ(16u, wasm_runtime_module_malloc(inst, 8, nullptr));
    EXPECT_NE(nullptr, allocates);
    EXPECT_NE(exec_env, allocates);
    wasm_runtime_module_free(inst, 16);
    EXPECT_EQ(frame, wasm_exec_env_get_cur_frame(exec_env));
    go_on.set_value();
    thread.join();
}

/* The function of the host has no exec_env to give, and the one of its call is
   found */
TEST_F(StopThreadsTest, AFunctionOfTheHostAllocatesOnItsStack)
{
    ASSERT_NO_FATAL_FAILURE(start(module_bytes({ 0x10, 0x00, 0x41, 0x10 })));
    std::vector<wasm_exec_env_t> running;

    on_host = [&](wasm_exec_env_t env) {
        running.push_back(env);
        if (running.size() == 1) {
            EXPECT_EQ(16u, wasm_runtime_module_malloc(inst, 8, nullptr));
        }
    };
    EXPECT_EQ("", call(exec_env, "after_host"));
    EXPECT_EQ(7u, result);
    EXPECT_EQ((std::vector<wasm_exec_env_t>{ exec_env, exec_env }), running);
}

/* A cancel has no exception */
TEST_F(StopThreadsTest, TheHostAllocatesNothingWithACancelledExecEnv)
{
    wasm_cluster_cancel_thread(exec_env);
    EXPECT_EQ(0u, wasm_runtime_module_malloc(inst, 8, nullptr));
    EXPECT_EQ("", loaded->exception());
}

/* The code of an instance ends also while it calls another one */
TEST_F(StopThreadsTest, ATerminateFindsACallInAnotherInstance)
{
    ASSERT_NO_FATAL_FAILURE(start(importing_bytes()));
    on_host = [this](wasm_exec_env_t running) {
        wasm_runtime_terminate(inst);
        wasm_runtime_clear_exception(wasm_runtime_get_module_inst(running));
        wasm_runtime_clear_exception(inst);
    };
    EXPECT_EQ(TERMINATED, call(exec_env, "calls_lib"));
    expect_ended(exec_env);
}

/* and the one that it calls does not end it for good */
TEST_F(StopThreadsTest, ATerminateOfTheCalleeLeavesTheCaller)
{
    ASSERT_NO_FATAL_FAILURE(start(importing_bytes()));
    on_host = [](wasm_exec_env_t running) {
        wasm_runtime_terminate(wasm_runtime_get_module_inst(running));
    };
    EXPECT_EQ(TERMINATED, call(exec_env, "calls_lib"));
    expect_runs(exec_env);
}

/* but it ends the loop that the caller runs in it */
TEST_F(StopThreadsTest, ATerminateOfTheCalleeEndsItsLoop)
{
    std::promise<wasm_module_inst_t> running;
    std::thread other(
        [&running] { wasm_runtime_terminate(running.get_future().get()); });

    ASSERT_NO_FATAL_FAILURE(start(importing_bytes("spin")));
    on_host = [&running](wasm_exec_env_t env) {
        running.set_value(wasm_runtime_get_module_inst(env));
    };
    EXPECT_EQ(TERMINATED, call(exec_env, "calls_lib"));
    other.join();
    wasm_runtime_clear_exception(inst);
    expect_runs(exec_env);
}

/* also when the instance that called it has a newer exec_env */
TEST_F(StopThreadsTest, ACallerWithTwoExecEnvsGoesOn)
{
    ASSERT_NO_FATAL_FAILURE(start(importing_bytes()));
    wasm_exec_env_t newer = wasm_runtime_create_exec_env(inst, STACK_SIZE);

    ASSERT_NE(nullptr, newer);
    on_host = [](wasm_exec_env_t running) {
        wasm_runtime_terminate(wasm_runtime_get_module_inst(running));
    };
    EXPECT_EQ(TERMINATED, call(exec_env, "calls_lib"));
    expect_runs(exec_env);
    expect_runs(newer);
    wasm_runtime_destroy_exec_env(newer);
}

/* Each thread that ends writes its call stack in the instance */
TEST_F(StopThreadsTest, ATerminateEndsTwoThreadsAtOnce)
{
    for (int round = 0; round < 200; round++) {
        ASSERT_NO_FATAL_FAILURE(start(module_bytes()));
        std::atomic<int> running{ 0 };
        std::vector<std::thread> threads;

        on_host = [&running](wasm_exec_env_t) { running++; };
        for (int i = 0; i < 2; i++)
            threads.emplace_back([this] {
                ASSERT_TRUE(wasm_runtime_init_thread_env());
                wasm_exec_env_t env =
                    wasm_runtime_create_exec_env(inst, STACK_SIZE);
                uint32_t cells[1];

                EXPECT_FALSE(wasm_runtime_call_wasm(
                    env,
                    wasm_runtime_lookup_function(inst, wasm_name_of("spin")), 0,
                    cells));
                wasm_runtime_destroy_exec_env(env);
                wasm_runtime_destroy_thread_env();
            });
        while (running < 2)
            std::this_thread::yield();
        wasm_runtime_terminate(inst);
        for (std::thread &thread : threads)
            thread.join();
    }
}

/* The function of the host of an instance that ends allocates in another one,
   which keeps no exception of the first */
TEST_F(StopThreadsTest, AStoppedThreadLeavesNoExceptionInAnotherInstance)
{
    LoadedModule healthy(module_bytes());

    ASSERT_TRUE(healthy.instantiate(STACK_SIZE));
    on_host = [&](wasm_exec_env_t) {
        wasm_runtime_terminate(inst);
        wasm_runtime_module_free(healthy.inst, 16);
    };
    EXPECT_EQ(TERMINATED, call(exec_env, "after_host"));
    EXPECT_EQ("", healthy.exception());
    EXPECT_EQ(Values{ i32(7) }, healthy.call("seven"));
}

/* nor when the stop comes while the other one allocates */
TEST_F(StopThreadsTest, AStopInAnAllocationStaysInItsInstance)
{
    /* its malloc calls the host */
    LoadedModule healthy(module_bytes({ 0x10, 0x00, 0x41, 0x10 }));
    bool allocates = false;

    ASSERT_TRUE(healthy.instantiate(STACK_SIZE));
    on_host = [&](wasm_exec_env_t) {
        if (allocates) {
            wasm_runtime_terminate(inst);
            return;
        }
        allocates = true;
        wasm_runtime_module_malloc(healthy.inst, 8, nullptr);
    };
    EXPECT_EQ(TERMINATED, call(exec_env, "after_host"));
    EXPECT_TRUE(allocates);
    EXPECT_EQ("", healthy.exception());
    EXPECT_EQ(Values{ i32(7) }, healthy.call("seven"));
}

TEST_F(StopThreadsTest, AFunctionByNameFailsInACancelledThread)
{
    wasm_cluster_cancel_thread(wasm_runtime_get_exec_env_singleton(inst));
    EXPECT_FALSE(
        wasm_application_execute_func(inst, wasm_name_of("seven"), 0, nullptr));
    EXPECT_EQ("Exception: the call ended before its results",
              loaded->exception());
}

TEST_F(StopThreadsTest, TheMainFunctionFailsInACancelledThread)
{
    ASSERT_NO_FATAL_FAILURE(start(module_bytes({ 0x41, 0x10 }, "main")));
    wasm_cluster_cancel_thread(wasm_runtime_get_exec_env_singleton(inst));
    EXPECT_FALSE(wasm_application_execute_main(inst, 0, nullptr));
    EXPECT_EQ("Exception: the call ended before its results",
              loaded->exception());
}

/* A call that ended for an exception that was cleared does not succeed */
TEST_F(StopThreadsTest, ACallWithAClearedTrapFails)
{
    ASSERT_NO_FATAL_FAILURE(start(importing_bytes()));
    wasm_exec_env_t newer = nullptr;
    on_host = [&](wasm_exec_env_t running) {
        wasm_module_inst_t lib = wasm_runtime_get_module_inst(running);

        newer = wasm_runtime_create_exec_env(lib, STACK_SIZE);
        wasm_runtime_terminate(lib);
        wasm_runtime_clear_exception(lib);
    };
    EXPECT_EQ("no exception", call(exec_env, "calls_lib"));
    wasm_runtime_destroy_exec_env(newer);
    wasm_runtime_clear_exception(inst);
    expect_runs(exec_env);
}

/* A wait looks at the flags of the exec_env that waits, and not at the ones of
   another of the instance */
TEST_F(StopThreadsTest, ACancelEndsTheWaitOfItsThread)
{
    ASSERT_NO_FATAL_FAILURE(start(waiting_bytes()));
    wasm_exec_env_t newer = wasm_runtime_create_exec_env(inst, STACK_SIZE);
    std::promise<void> running;
    std::thread other([&] {
        running.get_future().wait();
        wasm_cluster_cancel_thread(exec_env);
    });

    ASSERT_NE(nullptr, newer);
    on_host = [&running](wasm_exec_env_t) { running.set_value(); };
    EXPECT_EQ("no exception", call(exec_env, "wait"));
    other.join();
    wasm_runtime_destroy_exec_env(newer);
}

TEST_F(StopThreadsTest, TheTrapOfAnotherThreadGoesWithItsException)
{
    wasm_runtime_set_exception(inst, "of the host");
    EXPECT_TRUE(wasm_cluster_is_thread_terminated(exec_env));
    wasm_runtime_clear_exception(inst);
    EXPECT_FALSE(wasm_cluster_is_thread_terminated(exec_env));
    expect_runs(exec_env);
}

TEST_F(StopThreadsTest, TheTrapOfAThreadGivesItsNumberToTheOthers)
{
    ASSERT_NO_FATAL_FAILURE(start(module_bytes({ 0x00 })));
    LoadedModule of_thread(module_bytes({ 0x00 }));
    ASSERT_TRUE(of_thread.instantiate(STACK_SIZE));
    /* the thread is in the cluster of exec_env, and not in one of its own */
    wasm_runtime_destroy_exec_env(of_thread.exec_env);
    of_thread.exec_env = nullptr;
    wasm_module_inst_t other_inst = of_thread.inst;
    WASMExecEnv *other = wasm_exec_env_create_internal(other_inst, STACK_SIZE);
    ASSERT_NE(nullptr, other);
    WASMCluster *cluster = wasm_exec_env_get_cluster(exec_env);
    other->cluster = cluster;
    ASSERT_EQ(BH_LIST_SUCCESS, bh_list_insert(&cluster->exec_env_list, other));

    std::thread([&] {
        uint32_t cells[1] = { 0 };

        ASSERT_TRUE(wasm_runtime_init_thread_env());
        EXPECT_FALSE(wasm_runtime_call_wasm(
            other,
            wasm_runtime_lookup_function(other_inst, wasm_name_of("malloc")), 1,
            cells));
        wasm_runtime_destroy_thread_env();
    }).join();
    EXPECT_EQ(WASM_EXCE_UNREACHABLE, wasm_runtime_get_exception_id(other_inst));
    EXPECT_EQ(WASM_EXCE_UNREACHABLE, wasm_runtime_get_exception_id(inst));
    wasm_runtime_clear_exception(inst);
    EXPECT_EQ(WASM_EXCE_NONE, wasm_runtime_get_exception_id(other_inst));
    wasm_cluster_del_exec_env(cluster, other);
    wasm_exec_env_destroy_internal(other);
}

/* wasm_clusters_stop reads the list of each cluster with its lock */
TEST_F(StopThreadsTest, AnExecEnvLeavesItsClusterWithTheLock)
{
    WASMExecEnv *other = wasm_exec_env_create_internal(inst, STACK_SIZE);
    ASSERT_NE(nullptr, other);
    WASMCluster *cluster = wasm_exec_env_get_cluster(exec_env);
    other->cluster = cluster;
    ASSERT_EQ(BH_LIST_SUCCESS, bh_list_insert(&cluster->exec_env_list, other));

    os_mutex_lock(&cluster->lock);
    std::future<bool> leaves = std::async(std::launch::async, [&] {
        return wasm_cluster_del_exec_env(cluster, other);
    });
    EXPECT_EQ(std::future_status::timeout,
              leaves.wait_for(std::chrono::milliseconds(100)));
    EXPECT_EQ(2u, cluster->exec_env_list.len);
    os_mutex_unlock(&cluster->lock);
    EXPECT_TRUE(leaves.get());
    EXPECT_EQ(1u, cluster->exec_env_list.len);
    wasm_exec_env_destroy_internal(other);
}

TEST_F(StopThreadsTest, ATerminateHasItsNumber)
{
    wasm_runtime_terminate(inst);
    EXPECT_EQ(WASM_EXCE_TERMINATED, wasm_runtime_get_exception_id(inst));
    wasm_runtime_clear_exception(inst);
    wasm_runtime_call_wasm(
        exec_env, wasm_runtime_lookup_function(inst, wasm_name_of("seven")), 0,
        &result);
    EXPECT_EQ(WASM_EXCE_TERMINATED, wasm_runtime_get_exception_id(inst));
}

/* A thread in an operation that no signal ends, as getaddrinfo of glibc, keeps
   waiting who ends it, and not who uses another instance */
TEST_F(StopThreadsTest, TheEndOfABlockedThreadLeavesTheOthers)
{
    const std::pair<const char *, std::function<void()>> ends[] = {
        { "terminate", [this] { wasm_runtime_terminate(inst); } },
        { "cancel", [this] { wasm_cluster_cancel_thread(exec_env); } },
        { "trap", [this] { wasm_runtime_set_exception(inst, "of a test"); } },
    };
    const std::chrono::seconds LONG(5);

    for (const auto &end : ends) {
        SCOPED_TRACE(end.first);
        ASSERT_NO_FATAL_FAILURE(start(module_bytes()));
        LoadedModule healthy(module_bytes());
        std::promise<void> blocked, unblock;
        bool began = false;

        ASSERT_TRUE(healthy.instantiate(STACK_SIZE));
        on_host = [&](wasm_exec_env_t env) {
            began = wasm_runtime_begin_blocking_op(env);
            blocked.set_value();
            unblock.get_future().wait();
            if (began)
                wasm_runtime_end_blocking_op(env);
        };
        std::thread thread([this] {
            uint32_t cells[1];

            ASSERT_TRUE(wasm_runtime_init_thread_env());
            EXPECT_FALSE(wasm_runtime_call_wasm(
                exec_env,
                wasm_runtime_lookup_function(inst, wasm_name_of("after_host")),
                0, cells));
            wasm_runtime_destroy_thread_env();
        });
        blocked.get_future().wait();
        std::future<void> ender = std::async(std::launch::async, end.second);
        while (!wasm_cluster_is_thread_terminated(exec_env))
            std::this_thread::yield();

        std::future<void> user = std::async(std::launch::async, [&healthy] {
            /* looks at each cluster */
            EXPECT_EQ(nullptr, wasm_clusters_search_exec_env(nullptr));
            wasm_exec_env_t other =
                wasm_runtime_create_exec_env(healthy.inst, STACK_SIZE);
            EXPECT_NE(nullptr, other);
            wasm_runtime_destroy_exec_env(other);
        });
        EXPECT_EQ(std::future_status::ready, user.wait_for(LONG));
#ifdef OS_ENABLE_WAKEUP_BLOCKING_OP
        EXPECT_EQ(std::future_status::timeout,
                  ender.wait_for(std::chrono::seconds(0)));
#endif

        unblock.set_value();
        thread.join();
        ender.get();
        user.get();
        EXPECT_TRUE(began);
        EXPECT_EQ("", healthy.exception());
    }
}

/* The frames of a thread that runs change while another one reads them, so an
   exception keeps only the ones of the thread that raises it */
TEST_F(StopThreadsTest, AnExceptionKeepsNoFramesOfAnotherThread)
{
    WASMCluster *cluster = wasm_exec_env_get_cluster(exec_env);
    std::promise<void> in_host, go_on;

    on_host = [&](wasm_exec_env_t) {
        wasm_runtime_set_exception(inst, "of its thread");
        /* the function of the host, and the one that calls it */
        EXPECT_EQ(2u, cluster->exception_frames.num_elems);
        in_host.set_value();
        go_on.get_future().wait();
    };
    std::thread thread([this] {
        ASSERT_TRUE(wasm_runtime_init_thread_env());
        EXPECT_EQ("Exception: of another thread", call(exec_env, "after_host"));
        wasm_runtime_destroy_thread_env();
    });
    in_host.get_future().wait();
    wasm_runtime_set_exception(inst, "of another thread");
    EXPECT_EQ(0u, cluster->exception_frames.num_elems);
    go_on.set_value();
    thread.join();
}

/* What the host gives to the threads of an instance goes to none that was
   deleted. The blocks are of the system, so ASan sees a read of a freed one. */
class SpreadTest : public testing::Test
{
  protected:
    void SetUp() override
    {
        RuntimeInitArgs args = {};

        args.mem_alloc_type = Alloc_With_System_Allocator;
        ASSERT_TRUE(wasm_runtime_full_init(&args));
        loaded.reset(
            new LoadedModule({ 0x00, 'a', 's', 'm', 0x01, 0x00, 0x00, 0x00 }));
        ASSERT_TRUE(loaded->instantiate(STACK_SIZE));
        inst = loaded->inst;
    }

    void TearDown() override
    {
        loaded.reset();
        wasm_runtime_destroy();
    }

    /* Calls spread while another thread makes exec_envs and deletes them */
    void while_exec_envs_go(std::function<void()> spread)
    {
        std::atomic<bool> gone{ false };
        std::thread thread([&] {
            for (int i = 0; i < 20000; i++)
                wasm_runtime_destroy_exec_env(
                    wasm_runtime_create_exec_env(inst, STACK_SIZE));
            gone = true;
        });

        while (!gone)
            spread();
        thread.join();
    }

    std::unique_ptr<LoadedModule> loaded;
    wasm_module_inst_t inst = nullptr;
};

TEST_F(SpreadTest, AnExceptionWhileExecEnvsGo)
{
    while_exec_envs_go([this] { wasm_runtime_set_exception(inst, "a test"); });
    EXPECT_EQ("Exception: a test", loaded->exception());
}

TEST_F(SpreadTest, CustomDataWhileExecEnvsGo)
{
    while_exec_envs_go([this] { wasm_runtime_set_custom_data(inst, this); });
    EXPECT_EQ(this, wasm_runtime_get_custom_data(inst));
}

TEST_F(SpreadTest, AContextWhileExecEnvsGo)
{
    void *key = wasm_runtime_create_context_key(nullptr);

    ASSERT_NE(nullptr, key);
    while_exec_envs_go(
        [&] { wasm_runtime_set_context_spread(inst, key, this); });
    EXPECT_EQ(this, wasm_runtime_get_context(inst, key));
    wasm_runtime_destroy_context_key(key);
}

/* Threads of the cluster of an instance, which end when they are told to */
class ClusterThreadsTest : public FailingAllocTest
{
  protected:
    enum { THREADS = 2 };

    static void *run(void *arg)
    {
        WASMExecEnv *env = (WASMExecEnv *)arg;
        ClusterThreadsTest *test = (ClusterThreadsTest *)env->thread_arg;

        while (!test->may_end && !wasm_cluster_is_thread_terminated(env))
            std::this_thread::yield();
        if (wasm_cluster_is_thread_terminated(env))
            test->stopped++;
        /* who does not wait for the thread goes on before this */
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        test->ended++;
        return nullptr;
    }

    /* The exec_env of the last thread that came into the cluster */
    static WASMExecEnv *newest(wasm_exec_env_t exec_env)
    {
        WASMCluster *cluster = wasm_exec_env_get_cluster(exec_env);
        WASMExecEnv *env =
            (WASMExecEnv *)bh_list_first_elem(&cluster->exec_env_list);

        while (env->cluster_number != cluster->last_number)
            env = (WASMExecEnv *)bh_list_elem_next(env);
        return env;
    }

    void start(wasm_module_t module, wasm_exec_env_t exec_env, bool detached)
    {
        ended = stopped = 0;
        for (int i = 0; i < THREADS; i++) {
            WASMError error = {};
            /* the thread deletes its instance */
            wasm_module_inst_t of_thread =
                wasm_runtime_instantiate(module, STACK_SIZE, 0, &error);

            ASSERT_NE(nullptr, of_thread) << error.text;
            ASSERT_EQ(0, wasm_cluster_create_thread(exec_env, of_thread, false,
                                                    0, 0, run, this));
            if (detached) {
                ASSERT_EQ(0, wasm_cluster_detach_thread(newest(exec_env)));
            }
        }
    }

    /* Runs call, which deletes the exec_env that it sets to null, with each of
       its allocations failing, in turn: at the end of each one, all the threads
       did. told says that they end with no stop. */
    void expect_all_end(bool told, std::function<void(wasm_exec_env_t &)> call)
    {
        for (bool detached : { false, true }) {
            SCOPED_TRACE(detached ? "detached" : "joinable");
            expect_all_end(told, detached, call);
        }
    }

    void expect_all_end(bool told, bool detached,
                        std::function<void(wasm_exec_env_t &)> call)
    {
        LoadedModule loaded({ 0x00, 'a', 's', 'm', 0x01, 0x00, 0x00, 0x00 });
        bool failed = true;

        ASSERT_TRUE(loaded.instantiate(STACK_SIZE));
        for (int n = 0; failed; n++) {
            int64_t blocks = failing_alloc_live_blocks;
            wasm_exec_env_t exec_env =
                wasm_runtime_create_exec_env(loaded.inst, STACK_SIZE);

            ASSERT_NE(nullptr, exec_env);
            may_end = false;
            ASSERT_NO_FATAL_FAILURE(start(loaded.module, exec_env, detached));
            may_end = told;
            failed = fails_allocation(n, [&] { call(exec_env); });
            EXPECT_EQ(THREADS, ended) << n;
            EXPECT_EQ(told ? 0 : THREADS, stopped) << n;
            /* so that a failure of the test does not wait for ever */
            may_end = true;
            while (ended < THREADS)
                std::this_thread::yield();
            if (exec_env)
                wasm_runtime_destroy_exec_env(exec_env);
            EXPECT_EQ(blocks, failing_alloc_live_blocks) << n;
        }
    }

    std::atomic<bool> may_end{ false };
    std::atomic<int> ended{ 0 }, stopped{ 0 };
};

TEST_F(ClusterThreadsTest, AWaitNeedsNoMemory)
{
    expect_all_end(true, [](wasm_exec_env_t &exec_env) {
        wasm_cluster_wait_for_all_except_self(
            wasm_exec_env_get_cluster(exec_env), exec_env);
    });
}

TEST_F(ClusterThreadsTest, AStopOfTheOthersNeedsNoMemory)
{
    expect_all_end(false, [](wasm_exec_env_t &exec_env) {
        wasm_cluster_terminate_all_except_self(
            wasm_exec_env_get_cluster(exec_env), exec_env);
    });
}

/* What the threads use is there until they end */
TEST_F(ClusterThreadsTest, TheEndOfAnExecEnvWaitsWithNoMemory)
{
    expect_all_end(true, [](wasm_exec_env_t &exec_env) {
        wasm_runtime_destroy_exec_env(exec_env);
        exec_env = nullptr;
    });
}
