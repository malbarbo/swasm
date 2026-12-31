/*
 * Copyright (C) 2019 Intel Corporation. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/*
 * wasm_runtime_common.c: calls with values of every type, the life of the
 * host objects that the guest holds as externref, and the descriptors of the
 * imports of every kind.
 */

#include "test_helper.h"
#include "gtest/gtest.h"

#include "bh_read_file.h"
#include "wasm_export.h"
#include "wasm_runtime_common.h"

#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace {

int g_cleanups;

void
count_cleanup(void *object)
{
    g_cleanups++;
}

/* What the last call of `many` got */
std::vector<double> g_many;
uintptr_t g_many_object;

int64_t
many(wasm_exec_env_t exec_env, int64_t a, int64_t b, int64_t c, int64_t d,
     int64_t e, int64_t f, int64_t g, float h, float i, float j, float k,
     double l, double m, double n, double o, float p, double q,
     uintptr_t object)
{
    g_many = { (double)a, (double)b, (double)c, (double)d, (double)e, (double)f,
               (double)g, h,         i,         j,         k,         l,
               m,         n,         o,         p,         q };
    g_many_object = object;
    return -((int64_t)1 << 40);
}

float
half(wasm_exec_env_t exec_env, float x)
{
    return x / 2;
}

double
twice(wasm_exec_env_t exec_env, double x)
{
    return x * 2;
}

uintptr_t
same(wasm_exec_env_t exec_env, uintptr_t object)
{
    return object;
}

/* A raw native reads its arguments from slots of 64 bits, and returns in the
 * first */
void
raw_many(wasm_exec_env_t exec_env, uint64_t *args)
{
    g_many.clear();
    for (int i = 0; i < 7; i++)
        g_many.push_back((double)(int64_t)args[i]);
    for (int i = 7; i < 17; i++)
        g_many.push_back(i < 11 || i == 15 ? *(float *)&args[i]
                                           : *(double *)&args[i]);
    *(int64_t *)args = -((int64_t)1 << 40);
}

void
raw_half(wasm_exec_env_t exec_env, uint64_t *args)
{
    *(float *)args = *(float *)args / 2;
}

/* The bytes of the buffer added to the length of the string */
void
raw_length(wasm_exec_env_t exec_env, uint64_t *args)
{
    const uint8_t *buffer = (const uint8_t *)(uintptr_t)args[0];
    uint32_t sum = (uint32_t)strlen((const char *)(uintptr_t)args[2]);

    for (uint32_t i = 0; i < (uint32_t)args[1]; i++)
        sum += buffer[i];
    *(uint32_t *)args = sum;
}

int g_counted;

void
count(wasm_exec_env_t exec_env)
{
    g_counted++;
}

static std::string
text_of(WASMName name)
{
    return std::string(name.bytes, name.size);
}

NativeSymbol host_natives[] = {
    { WASM_NAME("many"), (void *)many, "(IIIIIIIffffFFFFfFr)I", nullptr },
    { WASM_NAME("half"), (void *)half, "(f)f", nullptr },
    { WASM_NAME("twice"), (void *)twice, "(F)F", nullptr },
    { WASM_NAME("same"), (void *)same, "(r)r", nullptr },
    { WASM_NAME("count"), (void *)count, "()", nullptr },
};

const uint32_t host_native_count = sizeof(host_natives) / sizeof(NativeSymbol);

NativeSymbol raw_natives[] = {
    { WASM_NAME("many"), (void *)raw_many, "(IIIIIIIffffFFFFfF)I", nullptr },
    { WASM_NAME("half"), (void *)raw_half, "(f)f", nullptr },
    { WASM_NAME("length"), (void *)raw_length, "(*~$)i", nullptr },
};

} // namespace

class wasm_runtime_reference_suite : public testing::Test
{
  protected:
    void load(const char *file)
    {
        std::string path = get_test_binary_dir() + "/" + file;

        buf = (uint8_t *)bh_read_file_to_buffer(path.c_str(), &size);
        ASSERT_NE(nullptr, buf);
        module = wasm_runtime_load(buf, size, error, sizeof(error));
        ASSERT_NE(nullptr, module) << error;
    }

    void instantiate(const char *file = "references.wasm")
    {
        ASSERT_NO_FATAL_FAILURE(load(file));
        inst = wasm_runtime_instantiate(module, 16 * 1024, 0, error,
                                        sizeof(error));
        ASSERT_NE(nullptr, inst) << error;
        exec_env = wasm_runtime_create_exec_env(inst, 16 * 1024);
        ASSERT_NE(nullptr, exec_env);
    }

    void deinstantiate()
    {
        if (exec_env)
            wasm_runtime_destroy_exec_env(exec_env);
        if (inst)
            wasm_runtime_deinstantiate(inst);
        exec_env = nullptr;
        inst = nullptr;
    }

    void SetUp() override { g_cleanups = 0; }

    void TearDown() override
    {
        deinstantiate();
        if (module)
            wasm_runtime_unload(module);
        if (buf)
            wasm_runtime_free(buf);
    }

    /* Register object, with a cleanup that counts; return its index */
    uint32_t reference_to(void *object)
    {
        uint32_t index = 0;

        EXPECT_TRUE(wasm_externref_obj2ref(inst, object, &index));
        EXPECT_TRUE(wasm_externref_set_cleanup(inst, object, count_cleanup));
        return index;
    }

    wasm_function_inst_t func(const char *name)
    {
        return wasm_runtime_lookup_function(inst, wasm_name_of(name));
    }

    /* Call a function with one result. Each argument has the type that
     * wasm_runtime_call_wasm_v reads for its param. */
    template<typename... Args>
    wasm_val_t call(const char *name, Args... args)
    {
        wasm_val_t result = {};

        EXPECT_TRUE(wasm_runtime_call_wasm_v(exec_env, func(name), 1, &result,
                                             sizeof...(args), args...))
            << name << ": " << wasm_runtime_get_exception(inst);
        return result;
    }

    /* Call a function that takes an externref */
    void call_with(const char *name, uintptr_t object)
    {
        EXPECT_TRUE(wasm_runtime_call_wasm_v(exec_env, func(name), 0, nullptr,
                                             1, object))
            << name << ": " << wasm_runtime_get_exception(inst);
    }

    /* Whether the index still names object */
    bool alive(uint32_t index, void *object)
    {
        void *found = nullptr;

        return wasm_externref_ref2obj(index, &found) && found == object;
    }

    static constexpr uintptr_t null = (uintptr_t)-1;

    WasmRuntimeRAII<512 * 1024> runtime;
    uint8_t *buf = nullptr;
    uint32_t size = 0;
    wasm_module_t module = nullptr;
    wasm_module_inst_t inst = nullptr;
    wasm_exec_env_t exec_env = nullptr;
    char error[128] = { 0 };
    int object = 0, other = 0;
};

TEST_F(wasm_runtime_reference_suite, call_with_every_type)
{
    ASSERT_NO_FATAL_FAILURE(instantiate());
    wasm_function_inst_t echo = func("echo");
    wasm_val_t results[6] = {};

    /* The index of a function is its funcref; a float is passed as double */
    ASSERT_TRUE(wasm_runtime_call_wasm_v(exec_env, echo, 6, results, 6,
                                         (uint32_t)-7, (uint64_t)1 << 40, 1.5,
                                         -2.25, 3u, (uintptr_t)&object))
        << wasm_runtime_get_exception(inst);
    EXPECT_EQ(WASM_I32, results[0].kind);
    EXPECT_EQ(-7, results[0].of.i32);
    EXPECT_EQ(WASM_I64, results[1].kind);
    EXPECT_EQ((int64_t)1 << 40, results[1].of.i64);
    EXPECT_EQ(WASM_F32, results[2].kind);
    EXPECT_EQ(1.5f, results[2].of.f32);
    EXPECT_EQ(WASM_F64, results[3].kind);
    EXPECT_EQ(-2.25, results[3].of.f64);
    EXPECT_EQ(3, results[4].of.i32);
    EXPECT_EQ(WASM_EXTERNREF, results[5].kind);
    EXPECT_EQ((uintptr_t)&object, results[5].of.foreign);
}

TEST_F(wasm_runtime_reference_suite, call_with_more_arguments_than_the_buffers)
{
    ASSERT_NO_FATAL_FAILURE(instantiate());
    wasm_function_inst_t first_and_last = func("first_and_last");
    wasm_val_t results[2] = {};

    ASSERT_TRUE(wasm_runtime_call_wasm_v(
        exec_env, first_and_last, 2, results, 9, (uint64_t)11, (uint64_t)2,
        (uint64_t)3, (uint64_t)4, (uint64_t)5, (uint64_t)6, (uint64_t)7,
        (uint64_t)8, (uint64_t)99))
        << wasm_runtime_get_exception(inst);
    EXPECT_EQ(11, results[0].of.i64);
    EXPECT_EQ(99, results[1].of.i64);

    /* The number of results must match the type too */
    EXPECT_FALSE(wasm_runtime_call_wasm_v(
        exec_env, first_and_last, 1, results, 9, (uint64_t)1, (uint64_t)2,
        (uint64_t)3, (uint64_t)4, (uint64_t)5, (uint64_t)6, (uint64_t)7,
        (uint64_t)8, (uint64_t)9));
}

TEST_F(wasm_runtime_reference_suite, an_object_the_guest_forgets_is_reclaimed)
{
    ASSERT_NO_FATAL_FAILURE(instantiate());
    uint32_t index = reference_to(&object), again = 0;

    /* The same object has one index, and another object another */
    ASSERT_TRUE(wasm_externref_obj2ref(inst, &object, &again));
    EXPECT_EQ(index, again);
    EXPECT_NE(index, reference_to(&other));

    call_with("forget", (uintptr_t)&object);
    EXPECT_TRUE(alive(index, &object));
    wasm_externref_reclaim(inst);
    EXPECT_FALSE(alive(index, &object));
    /* Both objects: the guest holds neither */
    EXPECT_EQ(2, g_cleanups);
}

TEST_F(wasm_runtime_reference_suite, an_object_the_guest_keeps_stays)
{
    ASSERT_NO_FATAL_FAILURE(instantiate());

    for (const char *keep : { "keep_in_global", "keep_in_table" }) {
        SCOPED_TRACE(keep);
        g_cleanups = 0;
        uint32_t index = reference_to(&object);

        call_with(keep, (uintptr_t)&object);
        wasm_externref_reclaim(inst);
        EXPECT_TRUE(alive(index, &object));
        EXPECT_EQ(0, g_cleanups);

        call_with(keep, null);
        wasm_externref_reclaim(inst);
        EXPECT_FALSE(alive(index, &object));
        EXPECT_EQ(1, g_cleanups);
    }
}

TEST_F(wasm_runtime_reference_suite, a_retained_object_lives_with_the_instance)
{
    ASSERT_NO_FATAL_FAILURE(instantiate());
    uint32_t index = reference_to(&object);

    EXPECT_TRUE(wasm_externref_retain(index));
    EXPECT_FALSE(wasm_externref_retain(index + 1));
    wasm_externref_reclaim(inst);
    EXPECT_TRUE(alive(index, &object));
    EXPECT_EQ(0, g_cleanups);

    deinstantiate();
    EXPECT_FALSE(alive(index, &object));
    EXPECT_EQ(1, g_cleanups);
}

TEST_F(wasm_runtime_reference_suite, an_object_is_deleted_by_the_host)
{
    ASSERT_NO_FATAL_FAILURE(instantiate());
    uint32_t index = reference_to(&object);

    EXPECT_FALSE(wasm_externref_objdel(inst, &other));
    EXPECT_FALSE(wasm_externref_set_cleanup(inst, &other, count_cleanup));
    EXPECT_TRUE(alive(index, &object));

    EXPECT_TRUE(wasm_externref_objdel(inst, &object));
    EXPECT_EQ(1, g_cleanups);
    EXPECT_FALSE(alive(index, &object));
    EXPECT_FALSE(wasm_externref_objdel(inst, &object));
    EXPECT_EQ(1, g_cleanups);
}

TEST_F(wasm_runtime_reference_suite, descriptors_of_imports_of_every_kind)
{
    ASSERT_NO_FATAL_FAILURE(load("imports.wasm"));
    ASSERT_EQ(4, wasm_runtime_get_import_count(module));
    ASSERT_EQ(4, wasm_runtime_get_export_count(module));

    /* The loader groups the imports by kind, so find each export by name */
    std::map<std::string, wasm_export_t> exports;
    for (int32_t i = 0; i < 4; i++) {
        wasm_export_t export_type = {};

        wasm_runtime_get_export_type(module, i, &export_type);
        exports[text_of(export_type.name)] = export_type;
    }

    for (int32_t i = 0; i < 4; i++) {
        wasm_import_t import = {};

        wasm_runtime_get_import_type(module, i, &import);
        SCOPED_TRACE(text_of(import.name));
        ASSERT_EQ(1u, exports.count(text_of(import.name) + "2"));
        const wasm_export_t &export_type = exports[text_of(import.name) + "2"];
        EXPECT_EQ("host", text_of(import.module_name));
        EXPECT_FALSE(import.linked);
        ASSERT_EQ(import.kind, export_type.kind);

        /* An import and its export describe the same thing */
        switch (import.kind) {
            case WASM_IMPORT_EXPORT_KIND_FUNC:
                EXPECT_EQ("f", text_of(import.name));
                for (wasm_func_type_t type :
                     { import.u.func_type, export_type.u.func_type }) {
                    ASSERT_EQ(3u, wasm_func_type_get_param_count(type));
                    EXPECT_EQ(WASM_I64,
                              wasm_func_type_get_param_valkind(type, 0));
                    EXPECT_EQ(WASM_FUNCREF,
                              wasm_func_type_get_param_valkind(type, 1));
                    EXPECT_EQ(WASM_EXTERNREF,
                              wasm_func_type_get_param_valkind(type, 2));
                    ASSERT_EQ(4u, wasm_func_type_get_result_count(type));
                    EXPECT_EQ(WASM_I64,
                              wasm_func_type_get_result_valkind(type, 0));
                    EXPECT_EQ(WASM_F32,
                              wasm_func_type_get_result_valkind(type, 1));
                    EXPECT_EQ(WASM_FUNCREF,
                              wasm_func_type_get_result_valkind(type, 2));
                    EXPECT_EQ(WASM_EXTERNREF,
                              wasm_func_type_get_result_valkind(type, 3));
                }
                break;
            case WASM_IMPORT_EXPORT_KIND_GLOBAL:
                EXPECT_EQ("g", text_of(import.name));
                for (wasm_global_type_t type :
                     { import.u.global_type, export_type.u.global_type }) {
                    EXPECT_EQ(WASM_F64, wasm_global_type_get_valkind(type));
                    EXPECT_TRUE(wasm_global_type_get_mutable(type));
                }
                break;
            case WASM_IMPORT_EXPORT_KIND_TABLE:
                EXPECT_EQ("t", text_of(import.name));
                for (wasm_table_type_t type :
                     { import.u.table_type, export_type.u.table_type }) {
                    EXPECT_EQ(WASM_EXTERNREF,
                              wasm_table_type_get_elem_kind(type));
                    EXPECT_EQ(3u, wasm_table_type_get_init_size(type));
                    EXPECT_EQ(5u, wasm_table_type_get_max_size(type));
                }
                break;
            case WASM_IMPORT_EXPORT_KIND_MEMORY:
                EXPECT_EQ("m", text_of(import.name));
                for (wasm_memory_type_t type :
                     { import.u.memory_type, export_type.u.memory_type }) {
                    EXPECT_EQ(2u, wasm_memory_type_get_init_page_count(type));
                    EXPECT_EQ(4u, wasm_memory_type_get_max_page_count(type));
                }
                break;
            default:
                ADD_FAILURE() << "unexpected kind " << import.kind;
        }
    }
}

class wasm_runtime_native_suite : public wasm_runtime_reference_suite
{
  protected:
    void SetUp() override
    {
        wasm_runtime_reference_suite::SetUp();
        g_many.clear();
        g_many_object = 0;
        ASSERT_TRUE(wasm_runtime_register_natives(
            wasm_name_of("host"), host_natives, host_native_count));
        ASSERT_TRUE(wasm_runtime_register_natives_raw(wasm_name_of("raw"),
                                                      raw_natives, 3));
        ASSERT_NO_FATAL_FAILURE(instantiate("natives.wasm"));
    }

    void TearDown() override
    {
        wasm_runtime_reference_suite::TearDown();
        wasm_runtime_unregister_natives(wasm_name_of("raw"), raw_natives);
        wasm_runtime_unregister_natives(wasm_name_of("host"), host_natives);
    }

    const std::vector<double> many_arguments = {
        1,     2,    3,    4,    5,     6,     7.0 * ((int64_t)1 << 32),
        8.5,   9.5,  10.5, 11.5, 12.25, 13.25, 14.25,
        15.25, 16.5, 17.25
    };
};

TEST_F(wasm_runtime_native_suite, arguments_past_the_registers)
{
    wasm_val_t result = call("many", (uintptr_t)&object);
    EXPECT_EQ(many_arguments, g_many);
    EXPECT_EQ((uintptr_t)&object, g_many_object);
    EXPECT_EQ(-((int64_t)1 << 40), result.of.i64);

    g_many.clear();
    result = call("raw_many");
    EXPECT_EQ(many_arguments, g_many);
    EXPECT_EQ(-((int64_t)1 << 40), result.of.i64);
}

TEST_F(wasm_runtime_native_suite, results_of_every_type)
{
    for (const char *name : { "half", "raw_half" }) {
        EXPECT_EQ(2.5f, call(name, 5.0).of.f32) << name;
    }
    EXPECT_EQ(2.5, call("twice", 1.25).of.f64);
    EXPECT_EQ((uintptr_t)&object, call("same", (uintptr_t)&object).of.foreign);
}

TEST_F(wasm_runtime_native_suite, a_raw_native_gets_checked_pointers)
{
    uint32_t argv[3] = { 8, 3, 8 };

    ASSERT_TRUE(wasm_runtime_call_wasm(exec_env, func("raw_length"), 3, argv))
        << wasm_runtime_get_exception(inst);
    EXPECT_EQ((uint32_t)('a' + 'b' + 'c' + 3), argv[0]);

    /* A buffer that passes the end of the memory, and a string with no NUL
     * before it */
    for (std::vector<uint32_t> bad :
         { std::vector<uint32_t>{ 65533, 4, 8 }, { 8, 3, 65533 } }) {
        EXPECT_FALSE(wasm_runtime_call_wasm(exec_env, func("raw_length"), 3,
                                            bad.data()));
        EXPECT_STREQ("Exception: out of bounds memory access",
                     wasm_runtime_get_exception(inst));
        wasm_runtime_clear_exception(inst);
    }
}
