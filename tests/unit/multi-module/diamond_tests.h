/*
 * Copyright (C) 2026 Intel Corporation. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/* The tests of the modules that share counter.wat, for the suites to include
   after defining read_module and DIAMOND_TEST_BASE, their fixture */

/* The modules that import counter.wat share one instance of it */
class DiamondTest : public DIAMOND_TEST_BASE
{
  protected:
    void SetUp() override
    {
        start_count = 0;
        start("diamond");
    }
};

TEST_F(DiamondTest, one_instance)
{
    EXPECT_EQ(start_count, 1);
}

TEST_F(DiamondTest, function)
{
    check("function");
}

/* AOT modules only import functions from each other */
#ifndef DIAMOND_TEST_AOT
class SharedGlobalTest : public DIAMOND_TEST_BASE
{
  protected:
    void SetUp() override { start("shared_global"); }
};

TEST_F(SharedGlobalTest, global)
{
    check("global");
}

TEST_F(DiamondTest, memory)
{
    check("memory");
}

TEST_F(DiamondTest, grown_memory)
{
    check("grown_memory");
}
#endif

/* A trap doesn't stay in the instance the modules share, nor leaves the
   exec_env in it */
class TrapTest : public DiamondTest
{
  protected:
    void check_call_after(const char *func, const char *message)
    {
        EXPECT_FALSE(wasm_runtime_call_wasm(
            exec_env, wasm_runtime_lookup_function(inst, wasm_name_of(func)), 0,
            NULL));
        EXPECT_STREQ(wasm_runtime_get_exception(inst), message);
        ASSERT_EQ(wasm_runtime_get_module_inst(exec_env), inst);
        wasm_runtime_clear_exception(inst);
        check("function");
    }
};

TEST_F(TrapTest, call_after_trap)
{
    check_call_after("trap", "Exception: unreachable");
}

class StartTest : public DIAMOND_TEST_BASE
{
  protected:
    void SetUp() override
    {
        start_count = 0;
        /* also initializes the runtime */
        start("native_start");
    }

    /* the module fails to instantiate, after one instance of counter.wat */
    void check_failure(const char *name)
    {
        uint8_t *bad_buf;
        uint32_t size;

        ASSERT_TRUE(read_module(Wasm_Module_Bytecode, wasm_name_of(name),
                                &bad_buf, &size));
        wasm_module_t bad =
            wasm_runtime_load(bad_buf, size, error_buf, sizeof(error_buf));
        ASSERT_NE(bad, nullptr) << error_buf;
        start_count = 0;
        wasm_module_inst_t bad_inst = wasm_runtime_instantiate(
            bad, 8192, 0, error_buf, sizeof(error_buf));
        EXPECT_EQ(bad_inst, nullptr);
        EXPECT_NE(strstr(error_buf, "unreachable"), nullptr) << error_buf;
        EXPECT_EQ(start_count, 1);
        if (bad_inst)
            wasm_runtime_deinstantiate(bad_inst);
        wasm_runtime_unload(bad);
        wasm_runtime_free(bad_buf);
    }
};

/* The start function may be an import */
TEST_F(StartTest, native)
{
    EXPECT_EQ(start_count, 1);
}

TEST_F(StartTest, trap_of_module)
{
    check_failure("module_start_trap");
}

/* a module that shares counter.wat fails */
TEST_F(StartTest, failed_instance)
{
    check_failure("half_diamond");
}

class ModuleStartTest : public DIAMOND_TEST_BASE
{
  protected:
    void SetUp() override { start("module_start"); }
};

TEST_F(ModuleStartTest, function_of_module)
{
    check("function");
}
