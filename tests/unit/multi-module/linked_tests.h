/*
 * Copyright (C) 2026 Intel Corporation. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/* The tests of the instances that the host links to one that ran, for the
   suites to include after defining read_module and LINKED_TEST_BASE, their
   fixture */

#include <functional>
#include <vector>

/* A test links instances to `first` */
class LinkingTest : public LINKED_TEST_BASE
{
  protected:
    void start_first(const char *name)
    {
        start(name);
        ASSERT_TRUE(wasm_runtime_register_module(wasm_name_of(name), module,
                                                 error_buf, sizeof(error_buf)))
            << error_buf;
        first = inst;
    }

    void TearDown() override
    {
        LINKED_TEST_BASE::TearDown();
        /* the modules that a test does not unload are unloaded there */
        free_files();
    }

    /* Free the files of the modules, which must be unloaded */
    void free_files()
    {
        for (uint8_t *linked_buf : bufs)
            free(linked_buf);
        bufs.clear();
    }

    /* Load a module and give it a name. Return NULL and leave the reason in
       error_buf if it fails. */
    wasm_module_t load(const char *name, const uint8_t *bytes, uint32_t size)
    {
        /* the runtime uses the bytes while the module is loaded */
        uint8_t *copy = (uint8_t *)malloc(size);

        memcpy(copy, bytes, size);
        bufs.push_back(copy);
        error_buf[0] = '\0';
        wasm_module_t loaded =
            wasm_runtime_load(copy, size, error_buf, sizeof(error_buf));
        if (loaded
            && !wasm_runtime_register_module(wasm_name_of(name), loaded,
                                             error_buf, sizeof(error_buf)))
            return nullptr;
        return loaded;
    }

    wasm_module_t load(const char *name)
    {
        uint8_t *file;
        uint32_t size;

        if (!read_module(Wasm_Module_Bytecode, wasm_name_of(name), &file,
                         &size))
            return nullptr;
        wasm_module_t loaded = load(name, file, size);
        wasm_runtime_free(file);
        return loaded;
    }

    /* Make an instance of a module, linked to `first` if there is one. Return
       NULL and leave the reason in error_buf if it fails. */
    wasm_module_inst_t link(wasm_module_t loaded)
    {
        struct InstantiationArgs2 *args;
        wasm_module_inst_t linked = nullptr;

        if (!loaded || !wasm_runtime_instantiation_args_create(&args))
            return nullptr;
        wasm_runtime_instantiation_args_set_default_stack_size(args, 8192);
        if (configure)
            configure(loaded, args);
        if (!first
            || wasm_runtime_instantiation_args_set_linked_inst(args, first))
            linked = wasm_runtime_instantiate_ex2(loaded, args, error_buf,
                                                  sizeof(error_buf));
        wasm_runtime_instantiation_args_destroy(args);
        return linked;
    }

    wasm_module_inst_t link(const char *name, const uint8_t *bytes,
                            uint32_t size)
    {
        return link(load(name, bytes, size));
    }

    wasm_module_inst_t link(const char *name) { return link(load(name)); }

    /* The result of an export of an instance, or -1 if it traps */
    static uint32_t result_of(wasm_module_inst_t of, const char *func)
    {
        wasm_exec_env_t env = wasm_runtime_create_exec_env(of, 8192);
        uint32_t argv[1] = { 0 };

        if (!wasm_runtime_call_wasm(
                env, wasm_runtime_lookup_function(of, wasm_name_of(func)), 0,
                argv)) {
            ADD_FAILURE() << func << ": " << wasm_runtime_get_exception(of);
            wasm_runtime_clear_exception(of);
            argv[0] = (uint32_t)-1;
        }
        wasm_runtime_destroy_exec_env(env);
        return argv[0];
    }

    wasm_module_inst_t first = nullptr;
    /* changes the module and the arguments of the next instances */
    std::function<void(wasm_module_t, struct InstantiationArgs2 *)> configure;

  private:
    std::vector<uint8_t *> bufs;
};

static uint32_t freed_insts;

static void
count_freed_inst(wasm_module_inst_t, void *)
{
    freed_insts++;
}

class LinkedTest : public LinkingTest
{
  protected:
    void SetUp() override { start_first("linked_first"); }

    /* the module can not be instantiated, and error_buf has why */
    void link_failure(const char *name, const char *why)
    {
        EXPECT_EQ(link(name), nullptr);
        EXPECT_NE(strstr(error_buf, why), nullptr) << error_buf;
    }
};

/* What the first instance has when the second is linked, not what it started
   with, and what each changes, the other sees */
TEST_F(LinkedTest, each_kind_of_import)
{
    result_of(inst, "next");
    result_of(inst, "next");
    wasm_module_inst_t second = link("linked_second");
    ASSERT_NE(second, nullptr) << error_buf;
    for (const char *func :
         { "global", "function", "function_of_table", "set_global", "grow" })
        EXPECT_EQ(result_of(second, func), 7u) << func;
    EXPECT_EQ(result_of(inst, "next"), 8u);
    EXPECT_EQ(result_of(inst, "call1"), 7u);
    EXPECT_EQ(result_of(inst, "load"), 7u);
}

/* An import that a registered module gives is linked, and one that no module
   gives is not */
TEST_F(LinkedTest, import_descriptors)
{
    wasm_import_t import;
    wasm_module_t second = load("linked_second");

    ASSERT_NE(second, nullptr) << error_buf;
    ASSERT_EQ(wasm_runtime_get_import_count(second), 5);
    for (int32_t i = 0; i < 5; i++) {
        wasm_runtime_get_import_type(second, i, &import);
        EXPECT_TRUE(import.linked)
            << std::string(import.name.bytes, import.name.size);
    }
    const std::vector<std::pair<uint8_t, Bytes>> imports = {
        { KIND_TABLE, { 0x70, 0x00, 0x01 } },
        { KIND_MEMORY, { 0x00, 0x01 } },
    };
    for (const auto &[kind, type] : imports) {
        Bytes m = importer("no_module", kind, type);
        wasm_module_t loaded = load("unlinked", m.data(), (uint32_t)m.size());
        ASSERT_NE(loaded, nullptr) << error_buf;
        wasm_runtime_get_import_type(loaded, 0, &import);
        EXPECT_FALSE(import.linked) << (int)kind;
        EXPECT_TRUE(wasm_runtime_unload_registered_module(loaded));
    }
}

/* The first instance still calls a function of the second */
TEST_F(LinkedTest, the_host_frees_an_instance)
{
    wasm_module_inst_t second = link("linked_second");
    ASSERT_NE(second, nullptr) << error_buf;
    wasm_runtime_deinstantiate(second);
    EXPECT_EQ(result_of(inst, "call1"), 7u);
}

/* The instances that the host links to the first share the one that the
   runtime makes, and it does not go with them */
TEST_F(LinkedTest, instance_made_by_the_runtime)
{
    ASSERT_NE(link("linked_second"), nullptr) << error_buf;
    wasm_module_inst_t third = link("linked_third");
    ASSERT_NE(third, nullptr) << error_buf;
    EXPECT_EQ(result_of(third, "function"), 7u);
    EXPECT_EQ(result_of(third, "next"), 6u);
    wasm_runtime_deinstantiate(third);
    EXPECT_EQ(result_of(inst, "call2"), 7u);

    uint8_t *file;
    uint32_t size;
    ASSERT_TRUE(read_module(Wasm_Module_Bytecode, wasm_name_of("linked_third"),
                            &file, &size));
    wasm_module_inst_t fourth = link("linked_fourth", file, size);
    wasm_runtime_free(file);
    ASSERT_NE(fourth, nullptr) << error_buf;
    EXPECT_EQ(result_of(fourth, "next"), 8u);
}

/* Only the first instance can be given to link others to */
TEST_F(LinkedTest, to_an_instance_that_is_not_the_first)
{
    wasm_module_inst_t second = link("linked_second");
    struct InstantiationArgs2 *args;

    ASSERT_NE(second, nullptr) << error_buf;
    ASSERT_TRUE(wasm_runtime_instantiation_args_create(&args));
    EXPECT_FALSE(wasm_runtime_instantiation_args_set_linked_inst(args, second));
    EXPECT_TRUE(wasm_runtime_instantiation_args_set_linked_inst(args, inst));
    wasm_runtime_instantiation_args_destroy(args);
}

/* freed_insts has the count of the instances freed */
class FreedInstsTest : public LinkedTest
{
  protected:
    void SetUp() override
    {
        LinkedTest::SetUp();
        key = wasm_runtime_create_context_key(count_freed_inst);
        ASSERT_NE(key, nullptr);
        freed_insts = 0;
    }

    void TearDown() override
    {
        if (key)
            wasm_runtime_destroy_context_key(key);
        LinkedTest::TearDown();
    }

    void free_first()
    {
        wasm_runtime_destroy_exec_env(exec_env);
        exec_env = nullptr;
        wasm_runtime_deinstantiate(inst);
        inst = nullptr;
    }

  private:
    void *key = nullptr;
};

/* The first instance frees them all, each once */
TEST_F(FreedInstsTest, the_first_frees_all)
{
    wasm_module_inst_t second = link("linked_second");
    ASSERT_NE(second, nullptr) << error_buf;
    ASSERT_NE(link("linked_third"), nullptr) << error_buf;
    wasm_runtime_deinstantiate(second);
    EXPECT_EQ(freed_insts, 0u);
    free_first();
    /* the first one, the second, the third and linked_lib.wat */
    EXPECT_EQ(freed_insts, 4u);
}

/* What an instance wrote to another before its instantiation failed stays */
TEST_F(LinkedTest, function_of_a_failed_instance)
{
    link_failure("linked_bad_segment", "out of bounds table access");
    EXPECT_EQ(result_of(inst, "call1"), 7u);
    /* the next one is linked as if it had not been there */
    wasm_module_inst_t second = link("linked_second");
    ASSERT_NE(second, nullptr) << error_buf;
    EXPECT_EQ(result_of(second, "set_global"), 7u);
}

/* The start function runs after the segments */
TEST_F(LinkedTest, function_of_an_instance_whose_start_trapped)
{
    link_failure("linked_bad_start", "unreachable");
    EXPECT_EQ(result_of(inst, "call1"), 7u);
}

/* The elements are laid before the data */
TEST_F(LinkedTest, function_of_an_instance_whose_data_does_not_fit)
{
    link_failure("linked_bad_data", "out of bounds memory access");
    EXPECT_EQ(result_of(inst, "call1"), 7u);
}

TEST_F(LinkedTest, neither_the_elements_nor_the_data_fit)
{
    link_failure("linked_bad_both", "out of bounds table access");
}

/* An import does not take the instance that failed, but a new one */
TEST_F(LinkedTest, import_from_a_module_whose_instance_failed)
{
    link_failure("linked_bad_start", "unreachable");
    result_of(inst, "next");
    wasm_module_inst_t after = link("linked_after_bad");
    ASSERT_NE(after, nullptr) << error_buf;
    /* the start function of the new one ran */
    EXPECT_EQ(result_of(inst, "next"), 4u);
    EXPECT_EQ(result_of(after, "seven"), 7u);
}

/* The first instance keeps one that failed after its segments began, as they
   may have written to it, and no other */
TEST_F(FreedInstsTest, failed_instances_that_are_kept)
{
    link_failure("linked_bad_start", "unreachable");
    EXPECT_EQ(freed_insts, 0u);
    link_failure("linked_bad_data", "out of bounds memory access");
    EXPECT_EQ(freed_insts, 0u);
    /* its table has no definition, so it does not get to the segments */
    Bytes m = importer("no_module", KIND_TABLE, { 0x70, 0x00, 0x01 });
    EXPECT_EQ(link("unlinked", m.data(), (uint32_t)m.size()), nullptr);
    EXPECT_NE(strstr(error_buf, "instantiate failed"), nullptr) << error_buf;
    EXPECT_EQ(freed_insts, 1u);
    free_first();
    EXPECT_EQ(freed_insts, 4u);
}

static uint32_t freed_files;

static void
count_freed_file(uint8_t *buffer, uint32_t size)
{
    freed_files++;
    free_module(buffer, size);
}

/* The instances and the modules of a session can go before the runtime */
class UnloadTest : public LinkingTest
{
  protected:
    /* the runtime starts with an instance, which these tests do not use */
    void SetUp() override { start("linked_first"); }

    void unload(const char *name)
    {
        wasm_module_t named =
            wasm_runtime_find_module_registered(wasm_name_of(name));

        ASSERT_NE(named, nullptr) << name;
        EXPECT_TRUE(wasm_runtime_unload_registered_module(named)) << name;
        EXPECT_EQ(wasm_runtime_find_module_registered(wasm_name_of(name)),
                  nullptr)
            << name;
        /* it is not there any more */
        EXPECT_FALSE(wasm_runtime_unload_registered_module(named)) << name;
    }
};

TEST_F(UnloadTest, sessions_with_the_same_names)
{
    wasm_runtime_set_module_reader(read_module, count_freed_file);
    freed_files = 0;
    for (uint32_t session = 1; session <= 3; session++) {
        first = nullptr;
        first = link("linked_first");
        ASSERT_NE(first, nullptr) << error_buf;
        ASSERT_NE(link("linked_second"), nullptr) << error_buf;
        wasm_module_inst_t third = link("linked_third");
        ASSERT_NE(third, nullptr) << error_buf;
        EXPECT_EQ(result_of(third, "function"), 7u);
        EXPECT_EQ(link("linked_bad_segment"), nullptr);
        wasm_runtime_deinstantiate(first);
        /* those that import from a module go before it and after it */
        for (const char *name : { "linked_second", "linked_third", "linked_lib",
                                  "linked_first", "linked_bad_segment" })
            unload(name);
        /* only that of linked_lib.wat is not of the host */
        EXPECT_EQ(freed_files, session);
    }
}

/* The runtime loaded linked_lib.wat because linked_third.wat imports it, and
   keeps its name when that module goes */
TEST_F(UnloadTest, name_of_a_module_loaded_for_another)
{
    first = nullptr;
    first = link("linked_first");
    ASSERT_NE(first, nullptr) << error_buf;
    ASSERT_NE(link("linked_second"), nullptr) << error_buf;
    ASSERT_NE(link("linked_third"), nullptr) << error_buf;
    wasm_runtime_deinstantiate(first);
    for (const char *name : { "linked_third", "linked_second", "linked_first" })
        unload(name);
    free_files();

    wasm_module_t lib =
        wasm_runtime_find_module_registered(wasm_name_of("linked_lib"));
    ASSERT_NE(lib, nullptr);
    EXPECT_TRUE(wasm_name_is(wasm_runtime_get_module_name(lib), "linked_lib"));
}
