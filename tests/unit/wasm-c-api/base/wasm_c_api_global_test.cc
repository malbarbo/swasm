/*
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/* The globals of the host, and those that an instance exports, given to the
   instances that import them. */

#include "c_api_test_fixture.h"
#include "module_bytes.h"

namespace {

enum class Start { nothing, traps, calls_host };

/* A module that imports the mutable global `env.g` of a type, `imports` times,
   and, if it starts with a call to the host, the function `env.f`:

     (export "g" (global 0))
     (func (export "read") (result t) (global.get <the last one>))
     (func (export "write") (param t) (global.set 0 (local.get 0)))
     (start <nothing, or>
       (global.set 0 (i32.const 99)) unreachable, or
       (call $f) (global.set 0 (i32.const 5))) */
static Bytes
importer_bytes(uint8_t type, Start start = Start::nothing, uint8_t imports = 1)
{
    Bytes m = { 0x00, 'a', 's', 'm', 0x01, 0x00, 0x00, 0x00 };
    Bytes global = name("env"), function = name("env"), all;
    Bytes exports = name("g"), code;
    uint8_t first = start == Start::calls_host ? 1 : 0;

    append(global, name("g"));
    append(global, { 0x03, type, 0x01 });
    append(all, global, imports);
    append(function, name("f"));
    append(function, { 0x00, 0x02 });
    append(all, function, first);

    append(exports, { 0x03, 0x00 });
    append(exports, name("read"));
    append(exports, { 0x00, first });
    append(exports, name("write"));
    append(exports, { 0x00, (uint8_t)(first + 1) });

    append(code, code_entry({ 0x00 }, { 0x23, (uint8_t)(imports - 1) }));
    append(code, code_entry({ 0x00 }, { 0x20, 0x00, 0x24, 0x00 }));
    if (start == Start::traps)
        append(code,
               code_entry({ 0x00 }, { 0x41, 0xe3, 0x00, 0x24, 0x00, 0x00 }));
    else if (start == Start::calls_host)
        append(code,
               code_entry({ 0x00 }, { 0x10, 0x00, 0x41, 0x05, 0x24, 0x00 }));
    else
        append(code, code_entry({ 0x00 }, {}));

    append_section(m, 0x01,
                   { 3, 0x60, 0, 1, type, 0x60, 1, type, 0, 0x60, 0, 0 });
    append_section(m, 0x02, vec(imports + first, all));
    append_section(m, 0x03, { 0x03, 0x00, 0x01, 0x02 });
    append_section(m, 0x07, vec(3, exports));
    append_section(m, 0x08, { (uint8_t)(first + 2) });
    append_section(m, 0x0a, vec(3, code));
    return m;
}

/* (global (export "other") (mut i32) (i32.const 4))
   (global (export "g") (mut i32) (i32.const 3)) */
static Bytes
owner_bytes()
{
    Bytes m = { 0x00, 'a', 's', 'm', 0x01, 0x00, 0x00, 0x00 };
    Bytes exports = name("other");

    append(exports, { 0x03, 0x00 });
    append(exports, name("g"));
    append(exports, { 0x03, 0x01 });
    append_section(
        m, 0x06,
        { 0x02, 0x7f, 0x01, 0x41, 0x04, 0x0b, 0x7f, 0x01, 0x41, 0x03, 0x0b });
    append_section(m, 0x07, vec(2, exports));
    return m;
}

/* A value of the kind, with bits in each half of one of 64 */
static wasm_val_t
value_of(wasm_valkind_t kind, int n)
{
    switch (kind) {
        case WASM_I32:
            return val_i32(n);
        case WASM_I64:
            return val_i64(((int64_t)n << 40) + n);
        case WASM_F32:
            return val_f32(n + 0.5f);
        default:
            return val_f64(n + 0.1);
    }
}

static void
expect_value(const wasm_val_t &value, wasm_valkind_t kind, int n)
{
    wasm_val_t expected = value_of(kind, n);

    ASSERT_EQ(kind, value.kind);
    switch (kind) {
        case WASM_I32:
            EXPECT_EQ(expected.of.i32, value.of.i32);
            break;
        case WASM_I64:
            EXPECT_EQ(expected.of.i64, value.of.i64);
            break;
        case WASM_F32:
            EXPECT_EQ(expected.of.f32, value.of.f32);
            break;
        default:
            EXPECT_EQ(expected.of.f64, value.of.f64);
    }
}

static wasm_val_t
get(const wasm_global_t *global)
{
    wasm_val_t out = val_i32(-1);

    wasm_global_get(global, &out);
    return out;
}

static void
set(wasm_global_t *global, wasm_val_t value)
{
    wasm_global_set(global, &value);
}

class WasmCApiGlobalTest : public CApiTestBase
{
  protected:
    wasm_global_t *make(wasm_val_t value, wasm_mutability_t mutability)
    {
        return make(value.kind, value, mutability);
    }

    wasm_global_t *make(wasm_valkind_t kind, wasm_val_t value,
                        wasm_mutability_t mutability)
    {
        wasm_globaltype_t *type =
            wasm_globaltype_new(wasm_valtype_new(kind), mutability);
        wasm_global_t *global = wasm_global_new(store, type, &value);

        wasm_globaltype_delete(type);
        return global;
    }

    static void instantiate(FixtureInstance &instance, wasm_store_t *store,
                            const FixtureModule &module,
                            std::vector<wasm_extern_t *> imports)
    {
        wasm_extern_vec_t given = { imports.size(), imports.data(),
                                    imports.size(), sizeof(wasm_extern_t *),
                                    nullptr };

        instance.init(store, module.get(), &given);
    }

    static wasm_val_t read(const FixtureInstance &instance)
    {
        wasm_val_t out = val_i32(-1);
        wasm_val_vec_t args = { 0, nullptr, 0, 0, nullptr };
        wasm_val_vec_t results = { 1, &out, 1, sizeof(out), nullptr };

        EXPECT_EQ(nullptr, wasm_func_call(wasm_extern_as_func(
                                              instance.export_by_name("read")),
                                          &args, &results));
        return out;
    }

    static void write(const FixtureInstance &instance, wasm_val_t value)
    {
        wasm_val_vec_t args = { 1, &value, 1, sizeof(value), nullptr };
        wasm_val_vec_t results = { 0, nullptr, 0, 0, nullptr };

        EXPECT_EQ(nullptr, wasm_func_call(wasm_extern_as_func(
                                              instance.export_by_name("write")),
                                          &args, &results));
    }

    static wasm_global_t *global_of(const FixtureInstance &instance,
                                    const char *name = "g")
    {
        return wasm_extern_as_global(instance.export_by_name(name));
    }
};

/* The binary type of each kind that a global of the host may have */
static const struct {
    uint8_t type;
    wasm_valkind_t kind;
} kinds[] = { { 0x7f, WASM_I32 },
              { 0x7e, WASM_I64 },
              { 0x7d, WASM_F32 },
              { 0x7c, WASM_F64 } };

TEST_F(WasmCApiGlobalTest, all_that_have_a_global_of_the_host_share_its_value)
{
    for (auto [type, kind] : kinds) {
        FixtureModule module;
        module.init(store, importer_bytes(type));
        ASSERT_NE(nullptr, module.get());
        wasm_global_t *global = make(value_of(kind, 1), WASM_VAR);
        wasm_global_t *copy = wasm_global_copy(global);
        FixtureInstance a, b;

        instantiate(a, store, module, { wasm_global_as_extern(global) });
        expect_value(read(a), kind, 1);
        write(a, value_of(kind, 99));
        instantiate(b, store, module, { wasm_global_as_extern(global) });
        expect_value(read(b), kind, 99);
        expect_value(get(global), kind, 99);

        set(global, value_of(kind, 5));
        expect_value(read(a), kind, 5);
        expect_value(read(b), kind, 5);
        expect_value(get(copy), kind, 5);

        /* it lives while an instance has it */
        wasm_global_delete(global);
        write(b, value_of(kind, 6));
        expect_value(read(a), kind, 6);
        expect_value(get(copy), kind, 6);
        wasm_global_delete(copy);
        write(a, value_of(kind, 7));
        expect_value(read(b), kind, 7);
        expect_value(get(global_of(a)), kind, 7);
    }
}

TEST_F(WasmCApiGlobalTest,
       all_that_have_a_global_of_an_instance_share_its_value)
{
    FixtureModule owner_module, module;
    owner_module.init(store, owner_bytes());
    module.init(store, importer_bytes(0x7f));
    FixtureInstance owner, a, b;
    instantiate(owner, store, owner_module, {});
    ASSERT_NE(nullptr, owner.get());
    wasm_global_t *global = global_of(owner);

    set(global, val_i32(7));
    instantiate(a, store, module, { wasm_global_as_extern(global) });
    /* the import that `a` exports again is the same global */
    instantiate(b, store, module, { a.export_by_name("g") });
    expect_value(read(a), WASM_I32, 7);
    expect_value(read(b), WASM_I32, 7);

    write(b, val_i32(99));
    expect_value(read(a), WASM_I32, 99);
    expect_value(get(global), WASM_I32, 99);
    /* the handle is still of `owner` */
    set(global, val_i32(8));
    expect_value(get(global_of(owner)), WASM_I32, 8);
    expect_value(read(a), WASM_I32, 8);
    expect_value(read(b), WASM_I32, 8);
    expect_value(get(global_of(owner, "other")), WASM_I32, 4);

    EXPECT_TRUE(wasm_global_same(global, global_of(b)));
    EXPECT_FALSE(wasm_global_same(global, global_of(owner, "other")));
}

TEST_F(WasmCApiGlobalTest, a_global_given_to_two_imports_of_a_module)
{
    FixtureModule module;
    module.init(store, importer_bytes(0x7f, Start::nothing, 2));
    wasm_global_t *global = make(val_i32(1), WASM_VAR);
    FixtureInstance instance;

    instantiate(
        instance, store, module,
        { wasm_global_as_extern(global), wasm_global_as_extern(global) });
    ASSERT_NE(nullptr, instance.get());
    write(instance, val_i32(6));
    expect_value(read(instance), WASM_I32, 6);
    wasm_global_delete(global);
    write(instance, val_i32(7));
    expect_value(read(instance), WASM_I32, 7);
}

TEST_F(WasmCApiGlobalTest, the_same_global_and_its_refs)
{
    FixtureModule module;
    module.init(store, importer_bytes(0x7f));
    wasm_global_t *global = make(val_i32(1), WASM_VAR);
    wasm_global_t *other = make(val_i32(1), WASM_VAR);
    wasm_global_t *copy = wasm_global_copy(global);
    wasm_ref_t *ref = wasm_global_as_ref(global);
    FixtureInstance instance;

    EXPECT_TRUE(wasm_global_same(global, copy));
    EXPECT_FALSE(wasm_global_same(global, other));
    instantiate(instance, store, module, { wasm_global_as_extern(global) });
    ASSERT_NE(nullptr, instance.get());
    wasm_global_t *import = global_of(instance);
    EXPECT_TRUE(wasm_global_same(global, import));
    EXPECT_FALSE(wasm_global_same(other, import));

    /* a ref is of the same global, and keeps it */
    wasm_ref_t *ref_of_import = wasm_global_as_ref(import);
    wasm_ref_t *ref_of_other = wasm_global_as_ref(other);
    wasm_ref_t *ref_copy = wasm_ref_copy(ref);
    EXPECT_TRUE(wasm_ref_same(ref, ref_of_import));
    EXPECT_TRUE(wasm_ref_same(ref, ref_copy));
    EXPECT_FALSE(wasm_ref_same(ref, ref_of_other));
    wasm_global_delete(global);
    wasm_global_delete(copy);
    wasm_ref_delete(ref);

    wasm_global_t *again = wasm_ref_as_global(ref_copy);
    wasm_global_t *import_again = wasm_ref_as_global(ref_of_import);
    ASSERT_NE(nullptr, again);
    ASSERT_NE(nullptr, import_again);
    EXPECT_TRUE(wasm_global_same(again, import_again));
    wasm_globaltype_t *type = wasm_global_type(again);
    EXPECT_EQ(WASM_I32, wasm_valtype_kind(wasm_globaltype_content(type)));
    EXPECT_EQ(WASM_VAR, wasm_globaltype_mutability(type));
    wasm_globaltype_delete(type);
    set(again, val_i32(11));
    expect_value(read(instance), WASM_I32, 11);
    expect_value(get(import_again), WASM_I32, 11);

    wasm_global_delete(again);
    wasm_global_delete(import_again);
    wasm_global_delete(other);
    wasm_ref_delete(ref_copy);
    wasm_ref_delete(ref_of_import);
    wasm_ref_delete(ref_of_other);
}

/* The value of a global of an instance ends with its store, and that of one of
   the host does not */
TEST_F(WasmCApiGlobalTest, a_global_of_another_store)
{
    FixtureModule owner_module, module;
    wasm_store_t *other = wasm_store_new(engine);
    ASSERT_NE(nullptr, other);
    owner_module.init(store, owner_bytes());
    module.init(other, importer_bytes(0x7f));
    FixtureInstance owner, instance;
    instantiate(owner, store, owner_module, {});
    wasm_global_t *global = make(val_i32(1), WASM_VAR);

    instantiate(instance, other, module, { owner.export_by_name("g") });
    EXPECT_EQ(nullptr, instance.get());
    instantiate(instance, other, module, { wasm_global_as_extern(global) });
    ASSERT_NE(nullptr, instance.get());

    /* two handles are compared and deleted after their instance */
    wasm_global_t *of_owner = wasm_global_copy(global_of(owner));
    wasm_global_t *of_owner_too = wasm_global_copy(global_of(owner));
    wasm_global_delete(global);
    owner.reset();
    owner_module.reset();
    wasm_store_delete(store);
    store = nullptr;
    EXPECT_TRUE(wasm_global_same(of_owner, of_owner_too));
    wasm_global_delete(of_owner);
    wasm_global_delete(of_owner_too);
    write(instance, val_i32(3));
    expect_value(read(instance), WASM_I32, 3);

    instance.reset();
    module.reset();
    wasm_store_delete(other);
}

/* What the instance wrote stays, as the specification says */
TEST_F(WasmCApiGlobalTest, a_start_function_that_writes_and_fails)
{
    FixtureModule module;
    module.init(store, importer_bytes(0x7f, Start::traps));
    wasm_global_t *global = make(val_i32(1), WASM_VAR);
    FixtureInstance instance;

    instantiate(instance, store, module, { wasm_global_as_extern(global) });
    EXPECT_EQ(nullptr, instance.get());
    expect_value(get(global), WASM_I32, 99);
    wasm_global_delete(global);
}

static wasm_trap_t *
delete_global(void *env, const wasm_val_vec_t *, wasm_val_vec_t *)
{
    wasm_global_delete(static_cast<wasm_global_t *>(env));
    return nullptr;
}

TEST_F(WasmCApiGlobalTest, a_start_function_that_deletes_the_global)
{
    FixtureModule module;
    module.init(store, importer_bytes(0x7f, Start::calls_host));
    ASSERT_NE(nullptr, module.get());
    wasm_global_t *global = make(val_i32(1), WASM_VAR);
    wasm_functype_t *type = wasm_functype_new_0_0();
    wasm_func_t *func =
        wasm_func_new_with_env(store, type, delete_global, global, nullptr);
    FixtureInstance instance;

    instantiate(instance, store, module,
                { wasm_global_as_extern(global), wasm_func_as_extern(func) });
    ASSERT_NE(nullptr, instance.get());
    expect_value(read(instance), WASM_I32, 5);
    wasm_functype_delete(type);
    wasm_func_delete(func);
}

TEST_F(WasmCApiGlobalTest, a_placeholder_for_an_import_with_no_value_is_refused)
{
    FixtureModule module;
    module.init(store, importer_bytes(0x7f));
    wasm_extern_t *placeholder =
        wasm_extern_new_empty(store, WASM_EXTERN_GLOBAL);
    FixtureInstance instance;

    instantiate(instance, store, module, { placeholder });
    EXPECT_EQ(nullptr, instance.get());
    wasm_extern_delete(placeholder);
}

TEST_F(WasmCApiGlobalTest, an_import_of_another_mutability_is_refused)
{
    FixtureModule constant, variable;
    constant.init(store, "global_import");
    variable.init(store, importer_bytes(0x7f));
    ASSERT_NE(nullptr, constant.get());
    ASSERT_NE(nullptr, variable.get());

    for (wasm_mutability_t mutability : { WASM_CONST, WASM_VAR }) {
        wasm_global_t *global = make(val_i32(1), mutability);
        FixtureInstance of_constant, of_variable;

        instantiate(of_constant, store, constant,
                    { wasm_global_as_extern(global) });
        EXPECT_EQ(mutability == WASM_CONST, of_constant.get() != nullptr);
        instantiate(of_variable, store, variable,
                    { wasm_global_as_extern(global) });
        EXPECT_EQ(mutability == WASM_VAR, of_variable.get() != nullptr);
        wasm_global_delete(global);
    }
}

TEST_F(WasmCApiGlobalTest, a_first_value_of_another_kind_is_refused)
{
    EXPECT_EQ(nullptr, make(WASM_I64, val_i32(1), WASM_VAR));
    EXPECT_EQ(nullptr, make(WASM_F32, val_i32(1), WASM_CONST));
}

} // namespace

TEST(WasmCApiGlobalAllocTest, each_allocation_that_fails)
{
    wasm_config_t config = failing_alloc_config();
    wasm_engine_t *engine = wasm_engine_new_with_config(&config);
    ASSERT_NE(nullptr, engine);
    wasm_store_t *store = wasm_store_new(engine);
    FixtureModule module;
    module.init(store, importer_bytes(0x7f));
    ASSERT_NE(nullptr, module.get());
    wasm_globaltype_t *type =
        wasm_globaltype_new(wasm_valtype_new(WASM_I32), WASM_VAR);
    wasm_val_t value = val_i32(1);
    bool failed = true;

    /* a global, its copy, its ref, and the global of it */
    for (int n = 0; failed; n++) {
        int64_t blocks = failing_alloc_live_blocks;
        wasm_global_t *global, *copy, *again;
        wasm_ref_t *ref;

        failed = fails_allocation(n, [&] {
            global = wasm_global_new(store, type, &value);
            copy = wasm_global_copy(global);
            ref = wasm_global_as_ref(copy);
            again = wasm_ref_as_global(ref);
        });
        EXPECT_EQ(failed, again == nullptr) << n;
        wasm_global_delete(global);
        wasm_global_delete(copy);
        wasm_global_delete(again);
        wasm_ref_delete(ref);
        EXPECT_EQ(blocks, failing_alloc_live_blocks) << n;
    }

    /* the instance, which leaves no count when it fails: the delete of the
       global frees its value */
    wasm_instance_t *instance = nullptr;
    for (int n = 0; !instance; n++) {
        int64_t blocks = failing_alloc_live_blocks;
        wasm_global_t *global = wasm_global_new(store, type, &value);
        wasm_extern_t *externs[] = { wasm_global_as_extern(global) };
        wasm_extern_vec_t imports = { 1, externs, 1, sizeof(externs[0]),
                                      nullptr };

        fails_allocation(n, [&] {
            instance =
                wasm_instance_new(store, module.get(), &imports, nullptr);
        });
        wasm_global_delete(global);
        if (!instance)
            EXPECT_EQ(blocks, failing_alloc_live_blocks) << n;
    }

    wasm_globaltype_delete(type);
    module.reset();
    wasm_store_delete(store);
    wasm_engine_delete(engine);
    EXPECT_EQ(0, failing_alloc_live_blocks);
}
