/*
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#include "test_helper.h"
#include "gtest/gtest.h"

#include <functional>
#include <list>
#include <vector>

#include "failing_allocator.h"
#include "gc_export.h"
#include "loaded_module.h"
#include "module_bytes.h"
#include "name_text.h"

static void
host_seven(wasm_exec_env_t exec_env, uint64_t *args)
{
    *(int32_t *)args =
        *(int32_t *)wasm_runtime_get_function_attachment(exec_env);
}

static int32_t attached = 7;

static WASMImportValue
host_function()
{
    WASMImportValue value = {};

    value.kind = WASM_VALUE_FUNCTION;
    value.u.of_function.function = (void *)host_seven;
    value.u.of_function.attachment = &attached;
    return value;
}

static WASMImportValue
wasi()
{
    WASMImportValue value = {};

    value.kind = WASM_VALUE_WASI;
    return value;
}

static WASMImportValue
export_of(wasm_module_t module, const char *name)
{
    WASMImportValue value = {};

    value.kind = WASM_VALUE_EXPORT;
    value.u.of_export.module = module;
    value.u.of_export.name = wasm_name_of(name);
    return value;
}

/* An import that the runtime asked for */
struct Asked {
    uint32_t index;
    uint32_t count;
    std::string module;
    std::string name;
    int kind;
    bool has_type;

    bool operator==(const Asked &other) const
    {
        return index == other.index && count == other.count
               && module == other.module && name == other.name
               && kind == other.kind && has_type == other.has_type;
    }
};

class LinkByValueTest : public testing::Test
{
  protected:
    void SetUp() override
    {
        RuntimeInitArgs args = {};

        args.mem_alloc_type = Alloc_With_System_Allocator;
        ASSERT_TRUE(wasm_runtime_full_init(&args));
        lib = load("lib", { host_function() });
        ASSERT_NE(lib, nullptr) << error.text;
    }

    void TearDown() override
    {
        for (wasm_module_inst_t instance : instances)
            wasm_runtime_deinstantiate(instance);
        wasm_runtime_destroy();
    }

    static bool link(const WASMImportRequest *request, WASMImportValue *value,
                     void *data)
    {
        LinkByValueTest *test = (LinkByValueTest *)data;

        test->asked.push_back({ request->index, request->count,
                                text_of(request->module_name),
                                text_of(request->name), (int)request->kind,
                                request->func_type != nullptr });
        if (request->index >= test->values.size())
            return false;
        *value = test->values[request->index];
        return true;
    }

    /* Loads a module whose imports get the values, in their order. Those with
       none are refused. */
    wasm_module_t load(const Bytes &wasm, std::vector<WASMImportValue> given)
    {
        LoadArgs args = {};

        /* the runtime uses the bytes while the module is loaded */
        files.push_back(wasm);
        values = std::move(given);
        asked.clear();
        error = {};
        args.name = (char *)"";
        return wasm_runtime_load_linked(files.back().data(),
                                        (uint32_t)files.back().size(), &args,
                                        link, this, &error);
    }

    wasm_module_t load(const char *name, std::vector<WASMImportValue> given)
    {
        return load(LoadedModule::read(name), std::move(given));
    }

    wasm_module_t load_by_name(const char *name)
    {
        files.push_back(LoadedModule::read(name));
        error = {};
        return wasm_runtime_load(files.back().data(),
                                 (uint32_t)files.back().size(), &error);
    }

    wasm_module_inst_t instantiate(wasm_module_t module)
    {
        if (!module)
            return nullptr;
        wasm_module_inst_t instance =
            wasm_runtime_instantiate(module, 8192, 0, &error);
        if (instance)
            instances.push_front(instance);
        return instance;
    }

    static uint32_t call(wasm_module_inst_t instance, const char *name)
    {
        wasm_exec_env_t env = wasm_runtime_create_exec_env(instance, 8192);
        uint32_t result[1] = { 0 };

        EXPECT_TRUE(wasm_runtime_call_wasm(
            env, wasm_runtime_lookup_function(instance, wasm_name_of(name)), 0,
            result))
            << name << ": " << wasm_runtime_get_exception(instance);
        wasm_runtime_clear_exception(instance);
        wasm_runtime_destroy_exec_env(env);
        return result[0];
    }

    /* The values of again.wat and of user.wat, which `module` exports with a
       name that begins so */
    static std::vector<WASMImportValue> all_of(wasm_module_t module,
                                               const std::string &prefix)
    {
        static std::list<std::string> names;
        std::vector<WASMImportValue> all;

        for (const char *name : { "global", "table", "memory", "tag", "seven",
                                  "nine", "throw", "host" }) {
            names.push_back(prefix + " " + name);
            all.push_back(export_of(module, names.back().c_str()));
        }
        return all;
    }

    void check_user(wasm_module_inst_t user)
    {
        ASSERT_NE(user, nullptr) << error.text;
        for (const char *name :
             { "global", "table", "memory", "tag", "seven", "host" })
            EXPECT_EQ(call(user, name), 7u) << name;
        EXPECT_EQ(call(user, "nine"), 9u);
    }

    /* A module with one import, `m.x`, of the kind, after the type
       [i32] -> [i32] */
    static Bytes importer(int kind, const Bytes &type,
                          const std::string &module = "m",
                          const std::string &field = "x")
    {
        Bytes m = { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00 };
        Bytes import = { 0x01 };

        append_section(
            m, 0x01, { 0x02, 0x60, 0x01, 0x7f, 0x01, 0x7f, 0x60, 0x00, 0x00 });
        append(import, name(module));
        append(import, name(field));
        import.push_back((uint8_t)kind);
        append(import, type);
        append_section(m, 0x02, import);
        return m;
    }

    /* The module is refused with the error */
    void refused(const Bytes &wasm, std::vector<WASMImportValue> given,
                 WASMErrorKind kind, const char *text)
    {
        EXPECT_EQ(load(wasm, std::move(given)), nullptr);
        EXPECT_EQ(error.kind, kind) << error.text;
        EXPECT_STREQ(error.text + error.reason, text);
    }

    wasm_module_t lib = nullptr;
    WASMError error = {};
    std::vector<WASMImportValue> values;
    std::vector<Asked> asked;

  private:
    std::list<Bytes> files;
    std::list<wasm_module_inst_t> instances;
};

TEST_F(LinkByValueTest, imports_with_the_same_names_have_their_values)
{
    check_user(instantiate(load("user", all_of(lib, "lib"))));
}

/* And they can be of two modules */
TEST_F(LinkByValueTest, imports_with_the_same_names_from_two_modules)
{
    wasm_module_t other = load("lib", { host_function() });
    ASSERT_NE(other, nullptr) << error.text;
    std::vector<WASMImportValue> mixed = all_of(lib, "lib");
    /* the table and a function */
    mixed[1] = export_of(other, "lib table");
    mixed[5] = export_of(other, "lib nine");
    check_user(instantiate(load("user", mixed)));
}

TEST_F(LinkByValueTest, what_a_module_imports_and_exports_again)
{
    wasm_module_t again = load("again", all_of(lib, "lib"));
    ASSERT_NE(again, nullptr) << error.text;
    /* again through a second module */
    wasm_module_t third = load("again", all_of(again, "again"));
    ASSERT_NE(third, nullptr) << error.text;
    check_user(instantiate(load("user", all_of(third, "again"))));
}

/* The imports are of the instance that the host gives, as it is now */
TEST_F(LinkByValueTest, instances_linked_to_the_same_first)
{
    wasm_module_inst_t first = instantiate(lib);
    ASSERT_NE(first, nullptr) << error.text;
    wasm_global_inst_t global;
    ASSERT_TRUE(wasm_runtime_get_export_global_inst(
        first, wasm_name_of("lib global"), &global));
    *(int32_t *)global.global_data = 5;
    struct InstantiationArgs2 *args;
    ASSERT_TRUE(wasm_runtime_instantiation_args_create(&args));
    wasm_runtime_instantiation_args_set_default_stack_size(args, 8192);
    ASSERT_TRUE(wasm_runtime_instantiation_args_set_linked_inst(args, first));
    wasm_module_t module = load("user", all_of(lib, "lib"));
    ASSERT_NE(module, nullptr) << error.text;
    wasm_module_inst_t user =
        wasm_runtime_instantiate_ex2(module, args, &error);
    wasm_runtime_instantiation_args_destroy(args);
    ASSERT_NE(user, nullptr) << error.text;
    EXPECT_EQ(call(user, "global"), 5u);
}

TEST_F(LinkByValueTest, each_import_is_asked_for_once_and_in_order)
{
    ASSERT_NE(
        load("env", { export_of(lib, "lib table"), export_of(lib, "lib memory"),
                      export_of(lib, "lib global"), export_of(lib, "lib seven"),
                      export_of(lib, "lib nine") }),
        nullptr)
        << error.text;
    EXPECT_EQ(asked, (std::vector<Asked>{
                         { 0, 5, "spectest", "table", 1, false },
                         { 1, 5, "spectest", "memory", 2, false },
                         { 2, 5, "env", "x", 3, false },
                         { 3, 5, "", "", 0, true },
                         { 4, 5, "wasi_unstable", "x", 0, true },
                     }));
}

/* Nor does an import from `wasi_unstable` with a value of the host ask for the
   memory of WASI */
TEST_F(LinkByValueTest, no_name_of_a_module_has_a_meaning)
{
    wasm_module_inst_t env = instantiate(
        load("env", { export_of(lib, "lib table"), export_of(lib, "lib memory"),
                      export_of(lib, "lib global"), export_of(lib, "lib seven"),
                      host_function() }));
    ASSERT_NE(env, nullptr) << error.text;
    for (const char *name : { "table", "memory", "global", "seven", "nine" })
        EXPECT_EQ(call(env, name), 7u) << name;
}

TEST_F(LinkByValueTest, no_name_of_an_export_has_a_meaning)
{
    struct {
        bool by_value;
        uint32_t calls;
        bool has_last_page;
        uint64_t allocated;
    } cases[] = { { false, 2, false, 64 }, { true, 0, true, 0 } };

    for (const auto &c : cases) {
        wasm_module_inst_t names =
            instantiate(c.by_value ? load("names", {}) : load_by_name("names"));
        ASSERT_NE(names, nullptr) << error.text;
        EXPECT_EQ(call(names, "calls"), c.calls) << c.by_value;
        EXPECT_EQ(wasm_runtime_validate_app_addr(names, 70000, 1),
                  c.has_last_page)
            << c.by_value;
        wasm_runtime_clear_exception(names);
        EXPECT_EQ(wasm_runtime_module_malloc(names, 8, nullptr), c.allocated)
            << c.by_value;
    }
}

TEST_F(LinkByValueTest, functions_of_wasi)
{
    for (bool by_value : { false, true }) {
        wasm_module_inst_t instance = instantiate(
            by_value ? load("wasi", { wasi() }) : load_by_name("wasi"));
        ASSERT_NE(instance, nullptr) << error.text;
        EXPECT_EQ(call(instance, "yield"), 0u) << by_value;
        /* `_initialize` */
        EXPECT_EQ(call(instance, "calls"), by_value ? 0u : 1u);
    }
    EXPECT_EQ(load_by_name("wasi_start"), nullptr);
    EXPECT_NE(instantiate(load("wasi_start", { wasi() })), nullptr)
        << error.text;
}

TEST_F(LinkByValueTest, what_wasi_does_not_have)
{
    const char *preview1 = "wasi_snapshot_preview1";

    for (const auto &[module, field] :
         std::vector<std::pair<const char *, const char *>>{
             { preview1, "no_function" },
             { preview1, "" },
             /* by its names, it is `sched_yield` */
             { preview1, "_sched_yield" },
             { "m", "sched_yield" },
             /* the host has it, and WASI does not */
             { "env", "printf" } })
        refused(importer(0, { 0x00 }, module, field), { wasi() },
                WASM_ERROR_NO_IMPORT, "unknown import");
    refused(importer(0, { 0x00 }, preview1, "sched_yield"), { wasi() },
            WASM_ERROR_IMPORT_TYPE, "incompatible import type");
    refused(importer(3, { 0x7f, 0x00 }, preview1, "sched_yield"), { wasi() },
            WASM_ERROR_IMPORT_TYPE, "incompatible import type");
    /* it exports no memory */
    refused(importer(0, { 0x00 }, preview1, "proc_raise"), { wasi() },
            WASM_ERROR_INVALID,
            "a module with WASI apis must export memory by default");
}

TEST_F(LinkByValueTest, an_import_with_no_value)
{
    Bytes types[] = { { 0x00 },
                      { 0x70, 0x00, 0x00 },
                      { 0x00, 0x00 },
                      { 0x7f, 0x00 },
                      { 0x00, 0x01 } };

    for (int kind = 0; kind < 5; kind++) {
        refused(importer(kind, types[kind]), {}, WASM_ERROR_NO_IMPORT,
                "unknown import");
        EXPECT_EQ(asked.size(), 1u);
    }
    /* the ones after it are not asked for */
    EXPECT_EQ(load("user", { export_of(lib, "lib global") }), nullptr);
    EXPECT_EQ(error.kind, WASM_ERROR_NO_IMPORT);
    EXPECT_EQ(asked.size(), 2u);
}

TEST_F(LinkByValueTest, a_value_of_another_type)
{
    struct {
        int kind;
        Bytes type;
        const char *name;
    } cases[] = {
        { 0, { 0x00 }, "lib seven" },
        { 0, { 0x00 }, "lib host" },
        /* an externref, more elements, and fewer at most */
        { 1, { 0x6f, 0x01, 0x02, 0x04 }, "lib table" },
        { 1, { 0x70, 0x01, 0x03, 0x04 }, "lib table" },
        { 1, { 0x70, 0x01, 0x02, 0x03 }, "lib table" },
        { 2, { 0x01, 0x02, 0x02 }, "lib memory" },
        { 2, { 0x01, 0x01, 0x01 }, "lib memory" },
        { 3, { 0x7e, 0x01 }, "lib global" },
        { 3, { 0x7f, 0x00 }, "lib global" },
        { 4, { 0x00, 0x01 }, "lib tag" },
    };

    for (const auto &c : cases)
        refused(importer(c.kind, c.type), { export_of(lib, c.name) },
                WASM_ERROR_IMPORT_TYPE, "incompatible import type");
}

/* Whichever allocation of the load fails, the error is not that the types
   differ */
TEST_F(LinkByValueTest, no_memory_is_not_another_type)
{
    /* $a is [] -> [] and $b is [(ref null $a)] -> [] */
    const Bytes types = {
        0x02, 0x60, 0x00, 0x00, 0x60, 0x01, 0x63, 0x00, 0x00
    };
    Bytes first = { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00 };
    Bytes second = first;
    uint32_t refused = 0;
    bool failed = true;

    append_section(first, 0x01, types);
    append_section(first, 0x03, { 0x01, 0x01 });
    append_section(first, 0x07, { 0x01, 0x01, 'f', 0x00, 0x00 });
    append_section(first, 0x0a, { 0x01, 0x02, 0x00, 0x0b });
    append_section(second, 0x01, types);
    append_section(second, 0x02, { 0x01, 0x01, 'm', 0x01, 'f', 0x00, 0x01 });

    wasm_runtime_destroy();
    ASSERT_TRUE(failing_alloc_runtime_init());
    wasm_module_t exporter = load(first, {});
    ASSERT_NE(exporter, nullptr) << error.text;
    for (int n = 0; failed; n++) {
        wasm_module_t module = nullptr;

        failed = fails_allocation(
            n, [&] { module = load(second, { export_of(exporter, "f") }); });
        if (module)
            continue;
        refused++;
        EXPECT_EQ(error.kind, WASM_ERROR_NO_MEMORY) << n << ": " << error.text;
    }
    EXPECT_LT(0u, refused);
}

TEST_F(LinkByValueTest, a_value_of_another_kind)
{
    Bytes types[] = { { 0x01 },
                      { 0x70, 0x00, 0x00 },
                      { 0x00, 0x00 },
                      { 0x7f, 0x01 },
                      { 0x00, 0x01 } };
    const char *exports[] = { "lib throw", "lib table", "lib memory",
                              "lib global", "lib tag" };

    for (int kind = 0; kind < 5; kind++) {
        for (const char *name : exports)
            if (name != exports[kind])
                refused(importer(kind, types[kind]), { export_of(lib, name) },
                        WASM_ERROR_IMPORT_TYPE, "incompatible import type");
        refused(importer(kind, types[kind]), { export_of(lib, "no_export") },
                WASM_ERROR_IMPORT_TYPE, "incompatible import type");
        if (kind != 0)
            refused(importer(kind, types[kind]), { host_function() },
                    WASM_ERROR_IMPORT_TYPE, "incompatible import type");
    }
}

/* A module that was linked by name has an import that nothing gives */
TEST_F(LinkByValueTest, an_export_that_is_an_import_with_no_value)
{
    wasm_module_t unlinked = load_by_name("again");
    ASSERT_NE(unlinked, nullptr) << error.text;
    refused(importer(0, { 0x01 }), { export_of(unlinked, "again throw") },
            WASM_ERROR_NO_IMPORT, "unknown import");
    refused(importer(1, { 0x70, 0x00, 0x00 }),
            { export_of(unlinked, "again table") }, WASM_ERROR_NO_IMPORT,
            "unknown import");
}

TEST_F(LinkByValueTest, arguments_that_are_refused)
{
    LoadArgs args = {};
    Bytes wasm = LoadedModule::read("names");

    args.name = (char *)"";
    EXPECT_EQ(wasm_runtime_load_linked(wasm.data(), (uint32_t)wasm.size(),
                                       &args, nullptr, nullptr, &error),
              nullptr);
    EXPECT_STREQ(error.text + error.reason,
                 "no function to link the imports with");
    args.no_resolve = true;
    EXPECT_EQ(wasm_runtime_load_linked(wasm.data(), (uint32_t)wasm.size(),
                                       &args, link, this, &error),
              nullptr);
    EXPECT_STREQ(error.text + error.reason,
                 "the imports can not be linked later");
    EXPECT_EQ(wasm_runtime_load_linked(wasm.data(), (uint32_t)wasm.size(),
                                       nullptr, link, this, &error),
              nullptr);
    EXPECT_EQ(error.kind, WASM_ERROR_INVALID);
}

static void
count_finalizer(const wasm_obj_t, void *count)
{
    ++*(int *)count;
}

static int finalized;

static void
watch(wasm_exec_env_t exec_env, uint64_t *args)
{
    wasm_obj_set_gc_finalizer(exec_env, *(wasm_obj_t *)args, count_finalizer,
                              &finalized);
}

/* An object lives for as long as the global has it, and no more, in the
   instance that imports the global too */
TEST_F(LinkByValueTest, the_object_of_a_global_of_another_module)
{
    wasm_module_t owner = load("object_owner", {});
    ASSERT_NE(owner, nullptr) << error.text;

    WASMImportValue watcher = host_function();
    watcher.u.of_function.function = (void *)watch;
    wasm_module_inst_t user = instantiate(
        load("object_user", { export_of(owner, "object"),
                              export_of(owner, "forget"), watcher }));
    ASSERT_NE(user, nullptr) << error.text;

    finalized = 0;
    call(user, "watch");
    call(user, "fill");
    EXPECT_EQ(finalized, 0);
    call(user, "forget");
    call(user, "fill");
    EXPECT_EQ(finalized, 1);
}
