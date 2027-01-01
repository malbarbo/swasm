/*
 * Copyright (C) 2026 Intel Corporation.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/* Every kind of import, and every type of value, externref among them, that
   the C API passes between the host and a module */

#include "c_api_test_fixture.h"
#include "module_bytes.h"
#include "thread_manager.h"
#include "wasm_c_api_internal.h"

#include <cmath>

namespace {

const size_t sum_arity = 17;

wasm_val_t
val_ref(void *object)
{
    wasm_val_t val = { 0 };

    val.kind = WASM_EXTERNREF;
    val.of.ref = (wasm_ref_t *)object;
    return val;
}

wasm_functype_t *
functype(const std::vector<wasm_valkind_t> &params,
         const std::vector<wasm_valkind_t> &results)
{
    std::vector<wasm_valtype_t *> param_list, result_list;
    wasm_valtype_vec_t param_types, result_types;

    for (wasm_valkind_t kind : params)
        param_list.push_back(wasm_valtype_new(kind));
    for (wasm_valkind_t kind : results)
        result_list.push_back(wasm_valtype_new(kind));
    wasm_valtype_vec_new(&param_types, param_list.size(), param_list.data());
    wasm_valtype_vec_new(&result_types, result_list.size(), result_list.data());
    return wasm_functype_new(&param_types, &result_types);
}

/* What the host functions get as their env */
struct Host {
    int calls = 0;
    int finalized = 0;
    std::vector<wasm_val_t> args;
    const char *trap = nullptr;
    /* what to call, for its trap */
    const wasm_func_t *traps = nullptr;
    wasm_store_t *store = nullptr;
};

void
finalize(void *env)
{
    ((Host *)env)->finalized++;
}

/* Keeps the arguments and gives the last one back, or traps */
wasm_trap_t *
host_mix(void *env, const wasm_val_vec_t *args, wasm_val_vec_t *results)
{
    Host *host = (Host *)env;

    host->calls++;
    if (host->trap) {
        wasm_message_t message;
        wasm_name_new_from_string_nt(&message, host->trap);
        wasm_trap_t *trap = wasm_trap_new(host->store, &message);
        wasm_byte_vec_delete(&message);
        return trap;
    }
    if (host->traps) {
        wasm_val_t index[1] = { val_i32(100) }, results[1] = {};
        wasm_val_vec_t args_vec = { 1, index, 1, sizeof(wasm_val_t), nullptr };
        wasm_val_vec_t results_vec = { 1, results, 0, sizeof(wasm_val_t),
                                       nullptr };
        return wasm_func_call(host->traps, &args_vec, &results_vec);
    }
    host->args.assign(args->data, args->data + args->num_elems);
    results->data[0] = args->data[args->num_elems - 1];
    return nullptr;
}

/* Weighs each argument by its position, so that their order counts */
wasm_trap_t *
host_sum(const wasm_val_vec_t *args, wasm_val_vec_t *results)
{
    int64_t sum = 0;

    for (size_t i = 0; i < args->num_elems; i++)
        sum += args->data[i].of.i64 * (int64_t)(i + 1);
    results->data[0] = val_i64(sum);
    return nullptr;
}

/* The imports of every_kind.wat, in its order */
void
new_imports(wasm_store_t *store, Host *host, wasm_extern_vec_t *out)
{
    const wasm_limits_t memory_limits = { 1, 2 }, table_limits = { 3, 5 };
    std::vector<wasm_extern_t *> list;

    wasm_functype_t *type =
        functype({ WASM_I32, WASM_I64, WASM_F32, WASM_F64, WASM_EXTERNREF },
                 { WASM_EXTERNREF });
    list.push_back(wasm_func_as_extern(
        wasm_func_new_with_env(store, type, host_mix, host, finalize)));
    wasm_functype_delete(type);

    type = functype(std::vector<wasm_valkind_t>(sum_arity, WASM_I64),
                    { WASM_I64 });
    list.push_back(wasm_func_as_extern(wasm_func_new(store, type, host_sum)));
    wasm_functype_delete(type);

    list.push_back(new_global(store, val_i32(-3)));
    list.push_back(new_global(store, val_i64(-0x123456789)));
    list.push_back(new_global(store, val_f32(0.25f)));
    list.push_back(new_global(store, val_f64(-0.125)));

    wasm_memorytype_t *memory_type = wasm_memorytype_new(&memory_limits);
    list.push_back(wasm_memory_as_extern(wasm_memory_new(store, memory_type)));
    wasm_memorytype_delete(memory_type);

    wasm_tabletype_t *table_type =
        wasm_tabletype_new(wasm_valtype_new(WASM_FUNCREF), &table_limits);
    list.push_back(
        wasm_table_as_extern(wasm_table_new(store, table_type, nullptr)));
    wasm_tabletype_delete(table_type);

    wasm_extern_vec_new(out, list.size(), list.data());
}

class WasmCApiReferencesTest : public CApiTestBase
{
  protected:
    void SetUp() override
    {
        CApiTestBase::SetUp();
        module.init(store, "every_kind");
        ASSERT_NE(nullptr, module.get());
        host.store = store;
        new_imports(store, &host, &imports);
        instance.init(store, module.get(), &imports);
        ASSERT_NE(nullptr, instance.get());
    }

    void TearDown() override
    {
        instance.reset();
        wasm_extern_vec_delete(&imports);
        module.reset();
        CApiTestBase::TearDown();
    }

    /* Calls an export; its results go to results */
    wasm_trap_t *call(const char *name, std::vector<wasm_val_t> args,
                      size_t result_count)
    {
        wasm_func_t *func = wasm_extern_as_func(instance.export_by_name(name));
        results.assign(result_count, wasm_val_t{});
        wasm_val_vec_t args_vec = { args.size(), args.data(), args.size(),
                                    sizeof(wasm_val_t), nullptr };
        wasm_val_vec_t results_vec = { result_count, results.data(), 0,
                                       sizeof(wasm_val_t), nullptr };
        return wasm_func_call(func, &args_vec, &results_vec);
    }

    wasm_global_t *global(const char *name)
    {
        return wasm_extern_as_global(instance.export_by_name(name));
    }

    Host host;
    FixtureModule module;
    wasm_extern_vec_t imports = { 0, nullptr, 0, 0, nullptr };
    FixtureInstance instance;
    std::vector<wasm_val_t> results;
};

TEST_F(WasmCApiReferencesTest, imports_of_every_kind_are_reported)
{
    wasm_importtype_vec_t types;
    const wasm_externtype_t *type[8];
    const char *const names[8] = { "mix", "sum", "i32",    "i64",
                                   "f32", "f64", "memory", "table" };

    wasm_module_imports(module.get(), &types);
    ASSERT_EQ(8u, types.num_elems);
    for (size_t i = 0; i < 8; i++) {
        EXPECT_EQ("env", text(wasm_importtype_module(types.data[i])));
        EXPECT_EQ(names[i], text(wasm_importtype_name(types.data[i])));
        type[i] = wasm_importtype_type(types.data[i]);
        /* only the linker of natives links an import of a type */
        EXPECT_FALSE(wasm_importtype_is_linked(types.data[i]));
    }

    ASSERT_EQ(WASM_EXTERN_FUNC, wasm_externtype_kind(type[0]));
    const wasm_functype_t *mix = wasm_externtype_as_functype_const(type[0]);
    const wasm_valkind_t mix_params[] = { WASM_I32, WASM_I64, WASM_F32,
                                          WASM_F64, WASM_EXTERNREF };
    ASSERT_EQ(5u, wasm_functype_params(mix)->num_elems);
    for (size_t i = 0; i < 5; i++)
        EXPECT_EQ(mix_params[i],
                  wasm_valtype_kind(wasm_functype_params(mix)->data[i]));
    ASSERT_EQ(1u, wasm_functype_results(mix)->num_elems);
    EXPECT_EQ(WASM_EXTERNREF,
              wasm_valtype_kind(wasm_functype_results(mix)->data[0]));

    const wasm_valkind_t kinds[] = { WASM_I32, WASM_I64, WASM_F32, WASM_F64 };
    for (size_t i = 0; i < 4; i++) {
        ASSERT_EQ(WASM_EXTERN_GLOBAL, wasm_externtype_kind(type[2 + i]));
        const wasm_globaltype_t *global =
            wasm_externtype_as_globaltype_const(type[2 + i]);
        EXPECT_EQ(kinds[i], wasm_valtype_kind(wasm_globaltype_content(global)));
        EXPECT_EQ(WASM_CONST, wasm_globaltype_mutability(global));
    }

    ASSERT_EQ(WASM_EXTERN_MEMORY, wasm_externtype_kind(type[6]));
    const wasm_limits_t *limits =
        wasm_memorytype_limits(wasm_externtype_as_memorytype_const(type[6]));
    EXPECT_EQ(1u, limits->min);
    EXPECT_EQ(2u, limits->max);

    ASSERT_EQ(WASM_EXTERN_TABLE, wasm_externtype_kind(type[7]));
    const wasm_tabletype_t *table = wasm_externtype_as_tabletype_const(type[7]);
    EXPECT_EQ(WASM_FUNCREF, wasm_valtype_kind(wasm_tabletype_element(table)));
    EXPECT_EQ(3u, wasm_tabletype_limits(table)->min);
    EXPECT_EQ(5u, wasm_tabletype_limits(table)->max);

    wasm_importtype_vec_delete(&types);
}

TEST_F(WasmCApiReferencesTest, a_call_passes_every_type)
{
    int object;

    ASSERT_EQ(nullptr, call("mix",
                            { val_i32(-7), val_i64(0x123456789abcdef),
                              val_f32(1.25f), val_f64(-2.5), val_ref(&object) },
                            5));
    EXPECT_EQ(1, host.calls);
    ASSERT_EQ(5u, host.args.size());
    EXPECT_EQ(WASM_I32, host.args[0].kind);
    EXPECT_EQ(-7, host.args[0].of.i32);
    EXPECT_EQ(WASM_I64, host.args[1].kind);
    EXPECT_EQ(0x123456789abcdef, host.args[1].of.i64);
    EXPECT_EQ(WASM_F32, host.args[2].kind);
    EXPECT_EQ(1.25f, host.args[2].of.f32);
    EXPECT_EQ(WASM_F64, host.args[3].kind);
    EXPECT_EQ(-2.5, host.args[3].of.f64);
    EXPECT_EQ(WASM_EXTERNREF, host.args[4].kind);
    EXPECT_EQ((void *)&object, (void *)host.args[4].of.ref);

    EXPECT_EQ(WASM_EXTERNREF, results[0].kind);
    EXPECT_EQ((void *)&object, (void *)results[0].of.ref);
    EXPECT_EQ(WASM_F64, results[1].kind);
    EXPECT_EQ(-2.5, results[1].of.f64);
    EXPECT_EQ(WASM_F32, results[2].kind);
    EXPECT_EQ(1.25f, results[2].of.f32);
    EXPECT_EQ(WASM_I64, results[3].kind);
    EXPECT_EQ(0x123456789abcdef, results[3].of.i64);
    EXPECT_EQ(WASM_I32, results[4].kind);
    EXPECT_EQ(-7, results[4].of.i32);
}

/* More arguments than the buffers of the runtime hold */
TEST_F(WasmCApiReferencesTest, a_call_passes_seventeen_arguments)
{
    std::vector<wasm_val_t> args;
    int64_t sum = 0;

    for (int64_t i = 0; i < (int64_t)sum_arity; i++) {
        args.push_back(val_i64((i + 1) << 33));
        sum += ((i + 1) << 33) * (i + 1);
    }
    ASSERT_EQ(nullptr, call("sum", args, 1));
    EXPECT_EQ(WASM_I64, results[0].kind);
    EXPECT_EQ(sum, results[0].of.i64);
}

TEST_F(WasmCApiReferencesTest, a_trap_of_the_host_keeps_its_message)
{
    host.trap = "the host says no";
    wasm_trap_t *trap = call(
        "mix",
        { val_i32(0), val_i64(0), val_f32(0), val_f64(0), val_ref(nullptr) },
        5);
    ASSERT_NE(nullptr, trap);
    EXPECT_NE(std::string::npos, take_message(trap).find("the host says no"));

    /* and the instance can be called again */
    host.trap = nullptr;
    EXPECT_EQ(nullptr, call("mix",
                            { val_i32(5), val_i64(0), val_f32(0), val_f64(0),
                              val_ref(nullptr) },
                            5));
    EXPECT_EQ(5, results[4].of.i32);
    EXPECT_EQ(nullptr, results[0].of.ref);
}

/* A trap says what it is by its number, also after the host passes it on */
TEST_F(WasmCApiReferencesTest, a_trap_keeps_its_number)
{
    const std::vector<wasm_val_t> args = { val_i32(0), val_i64(0), val_f32(0),
                                           val_f64(0), val_ref(nullptr) };

    host.traps = wasm_extern_as_func(instance.export_by_name("object_at"));
    wasm_trap_t *trap = call("mix", args, 5);
    ASSERT_NE(nullptr, trap);
    EXPECT_EQ(WASM_EXCE_TABLE_OUT_OF_BOUNDS,
              wasm_runtime_get_exception_id(host.traps->inst_comm_rt));
    wasm_trap_delete(trap);

    host.traps = nullptr;
    host.trap = "out of bounds table access";
    trap = call("mix", args, 5);
    ASSERT_NE(nullptr, trap);
    EXPECT_EQ(WASM_EXCE_HOST,
              wasm_runtime_get_exception_id(instance.get()->inst_comm_rt));
    wasm_trap_delete(trap);
}

/* The code of a thread that was cancelled ends with no exception, and gives no
   results. Its trap has not the frames of the one before. */
TEST_F(WasmCApiReferencesTest, a_call_in_a_cancelled_thread_gives_a_trap)
{
    std::vector<wasm_val_t> args(sum_arity, val_i32(1));

    host.trap = "the host says no";
    wasm_trap_t *before = call(
        "mix",
        { val_i32(0), val_i64(0), val_f32(0), val_f64(0), val_ref(nullptr) },
        5);
    ASSERT_NE(nullptr, before);
    wasm_frame_t *frame = wasm_trap_origin(before);
    EXPECT_NE(nullptr, frame);
    wasm_frame_delete(frame);
    wasm_trap_delete(before);

    wasm_cluster_cancel_thread(
        wasm_runtime_get_exec_env_singleton(instance.get()->inst_comm_rt));
    wasm_trap_t *trap = call("sum", args, 1);
    ASSERT_NE(nullptr, trap);
    EXPECT_EQ(nullptr, wasm_trap_origin(trap));
    EXPECT_NE(std::string::npos,
              take_message(trap).find("the call ended before its results"));
}

TEST_F(WasmCApiReferencesTest, imported_globals_have_the_value_of_the_host)
{
    ASSERT_EQ(nullptr, call("imported_globals", {}, 4));
    EXPECT_EQ(-3, results[0].of.i32);
    EXPECT_EQ(-0x123456789, results[1].of.i64);
    EXPECT_EQ(0.25f, results[2].of.f32);
    EXPECT_EQ(-0.125, results[3].of.f64);
}

TEST_F(WasmCApiReferencesTest, globals_of_every_type_are_read_and_written)
{
    wasm_val_t value = { 0 };
    int object;

    wasm_global_get(global("long"), &value);
    EXPECT_EQ(WASM_I64, value.kind);
    EXPECT_EQ(0x1234567890, value.of.i64);
    value = val_i64(INT64_MIN);
    wasm_global_set(global("long"), &value);
    wasm_global_get(global("long"), &value);
    EXPECT_EQ(INT64_MIN, value.of.i64);

    wasm_global_get(global("single"), &value);
    EXPECT_EQ(WASM_F32, value.kind);
    EXPECT_EQ(1.5f, value.of.f32);
    value = val_f32(-8);
    wasm_global_set(global("single"), &value);
    wasm_global_get(global("single"), &value);
    EXPECT_EQ(-8, value.of.f32);

    wasm_global_get(global("double"), &value);
    EXPECT_EQ(WASM_F64, value.kind);
    EXPECT_EQ(2.5, value.of.f64);
    value = val_f64(1e300);
    wasm_global_set(global("double"), &value);
    wasm_global_get(global("double"), &value);
    EXPECT_EQ(1e300, value.of.f64);

    wasm_global_get(global("object"), &value);
    EXPECT_EQ(WASM_EXTERNREF, value.kind);
    EXPECT_EQ(nullptr, value.of.ref);
    value = val_ref(&object);
    wasm_global_set(global("object"), &value);
    value = val_ref(nullptr);
    wasm_global_get(global("object"), &value);
    EXPECT_EQ((void *)&object, (void *)value.of.ref);
}

TEST_F(WasmCApiReferencesTest, a_table_of_objects_grows_with_an_object)
{
    wasm_table_t *table =
        wasm_extern_as_table(instance.export_by_name("objects"));
    wasm_foreign_t *foreign = wasm_foreign_new(store);
    wasm_ref_t *object = wasm_foreign_as_ref(foreign);

    ASSERT_NE(nullptr, foreign);
    EXPECT_FALSE(wasm_table_grow(table, 3, object));
    EXPECT_TRUE(wasm_table_grow(table, 2, object));
    EXPECT_EQ(4u, wasm_table_size(table));
    EXPECT_EQ(nullptr, wasm_table_get(table, 1));
    EXPECT_EQ(object, wasm_table_get(table, 2));
    EXPECT_EQ(object, wasm_table_get(table, 3));

    /* a function is not an object */
    wasm_ref_t *function =
        wasm_func_as_ref(wasm_extern_as_func(instance.export_by_name("sum")));
    ASSERT_NE(nullptr, function);
    EXPECT_FALSE(wasm_table_grow(table, 0, function));
    wasm_ref_delete(function);
    wasm_ref_delete(object);
    wasm_foreign_delete(foreign);
}

/* (import "env" "t" (table 1 5 funcref)) (import "env" "t" (table 2 5
   funcref)), which the module neither exports nor grows */
TEST_F(WasmCApiReferencesTest, a_table_grows_that_the_module_only_imports)
{
    Bytes bytes = { 0x00, 'a', 's', 'm', 0x01, 0x00, 0x00, 0x00 }, tables;
    for (uint8_t size : { 1, 2 }) {
        append(tables, name("env"));
        append(tables, name("t"));
        append(tables, { 0x01, 0x70, 0x01, size, 0x05 });
    }
    append_section(bytes, 0x02, vec(2, tables));
    FixtureModule importer;
    importer.init(store, bytes);
    ASSERT_NE(nullptr, importer.get());

    const wasm_limits_t limits = { 1, 5 };
    wasm_tabletype_t *type =
        wasm_tabletype_new(wasm_valtype_new(WASM_FUNCREF), &limits);
    wasm_table_t *table[3];
    wasm_extern_t *externs[3];
    for (int i = 0; i < 3; i++) {
        table[i] = wasm_table_new(store, type, nullptr);
        externs[i] = wasm_table_as_extern(table[i]);
    }
    wasm_tabletype_delete(type);
    wasm_extern_vec_t imports = { 2, externs, 2, sizeof(externs[0]), nullptr };

    FixtureInstance user;
    user.init(store, importer.get(), &imports);
    ASSERT_NE(nullptr, user.get());
    EXPECT_EQ(1u, wasm_table_size(table[0]));
    EXPECT_EQ(2u, wasm_table_size(table[1]));
    EXPECT_TRUE(wasm_table_grow(table[1], 3, nullptr));
    EXPECT_EQ(1u, wasm_table_size(table[0]));
    EXPECT_EQ(5u, wasm_table_size(table[1]));

    /* the module does not import a third one */
    imports.num_elems = imports.size = 3;
    user.init(store, importer.get(), &imports);
    EXPECT_EQ(nullptr, user.get());

    user.reset();
    for (wasm_table_t *t : table)
        wasm_table_delete(t);
}

TEST_F(WasmCApiReferencesTest, externs_report_their_types)
{
    const struct {
        const char *name;
        wasm_externkind_t kind;
    } exports[] = { { "mix", WASM_EXTERN_FUNC },
                    { "long", WASM_EXTERN_GLOBAL },
                    { "memory", WASM_EXTERN_MEMORY },
                    { "objects", WASM_EXTERN_TABLE } };
    wasm_externtype_t *types[4];

    for (size_t i = 0; i < 4; i++) {
        types[i] = wasm_extern_type(instance.export_by_name(exports[i].name));
        ASSERT_NE(nullptr, types[i]);
        EXPECT_EQ(exports[i].kind, wasm_externtype_kind(types[i]));
    }
    EXPECT_EQ(WASM_I64, wasm_valtype_kind(wasm_globaltype_content(
                            wasm_externtype_as_globaltype(types[1]))));
    EXPECT_EQ(WASM_EXTERNREF, wasm_valtype_kind(wasm_tabletype_element(
                                  wasm_externtype_as_tabletype(types[3]))));
    for (wasm_externtype_t *type : types)
        wasm_externtype_delete(type);
}

/* A placeholder leaves an import unlinked */
TEST_F(WasmCApiReferencesTest, a_placeholder_is_not_linked)
{
    const wasm_externkind_t kinds[] = { WASM_EXTERN_FUNC, WASM_EXTERN_FUNC,
                                        WASM_EXTERN_GLOBAL };
    wasm_extern_t *list[3];
    wasm_extern_vec_t placeholders;

    for (size_t i = 0; i < 3; i++)
        list[i] = wasm_extern_new_empty(store, kinds[i]);
    wasm_extern_vec_new(&placeholders, 3, list);
    wasm_trap_t *trap = nullptr;
    /* a module of its own, as the globals of the other are linked */
    FixtureModule unlinked;
    unlinked.init(store, "every_kind");
    wasm_instance_t *failed =
        wasm_instance_new(store, unlinked.get(), &placeholders, &trap);
    EXPECT_EQ(nullptr, failed);
    ASSERT_NE(nullptr, trap);
    EXPECT_NE(std::string::npos,
              take_message(trap).find("failed to link import global"));
    wasm_extern_vec_delete(&placeholders);
}

/* The value of an imported global is the one that its instance was given */
class WasmCApiGlobalsTest : public CApiTestBase
{
  protected:
    void SetUp() override
    {
        CApiTestBase::SetUp();
        module.init(store, "thread_globals");
        ASSERT_NE(nullptr, module.get());
    }

    void TearDown() override
    {
        for (wasm_extern_t *import : given)
            wasm_extern_delete(import);
        module.reset();
        CApiTestBase::TearDown();
    }

    /* The instance that gets one import, or NULL */
    wasm_instance_t *instantiate(wasm_extern_t *import)
    {
        wasm_extern_vec_t imports = { 1, &import, 1, sizeof(import), nullptr };

        given.push_back(import);
        return wasm_instance_new(store, module.get(), &imports, nullptr);
    }

    /* The global of the host in an instance, if the one of the runtime is
       right, or -1 */
    static int32_t read(wasm_exec_env_t exec_env)
    {
        uint32_t cells[3] = { 0 };
        double infinity;

        if (!exec_env)
            return -1;
        EXPECT_TRUE(wasm_runtime_call_wasm(
            exec_env,
            wasm_runtime_lookup_function(wasm_runtime_get_module_inst(exec_env),
                                         wasm_name_of("read")),
            0, cells));
        memcpy(&infinity, cells + 1, sizeof(infinity));
        return std::isinf(infinity) ? (int32_t)cells[0] : -1;
    }

    static wasm_exec_env_t main_thread(const wasm_instance_t *instance)
    {
        return wasm_runtime_get_exec_env_singleton(instance->inst_comm_rt);
    }

    /* The same in a new thread of the instance */
    static int32_t read_in_thread(const wasm_instance_t *instance)
    {
        wasm_exec_env_t thread =
            wasm_runtime_spawn_exec_env(main_thread(instance));
        int32_t value = read(thread);

        if (thread)
            wasm_runtime_destroy_spawned_exec_env(thread);
        return value;
    }

    FixtureModule module;
    std::vector<wasm_extern_t *> given;
};

TEST_F(WasmCApiGlobalsTest, an_instance_without_the_global_is_refused)
{
    const wasm_extern_vec_t none = WASM_EMPTY_VEC;

    /* before and after one that has it */
    for (int round = 0; round < 2; round++) {
        EXPECT_EQ(nullptr,
                  wasm_instance_new(store, module.get(), nullptr, nullptr));
        EXPECT_EQ(nullptr,
                  wasm_instance_new(store, module.get(), &none, nullptr));
        EXPECT_EQ(nullptr, instantiate(wasm_extern_new_empty(
                               store, WASM_EXTERN_GLOBAL)));
        wasm_instance_t *instance =
            instantiate(new_global(store, val_i32(41 + round)));
        ASSERT_NE(nullptr, instance);
        EXPECT_EQ(41 + round, read(main_thread(instance)));
    }
}

TEST_F(WasmCApiGlobalsTest, a_thread_has_the_globals_of_its_instance)
{
    wasm_instance_t *one = instantiate(new_global(store, val_i32(41)));
    ASSERT_NE(nullptr, one);
    EXPECT_EQ(41, read_in_thread(one));

    wasm_instance_t *two = instantiate(new_global(store, val_i32(42)));
    ASSERT_NE(nullptr, two);
    EXPECT_EQ(41, read_in_thread(one));
    EXPECT_EQ(42, read_in_thread(two));

    /* nor does an instance that is refused change them */
    EXPECT_EQ(nullptr, instantiate(new_global(store, val_i64(43))));
    EXPECT_EQ(41, read_in_thread(one));
    EXPECT_EQ(42, read(main_thread(two)));
}

/* The call that fails in a cancelled thread does not end the others */
TEST_F(WasmCApiGlobalsTest, a_cancelled_thread_leaves_the_others)
{
    wasm_instance_t *instance = instantiate(new_global(store, val_i32(41)));
    ASSERT_NE(nullptr, instance);
    wasm_exec_env_t thread = wasm_runtime_spawn_exec_env(main_thread(instance));
    ASSERT_NE(nullptr, thread);
    wasm_extern_vec_t exports = WASM_EMPTY_VEC;
    wasm_instance_exports(instance, &exports);
    wasm_func_t *func = nullptr;
    for (size_t i = 0; i < exports.num_elems; i++)
        if (wasm_extern_kind(exports.data[i]) == WASM_EXTERN_FUNC)
            func = wasm_extern_as_func(exports.data[i]);
    ASSERT_NE(nullptr, func);

    wasm_cluster_cancel_thread(main_thread(instance));
    const wasm_val_vec_t args = WASM_EMPTY_VEC;
    wasm_val_t values[2] = {};
    wasm_val_vec_t results = { 2, values, 0, sizeof(wasm_val_t), nullptr };
    wasm_trap_t *trap = wasm_func_call(func, &args, &results);
    ASSERT_NE(nullptr, trap);
    EXPECT_NE(std::string::npos,
              take_message(trap).find("the call ended before its results"));
    /* before a call, which clears the trap */
    EXPECT_FALSE(wasm_cluster_is_thread_terminated(thread));
    EXPECT_EQ(nullptr,
              wasm_runtime_get_exception(wasm_runtime_get_module_inst(thread)));
    EXPECT_EQ(41, read(thread));

    wasm_extern_vec_delete(&exports);
    wasm_runtime_destroy_spawned_exec_env(thread);
}

/* The module uses the bytes of the caller, which keeps them */
TEST_F(WasmCApiReferencesTest, a_module_without_a_copy_of_the_binary)
{
    std::vector<uint8_t> bytes = read_fixture_file("every_kind");
    wasm_byte_vec_t binary;
    LoadArgs args = { 0 };
    char name[] = "no-copy";

    args.name = name;
    args.clone_wasm_binary = false;
    wasm_byte_vec_new(&binary, bytes.size(), as_wasm_bytes(bytes.data()));
    wasm_module_t *loaded = wasm_module_new_ex(store, &binary, &args);
    ASSERT_NE(nullptr, loaded);
    EXPECT_STREQ("no-copy", wasm_module_get_name(loaded));
    wasm_module_delete(loaded);

    /* a section id that does not exist */
    binary.data[8] = 0x7f;
    EXPECT_EQ(nullptr, wasm_module_new_ex(store, &binary, &args));
    EXPECT_EQ(bytes.size(), binary.num_elems);
    wasm_byte_vec_delete(&binary);
}

} // namespace
