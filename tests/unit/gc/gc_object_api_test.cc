/*
 * Copyright (C) 2026 Intel Corporation.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/* The types and objects of GC as the host sees them, through gc_export.h */

#include <algorithm>
#include <vector>

#include "test_helper.h"
#include "gtest/gtest.h"
#include "bh_platform.h"
#include "wasm_runtime_common.h"
#include "gc_export.h"
#include "gc_type.h"

#include <vector>

namespace {

/* The types of object_api.wat */
enum {
    VEC,
    SUB,
    BYTES,
    REFS,
    TAKE,
    ADD,
    OTHER,
    VEC2,
    ALL,
    LAST,
    TYPE_COUNT,
};

class WasmGCObjectApiTest : public testing::Test
{
  protected:
    void SetUp() override
    {
        std::ifstream file(get_test_binary_dir() + "/object_api.wasm",
                           std::ios::binary);
        bytes.assign(std::istreambuf_iterator<char>(file),
                     std::istreambuf_iterator<char>());
        ASSERT_TRUE(wasm_runtime_init());
        module = wasm_runtime_load(bytes.data(), (uint32_t)bytes.size(), error,
                                   sizeof(error));
        ASSERT_NE(nullptr, module) << error;
        inst = wasm_runtime_instantiate(module, 16 * 1024, 0, error,
                                        sizeof(error));
        ASSERT_NE(nullptr, inst) << error;
        exec_env = wasm_runtime_create_exec_env(inst, 16 * 1024);
        ASSERT_NE(nullptr, exec_env);
    }

    void TearDown() override
    {
        if (exec_env)
            wasm_runtime_destroy_exec_env(exec_env);
        if (inst)
            wasm_runtime_deinstantiate(inst);
        if (module)
            wasm_runtime_unload(module);
        wasm_runtime_destroy();
    }

    wasm_defined_type_t type(uint32_t index)
    {
        return wasm_get_defined_type(module, index);
    }
    wasm_struct_type_t struct_type(uint32_t index)
    {
        return (wasm_struct_type_t)type(index);
    }
    wasm_array_type_t array_type(uint32_t index)
    {
        return (wasm_array_type_t)type(index);
    }
    wasm_func_type_t func_type(uint32_t index)
    {
        return (wasm_func_type_t)type(index);
    }

    wasm_ref_type_t ref_to(bool nullable, int32_t type_idx)
    {
        wasm_ref_type_t ref_type = { 0 };
        wasm_ref_type_set_type_idx(&ref_type, nullable, type_idx);
        return ref_type;
    }
    wasm_ref_type_t ref_heap(bool nullable, int32_t heap_type)
    {
        wasm_ref_type_t ref_type = { 0 };
        wasm_ref_type_set_heap_type(&ref_type, nullable, heap_type);
        return ref_type;
    }
    bool equal(wasm_ref_type_t a, wasm_ref_type_t b)
    {
        return wasm_ref_type_equal(&a, &b, module);
    }
    bool subtype(wasm_ref_type_t a, wasm_ref_type_t b)
    {
        return wasm_ref_type_is_subtype_of(&a, &b, module);
    }

    std::vector<uint8_t> bytes;
    char error[128];
    wasm_module_t module = nullptr;
    wasm_module_inst_t inst = nullptr;
    wasm_exec_env_t exec_env = nullptr;
};

TEST_F(WasmGCObjectApiTest, defined_types)
{
    ASSERT_EQ((uint32_t)TYPE_COUNT, wasm_get_defined_type_count(module));
    for (uint32_t i = 0; i < TYPE_COUNT; i++) {
        bool is_array = i == BYTES || i == REFS;
        bool is_func = i == TAKE || i == ADD || i == ALL;
        EXPECT_EQ(is_func, wasm_defined_type_is_func_type(type(i))) << i;
        EXPECT_EQ(is_array, wasm_defined_type_is_array_type(type(i))) << i;
        EXPECT_EQ(!is_func && !is_array,
                  wasm_defined_type_is_struct_type(type(i)))
            << i;
    }

    EXPECT_TRUE(wasm_defined_type_equal(type(VEC), type(VEC2), module));
    EXPECT_FALSE(wasm_defined_type_equal(type(VEC), type(OTHER), module));
    EXPECT_FALSE(wasm_defined_type_equal(type(BYTES), type(REFS), module));
    EXPECT_FALSE(wasm_defined_type_equal(type(TAKE), type(ADD), module));

    EXPECT_TRUE(wasm_defined_type_is_subtype_of(type(SUB), type(VEC), module));
    EXPECT_FALSE(wasm_defined_type_is_subtype_of(type(VEC), type(SUB), module));
    EXPECT_TRUE(wasm_defined_type_is_subtype_of(type(LAST), type(VEC), module));
    EXPECT_FALSE(
        wasm_defined_type_is_subtype_of(type(OTHER), type(VEC), module));
}

TEST_F(WasmGCObjectApiTest, types_of_fields_elements_and_parameters)
{
    bool is_mutable;

    EXPECT_EQ(2u, wasm_struct_type_get_field_count(struct_type(VEC)));
    ASSERT_EQ(3u, wasm_struct_type_get_field_count(struct_type(SUB)));
    wasm_ref_type_t field =
        wasm_struct_type_get_field_type(struct_type(SUB), 0, &is_mutable);
    EXPECT_EQ(VALUE_TYPE_I32, field.value_type);
    EXPECT_FALSE(is_mutable);
    field = wasm_struct_type_get_field_type(struct_type(SUB), 1, &is_mutable);
    EXPECT_EQ(VALUE_TYPE_I64, field.value_type);
    EXPECT_TRUE(is_mutable);
    field = wasm_struct_type_get_field_type(struct_type(SUB), 2, &is_mutable);
    EXPECT_TRUE(is_mutable);
    EXPECT_TRUE(field.nullable);
    EXPECT_EQ(VEC, field.heap_type);

    wasm_ref_type_t elem =
        wasm_array_type_get_elem_type(array_type(BYTES), &is_mutable);
    EXPECT_EQ(VALUE_TYPE_I8, elem.value_type);
    EXPECT_TRUE(is_mutable);
    elem = wasm_array_type_get_elem_type(array_type(REFS), &is_mutable);
    EXPECT_FALSE(is_mutable);
    EXPECT_TRUE(equal(ref_to(true, VEC), elem));

    EXPECT_EQ(VALUE_TYPE_I32,
              wasm_func_type_get_param_type(func_type(TAKE), 0).value_type);
    EXPECT_TRUE(equal(ref_to(true, VEC),
                      wasm_func_type_get_param_type(func_type(TAKE), 1)));
    EXPECT_TRUE(equal(ref_to(false, SUB),
                      wasm_func_type_get_result_type(func_type(TAKE), 0)));
    EXPECT_EQ(VALUE_TYPE_I32,
              wasm_func_type_get_result_type(func_type(ADD), 0).value_type);
}

TEST_F(WasmGCObjectApiTest, reference_types)
{
    EXPECT_TRUE(equal(ref_to(true, VEC), ref_to(true, VEC)));
    EXPECT_TRUE(equal(ref_to(true, VEC), ref_to(true, VEC2)));
    EXPECT_FALSE(equal(ref_to(true, VEC), ref_to(false, VEC)));
    EXPECT_FALSE(equal(ref_to(true, VEC), ref_to(true, SUB)));

    EXPECT_TRUE(subtype(ref_to(false, SUB), ref_to(true, VEC)));
    EXPECT_FALSE(subtype(ref_to(true, SUB), ref_to(false, VEC)));
    EXPECT_FALSE(subtype(ref_to(true, VEC), ref_to(true, SUB)));

    /* each abstract heap type and its supertypes but itself */
    const struct {
        int32_t type;
        std::vector<int32_t> supertypes;
    } heap_types[] = {
        { HEAP_TYPE_ANY, {} },
        { HEAP_TYPE_EQ, { HEAP_TYPE_ANY } },
        { HEAP_TYPE_I31, { HEAP_TYPE_EQ, HEAP_TYPE_ANY } },
        { HEAP_TYPE_STRUCT, { HEAP_TYPE_EQ, HEAP_TYPE_ANY } },
        { HEAP_TYPE_ARRAY, { HEAP_TYPE_EQ, HEAP_TYPE_ANY } },
        { HEAP_TYPE_NONE,
          { HEAP_TYPE_I31, HEAP_TYPE_STRUCT, HEAP_TYPE_ARRAY, HEAP_TYPE_EQ,
            HEAP_TYPE_ANY } },
        { HEAP_TYPE_FUNC, {} },
        { HEAP_TYPE_NOFUNC, { HEAP_TYPE_FUNC } },
        { HEAP_TYPE_EXTERN, {} },
        { HEAP_TYPE_NOEXTERN, { HEAP_TYPE_EXTERN } },
    };
    for (const auto &sub : heap_types)
        for (const auto &super : heap_types) {
            const int32_t a = sub.type, b = super.type;
            const bool is_below =
                a == b
                || std::count(sub.supertypes.begin(), sub.supertypes.end(), b);
            for (bool null_a : { false, true })
                for (bool null_b : { false, true }) {
                    EXPECT_EQ(a == b && null_a == null_b,
                              equal(ref_heap(null_a, a), ref_heap(null_b, b)))
                        << a << " " << b << " " << null_a << null_b;
                    EXPECT_EQ(is_below && (null_b || !null_a),
                              subtype(ref_heap(null_a, a), ref_heap(null_b, b)))
                        << a << " " << b << " " << null_a << null_b;
                }
        }

    /* a defined type and the abstract ones */
    EXPECT_TRUE(subtype(ref_to(true, VEC), ref_heap(true, HEAP_TYPE_STRUCT)));
    EXPECT_TRUE(subtype(ref_to(false, VEC), ref_heap(false, HEAP_TYPE_EQ)));
    EXPECT_FALSE(subtype(ref_to(true, VEC), ref_heap(true, HEAP_TYPE_ARRAY)));
    EXPECT_TRUE(subtype(ref_to(true, REFS), ref_heap(true, HEAP_TYPE_ARRAY)));
    EXPECT_TRUE(subtype(ref_to(true, ADD), ref_heap(true, HEAP_TYPE_FUNC)));
    EXPECT_FALSE(subtype(ref_to(true, ADD), ref_heap(true, HEAP_TYPE_ANY)));
    EXPECT_TRUE(subtype(ref_heap(true, HEAP_TYPE_NONE), ref_to(true, VEC)));
    EXPECT_FALSE(subtype(ref_heap(true, HEAP_TYPE_NOFUNC), ref_to(true, VEC)));

    /* a byte that is no type */
    wasm_ref_type_t invalid = { 0 };
    invalid.value_type = VALUE_TYPE_VOID;
    EXPECT_FALSE(equal(invalid, invalid));
    EXPECT_FALSE(subtype(invalid, invalid));
}

TEST_F(WasmGCObjectApiTest, structs_and_arrays)
{
    wasm_local_obj_ref_t vec, sub, array;
    wasm_value_t value = { 0 };

    wasm_runtime_push_local_obj_ref(exec_env, &vec);
    wasm_runtime_push_local_obj_ref(exec_env, &sub);
    wasm_runtime_push_local_obj_ref(exec_env, &array);
    EXPECT_EQ(&array, wasm_runtime_get_cur_local_obj_ref(exec_env));

    wasm_struct_obj_t vec_obj =
        wasm_struct_obj_new_with_type(exec_env, struct_type(VEC));
    ASSERT_NE(nullptr, vec_obj);
    vec.val = (wasm_obj_t)vec_obj;
    value.i64 = -5;
    wasm_struct_obj_set_field(vec_obj, 1, &value);
    EXPECT_EQ(2u, wasm_struct_obj_get_field_count(vec_obj));

    wasm_struct_obj_t sub_obj = wasm_struct_obj_new_with_typeidx(exec_env, SUB);
    ASSERT_NE(nullptr, sub_obj);
    sub.val = (wasm_obj_t)sub_obj;
    value.gc_obj = vec.val;
    wasm_struct_obj_set_field(sub_obj, 2, &value);

    value.i32 = -2;
    wasm_array_obj_t bytes_obj =
        wasm_array_obj_new_with_type(exec_env, array_type(BYTES), 7, &value);
    ASSERT_NE(nullptr, bytes_obj);
    array.val = (wasm_obj_t)bytes_obj;
    EXPECT_EQ(7u, wasm_array_obj_length(bytes_obj));
    wasm_array_obj_get_elem(bytes_obj, 6, false, &value);
    EXPECT_EQ(254, value.i32);
    wasm_array_obj_get_elem(bytes_obj, 6, true, &value);
    EXPECT_EQ(-2, value.i32);

    memset(&value, 0, sizeof(value));
    wasm_struct_obj_get_field(sub_obj, 2, false, &value);
    ASSERT_EQ(vec.val, value.gc_obj);
    wasm_struct_obj_get_field((wasm_struct_obj_t)value.gc_obj, 1, false,
                              &value);
    EXPECT_EQ(-5, value.i64);

    EXPECT_EQ(type(VEC), wasm_obj_get_defined_type(vec.val));
    EXPECT_EQ(VEC, wasm_obj_get_defined_type_idx(module, vec.val));
    EXPECT_EQ(SUB, wasm_obj_get_defined_type_idx(module, sub.val));
    EXPECT_EQ(BYTES, wasm_obj_get_defined_type_idx(module, array.val));
    EXPECT_TRUE(
        wasm_obj_is_instance_of_defined_type(sub.val, type(VEC), module));
    EXPECT_FALSE(
        wasm_obj_is_instance_of_defined_type(vec.val, type(SUB), module));
    EXPECT_FALSE(
        wasm_obj_is_instance_of_defined_type(array.val, type(VEC), module));

    wasm_ref_type_t ref_type = { 0 };
    ref_type.heap_type = HEAP_TYPE_STRUCT;
    EXPECT_TRUE(wasm_obj_is_instance_of_ref_type(vec.val, &ref_type));
    EXPECT_FALSE(wasm_obj_is_instance_of_ref_type(array.val, &ref_type));
    ref_type.heap_type = HEAP_TYPE_EQ;
    EXPECT_TRUE(wasm_obj_is_instance_of_ref_type(array.val, &ref_type));

    wasm_runtime_pop_local_obj_refs(exec_env, 2);
    EXPECT_EQ(&vec, wasm_runtime_get_cur_local_obj_ref(exec_env));
    EXPECT_EQ(&vec, wasm_runtime_pop_local_obj_ref(exec_env));
}

TEST_F(WasmGCObjectApiTest, a_function_made_by_the_host_is_called)
{
    uint32_t argv[2] = { 20, 21 };

    wasm_func_obj_t func =
        wasm_func_obj_new_with_type(exec_env, func_type(ADD), 0);
    ASSERT_NE(nullptr, func);
    EXPECT_EQ(0u, wasm_func_obj_get_func_idx_bound(func));
    EXPECT_EQ(func_type(ADD), wasm_func_obj_get_func_type(func));
    ASSERT_TRUE(wasm_runtime_call_func_ref(exec_env, func, 2, argv));
    EXPECT_EQ(42u, argv[0]);
}

/* What the loader prints with TRACE_WASM_LOADER */
TEST_F(WasmGCObjectApiTest, types_are_printed_in_the_text_format)
{
    testing::internal::CaptureStdout();
    wasm_dump_struct_type((WASMStructType *)type(VEC));
    wasm_dump_struct_type((WASMStructType *)type(SUB));
    wasm_dump_struct_type((WASMStructType *)type(LAST));
    wasm_dump_array_type((WASMArrayType *)type(BYTES));
    wasm_dump_array_type((WASMArrayType *)type(REFS));
    wasm_dump_func_type((WASMFuncType *)type(TAKE));
    wasm_dump_func_type((WASMFuncType *)type(ALL));
    fflush(stdout);
    EXPECT_EQ(
        "struct (field i32) (field (mut i64))\n"
        "sub 0 struct (field i32) (field (mut i64)) "
        "(field (mut (ref null 0)))\n"
        "sub final 1 struct (field i32) (field (mut i64)) "
        "(field (mut (ref null 0))) (field (mut i16))\n"
        "array (mut i8)\n"
        "array (ref null 0)\n"
        "func [i32 (ref null 0)] -> [(ref 1)]\n"
        "func [i32 i64 f32 f64 funcref externref anyref eqref i31ref "
        "structref arrayref nullref nullfuncref nullexternref (ref func) "
        "(ref extern) (ref any) (ref eq) (ref i31) (ref struct) (ref array) "
        "(ref none) (ref nofunc) (ref noextern) (ref 3)] -> []\n",
        testing::internal::GetCapturedStdout());
}

} // namespace
