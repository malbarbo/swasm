/*
 * Copyright (C) 2019 Intel Corporation. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 * Changed by the authors of swasm from the file of WAMR
 */

#include "test_helper.h"
#include "gtest/gtest.h"
#include <set>
#include "bh_platform.h"
#include "bh_read_file.h"
#include "wasm_export.h"
#include "wasm_runtime_common.h"
#include "gc_type.h"
#include "module_bytes.h"
#include "failing_allocator.h"

class WasmGCTest : public testing::Test
{
  protected:
    void SetUp()
    {
        CWD = get_test_binary_dir();

        memset(&init_args, 0, sizeof(RuntimeInitArgs));

        init_args.mem_alloc_type = Alloc_With_Pool;
        init_args.mem_alloc_option.pool.heap_buf = global_heap_buf;
        init_args.mem_alloc_option.pool.heap_size = sizeof(global_heap_buf);

        ASSERT_EQ(wasm_runtime_full_init(&init_args), true);

        cleanup = true;
    }

    void TearDown()
    {
        if (cleanup) {
            wasm_runtime_destroy();
        }
    }

  public:
    bool load_wasm_file(const char *wasm_file)
    {
        char *file;
        unsigned char *wasm_file_buf;
        uint32 wasm_file_size;

        file = strdup((CWD + "/" + wasm_file).c_str());

        wasm_file_buf =
            (unsigned char *)bh_read_file_to_buffer(file, &wasm_file_size);
        free(file);

        if (!wasm_file_buf)
            return false;

        module = wasm_runtime_load(wasm_file_buf, wasm_file_size, &error);
        if (!module)
            return false;

        return true;
    }

  public:
    std::string CWD;
    RuntimeInitArgs init_args;
    wasm_module_t module = NULL;
    wasm_module_inst_t module_inst = NULL;
    wasm_function_inst_t func_inst = NULL;
    wasm_exec_env_t exec_env = NULL;
    WASMError error = {};
    char global_heap_buf[512 * 1024];
    bool cleanup = true;

  public:
    bool instantiate()
    {
        module_inst =
            wasm_runtime_instantiate(module, 16 * 1024, 16 * 1024, &error);
        return module_inst != NULL;
    }

    /* Call an exported function that takes nothing and returns one i32 */
    bool call_i32(const char *name, int32_t *result)
    {
        uint32_t argv[1] = { 0 };
        bool ret;

        func_inst =
            wasm_runtime_lookup_function(module_inst, wasm_name_of(name));
        if (!func_inst)
            return false;

        exec_env = wasm_runtime_create_exec_env(module_inst, 16 * 1024);
        if (!exec_env)
            return false;

        ret = wasm_runtime_call_wasm(exec_env, func_inst, 0, argv);
        wasm_runtime_destroy_exec_env(exec_env);
        exec_env = NULL;

        if (ret)
            *result = (int32_t)argv[0];
        return ret;
    }
};

TEST_F(WasmGCTest, Test_app1)
{
    ASSERT_TRUE(load_wasm_file("test1.wasm"));
    ASSERT_TRUE(load_wasm_file("test2.wasm"));
    ASSERT_TRUE(load_wasm_file("test3.wasm"));
    ASSERT_TRUE(load_wasm_file("test4.wasm"));
    ASSERT_TRUE(load_wasm_file("test5.wasm"));
    ASSERT_TRUE(load_wasm_file("test6.wasm"));

    ASSERT_TRUE(load_wasm_file("struct1.wasm"));
    ASSERT_TRUE(load_wasm_file("struct2.wasm"));
    ASSERT_TRUE(load_wasm_file("struct3.wasm"));

    ASSERT_TRUE(load_wasm_file("func1.wasm"));
    ASSERT_TRUE(load_wasm_file("func2.wasm"));
}

TEST_F(WasmGCTest, Test_nested_struct)
{
    int32_t result = -1;

    /* A global whose initializer is a struct.new over another struct.new:
       what the field holds is a pointer to the nested initializer rather
       than a value, and only the operand kind the loader recorded tells the
       two apart. The fields are anyref, which is also what the module needs
       for the nested reference to be storable at all. */
    ASSERT_TRUE(load_wasm_file("nested_struct_field_any.wasm"));
    ASSERT_TRUE(instantiate());

    ASSERT_TRUE(call_i32("get_field1", &result));
    ASSERT_EQ(result, 10);
    ASSERT_TRUE(call_i32("get_field2_field1", &result));
    ASSERT_EQ(result, 20);
    ASSERT_TRUE(call_i32("get_field2_field2_field1", &result));
    ASSERT_EQ(result, 0);

    wasm_runtime_deinstantiate(module_inst);
    module_inst = NULL;
}

TEST_F(WasmGCTest, Test_nested_array)
{
    int32_t result = -1;

    /* The same for array.new_fixed: an i31 operand, a nested array.new_fixed
       and a nested array.new_default, none of which the element type alone
       can tell apart */
    ASSERT_TRUE(load_wasm_file("nested_array_elem_any.wasm"));
    ASSERT_TRUE(instantiate());

    ASSERT_TRUE(call_i32("get_elem0", &result));
    ASSERT_EQ(result, 10);
    ASSERT_TRUE(call_i32("get_elem1_elem0", &result));
    ASSERT_EQ(result, 20);
    /* the innermost array is an array.new_default, so its elements are null
       and reading one as an i31 traps -- do this last, it leaves the
       exception set on the instance */
    ASSERT_FALSE(call_i32("get_elem1_elem1_elem0", &result));

    wasm_runtime_deinstantiate(module_inst);
    module_inst = NULL;
}

TEST_F(WasmGCTest, Test_passive_elem_seg_other_table)
{
    int32_t result = -1;

    /* A passive element segment belongs to no table, so instantiation must
       neither write it anywhere nor type-check it against table 0 -- which is
       where the loader leaves its unused table_index. Here table 0 is i31ref
       and the segment is funcref, so checking the two would reject a valid
       module outright. */
    ASSERT_TRUE(load_wasm_file("passive_elem_seg_other_table.wasm"));
    ASSERT_TRUE(instantiate());

    ASSERT_TRUE(call_i32("init_other_table", &result));
    ASSERT_EQ(result, 7);

    wasm_runtime_deinstantiate(module_inst);
    module_inst = NULL;
}

TEST_F(WasmGCTest, Test_empty_rec_group)
{
    int32_t result = -1;

    /* The type section's count is a count of recursive-type entries, and an
       empty rec group is an entry that defines no type.  */
    ASSERT_TRUE(load_wasm_file("empty_rec_group.wasm"));
    ASSERT_TRUE(instantiate());

    ASSERT_TRUE(call_i32("array_len", &result));
    ASSERT_EQ(result, 5);
    ASSERT_TRUE(call_i32("struct_field", &result));
    ASSERT_EQ(result, 7);
    ASSERT_TRUE(call_i32("rec_group_is_intact", &result));
    ASSERT_EQ(result, 1);

    wasm_runtime_deinstantiate(module_inst);
    module_inst = NULL;
}

TEST_F(WasmGCTest, Test_only_empty_rec_groups)
{
    /* A type section made entirely of
       empty rec groups defines no types, so the count has to reach zero --
       and nothing downstream may assume it is non-zero. */
    ASSERT_TRUE(load_wasm_file("only_empty_rec_groups.wasm"));
    ASSERT_TRUE(instantiate());

    wasm_runtime_deinstantiate(module_inst);
    module_inst = NULL;
}

TEST_F(WasmGCTest, Test_extern_convert_const)
{
    int32_t result = -1;

    /* `extern.convert_any` and `any.convert_extern` are constant expressions.
       Each applies to a whole constant expression of its own, so the operand
       has to be kept as an expression through loading rather than flattened
       to the bare value it leaves behind -- and the externalize direction
       allocates, at instantiation, where there is no exec_env. */
    ASSERT_TRUE(load_wasm_file("extern_convert_const.wasm"));
    ASSERT_TRUE(instantiate());

    ASSERT_TRUE(call_i32("global_struct", &result));
    ASSERT_EQ(result, 55);
    ASSERT_TRUE(call_i32("global_null_any_to_extern", &result));
    ASSERT_EQ(result, 1);
    ASSERT_TRUE(call_i32("global_round_trip", &result));
    ASSERT_EQ(result, 7);
    ASSERT_TRUE(call_i32("global_null_extern_to_any", &result));
    ASSERT_EQ(result, 1);
    ASSERT_TRUE(call_i32("struct_field_extern", &result));
    ASSERT_EQ(result, 21);
    ASSERT_TRUE(call_i32("struct_field_any", &result));
    ASSERT_EQ(result, 6);
    ASSERT_TRUE(call_i32("table_initializer", &result));
    ASSERT_EQ(result, 44);
    ASSERT_TRUE(call_i32("elem_item", &result));
    ASSERT_EQ(result, 1);

    wasm_runtime_deinstantiate(module_inst);
    module_inst = NULL;
}

TEST_F(WasmGCTest, Test_array_new_elem)
{
    int32_t result = -1;

    /* array.new_elem builds an array out of an element segment's items, and
       an item is any constant expression of reference type -- not just a
       function index. The segment is spent the same way a data segment is, so
       a dropped one has nothing left to read. */
    ASSERT_TRUE(load_wasm_file("array_new_elem.wasm"));
    ASSERT_TRUE(instantiate());

    ASSERT_TRUE(call_i32("elem0", &result));
    ASSERT_EQ(result, 42);
    ASSERT_TRUE(call_i32("elem1_is_null", &result));
    ASSERT_EQ(result, 1);
    ASSERT_TRUE(call_i32("offset", &result));
    ASSERT_EQ(result, 7);
    ASSERT_TRUE(call_i32("funcref_elem", &result));
    ASSERT_EQ(result, 99);
    ASSERT_TRUE(call_i32("zero_len", &result));
    ASSERT_EQ(result, 0);

    /* the reads that go out of bounds; each leaves an exception behind */
    ASSERT_FALSE(call_i32("oob", &result));
    wasm_runtime_clear_exception(module_inst);
    ASSERT_FALSE(call_i32("dropped", &result));
    wasm_runtime_clear_exception(module_inst);
    ASSERT_TRUE(call_i32("zero_len_dropped", &result));
    ASSERT_EQ(result, 0);

    wasm_runtime_deinstantiate(module_inst);
    module_inst = NULL;
}

TEST_F(WasmGCTest, array_new_fixed_of_each_size)
{
    int32_t result;

    ASSERT_TRUE(load_wasm_file("array_new_fixed.wasm"));
    ASSERT_TRUE(instantiate());
    for (const char *func : { "i16", "i64", "f64", "i31ref", "structref" }) {
        result = -1;
        EXPECT_TRUE(call_i32(func, &result)) << func;
        EXPECT_EQ(result, 321) << func;
    }

    wasm_runtime_deinstantiate(module_inst);
    module_inst = NULL;
}

TEST_F(WasmGCTest, Test_array_init)
{
    int32_t result = -1;

    /* array.init_data and array.init_elem write into an array that already
       exists: the destination offset, the segment offset and the length are
       all checked, the segment offset counts bytes for a data segment and
       items for an element segment, and an item is any constant expression of
       reference type. */
    ASSERT_TRUE(load_wasm_file("array_init.wasm"));
    ASSERT_TRUE(instantiate());

    ASSERT_TRUE(call_i32("data_middle", &result));
    ASSERT_EQ(result, 108000);
    ASSERT_TRUE(call_i32("data_i32_elems", &result));
    ASSERT_EQ(result, 2);
    ASSERT_TRUE(call_i32("data_zero_len", &result));
    ASSERT_EQ(result, 1);
    ASSERT_TRUE(call_i32("elem_middle", &result));
    ASSERT_EQ(result, 7);
    ASSERT_TRUE(call_i32("elem_i31_item", &result));
    ASSERT_EQ(result, 6);
    ASSERT_TRUE(call_i32("elem_null_item", &result));
    ASSERT_EQ(result, 52);

    /* the calls that trap; each leaves an exception behind */
    const char *traps[] = { "oob_array",    "oob_data",     "oob_elem",
                            "data_dropped", "elem_dropped", "null_array" };
    for (size_t i = 0; i < sizeof(traps) / sizeof(traps[0]); i++) {
        wasm_runtime_clear_exception(module_inst);
        ASSERT_FALSE(call_i32(traps[i], &result)) << traps[i];
    }

    wasm_runtime_deinstantiate(module_inst);
    module_inst = NULL;
}

TEST_F(WasmGCTest, Test_elem_seg_once)
{
    int32_t result = -1;

    /* An element segment's items are constant expressions, and instantiation
       evaluates each of them exactly once: every later read of a segment --
       array.new_elem, table.init, array.init_elem -- hands back the same
       reference, and the references survive a collection for as long as the
       segment does. A segment is spent by instantiation if it is active or
       declarative, and by elem.drop if it is passive. */
    ASSERT_TRUE(load_wasm_file("elem_seg_once.wasm"));
    ASSERT_TRUE(instantiate());

    ASSERT_TRUE(call_i32("new_elem_same", &result));
    ASSERT_EQ(result, 1);
    ASSERT_TRUE(call_i32("table_init_same", &result));
    ASSERT_EQ(result, 1);
    ASSERT_TRUE(call_i32("init_elem_same", &result));
    ASSERT_EQ(result, 1);
    ASSERT_TRUE(call_i32("null_item", &result));
    ASSERT_EQ(result, 1);
    ASSERT_TRUE(call_i32("survives_gc", &result));
    ASSERT_EQ(result, 12345);
    ASSERT_TRUE(call_i32("active_landed", &result));
    ASSERT_EQ(result, 0);

    /* the reads of a spent segment; each traps and leaves an exception
       behind. read_dropped runs last: it drops the segment the others use. */
    const char *traps[] = { "read_active", "read_declarative", "read_dropped" };
    for (size_t i = 0; i < sizeof(traps) / sizeof(traps[0]); i++) {
        wasm_runtime_clear_exception(module_inst);
        ASSERT_FALSE(call_i32(traps[i], &result)) << traps[i];
    }

    wasm_runtime_deinstantiate(module_inst);
    module_inst = NULL;
}

TEST_F(WasmGCTest, Test_reuse_holes)
{
    int32_t result = 0;

    /* With little free memory, a small object goes to a hole of its size and
       leaves the large free chunks to the objects that fit nowhere else. */
    ASSERT_TRUE(load_wasm_file("reuse_holes.wasm"));
    ASSERT_TRUE(instantiate());
    ASSERT_TRUE(call_i32("fill_holes", &result))
        << wasm_runtime_get_exception(module_inst);
    ASSERT_EQ(result, 1);

    wasm_runtime_deinstantiate(module_inst);
    module_inst = NULL;
}

TEST_F(WasmGCTest, Test_get_table_func_inst_funcref_table)
{
    ASSERT_TRUE(load_wasm_file("table_funcref.wasm"));
    module_inst = wasm_runtime_instantiate(module, 8192, 8192, &error);
    ASSERT_NE(module_inst, nullptr) << error.text;

    EXPECT_NE(wasm_runtime_get_table_func_inst(module_inst, 1), nullptr);
    /* null element and out of range */
    EXPECT_EQ(wasm_runtime_get_table_func_inst(module_inst, 0), nullptr);
    EXPECT_EQ(wasm_runtime_get_table_func_inst(module_inst, 2), nullptr);

    wasm_runtime_deinstantiate(module_inst);
}

TEST_F(WasmGCTest, Test_get_table_func_inst_rejects_non_func_ref)
{
    ASSERT_TRUE(load_wasm_file("table_anyref_i31.wasm"));
    module_inst = wasm_runtime_instantiate(module, 8192, 8192, &error);
    ASSERT_NE(module_inst, nullptr) << error.text;

    exec_env = wasm_runtime_create_exec_env(module_inst, 8192);
    ASSERT_NE(exec_env, nullptr);
    func_inst = wasm_runtime_lookup_function(module_inst, wasm_name_of("init"));
    ASSERT_NE(func_inst, nullptr);
    ASSERT_TRUE(wasm_runtime_call_wasm(exec_env, func_inst, 0, NULL));

    /* element 1 is a non-null i31ref, it must not be read as a function
       object */
    EXPECT_EQ(wasm_runtime_get_table_func_inst(module_inst, 1), nullptr);
    EXPECT_EQ(wasm_runtime_get_table_func_inst(module_inst, 0), nullptr);

    wasm_runtime_destroy_exec_env(exec_env);
    wasm_runtime_deinstantiate(module_inst);
}

static void
count_finalizer(const wasm_obj_t obj, void *data)
{
    ++*(int *)data;
}

static int finalized[2];
static int watched;

static void
watch(wasm_exec_env_t exec_env, wasm_obj_t obj)
{
    wasm_obj_set_gc_finalizer(exec_env, obj, count_finalizer,
                              &finalized[watched++]);
}

TEST_F(WasmGCTest, Test_func_finalizers)
{
    static NativeSymbol symbols[] = { { WASM_NAME("watch"), (void *)watch,
                                        "(r)", NULL } };
    int32_t result = -1;

    /* The host sets a finalizer on what each of two ref.func of the same
       function gives: the second may not cancel the first */
    ASSERT_TRUE(wasm_runtime_register_natives(wasm_name_of("env"), symbols, 1));
    ASSERT_TRUE(load_wasm_file("func_finalizers.wasm"));
    ASSERT_TRUE(instantiate());
    ASSERT_TRUE(call_i32("go", &result));
    ASSERT_EQ(watched, 2);
    EXPECT_EQ(finalized[0], 1);
    EXPECT_EQ(finalized[1], 1);

    wasm_runtime_deinstantiate(module_inst);
    module_inst = NULL;
}

/* The value types that are references, each named: the one-byte ones, the
   0x63 and 0x64 that a heap type follows, and the stringref ones when the
   build has them */
TEST(WasmGCTypes, reference_types)
{
    std::set<uint8> refs = {
        REF_TYPE_ARRAYREF,        REF_TYPE_STRUCTREF,
        REF_TYPE_I31REF,          REF_TYPE_EQREF,
        REF_TYPE_ANYREF,          REF_TYPE_EXTERNREF,
        REF_TYPE_FUNCREF,         REF_TYPE_NULLREF,
        REF_TYPE_NULLEXTERNREF,   REF_TYPE_NULLFUNCREF,
        REF_TYPE_HT_NULLABLE,     REF_TYPE_HT_NON_NULLABLE,
#if WASM_ENABLE_EXCE_HANDLING != 0
        REF_TYPE_EXNREF,          REF_TYPE_NULLEXNREF,
#endif
#if WASM_ENABLE_STRINGREF != 0
        REF_TYPE_STRINGREF,       REF_TYPE_STRINGVIEWWTF8,
        REF_TYPE_STRINGVIEWWTF16, REF_TYPE_STRINGVIEWITER,
#endif
    };

    for (uint32 type = 0; type < 256; type++) {
        bool is_ref = refs.count((uint8)type) > 0;

        EXPECT_EQ(wasm_is_type_reftype((uint8)type), is_ref) << type;
        if (is_ref) {
            EXPECT_EQ(wasm_value_type_size((uint8)type), sizeof(void *))
                << type;
        }
    }
}

/* A type section of one rec group adds types to the count of the section:
   the loader's table of reference types, sized by that count, grows with
   them. Type i is (struct (field (ref null $i+1))), the last one refers to
   type 0; every field must get its own type back. */
TEST_F(WasmGCTest, rec_group_beyond_section_count)
{
    const uint32 count = 2000;
    Bytes group = { 0x4e },
          bytes = { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00 };

    append_leb(group, count);
    for (uint32 i = 0; i < count; i++) {
        /* struct, one field, (ref null $next), immutable */
        append(group, { 0x5f, 0x01, 0x63 });
        append_sleb(group, (int32)((i + 1) % count));
        group.push_back(0x00);
    }
    append_section(bytes, 0x01, vec(1, group));

    module = wasm_runtime_load(bytes.data(), (uint32)bytes.size(), &error);
    ASSERT_NE(module, nullptr) << error.text;

    WASMModule *wasm_module = (WASMModule *)module;

    ASSERT_EQ(wasm_module->type_count, count);
    for (uint32 i = 0; i < count; i++) {
        WASMStructType *type = (WASMStructType *)wasm_module->types[i];

        ASSERT_EQ(type->ref_type_map_count, 1u) << i;
        EXPECT_EQ(type->ref_type_maps[0].ref_type->ref_ht_typeidx.type_idx,
                  (int32)((i + 1) % count))
            << i;
        EXPECT_EQ(type->ref_type_maps[0].ref_type->ref_type,
                  (uint8)REF_TYPE_HT_NULLABLE)
            << i;
    }
    wasm_runtime_unload(module);
    module = NULL;
}

/* A global made from __heap_base is past the heap of the host too */
TEST_F(WasmGCTest, a_copy_of_the_heap_base_has_its_new_value)
{
    int32_t heap_base = 0, copy = 0;

    ASSERT_TRUE(load_wasm_file("heap_base_copy.wasm")) << error.text;
    ASSERT_TRUE(instantiate()) << error.text;
    ASSERT_TRUE(call_i32("heap_base", &heap_base));
    ASSERT_TRUE(call_i32("copy", &copy));
    EXPECT_GE(heap_base, 2048 + 16 * 1024);
    EXPECT_EQ(heap_base, copy);
    wasm_runtime_deinstantiate(module_inst);
    wasm_runtime_unload(module);
}

typedef FailingAllocTest WasmGCAllocTest;

/* A global whose expression is array.new_fixed of a concrete type: after the
   expression comes the insertion of the type of the global, and any of their
   allocations may fail without leaking the elements of the array */
TEST_F(WasmGCAllocTest, any_allocation_of_a_global_of_a_ref_type_may_fail)
{
    Bytes m = { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00 };

    /* (type $a (array i32)) */
    append_section(m, 0x01, { 0x01, 0x5e, 0x7f, 0x00 });
    /* (global (ref $a) (array.new_fixed $a 2 (i32.const 1) (i32.const 2))) */
    append_section(m, 0x06,
                   { 0x01, 0x64, 0x00, 0x00, 0x41, 0x01, 0x41, 0x02, 0xfb, 0x08,
                     0x00, 0x02, 0x0b });
    EXPECT_GT(load_failing_each_allocation(m), 0u);
}
