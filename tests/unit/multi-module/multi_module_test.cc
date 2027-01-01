/*
 * Copyright (C) 2026 Intel Corporation. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#include "test_helper.h"
#include "gtest/gtest.h"

#include "bh_read_file.h"
#include "wasm_runtime_common.h"

#include "diamond_natives.h"
#include "failing_allocator.h"
#include "linked_modules.h"

/* how many times the reader was asked for host_late, which has no file */
static uint32_t host_late_reads;

static bool
read_module(package_type_t module_type, WASMName module_name,
            uint8_t **p_buffer, uint32_t *p_size)
{
    if (wasm_name_is(module_name, "host_late"))
        host_late_reads++;
    std::string file =
        get_test_binary_dir() + "/" + text_of(module_name) + ".wasm";

    *p_buffer = (uint8_t *)bh_read_file_to_buffer(file.c_str(), p_size);
    return *p_buffer != nullptr;
}

static void
free_module(uint8_t *buffer, uint32_t size)
{
    wasm_runtime_free(buffer);
}

static int32_t
seven(wasm_exec_env_t exec_env)
{
    return 7;
}

class MultiModuleTest : public testing::Test
{
  protected:
    void SetUp() override { start("counter"); }

    /* instantiate the module and those it imports */
    void start(const char *name)
    {
        static NativeSymbol symbols[] = {
            { WASM_NAME("seven"), (void *)seven, "()i", NULL },
            { WASM_NAME("started"), (void *)started, "()", NULL },
        };
        RuntimeInitArgs init_args;
        uint32_t size;

        memset(&init_args, 0, sizeof(init_args));
        init_args.mem_alloc_type = Alloc_With_System_Allocator;
        ASSERT_TRUE(wasm_runtime_full_init(&init_args));
        wasm_runtime_set_module_reader(read_module, free_module);
        ASSERT_TRUE(
            wasm_runtime_register_natives(wasm_name_of("env"), symbols, 2));

        ASSERT_TRUE(
            read_module(Wasm_Module_Bytecode, wasm_name_of(name), &buf, &size));
        module = wasm_runtime_load(buf, size, &error);
        ASSERT_NE(module, nullptr) << error.text;
        inst = wasm_runtime_instantiate(module, 8192, 0, &error);
        ASSERT_NE(inst, nullptr) << error.text;
        exec_env = wasm_runtime_create_exec_env(inst, 8192);
        ASSERT_NE(exec_env, nullptr);
    }

    void TearDown() override
    {
        if (exec_env)
            wasm_runtime_destroy_exec_env(exec_env);
        if (inst)
            wasm_runtime_deinstantiate(inst);
        if (module)
            wasm_runtime_unload(module);
        if (buf)
            wasm_runtime_free(buf);
        wasm_runtime_destroy();
    }

    bool call(const char *func, uint32_t *result)
    {
        *result = 0;
        return wasm_runtime_call_wasm(
            exec_env, wasm_runtime_lookup_function(inst, wasm_name_of(func)), 0,
            result);
    }

    /* call the export func, which returns 7 */
    void check(const char *func)
    {
        uint32_t result;

        EXPECT_TRUE(call(func, &result))
            << func << ": " << wasm_runtime_get_exception(inst);
        EXPECT_EQ(result, 7u) << func;
        wasm_runtime_clear_exception(inst);
    }

    void check_trap(const char *func, const char *message)
    {
        uint32_t result;

        EXPECT_FALSE(call(func, &result)) << func;
        EXPECT_STREQ(wasm_runtime_get_exception(inst), message) << func;
        wasm_runtime_clear_exception(inst);
    }

    uint8_t *buf = nullptr;
    wasm_module_t module = nullptr;
    wasm_module_inst_t inst = nullptr;
    wasm_exec_env_t exec_env = nullptr;
    WASMError error = {};
};

/* A native function a module imports and exports is the native function to
   the module that imports it from there, also through another module */
class ReexportTest : public MultiModuleTest
{
  protected:
    void SetUp() override { start("reexport"); }
};

TEST_F(ReexportTest, native_function)
{
    check("lib_seven");
    check("mid_seven");
}

/* and is checked with its own type */
class ReexportWrongTypeTest : public MultiModuleTest
{
  protected:
    void SetUp() override { start("reexport_wrong_type"); }
};

TEST_F(ReexportWrongTypeTest, native_function_of_another_type)
{
    check_trap("seven", "Exception: failed to call unlinked import function "
                        "(reexport_lib, seven)");
}

/* A native function registered after the load links through the module
   that exports it again when the importer resolves its symbols */
TEST_F(MultiModuleTest, native_function_registered_late)
{
    static NativeSymbol late_symbols[] = {
        { WASM_NAME("seven"), (void *)seven, "()i", NULL },
    };
    uint8_t *late_buf;
    uint32_t size, result = 0;
    wasm_module_t late;
    wasm_module_inst_t late_inst;
    wasm_exec_env_t late_exec_env;

    ASSERT_TRUE(read_module(Wasm_Module_Bytecode, wasm_name_of("late"),
                            &late_buf, &size));
    late = wasm_runtime_load(late_buf, size, &error);
    ASSERT_NE(late, nullptr) << error.text;

    ASSERT_TRUE(wasm_runtime_register_natives(wasm_name_of("host_late"),
                                              late_symbols, 1));
    EXPECT_TRUE(wasm_runtime_resolve_symbols(late));

    late_inst = wasm_runtime_instantiate(late, 8192, 0, &error);
    ASSERT_NE(late_inst, nullptr) << error.text;
    late_exec_env = wasm_runtime_create_exec_env(late_inst, 8192);
    ASSERT_NE(late_exec_env, nullptr);
    EXPECT_TRUE(wasm_runtime_call_wasm(
        late_exec_env,
        wasm_runtime_lookup_function(late_inst, wasm_name_of("seven")), 0,
        &result))
        << wasm_runtime_get_exception(late_inst);
    EXPECT_EQ(result, 7u);

    wasm_runtime_destroy_exec_env(late_exec_env);
    wasm_runtime_deinstantiate(late_inst);
    wasm_runtime_unload(late);
    wasm_runtime_free(late_buf);
    /* late_lib stays registered and linked to the native function until
       TearDown destroys the runtime, which drops both */
}

/* and gives up on modules that export the function again from each other */
TEST_F(MultiModuleTest, reexport_cycle)
{
    uint8_t *cycle_buf;
    uint32_t size;
    wasm_module_t cycle;

    ASSERT_TRUE(read_module(Wasm_Module_Bytecode, wasm_name_of("cycle_a"),
                            &cycle_buf, &size));
    cycle = wasm_runtime_load(cycle_buf, size, &error);
    ASSERT_NE(cycle, nullptr) << error.text;
    EXPECT_FALSE(wasm_runtime_resolve_symbols(cycle));
    wasm_runtime_unload(cycle);
    wasm_runtime_free(cycle_buf);
}

/* A module whose import stays unlinked is read for when it is loaded, not
   again each time a module importing through it resolves its symbols */
TEST_F(MultiModuleTest, unlinked_import_read_once)
{
    uint8_t *late_buf;
    uint32_t size;
    wasm_module_t late;

    host_late_reads = 0;
    ASSERT_TRUE(read_module(Wasm_Module_Bytecode, wasm_name_of("late"),
                            &late_buf, &size));
    late = wasm_runtime_load(late_buf, size, &error);
    ASSERT_NE(late, nullptr) << error.text;
    EXPECT_FALSE(wasm_runtime_resolve_symbols(late));
    EXPECT_FALSE(wasm_runtime_resolve_symbols(late));
    EXPECT_EQ(host_late_reads, 1u);
    wasm_runtime_unload(late);
    wasm_runtime_free(late_buf);
}

/* A module that exports _start loads by itself, but no module links to it */
TEST_F(MultiModuleTest, command_as_sub_module)
{
    for (const char *name : { "command", "command_user" }) {
        uint8_t *command_buf;
        uint32_t size;
        wasm_module_t command;

        ASSERT_TRUE(read_module(Wasm_Module_Bytecode, wasm_name_of(name),
                                &command_buf, &size));
        command = wasm_runtime_load(command_buf, size, &error);
        EXPECT_NE(command, nullptr) << error.text;
        if (command) {
            EXPECT_EQ(wasm_runtime_resolve_symbols(command),
                      !strcmp(name, "command"))
                << name;
            wasm_runtime_unload(command);
        }
        wasm_runtime_free(command_buf);
    }
}

#define DIAMOND_TEST_BASE MultiModuleTest
#include "diamond_tests.h"

#define LINKED_TEST_BASE MultiModuleTest
#include "linked_tests.h"
#include "linked_wasi_tests.h"

/* The runtime gives a maximum to a table that declares none, and lowers a large
   one. Only the maximums that the two modules declare count for the link. */
struct TableLimits {
    const char *name;
    Bytes exported;
    Bytes imported;
    const char *result;
};

class LimitsOfAnImportedTable : public testing::TestWithParam<TableLimits>
{
  protected:
    WasmRuntimeRAII<> runtime;
};

TEST_P(LimitsOfAnImportedTable, Link)
{
    Bytes exported = { 0x70 }, imported = { 0x70 };

    append(exported, GetParam().exported);
    append(imported, GetParam().imported);
    LinkedModules modules({ { "m", exporter(KIND_TABLE, exported) } });
    EXPECT_EQ(modules.link(importer("m", KIND_TABLE, imported)),
              GetParam().result);
}

static const char *const table_not_linked =
    "WASM module instantiate failed: failed to link import table (m, x)";

/* 600 is d8 04, 1500 is dc 0b and 2000 is d0 0f */
INSTANTIATE_TEST_SUITE_P(
    , LimitsOfAnImportedTable,
    testing::Values(TableLimits{ "no_maximum_in_a_large_table",
                                 { 0x00, 0xd8, 0x04 },
                                 { 0x00, 0x01 },
                                 "linked" },
                    TableLimits{ "large_maximum_over_a_smaller_one",
                                 { 0x01, 0x0a, 0xdc, 0x0b },
                                 { 0x01, 0x0a, 0xd0, 0x0f },
                                 "linked" },
                    TableLimits{ "no_maximum_of_a_table_with_one",
                                 { 0x01, 0x0a, 0x14 },
                                 { 0x00, 0x0a },
                                 "linked" },
                    TableLimits{ "too_few_elements",
                                 { 0x00, 0x0a },
                                 { 0x00, 0x0b },
                                 table_not_linked }),
    [](const testing::TestParamInfo<TableLimits> &info) {
        return std::string(info.param.name);
    });

/* The last allocations of a load are of its registration */
TEST_F(FailingAllocTest, load_and_registration)
{
    EXPECT_GT(load_failing_each_allocation(module_with({}, {}, {}, {})), 0u);
}

/* The same of the load of a module that an import asks for. The runtime keeps
   it until it ends. */
TEST(FailingAllocOfASubModule, load_and_registration)
{
    const Bytes table = { 0x70, 0x00, 0x01 };
    bool failed = true;

    for (int n = 0; failed; n++) {
        int64_t blocks = failing_alloc_live_blocks;

        ASSERT_TRUE(failing_alloc_runtime_init());
        LinkedModules modules({ { "m", exporter(KIND_TABLE, table) } });
        failed = fails_allocation(
            n, [&] { modules.link(importer("m", KIND_TABLE, table)); });
        wasm_runtime_destroy();
        EXPECT_EQ(failing_alloc_live_blocks, blocks) << n;
    }
}

/* An import of bytes that are no module has no value, and the reason says so */
TEST_F(FailingAllocTest, a_sub_module_that_is_no_module)
{
    LinkedModules modules({ { "m", { 'n', 'o', 'n', 'e', 0, 0, 0, 0 } } });
    Bytes bytes = module_with({}, {}, {}, {});
    WASMError error = {};
    wasm_module_t module =
        wasm_runtime_load(bytes.data(), (uint32_t)bytes.size(), &error);

    ASSERT_NE(module, nullptr) << error.text;
    EXPECT_EQ(
        wasm_runtime_load_depended_module(module, wasm_name_of("m"), &error),
        nullptr);
    EXPECT_STREQ(
        error.text,
        "WASM module load failed: the sub module m is not a WASM module");
    wasm_runtime_unload(module);
}

/* An object of the host in a global of another module */
class ExternrefTest : public MultiModuleTest
{
  protected:
    void SetUp() override { start("externref"); }
};

TEST_F(ExternrefTest, the_object_of_a_global_of_another_module)
{
    int object;
    void *given = &object, *found = nullptr;
    uint32_t args[2], index;

    ASSERT_TRUE(wasm_externref_obj2ref(inst, &object, &index));
    memcpy(args, &given, sizeof(given));
    ASSERT_TRUE(wasm_runtime_call_wasm(
        exec_env, wasm_runtime_lookup_function(inst, wasm_name_of("keep")), 2,
        args));
    wasm_externref_reclaim(inst);
    EXPECT_TRUE(wasm_externref_ref2obj(index, &found));
    EXPECT_EQ(found, &object);
}
