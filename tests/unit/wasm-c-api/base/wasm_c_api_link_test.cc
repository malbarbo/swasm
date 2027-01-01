/*
 * Copyright (C) 2026 Intel Corporation.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 * Changed by the authors of swasm from the file of WAMR
 */

/* Linking and identity: a global import linked at instantiation,
   wasm_global_same(), writing a function reference into a table with
   wasm_table_set(), and the memory of an instance, which the host grows. */

#include "c_api_test_fixture.h"
#include "module_bytes.h"

#include <functional>

namespace {

class WasmCApiLinkTest : public CApiTestBase
{
  protected:
    void SetUp() override
    {
        CApiTestBase::SetUp();
        simple.init(store, "simple");
    }

    void TearDown() override
    {
        simple_instance.reset();
        host.reset();
        simple.reset();
        CApiTestBase::TearDown();
    }

    /* Instantiate simple.wat, whose one import is a host function. */
    void instantiate_simple()
    {
        host.reset(new HostImport(store, 1, 1, host_double));
        ASSERT_TRUE(host->valid());
        ASSERT_NE(nullptr, simple.get());
        simple_instance.init(store, simple.get(), &host->as_vec());
        ASSERT_NE(nullptr, simple_instance.get());
    }

    FixtureModule simple;
    FixtureInstance simple_instance;
    std::unique_ptr<HostImport> host;
};

/* A global of `kind` holding `init`, in an extern vector that owns it. */
class GlobalImport
{
  public:
    GlobalImport(wasm_store_t *store, wasm_valkind_t kind, wasm_val_t init)
    {
        wasm_globaltype_t *type =
            wasm_globaltype_new(wasm_valtype_new(kind), WASM_CONST);
        if (!type)
            return;
        global_ = wasm_global_new(store, type, &init);
        wasm_globaltype_delete(type);
        if (global_) {
            list_[0] = wasm_global_as_extern(global_);
            wasm_extern_vec_new(&imports_, 1, list_);
        }
    }

    ~GlobalImport() { wasm_extern_vec_delete(&imports_); }

    GlobalImport(const GlobalImport &) = delete;
    GlobalImport &operator=(const GlobalImport &) = delete;

    const wasm_extern_vec_t &as_vec() const { return imports_; }
    bool valid() const { return global_ != nullptr; }

  private:
    wasm_global_t *global_ = nullptr;
    wasm_extern_t *list_[1] = { nullptr };
    wasm_extern_vec_t imports_ = { 0, nullptr, 0, 0, nullptr };
};

TEST_F(WasmCApiLinkTest, global_import_is_linked_by_value)
{
    FixtureModule module;
    module.init(store, "global_import");
    ASSERT_NE(nullptr, module.get());

    GlobalImport import(store, WASM_I32, val_i32(42));
    ASSERT_TRUE(import.valid());

    FixtureInstance instance;
    instance.init(store, module.get(), &import.as_vec());
    ASSERT_NE(nullptr, instance.get());

    wasm_func_t *read = wasm_extern_as_func(instance.export_by_name("read"));
    ASSERT_NE(nullptr, read);

    wasm_val_t result = { 0 };
    wasm_val_vec_t args = { 0, nullptr, 0, 0, nullptr };
    wasm_val_vec_t results = { 1, &result, 1, sizeof(wasm_val_t), nullptr };
    EXPECT_EQ(nullptr, wasm_func_call(read, &args, &results));
    EXPECT_EQ(WASM_I32, result.kind);
    EXPECT_EQ(42, result.of.i32);
}

/* (module
     (import "env" "g" (global $g (mut i32)))
     (global (export "fixed") i32 (i32.const 5))
     (func (export "read") (result i32) (global.get $g))) */
static Bytes
mutable_global_bytes()
{
    Bytes m = { 0x00, 'a', 's', 'm', 0x01, 0x00, 0x00, 0x00 };
    Bytes import = name("env"), exports = name("fixed");

    append(import, name("g"));
    append(import, { 0x03, 0x7f, 0x01 });
    append(exports, { 0x03, 0x01 });
    append(exports, name("read"));
    append(exports, { 0x00, 0x00 });
    append_section(m, 0x01, { 0x01, 0x60, 0x00, 0x01, 0x7f });
    append_section(m, 0x02, vec(1, import));
    append_section(m, 0x03, { 0x01, 0x00 });
    append_section(m, 0x06, { 0x01, 0x7f, 0x00, 0x41, 0x05, 0x0b });
    append_section(m, 0x07, vec(2, exports));
    append_section(m, 0x0a, vec(1, code_entry({ 0x00 }, { 0x23, 0x00 })));
    return m;
}

TEST_F(WasmCApiLinkTest, a_global_is_written_before_and_after_it_is_linked)
{
    FixtureModule module;
    module.init(store, mutable_global_bytes());
    ASSERT_NE(nullptr, module.get());

    wasm_globaltype_t *type =
        wasm_globaltype_new(wasm_valtype_new(WASM_I32), WASM_VAR);
    wasm_val_t value = val_i32(42), out = val_i32(0);
    wasm_global_t *global = wasm_global_new(store, type, &value);
    ASSERT_NE(nullptr, global);
    value = val_i32(43);
    wasm_global_set(global, &value);

    wasm_extern_t *externs[] = { wasm_global_as_extern(global) };
    wasm_extern_vec_t imports = { 1, externs, 1, sizeof(externs[0]), nullptr };
    FixtureInstance instance;
    instance.init(store, module.get(), &imports);
    ASSERT_NE(nullptr, instance.get());

    wasm_func_t *read = wasm_extern_as_func(instance.export_by_name("read"));
    wasm_val_vec_t args = { 0, nullptr, 0, 0, nullptr };
    wasm_val_vec_t results = { 1, &out, 1, sizeof(wasm_val_t), nullptr };
    EXPECT_EQ(nullptr, wasm_func_call(read, &args, &results));
    EXPECT_EQ(43, out.of.i32);

    value = val_i32(44);
    wasm_global_set(global, &value);
    EXPECT_EQ(nullptr, wasm_func_call(read, &args, &results));
    EXPECT_EQ(44, out.of.i32);

    /* one that the module says is constant is not written */
    wasm_global_t *fixed =
        wasm_extern_as_global(instance.export_by_name("fixed"));
    wasm_global_set(fixed, &value);
    wasm_global_get(fixed, &out);
    EXPECT_EQ(5, out.of.i32);

    instance.reset();
    wasm_global_delete(global);
    wasm_globaltype_delete(type);
}

/* (import "env" "grow" (func)) (memory (export "memory") 3 5)
   (func (export "last") (result i32) <body>) */
static Bytes
memory_bytes(const Bytes &body)
{
    Bytes m = { 0x00, 'a', 's', 'm', 0x01, 0x00, 0x00, 0x00 };
    Bytes import = name("env"), exports = name("memory");

    append(import, name("grow"));
    append(import, { 0x00, 0x00 });
    append(exports, { 0x02, 0x00 });
    append(exports, name("last"));
    append(exports, { 0x00, 0x01 });
    append_section(m, 0x01, { 0x02, 0x60, 0x00, 0x00, 0x60, 0x00, 0x01, 0x7f });
    append_section(m, 0x02, vec(1, import));
    append_section(m, 0x03, { 0x01, 0x01 });
    append_section(m, 0x05, { 0x01, 0x01, 0x03, 0x05 });
    append_section(m, 0x07, vec(2, exports));
    append_section(m, 0x0a, vec(1, code_entry({ 0x00 }, body)));
    return m;
}

static wasm_trap_t *
grow_by_two(void *env, const wasm_val_vec_t *, wasm_val_vec_t *)
{
    EXPECT_TRUE(wasm_memory_grow(*static_cast<wasm_memory_t **>(env), 2));
    return nullptr;
}

TEST_F(WasmCApiLinkTest, a_memory_has_the_pages_that_the_module_declares)
{
    /* call $grow, and the last byte of the fifth page */
    const Bytes body = { 0x10, 0x00, 0x41, 0xff, 0xff, 0x13, 0x2d, 0x00, 0x00 };
    /* and the same with a memory.grow of 0 before it */
    Bytes with_grow = { 0x41, 0x00, 0x40, 0x00, 0x1a };
    append(with_grow, body);

    for (const Bytes &code : { body, with_grow }) {
        FixtureModule module;
        module.init(store, memory_bytes(code));
        ASSERT_NE(nullptr, module.get());

        wasm_memory_t *memory = nullptr;
        wasm_functype_t *type = wasm_functype_new_0_0();
        wasm_func_t *grow =
            wasm_func_new_with_env(store, type, grow_by_two, &memory, nullptr);
        wasm_functype_delete(type);
        wasm_extern_t *externs[] = { wasm_func_as_extern(grow) };
        wasm_extern_vec_t imports = { 1, externs, 1, sizeof(externs[0]),
                                      nullptr };
        FixtureInstance instance;
        instance.init(store, module.get(), &imports);
        ASSERT_NE(nullptr, instance.get());
        memory = wasm_extern_as_memory(instance.export_by_name("memory"));

        EXPECT_EQ(3u, wasm_memory_size(memory));
        EXPECT_EQ(3u * MEMORY_PAGE_SIZE, wasm_memory_data_size(memory));
        wasm_memorytype_t *memory_type = wasm_memory_type(memory);
        EXPECT_EQ(3u, wasm_memorytype_limits(memory_type)->min);
        EXPECT_EQ(5u, wasm_memorytype_limits(memory_type)->max);
        wasm_memorytype_delete(memory_type);

        /* the code sees the pages that the host adds while it runs */
        wasm_val_t out = val_i32(-1);
        wasm_val_vec_t args = { 0, nullptr, 0, 0, nullptr };
        wasm_val_vec_t results = { 1, &out, 1, sizeof(wasm_val_t), nullptr };
        wasm_func_t *last =
            wasm_extern_as_func(instance.export_by_name("last"));
        wasm_trap_t *trap = wasm_func_call(last, &args, &results);
        EXPECT_EQ(nullptr, trap);
        wasm_trap_delete(trap);
        EXPECT_EQ(0, out.of.i32);
        EXPECT_EQ(5u, wasm_memory_size(memory));
        EXPECT_EQ(5u * MEMORY_PAGE_SIZE, wasm_memory_data_size(memory));

        instance.reset();
        wasm_func_delete(grow);
    }
}

TEST_F(WasmCApiLinkTest, global_import_of_another_type_is_refused)
{
    FixtureModule module;
    module.init(store, "global_import");
    ASSERT_NE(nullptr, module.get());

    /* The module imports an i32 global; an i64 one does not match. */
    GlobalImport import(store, WASM_I64, val_i64(42));
    ASSERT_TRUE(import.valid());

    FixtureInstance instance;
    instance.init(store, module.get(), &import.as_vec());
    EXPECT_EQ(nullptr, instance.get());
}

TEST_F(WasmCApiLinkTest, global_same_compares_identity)
{
    instantiate_simple();
    wasm_global_t *counter =
        wasm_extern_as_global(simple_instance.export_by_name("counter"));
    ASSERT_NE(nullptr, counter);

    EXPECT_TRUE(wasm_global_same(counter, counter));
    EXPECT_TRUE(wasm_global_same(nullptr, nullptr));
    EXPECT_FALSE(wasm_global_same(counter, nullptr));
    EXPECT_FALSE(wasm_global_same(nullptr, counter));
}

TEST_F(WasmCApiLinkTest, table_set_stores_a_function_reference)
{
    instantiate_simple();
    wasm_table_t *table =
        wasm_extern_as_table(simple_instance.export_by_name("table"));
    ASSERT_NE(nullptr, table);

    /* Slots 0 and 1 hold $placeholder and $add. */
    wasm_ref_t *add_ref = wasm_table_get(table, 1);
    ASSERT_NE(nullptr, add_ref);

    /* The table takes the reference it is given. */
    wasm_ref_t *add_ref_to_store = wasm_ref_copy(add_ref);
    ASSERT_NE(nullptr, add_ref_to_store);
    EXPECT_TRUE(wasm_table_set(table, 0, add_ref_to_store));

    wasm_ref_t *slot0 = wasm_table_get(table, 0);
    ASSERT_NE(nullptr, slot0);
    EXPECT_TRUE(wasm_ref_same(slot0, add_ref));
    wasm_ref_delete(slot0);
    wasm_ref_delete(add_ref);

    /* A null reference empties the slot. */
    EXPECT_TRUE(wasm_table_set(table, 0, nullptr));
    EXPECT_EQ(nullptr, wasm_table_get(table, 0));
}

static wasm_trap_t *
other_double(const wasm_val_vec_t *args, wasm_val_vec_t *results)
{
    return nullptr;
}

/* The index of a function means something only in its instance */
TEST_F(WasmCApiLinkTest, a_table_does_not_take_a_function_of_another_instance)
{
    instantiate_simple();
    FixtureInstance other;
    other.init(store, simple.get(), &host->as_vec());
    ASSERT_NE(nullptr, other.get());
    wasm_table_t *table =
        wasm_extern_as_table(simple_instance.export_by_name("table"));
    wasm_functype_t *type = wasm_functype_new_0_0();
    wasm_func_t *unlinked = wasm_func_new(store, type, other_double);
    wasm_functype_delete(type);

    for (wasm_func_t *func :
         { wasm_extern_as_func(other.export_by_name("add")), unlinked }) {
        wasm_ref_t *ref = wasm_func_as_ref(func);
        ASSERT_NE(nullptr, ref);
        EXPECT_FALSE(wasm_table_set(table, 0, ref));
        EXPECT_FALSE(wasm_table_grow(table, 1, ref));
        wasm_ref_delete(ref);
    }
    EXPECT_EQ(2u, wasm_table_size(table));
    wasm_func_delete(unlinked);
}

/* The functions of two instances differ, even at the same index */
TEST_F(WasmCApiLinkTest, functions_of_two_instances_differ)
{
    instantiate_simple();
    FixtureInstance other;
    other.init(store, simple.get(), &host->as_vec());
    ASSERT_NE(nullptr, other.get());

    wasm_func_t *add =
        wasm_extern_as_func(simple_instance.export_by_name("add"));
    wasm_func_t *other_add = wasm_extern_as_func(other.export_by_name("add"));
    ASSERT_NE(nullptr, add);
    ASSERT_NE(nullptr, other_add);
    EXPECT_TRUE(wasm_func_same(add, add));
    EXPECT_FALSE(wasm_func_same(add, other_add));

    wasm_ref_t *ref = wasm_func_as_ref(add);
    wasm_ref_t *other_ref = wasm_func_as_ref(other_add);
    EXPECT_TRUE(wasm_ref_same(ref, ref));
    EXPECT_FALSE(wasm_ref_same(ref, other_ref));
    wasm_ref_delete(ref);
    wasm_ref_delete(other_ref);
}

/* A host function is the same before and after it is linked, whatever the
   number of instances that import it, and differs from another one */
TEST_F(WasmCApiLinkTest, identity_of_host_objects)
{
    wasm_functype_t *type =
        wasm_functype_new_1_1(wasm_valtype_new_i32(), wasm_valtype_new_i32());
    wasm_func_t *func = wasm_func_new(store, type, host_double);
    wasm_func_t *other = wasm_func_new(store, type, other_double);
    wasm_functype_delete(type);
    EXPECT_TRUE(wasm_func_same(func, func));
    EXPECT_FALSE(wasm_func_same(func, other));

    wasm_extern_t *list[1] = { wasm_func_as_extern(func) };
    wasm_extern_vec_t imports;
    wasm_extern_vec_new(&imports, 1, list);
    wasm_func_t *copy = wasm_func_copy(func);
    {
        FixtureInstance first, second;
        first.init(store, simple.get(), &imports);
        ASSERT_NE(nullptr, first.get());
        wasm_func_t *linked = wasm_func_copy(func);
        second.init(store, simple.get(), &imports);
        ASSERT_NE(nullptr, second.get());
        EXPECT_TRUE(wasm_func_same(copy, func));
        EXPECT_TRUE(wasm_func_same(linked, func));
        EXPECT_FALSE(wasm_func_same(other, func));
        wasm_func_delete(linked);
    }
    wasm_func_delete(copy);
    wasm_func_delete(other);
    wasm_extern_vec_delete(&imports);

    wasm_globaltype_t *global_type =
        wasm_globaltype_new(wasm_valtype_new_i32(), WASM_CONST);
    wasm_val_t one = val_i32(1), two = val_i32(2);
    wasm_global_t *global = wasm_global_new(store, global_type, &one);
    wasm_global_t *other_global = wasm_global_new(store, global_type, &two);
    wasm_globaltype_delete(global_type);
    EXPECT_TRUE(wasm_global_same(global, global));
    EXPECT_FALSE(wasm_global_same(global, other_global));
    wasm_global_delete(global);
    wasm_global_delete(other_global);
}

static int host_start_count;

static wasm_trap_t *
host_start(const wasm_val_vec_t *args, wasm_val_vec_t *results)
{
    host_start_count++;
    return nullptr;
}

/* The host functions are linked before the start function runs */
TEST_F(WasmCApiLinkTest, start_function_uses_the_host)
{
    for (const char *name : { "host_start", "start_calls_host" }) {
        FixtureModule module;
        FixtureInstance instance;
        HostImport import(store, 0, 0, host_start);

        module.init(store, name);
        ASSERT_NE(nullptr, module.get()) << name;
        host_start_count = 0;
        instance.init(store, module.get(), &import.as_vec());
        EXPECT_NE(nullptr, instance.get()) << name;
        EXPECT_EQ(1, host_start_count) << name;
    }
}

/* What a function of the host does when it is called */
struct OnCall {
    std::function<wasm_trap_t *()> run;
};

static wasm_trap_t *
on_call(void *env, const wasm_val_vec_t *, wasm_val_vec_t *)
{
    return static_cast<OnCall *>(env)->run();
}

/* The imports of start_with_imports.wat, which the start function may delete */
class WasmCApiStartTest : public WasmCApiLinkTest
{
  protected:
    void SetUp() override
    {
        WasmCApiLinkTest::SetUp();
        instantiate_simple();
        module.init(store, "start_with_imports");
        ASSERT_NE(nullptr, module.get());

        wasm_functype_t *type = wasm_functype_new_0_0();
        func =
            wasm_func_new_with_env(store, type, on_call, &host_call, nullptr);
        wasm_functype_delete(type);
        imports = { wasm_func_as_extern(func),
                    wasm_extern_copy(simple_instance.export_by_name("memory")),
                    wasm_extern_copy(simple_instance.export_by_name("table")),
                    wasm_extern_new_empty(store, WASM_EXTERN_FUNC) };
        for (wasm_extern_t *import : imports)
            ASSERT_NE(nullptr, import);
    }

    void TearDown() override
    {
        delete_imports();
        instance.reset();
        module.reset();
        WasmCApiLinkTest::TearDown();
    }

    void delete_imports()
    {
        for (wasm_extern_t *import : imports)
            wasm_extern_delete(import);
        imports.clear();
    }

    void expect_call_works(const FixtureInstance &of)
    {
        wasm_val_vec_t none = { 0, nullptr, 0, 0, nullptr };
        int calls = 0;

        host_call.run = [&]() -> wasm_trap_t * {
            calls++;
            return nullptr;
        };
        EXPECT_EQ(nullptr,
                  wasm_func_call(wasm_extern_as_func(of.export_by_name("call")),
                                 &none, &none));
        EXPECT_EQ(1, calls);
    }

    FixtureModule module;
    FixtureInstance instance;
    OnCall host_call;
    wasm_func_t *func = nullptr;
    std::vector<wasm_extern_t *> imports;
};

TEST_F(WasmCApiStartTest, a_start_function_that_deletes_the_imports)
{
    host_call.run = [&]() -> wasm_trap_t * {
        delete_imports();
        return nullptr;
    };
    instance.init(store, module, imports);
    ASSERT_NE(nullptr, instance.get());
    EXPECT_TRUE(imports.empty());
    expect_call_works(instance);
}

/* Two instances wait for the same imports when one deletes them */
TEST_F(WasmCApiStartTest, a_start_function_that_makes_an_instance)
{
    FixtureInstance inner;
    int depth = 0;

    host_call.run = [&]() -> wasm_trap_t * {
        if (++depth == 1) {
            inner.init(store, module, imports);
            EXPECT_NE(nullptr, inner.get());
        }
        else {
            delete_imports();
        }
        return nullptr;
    };
    instance.init(store, module, imports);
    ASSERT_NE(nullptr, instance.get());
    ASSERT_NE(nullptr, inner.get());
    EXPECT_EQ(2, depth);
    expect_call_works(instance);
    expect_call_works(inner);
}

/* They serve for another instance, and may be deleted */
TEST_F(WasmCApiStartTest, the_imports_of_an_instance_that_fails)
{
    wasm_message_t message;
    wasm_name_new_from_string_nt(&message, "not now");
    host_call.run = [&] { return wasm_trap_new(store, &message); };
    instance.init(store, module, imports);
    EXPECT_EQ(nullptr, instance.get());
    wasm_byte_vec_delete(&message);

    host_call.run = []() -> wasm_trap_t * { return nullptr; };
    instance.init(store, module, imports);
    ASSERT_NE(nullptr, instance.get());
    wasm_val_vec_t none = { 0, nullptr, 0, 0, nullptr };
    EXPECT_EQ(nullptr, wasm_func_call(func, &none, &none));
}

TEST_F(WasmCApiStartTest, a_trap_with_no_message)
{
    wasm_trap_t *trap = wasm_trap_new(store, nullptr);
    ASSERT_NE(nullptr, trap);
    wasm_message_t message;
    wasm_trap_message(trap, &message);
    EXPECT_EQ(0u, message.size);
    wasm_trap_delete(trap);

    host_call.run = []() -> wasm_trap_t * { return nullptr; };
    instance.init(store, module, imports);
    ASSERT_NE(nullptr, instance.get());
    host_call.run = [&] { return wasm_trap_new(store, nullptr); };
    wasm_val_vec_t none = { 0, nullptr, 0, 0, nullptr };
    trap = wasm_func_call(wasm_extern_as_func(instance.export_by_name("call")),
                          &none, &none);
    ASSERT_NE(nullptr, trap);
    EXPECT_NE("", take_message(trap));
}

} // namespace
