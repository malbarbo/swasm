/*
 * Copyright (C) 2019 Intel Corporation. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 * Changed by the authors of swasm from the file of WAMR
 */

#include "gc/gc_type.h"

void
wasm_dump_value_type(uint8 type, const WASMRefType *ref_type)
{
    switch (type) {
        case VALUE_TYPE_I32:
            os_printf("i32");
            break;
        case VALUE_TYPE_I64:
            os_printf("i64");
            break;
        case VALUE_TYPE_F32:
            os_printf("f32");
            break;
        case VALUE_TYPE_F64:
            os_printf("f64");
            break;
        case VALUE_TYPE_V128:
            os_printf("v128");
            break;
        case PACKED_TYPE_I8:
            os_printf("i8");
            break;
        case PACKED_TYPE_I16:
            os_printf("i16");
            break;
        case REF_TYPE_FUNCREF:
            os_printf("funcref");
            break;
        case REF_TYPE_EXTERNREF:
            os_printf("externref");
            break;
        case REF_TYPE_ANYREF:
            os_printf("anyref");
            break;
        case REF_TYPE_EQREF:
            os_printf("eqref");
            break;
        case REF_TYPE_HT_NULLABLE:
        case REF_TYPE_HT_NON_NULLABLE:
        {
            os_printf("(ref ");
            if (ref_type->ref_ht_common.nullable)
                os_printf("null ");
            if (wasm_is_refheaptype_common(&ref_type->ref_ht_common)) {
                switch (ref_type->ref_ht_common.heap_type) {
                    case HEAP_TYPE_FUNC:
                        os_printf("func");
                        break;
                    case HEAP_TYPE_EXTERN:
                        os_printf("extern");
                        break;
                    case HEAP_TYPE_ANY:
                        os_printf("any");
                        break;
                    case HEAP_TYPE_EQ:
                        os_printf("eq");
                        break;
                    case HEAP_TYPE_I31:
                        os_printf("i31");
                        break;
                    case HEAP_TYPE_STRUCT:
                        os_printf("struct");
                        break;
                    case HEAP_TYPE_ARRAY:
                        os_printf("array");
                        break;
                    case HEAP_TYPE_NONE:
                        os_printf("none");
                        break;
                    case HEAP_TYPE_NOFUNC:
                        os_printf("nofunc");
                        break;
                    case HEAP_TYPE_NOEXTERN:
                        os_printf("noextern");
                        break;
                    case HEAP_TYPE_EXN:
                        os_printf("exn");
                        break;
                    case HEAP_TYPE_NOEXN:
                        os_printf("noexn");
                        break;
                    default:
                        bh_assert(0);
                        break;
                }
            }
            else if (wasm_is_refheaptype_typeidx(&ref_type->ref_ht_common)) {
                os_printf("%" PRId32, ref_type->ref_ht_typeidx.type_idx);
            }
            else {
                bh_assert(0);
            }
            os_printf(")");
            break;
        }
        case REF_TYPE_I31REF:
            os_printf("i31ref");
            break;
        case REF_TYPE_STRUCTREF:
            os_printf("structref");
            break;
        case REF_TYPE_ARRAYREF:
            os_printf("arrayref");
            break;
        case REF_TYPE_NULLREF:
            os_printf("nullref");
            break;
        case REF_TYPE_NULLFUNCREF:
            os_printf("nullfuncref");
            break;
        case REF_TYPE_NULLEXTERNREF:
            os_printf("nullexternref");
            break;
        case REF_TYPE_EXNREF:
            os_printf("exnref");
            break;
        case REF_TYPE_NULLEXNREF:
            os_printf("nullexnref");
            break;
        default:
            bh_assert(0);
    }
}

void
wasm_dump_func_type(const WASMFuncType *type)
{
    uint32 i, j = 0;
    const WASMRefType *ref_type = NULL;

    if (type->base_type.parent_type_idx != (uint32)-1) {
        if (!type->base_type.is_sub_final)
            os_printf("sub ");
        else
            os_printf("sub final ");
        os_printf("%" PRIu32 " ", type->base_type.parent_type_idx);
    }

    os_printf("func [");

    for (i = 0; i < type->param_count; i++) {
        if (wasm_is_type_multi_byte_type(type->types[i])) {
            bh_assert(j < type->ref_type_map_count);
            bh_assert(i == type->ref_type_maps[j].index);
            ref_type = type->ref_type_maps[j++].ref_type;
        }
        else
            ref_type = NULL;
        wasm_dump_value_type(type->types[i], ref_type);
        if (i < (uint32)type->param_count - 1)
            os_printf(" ");
    }

    os_printf("] -> [");

    for (; i < (uint32)(type->param_count + type->result_count); i++) {
        if (wasm_is_type_multi_byte_type(type->types[i])) {
            bh_assert(j < type->ref_type_map_count);
            bh_assert(i == type->ref_type_maps[j].index);
            ref_type = type->ref_type_maps[j++].ref_type;
        }
        else
            ref_type = NULL;
        wasm_dump_value_type(type->types[i], ref_type);
        if (i < (uint32)type->param_count + type->result_count - 1)
            os_printf(" ");
    }

    os_printf("]\n");
}

void
wasm_dump_struct_type(const WASMStructType *type)
{
    uint32 i, j = 0;
    const WASMRefType *ref_type = NULL;

    if (type->base_type.parent_type_idx != (uint32)-1) {
        if (!type->base_type.is_sub_final)
            os_printf("sub ");
        else
            os_printf("sub final ");
        os_printf("%" PRIu32 " ", type->base_type.parent_type_idx);
    }

    os_printf("struct");

    for (i = 0; i < type->field_count; i++) {
        os_printf(" (field ");
        if (type->fields[i].field_flags & 1)
            os_printf("(mut ");
        if (wasm_is_type_multi_byte_type(type->fields[i].field_type)) {
            bh_assert(j < type->ref_type_map_count);
            bh_assert(i == type->ref_type_maps[j].index);
            ref_type = type->ref_type_maps[j++].ref_type;
        }
        else
            ref_type = NULL;
        wasm_dump_value_type(type->fields[i].field_type, ref_type);
        if (type->fields[i].field_flags & 1)
            os_printf(")");
        os_printf(")");
    }

    os_printf("\n");
}

void
wasm_dump_array_type(const WASMArrayType *type)
{
    if (type->base_type.parent_type_idx != (uint32)-1) {
        if (!type->base_type.is_sub_final)
            os_printf("sub ");
        else
            os_printf("sub final ");
        os_printf("%" PRIu32 " ", type->base_type.parent_type_idx);
    }

    os_printf("array ");

    if (type->elem_flags & 1)
        os_printf("(mut ");
    wasm_dump_value_type(type->elem_type, type->elem_ref_type);
    if (type->elem_flags & 1)
        os_printf(")");
    os_printf("\n");
}

bool
wasm_value_types_is_subtype_of(const uint8 *types1,
                               const WASMRefTypeMap *ref_type_maps1,
                               const uint8 *types2,
                               const WASMRefTypeMap *ref_type_maps2,
                               uint32 value_type_count,
                               const WASMTypePtr *types, uint32 type_count)
{
    uint32 i;
    WASMRefType *ref_type1, *ref_type2;

    for (i = 0; i < value_type_count; i++) {
        ref_type1 = ref_type2 = NULL;
        if (wasm_is_type_multi_byte_type(types1[i])) {
            ref_type1 = ref_type_maps1->ref_type;
            ref_type_maps1++;
        }
        if (wasm_is_type_multi_byte_type(types2[i])) {
            ref_type2 = ref_type_maps2->ref_type;
            ref_type_maps2++;
        }
        if (!wasm_reftype_is_subtype_of(types1[i], ref_type1, types2[i],
                                        ref_type2, types, type_count)) {
            return false;
        }
    }
    return true;
}

/* The type tables two types are read against: a single module's, or, for an
   import, the importing and the exporting modules', where a type index of
   one means nothing in the other */
typedef struct TypeTables {
    const WASMTypePtr *types1;
    const WASMTypePtr *types2;
    /* Across modules: for each rec group of types1, by the index of its first
       type, the first type of the rec group of types2 it was found equal to,
       so that a group referred to many times is compared once. An entry is
       NULL when nothing was found yet. */
    const WASMType **equal_groups;
    /* Across modules: how many rec groups are being compared, one inside
       the other */
    uint32 depth;
} TypeTables;

/* How deep a comparison across modules may follow references out of rec
   groups: each level takes native stack, and the types come from modules
   not trusted. Types nested deeper are not found equal. */
#define TYPE_COMPARISON_MAX_DEPTH 1024

static bool
type_equal(const WASMType *type1, const WASMType *type2, TypeTables *tables);

/* Whether the rec groups of two types, from different modules, are the same:
   the same size, and their types equal one to one */
static bool
rec_group_equal(const WASMType *type1, const WASMType *type2,
                TypeTables *tables)
{
    uint32 begin1 = type1->rec_begin_type_idx;
    uint32 begin2 = type2->rec_begin_type_idx;
    uint32 i;

    bh_assert(tables->types1 != tables->types2);

    if (type1->rec_count != type2->rec_count
        || type1->rec_idx != type2->rec_idx)
        return false;

    if (tables->equal_groups[begin1] == tables->types2[begin2])
        return true;

    if (tables->depth >= TYPE_COMPARISON_MAX_DEPTH)
        return false;

    tables->depth++;
    for (i = 0; i < type1->rec_count; i++) {
        if (!type_equal(tables->types1[begin1 + i], tables->types2[begin2 + i],
                        tables)) {
            tables->depth--;
            return false;
        }
    }
    tables->depth--;

    tables->equal_groups[begin1] = tables->types2[begin2];
    return true;
}

/* Whether two types are the same defined type. In one module equal types
   share a WASMType; across modules their rec groups are compared. A type
   outside the rec group it is referred from comes before that group, so the
   comparison ends. */
static bool
defined_type_equal(const WASMType *type1, const WASMType *type2,
                   TypeTables *tables)
{
    if (tables->types1 == tables->types2)
        return type1 == type2;
    return rec_group_equal(type1, type2, tables);
}

/* Whether two type indexes, each read in its own rec group of rec_count
   types, refer to the same type */
static bool
rec_type_idx_equal(uint32 type_idx1, uint32 type_idx2,
                   uint32 rec_begin_type_idx1, uint32 rec_begin_type_idx2,
                   uint32 rec_count, TypeTables *tables)
{
    bool in_group1 = type_idx1 >= rec_begin_type_idx1
                     && type_idx1 < rec_begin_type_idx1 + rec_count;
    bool in_group2 = type_idx2 >= rec_begin_type_idx2
                     && type_idx2 < rec_begin_type_idx2 + rec_count;

    if (in_group1 || in_group2)
        /* The converted iso-recursive types should be the same */
        return in_group1 && in_group2
               && type_idx1 - rec_begin_type_idx1
                      == type_idx2 - rec_begin_type_idx2;

    return defined_type_equal(tables->types1[type_idx1],
                              tables->types2[type_idx2], tables);
}

static bool
rec_ref_type_equal(const WASMRefType *ref_type1, const WASMRefType *ref_type2,
                   uint32 rec_begin_type_idx1, uint32 rec_begin_type_idx2,
                   uint32 rec_count, TypeTables *tables)
{
    if (!wasm_is_refheaptype_typeidx(&ref_type1->ref_ht_common)
        || !wasm_is_refheaptype_typeidx(&ref_type2->ref_ht_common))
        return ref_type1->ref_ht_common.heap_type
                       == ref_type2->ref_ht_common.heap_type
                   ? true
                   : false;

    /* Now both ref types are type of (ref type_idx) */
    return rec_type_idx_equal(
        ref_type1->ref_ht_typeidx.type_idx, ref_type2->ref_ht_typeidx.type_idx,
        rec_begin_type_idx1, rec_begin_type_idx2, rec_count, tables);
}

static bool
func_type_equal(const WASMFuncType *type1, const WASMFuncType *type2,
                TypeTables *tables)
{
    uint32 i, j = 0;

    if (type1 == type2)
        return true;

    if (type1->param_count != type2->param_count
        || type1->result_count != type2->result_count
        || type1->ref_type_map_count != type2->ref_type_map_count)
        return false;

    for (i = 0; i < (uint32)(type1->param_count + type1->result_count); i++) {
        if (type1->types[i] != type2->types[i])
            return false;

        if (wasm_is_type_multi_byte_type(type1->types[i])) {
            const WASMRefType *ref_type1, *ref_type2;

            bh_assert(j < type1->ref_type_map_count);
            bh_assert(i == type1->ref_type_maps[j].index
                      && i == type2->ref_type_maps[j].index);

            ref_type1 = type1->ref_type_maps[j].ref_type;
            ref_type2 = type2->ref_type_maps[j].ref_type;

            if (!rec_ref_type_equal(ref_type1, ref_type2,
                                    type1->base_type.rec_begin_type_idx,
                                    type2->base_type.rec_begin_type_idx,
                                    type1->base_type.rec_count, tables))
                return false;

            j++;
        }
    }

    return true;
}

bool
wasm_func_type_equal(const WASMFuncType *type1, const WASMFuncType *type2,
                     const WASMTypePtr *types, uint32 type_count)
{
    TypeTables tables = { types, types, NULL, 0 };
    (void)type_count;
    return func_type_equal(type1, type2, &tables);
}

static bool
struct_type_equal(const WASMStructType *type1, const WASMStructType *type2,
                  TypeTables *tables)
{
    uint32 i, j = 0;

    if (type1 == type2)
        return true;

    if (type1->field_count != type2->field_count
        || type1->ref_type_map_count != type2->ref_type_map_count)
        return false;

    for (i = 0; i < type1->field_count; i++) {
        if (type1->fields[i].field_type != type2->fields[i].field_type
            || type1->fields[i].field_flags != type2->fields[i].field_flags)
            return false;

        if (wasm_is_type_multi_byte_type(type1->fields[i].field_type)) {
            const WASMRefType *ref_type1, *ref_type2;

            bh_assert(j < type1->ref_type_map_count);
            bh_assert(i == type1->ref_type_maps[j].index
                      && i == type2->ref_type_maps[j].index);

            ref_type1 = type1->ref_type_maps[j].ref_type;
            ref_type2 = type2->ref_type_maps[j].ref_type;

            if (!rec_ref_type_equal(ref_type1, ref_type2,
                                    type1->base_type.rec_begin_type_idx,
                                    type2->base_type.rec_begin_type_idx,
                                    type1->base_type.rec_count, tables))
                return false;

            j++;
        }
    }

    return true;
}

bool
wasm_struct_type_equal(const WASMStructType *type1, const WASMStructType *type2,
                       const WASMTypePtr *types, uint32 type_count)
{
    TypeTables tables = { types, types, NULL, 0 };
    (void)type_count;
    return struct_type_equal(type1, type2, &tables);
}

static bool
array_type_equal(const WASMArrayType *type1, const WASMArrayType *type2,
                 TypeTables *tables)
{
    if (type1 == type2)
        return true;

    if (type1->elem_flags != type2->elem_flags)
        return false;

    if (type1->elem_type != type2->elem_type)
        return false;

    if (!wasm_is_type_multi_byte_type(type1->elem_type))
        return true;

    return rec_ref_type_equal(type1->elem_ref_type, type2->elem_ref_type,
                              type1->base_type.rec_begin_type_idx,
                              type2->base_type.rec_begin_type_idx,
                              type1->base_type.rec_count, tables);
}

bool
wasm_array_type_equal(const WASMArrayType *type1, const WASMArrayType *type2,
                      const WASMTypePtr *types, uint32 type_count)
{
    TypeTables tables = { types, types, NULL, 0 };
    (void)type_count;
    return array_type_equal(type1, type2, &tables);
}

/* type_hash in wasm_loader.c hashes the fields compared here, to find equal
   rec groups: equal types must have equal hashes, so a field that stops being
   compared, or is compared more loosely, changes there too. write_type in
   gc_canon_type.c writes the same fields, to compare rec groups of different
   modules. */
static bool
type_equal(const WASMType *type1, const WASMType *type2, TypeTables *tables)
{
    uint32 parent_type_idx1 = type1->parent_type_idx;
    uint32 parent_type_idx2 = type2->parent_type_idx;

    if (type1 == type2)
        return true;

    if (!(type1->type_flag == type2->type_flag
          && type1->is_sub_final == type2->is_sub_final
          && type1->rec_count == type2->rec_count
          && type1->rec_idx == type2->rec_idx))
        return false;

    if ((parent_type_idx1 == (uint32)-1) != (parent_type_idx2 == (uint32)-1))
        return false;

    if (parent_type_idx1 != (uint32)-1
        && !rec_type_idx_equal(
            parent_type_idx1, parent_type_idx2, type1->rec_begin_type_idx,
            type2->rec_begin_type_idx, type1->rec_count, tables))
        return false;

    if (wasm_type_is_func_type(type1))
        return func_type_equal((WASMFuncType *)type1, (WASMFuncType *)type2,
                               tables);
    else if (wasm_type_is_struct_type(type1))
        return struct_type_equal((WASMStructType *)type1,
                                 (WASMStructType *)type2, tables);
    else if (wasm_type_is_array_type(type1))
        return array_type_equal((WASMArrayType *)type1, (WASMArrayType *)type2,
                                tables);

    bh_assert(0);
    return false;
}

bool
wasm_type_equal(const WASMType *type1, const WASMType *type2,
                const WASMTypePtr *types, uint32 type_count)
{
    TypeTables tables = { types, types, NULL, 0 };
    (void)type_count;
    return type_equal(type1, type2, &tables);
}

/* Starts a comparison of types from types1 with types from types2 in
   another module. Without the table of the rec groups found equal, a group
   reached along many paths would be compared once for each, so no table
   means no comparison: false. */
static bool
tables_init(TypeTables *tables, const WASMTypePtr *types1, uint32 type_count1,
            const WASMTypePtr *types2)
{
    uint64 size = sizeof(WASMType *) * (uint64)type_count1;

    bh_assert(types1 != types2);
    tables->types1 = types1;
    tables->types2 = types2;
    tables->depth = 0;
    if (size == 0 || size >= UINT32_MAX
        || !(tables->equal_groups = wasm_runtime_malloc((uint32)size)))
        return false;
    memset((void *)tables->equal_groups, 0, (uint32)size);
    return true;
}

static void
tables_destroy(TypeTables *tables)
{
    wasm_runtime_free((void *)tables->equal_groups);
}

bool
wasm_type_equal_across_modules(const WASMType *type1, const WASMTypePtr *types1,
                               uint32 type_count1, const WASMType *type2,
                               const WASMTypePtr *types2, uint32 type_count2)
{
    TypeTables tables;
    bool ret;

    (void)type_count2;
    if (!tables_init(&tables, types1, type_count1, types2))
        return false;
    ret = defined_type_equal(type1, type2, &tables);
    tables_destroy(&tables);
    return ret;
}

bool
wasm_type_is_subtype_of_across_modules(
    const WASMType *type1, const WASMTypePtr *types1, uint32 type_count1,
    const WASMType *type2, const WASMTypePtr *types2, uint32 type_count2)
{
    TypeTables tables;
    bool ret;

    (void)type_count2;
    /* Equal types have equal super types, so only the super type of type1
       as deep as type2 can be it */
    if (type1->inherit_depth < type2->inherit_depth)
        return false;
    while (type1->inherit_depth > type2->inherit_depth)
        type1 = type1->parent_type;

    /* A function type alone in its rec group that refers to no other type
       needs no table of the rec groups found equal. A call_indirect of a
       function of another module compares types at each call. */
    if (wasm_type_is_func_type(type1) && type1->rec_count == 1
        && type1->parent_type_idx == (uint32)-1
        && ((const WASMFuncType *)type1)->ref_type_map_count == 0) {
        TypeTables no_groups = { types1, types2, NULL, 0 };

        return type_equal(type1, type2, &no_groups);
    }

    if (!tables_init(&tables, types1, type_count1, types2))
        return false;
    ret = defined_type_equal(type1, type2, &tables);
    tables_destroy(&tables);
    return ret;
}

int32
wasm_type_find_super_type_across_modules(const WASMType *type1,
                                         const WASMTypePtr *types1,
                                         uint32 type_count1,
                                         const WASMTypePtr *types2,
                                         uint32 type_count2)
{
    TypeTables tables;
    int32 found = -1;
    uint32 i;

    if (!tables_init(&tables, types1, type_count1, types2))
        return -1;
    for (; type1 && found < 0; type1 = type1->parent_type) {
        for (i = 0; i < type_count2; i++) {
            if (types2[i]->inherit_depth == type1->inherit_depth
                && types2[i]->type_flag == type1->type_flag
                && defined_type_equal(type1, types2[i], &tables)) {
                found = (int32)i;
                break;
            }
        }
    }
    tables_destroy(&tables);
    return found;
}

bool
wasm_func_type_is_subtype_of(const WASMFuncType *type1,
                             const WASMFuncType *type2,
                             const WASMTypePtr *types, uint32 type_count)
{
    const WASMRefType *ref_type1 = NULL, *ref_type2 = NULL;
    uint32 i, j1 = 0, j2 = 0;

    if (type1 == type2)
        return true;

    if (type1->param_count != type2->param_count
        || type1->result_count != type2->result_count)
        return false;

    for (i = 0; i < type1->param_count; i++) {
        if (wasm_is_type_multi_byte_type(type1->types[i])) {
            bh_assert(j1 < type1->ref_type_map_count);
            ref_type1 = type1->ref_type_maps[j1++].ref_type;
        }
        if (wasm_is_type_multi_byte_type(type2->types[i])) {
            bh_assert(j2 < type2->ref_type_map_count);
            ref_type2 = type2->ref_type_maps[j2++].ref_type;
        }
        if (!wasm_reftype_is_subtype_of(type2->types[i], ref_type2,
                                        type1->types[i], ref_type1, types,
                                        type_count)) {
            return false;
        }
    }

    for (; i < (uint32)(type1->param_count + type1->result_count); i++) {
        if (wasm_is_type_multi_byte_type(type1->types[i])) {
            bh_assert(j1 < type1->ref_type_map_count);
            ref_type1 = type1->ref_type_maps[j1++].ref_type;
        }
        if (wasm_is_type_multi_byte_type(type2->types[i])) {
            bh_assert(j2 < type2->ref_type_map_count);
            ref_type2 = type2->ref_type_maps[j2++].ref_type;
        }
        if (!wasm_reftype_is_subtype_of(type1->types[i], ref_type1,
                                        type2->types[i], ref_type2, types,
                                        type_count)) {
            return false;
        }
    }

    return true;
}

bool
wasm_func_type_result_is_subtype_of(const WASMFuncType *type1,
                                    const WASMFuncType *type2,
                                    const WASMTypePtr *types, uint32 type_count)
{
    const WASMRefType *ref_type1 = NULL, *ref_type2 = NULL;
    const WASMRefTypeMap *ref_type_map1, *ref_type_map2;
    uint32 i;

    if (type1 == type2)
        return true;

    if (type1->result_count != type2->result_count)
        return false;

    ref_type_map1 = type1->result_ref_type_maps;
    ref_type_map2 = type2->result_ref_type_maps;

    for (i = 0; i < type1->result_count; i++) {
        ref_type1 = ref_type2 = NULL;
        if (wasm_is_type_multi_byte_type(
                type1->types[type1->param_count + i])) {
            bh_assert(ref_type_map1
                      && ref_type_map1->index == type1->param_count + i);
            ref_type1 = ref_type_map1->ref_type;
            ref_type_map1++;
        }
        if (wasm_is_type_multi_byte_type(
                type2->types[type2->param_count + i])) {
            bh_assert(ref_type_map2
                      && ref_type_map2->index == type2->param_count + i);
            ref_type2 = ref_type_map2->ref_type;
            ref_type_map2++;
        }
        if (!wasm_reftype_is_subtype_of(type1->types[type1->param_count + i],
                                        ref_type1,
                                        type2->types[type2->param_count + i],
                                        ref_type2, types, type_count)) {
            return false;
        }
    }
    return true;
}

bool
wasm_struct_type_is_subtype_of(const WASMStructType *type1,
                               const WASMStructType *type2,
                               const WASMTypePtr *types, uint32 type_count)
{
    const WASMRefType *ref_type1 = NULL, *ref_type2 = NULL;
    uint32 i, j1 = 0, j2 = 0;

    /**
     * A structure type is a supertype of another structure type if
     *   its field list is a prefix of the other (width subtyping).
     * A structure type also is a supertype of another structure type
     *   if they have the same fields and for each field type:
     *     The field is mutable in both types and the storage types
     *       are the same.
     *     The field is immutable in both types and their storage types
     *       are in (covariant) subtype relation (depth subtyping).
     */

    if (type1 == type2)
        return true;

    if (type1->field_count > type2->field_count) {
        /* Check whether type1's field list is a prefix of type2 */
        for (i = 0; i < type2->field_count; i++) {
            if (type1->fields[i].field_flags != type2->fields[i].field_flags)
                return false;
            if (wasm_is_type_multi_byte_type(type1->fields[i].field_type)) {
                bh_assert(j1 < type1->ref_type_map_count);
                ref_type1 = type1->ref_type_maps[j1++].ref_type;
            }
            if (wasm_is_type_multi_byte_type(type2->fields[i].field_type)) {
                bh_assert(j2 < type2->ref_type_map_count);
                ref_type2 = type2->ref_type_maps[j2++].ref_type;
            }
            if (!wasm_reftype_is_subtype_of(type1->fields[i].field_type,
                                            ref_type1,
                                            type2->fields[i].field_type,
                                            ref_type2, types, type_count)) {
                return false;
            }
        }
        return true;
    }
    else if (type1->field_count == type2->field_count) {
        /* Check each field's flag and type */
        for (i = 0; i < type1->field_count; i++) {
            if (type1->fields[i].field_flags != type2->fields[i].field_flags)
                return false;

            if (type1->fields[i].field_flags & 1) {
                /* The field is mutable in both types: the storage types
                   must be the same */
                if (type1->fields[i].field_type != type2->fields[i].field_type)
                    return false;
                if (wasm_is_type_multi_byte_type(type1->fields[i].field_type)) {
                    bh_assert(j1 < type1->ref_type_map_count);
                    bh_assert(j2 < type2->ref_type_map_count);
                    ref_type1 = type1->ref_type_maps[j1++].ref_type;
                    ref_type2 = type2->ref_type_maps[j2++].ref_type;
                    if (!wasm_reftype_equal(ref_type1->ref_type, ref_type1,
                                            ref_type2->ref_type, ref_type2,
                                            types, type_count))
                        return false;
                }
            }
            else {
                /* The field is immutable in both types: their storage types
                   must be in (covariant) subtype relation (depth subtyping) */
                if (wasm_is_type_multi_byte_type(type1->fields[i].field_type)) {
                    bh_assert(j1 < type1->ref_type_map_count);
                    ref_type1 = type1->ref_type_maps[j1++].ref_type;
                }
                if (wasm_is_type_multi_byte_type(type2->fields[i].field_type)) {
                    bh_assert(j2 < type2->ref_type_map_count);
                    ref_type2 = type2->ref_type_maps[j2++].ref_type;
                }
                if (!wasm_reftype_is_subtype_of(type1->fields[i].field_type,
                                                ref_type1,
                                                type2->fields[i].field_type,
                                                ref_type2, types, type_count))
                    return false;
            }
        }
        return true;
    }

    return false;
}

bool
wasm_array_type_is_subtype_of(const WASMArrayType *type1,
                              const WASMArrayType *type2,
                              const WASMTypePtr *types, uint32 type_count)
{
    /**
     * An array type is a supertype of another array type if:
     *   Both element types are mutable and the storage types are the same.
     *   Both element types are immutable and their storage types are in
     *     (covariant) subtype relation (depth subtyping).
     */

    if (type1->elem_flags != type2->elem_flags)
        return false;

    if (type1->elem_flags & 1) {
        /* The elem is mutable in both types: the storage types
           must be the same */
        return wasm_reftype_equal(type1->elem_type, type1->elem_ref_type,
                                  type2->elem_type, type2->elem_ref_type, types,
                                  type_count);
    }
    else {
        /* The elem is immutable in both types: their storage types
           must be in (covariant) subtype relation (depth subtyping) */
        return wasm_reftype_is_subtype_of(
            type1->elem_type, type1->elem_ref_type, type2->elem_type,
            type2->elem_ref_type, types, type_count);
    }
    return false;
}

bool
wasm_type_is_subtype_of(const WASMType *type1, const WASMType *type2,
                        const WASMTypePtr *types, uint32 type_count)
{
    if (type1 == type2)
        return true;

    if (type1->type_flag != type2->type_flag)
        return false;

    if (wasm_type_is_func_type(type1))
        return wasm_func_type_is_subtype_of(
            (WASMFuncType *)type1, (WASMFuncType *)type2, types, type_count);
    else if (wasm_type_is_struct_type(type1))
        return wasm_struct_type_is_subtype_of((WASMStructType *)type1,
                                              (WASMStructType *)type2, types,
                                              type_count);
    else if (wasm_type_is_array_type(type1))
        return wasm_array_type_is_subtype_of(
            (WASMArrayType *)type1, (WASMArrayType *)type2, types, type_count);

    bh_assert(0);
    return false;
}

uint32
wasm_reftype_size(uint8 type)
{
    if (type == VALUE_TYPE_I32 || type == VALUE_TYPE_F32)
        return 4;
    else if (type == VALUE_TYPE_I64 || type == VALUE_TYPE_F64)
        return 8;
    else if (wasm_is_type_reftype(type))
        return sizeof(uintptr_t);
    else if (type == PACKED_TYPE_I8)
        return 1;
    else if (type == PACKED_TYPE_I16)
        return 2;
    else if (type == VALUE_TYPE_V128)
        return 16;
    else {
        bh_assert(0);
        return 0;
    }

    return 0;
}

uint32
wasm_reftype_struct_size(const WASMRefType *ref_type)
{
    bh_assert(wasm_is_reftype_htref_nullable(ref_type->ref_type)
              || wasm_is_reftype_htref_non_nullable(ref_type->ref_type));
    bh_assert(wasm_is_refheaptype_typeidx(&ref_type->ref_ht_common)
              || wasm_is_refheaptype_common(&ref_type->ref_ht_common));

    return (uint32)sizeof(RefHeapType_Common);
}

bool
wasm_refheaptype_equal(const RefHeapType_Common *ref_heap_type1,
                       const RefHeapType_Common *ref_heap_type2,
                       const WASMTypePtr *types, uint32 type_count)
{
    if (ref_heap_type1 == ref_heap_type2)
        return true;

    if (ref_heap_type1->ref_type != ref_heap_type2->ref_type)
        return false;

    if (ref_heap_type1->heap_type != ref_heap_type2->heap_type) {
        if (wasm_is_refheaptype_typeidx(ref_heap_type1)
            && wasm_is_refheaptype_typeidx(ref_heap_type2)) {
            if (ref_heap_type1->heap_type == ref_heap_type2->heap_type)
                return true;
            else
                /* the type_count may be 0 when called from reftype_equal */
                return ((uint32)ref_heap_type1->heap_type < type_count
                        && (uint32)ref_heap_type2->heap_type < type_count
                        && types[ref_heap_type1->heap_type]
                               == types[ref_heap_type2->heap_type])
                           ? true
                           : false;
        }
        return false;
    }

    /* No need to check extra info for common types and (type i)
       as their heap_types are the same */
    return true;
}

bool
wasm_reftype_equal(uint8 type1, const WASMRefType *reftype1, uint8 type2,
                   const WASMRefType *reftype2, const WASMTypePtr *types,
                   uint32 type_count)
{
    /* For (ref null func/extern/any/eq/i31/struct/array/none/nofunc/noextern),
       they are same as funcref/externref/anyref/eqref/i31ref/structref/arayref/
       nullref/nullfuncref/nullexternref, and have been converted into to the
       related one-byte type when loading, so here we don't consider the
       situations again:
         one is (ref null func/extern/any/eq/i31/struct/array/..),
         the other is
       funcref/externref/anyref/eqref/i31ref/structref/arrayref/.. */
    if (type1 != type2)
        return false;

    if (!wasm_is_type_multi_byte_type(type1))
        /* one byte type */
        return true;

    bh_assert(type1 == (uint8)REF_TYPE_HT_NULLABLE
              || type1 == (uint8)REF_TYPE_HT_NON_NULLABLE);

    /* (ref null ht) or (ref ht) */
    return wasm_refheaptype_equal((RefHeapType_Common *)reftype1,
                                  (RefHeapType_Common *)reftype2, types,
                                  type_count);
}

inline static bool
wasm_is_reftype_supers_of_eq(uint8 type)
{
    return (type == REF_TYPE_EQREF || type == REF_TYPE_ANYREF) ? true : false;
}

inline static bool
wasm_is_reftype_supers_of_i31(uint8 type)
{
    return (type == REF_TYPE_I31REF || wasm_is_reftype_supers_of_eq(type))
               ? true
               : false;
}

inline static bool
wasm_is_reftype_supers_of_struct(uint8 type)
{
    return (type == REF_TYPE_STRUCTREF || wasm_is_reftype_supers_of_eq(type))
               ? true
               : false;
}

inline static bool
wasm_is_reftype_supers_of_array(uint8 type)
{
    return (type == REF_TYPE_ARRAYREF || wasm_is_reftype_supers_of_eq(type))
               ? true
               : false;
}

inline static bool
wasm_is_reftype_supers_of_func(uint8 type)
{
    return (type == REF_TYPE_FUNCREF) ? true : false;
}

#if WASM_ENABLE_STRINGREF != 0
inline static bool
wasm_is_reftype_supers_of_string(uint8 type)
{
    return (type == REF_TYPE_STRINGREF || type == REF_TYPE_ANYREF) ? true
                                                                   : false;
}
#endif

inline static bool
wasm_is_reftype_supers_of_none(uint8 type, const WASMRefType *ref_type,
                               const WASMTypePtr *types, uint32 type_count)
{
    if (type == REF_TYPE_NULLREF || type == REF_TYPE_I31REF
        || type == REF_TYPE_STRUCTREF || type == REF_TYPE_ARRAYREF
        || wasm_is_reftype_supers_of_eq(type)
#if WASM_ENABLE_STRINGREF != 0
        || type == REF_TYPE_STRINGREF
#endif
    )
        return true;

    if (type == REF_TYPE_HT_NULLABLE && ref_type != NULL
        && wasm_is_refheaptype_typeidx(&ref_type->ref_ht_common)
        && (types[ref_type->ref_ht_typeidx.type_idx]->type_flag
                == WASM_TYPE_STRUCT
            || types[ref_type->ref_ht_typeidx.type_idx]->type_flag
                   == WASM_TYPE_ARRAY))
        return true;

    return false;
}

inline static bool
wasm_is_reftype_supers_of_nofunc(uint8 type, const WASMRefType *ref_type,
                                 const WASMTypePtr *types, uint32 type_count)
{
    if (type == REF_TYPE_NULLFUNCREF || type == REF_TYPE_FUNCREF)
        return true;

    if (type == REF_TYPE_HT_NULLABLE && ref_type != NULL
        && wasm_is_refheaptype_typeidx(&ref_type->ref_ht_common)
        && (types[ref_type->ref_ht_typeidx.type_idx]->type_flag
            == WASM_TYPE_FUNC))
        return true;

    return false;
}

inline static bool
wasm_is_reftype_supers_of_noextern(uint8 type)
{
    return (type == REF_TYPE_NULLEXTERNREF || type == REF_TYPE_EXTERNREF)
               ? true
               : false;
}

inline static bool
wasm_is_reftype_supers_of_noexn(uint8 type)
{
    return (type == REF_TYPE_NULLEXNREF || type == REF_TYPE_EXNREF) ? true
                                                                    : false;
}

/* Whether type1 is one of super types of type2 */
static bool
wasm_type_is_supers_of(const WASMType *type1, const WASMType *type2)
{
    uint32 i, inherit_depth_diff;

    if (type1 == type2)
        return true;

    if (!(type1->root_type == type2->root_type
          && type1->inherit_depth < type2->inherit_depth))
        return false;

    inherit_depth_diff = type2->inherit_depth - type1->inherit_depth;
    for (i = 0; i < inherit_depth_diff; i++) {
        type2 = type2->parent_type;
        if (type2 == type1)
            return true;
    }

    return false;
}

bool
wasm_func_type_is_super_of(const WASMFuncType *type1, const WASMFuncType *type2)
{
    return wasm_type_is_supers_of((const WASMType *)type1,
                                  (const WASMType *)type2);
}

bool
wasm_reftype_is_subtype_of(uint8 type1, const WASMRefType *ref_type1,
                           uint8 type2, const WASMRefType *ref_type2,
                           const WASMTypePtr *types, uint32 type_count)
{
    if (type1 >= PACKED_TYPE_I16 && type1 <= VALUE_TYPE_I32) {
        /* Primitive types (I32/I64/F32/F64/V128/I8/I16) are not
           subtypes of each other */
        return type1 == type2 ? true : false;
    }

    /**
     * Check subtype relationship of two ref types, the ref type hierarchy can
     * be described as:
     *
     * anyref -> eqref
     *            |-> i31ref
     *            |-> structref -> (ref null $t) -> (ref $t), $t is struct
     *            |-> arrayref -> (ref null $t) -> (ref $t), $t is array
     *
     * funcref -> (ref null $t) -> (ref $t), $t is func
     * externref
     * exnref
     */

    if (type1 == REF_TYPE_ANYREF) {
        /* any <: any */
        return type2 == REF_TYPE_ANYREF ? true : false;
    }
    else if (type1 == REF_TYPE_FUNCREF) {
        /* func <: func */
        return type2 == REF_TYPE_FUNCREF ? true : false;
    }
    else if (type1 == REF_TYPE_EXTERNREF) {
        /* extern <: extern */
        return type2 == REF_TYPE_EXTERNREF ? true : false;
    }
    else if (type1 == REF_TYPE_EQREF) {
        /* eq <: [eq, any] */
        return wasm_is_reftype_supers_of_eq(type2);
    }
    else if (type1 == REF_TYPE_I31REF) {
        /* i31 <: [i31, eq, any] */
        return wasm_is_reftype_supers_of_i31(type2);
    }
    else if (type1 == REF_TYPE_STRUCTREF) {
        /* struct <: [struct, eq, any] */
        return wasm_is_reftype_supers_of_struct(type2);
    }
    else if (type1 == REF_TYPE_ARRAYREF) {
        /* array <: [array, eq, any] */
        return wasm_is_reftype_supers_of_array(type2);
    }
    else if (type1 == REF_TYPE_NULLREF) {
        return wasm_is_reftype_supers_of_none(type2, ref_type2, types,
                                              type_count);
    }
    else if (type1 == REF_TYPE_NULLFUNCREF) {
        return wasm_is_reftype_supers_of_nofunc(type2, ref_type2, types,
                                                type_count);
    }
    else if (type1 == REF_TYPE_NULLEXTERNREF) {
        return wasm_is_reftype_supers_of_noextern(type2);
    }
    else if (type1 == REF_TYPE_EXNREF) {
        /* exn <: exn */
        return type2 == REF_TYPE_EXNREF ? true : false;
    }
    else if (type1 == REF_TYPE_NULLEXNREF) {
        return wasm_is_reftype_supers_of_noexn(type2);
    }
#if WASM_ENABLE_STRINGREF != 0
    else if (type1 == REF_TYPE_STRINGREF) {
        return wasm_is_reftype_supers_of_string(type2);
    }
    else if (type1 == REF_TYPE_STRINGVIEWWTF8) {
        return type2 == REF_TYPE_STRINGVIEWWTF8 ? true : false;
    }
    else if (type1 == REF_TYPE_STRINGVIEWWTF16) {
        return type2 == REF_TYPE_STRINGVIEWWTF16 ? true : false;
    }
    else if (type1 == REF_TYPE_STRINGVIEWITER) {
        return type2 == REF_TYPE_STRINGVIEWITER ? true : false;
    }
#endif
    else if (type1 == REF_TYPE_HT_NULLABLE) {
        if (wasm_is_refheaptype_typeidx(&ref_type1->ref_ht_common)) {
            bh_assert((uint32)ref_type1->ref_ht_typeidx.type_idx < type_count);
            /* reftype1 is (ref null $t) */
            if (type2 == REF_TYPE_HT_NULLABLE && ref_type2 != NULL
                && wasm_is_refheaptype_typeidx(&ref_type2->ref_ht_common)) {
                bh_assert((uint32)ref_type2->ref_ht_typeidx.type_idx
                          < type_count);
                return wasm_type_is_supers_of(
                    types[ref_type2->ref_ht_typeidx.type_idx],
                    types[ref_type1->ref_ht_typeidx.type_idx]);
            }
            else if (types[ref_type1->ref_ht_typeidx.type_idx]->type_flag
                     == WASM_TYPE_STRUCT)
                return wasm_is_reftype_supers_of_struct(type2);
            else if (types[ref_type1->ref_ht_typeidx.type_idx]->type_flag
                     == WASM_TYPE_ARRAY)
                return wasm_is_reftype_supers_of_array(type2);
            else if (types[ref_type1->ref_ht_typeidx.type_idx]->type_flag
                     == WASM_TYPE_FUNC)
                return wasm_is_reftype_supers_of_func(type2);
#if WASM_ENABLE_STRINGREF != 0
            else if (types[ref_type1->ref_ht_typeidx.type_idx]->type_flag
                     == WASM_TYPE_STRINGREF)
                return wasm_is_reftype_supers_of_string(type2);
            else if (types[ref_type1->ref_ht_typeidx.type_idx]->type_flag
                     == WASM_TYPE_STRINGVIEWWTF8) {
                return type2 == REF_TYPE_STRINGVIEWWTF8 ? true : false;
            }
            else if (types[ref_type1->ref_ht_typeidx.type_idx]->type_flag
                     == WASM_TYPE_STRINGVIEWWTF16) {
                return type2 == REF_TYPE_STRINGVIEWWTF16 ? true : false;
            }
            else if (types[ref_type1->ref_ht_typeidx.type_idx]->type_flag
                     == WASM_TYPE_STRINGVIEWITER) {
                return type2 == REF_TYPE_STRINGVIEWITER ? true : false;
            }
#endif
            else
                return false;
        }
        else {
            /* (ref null func/extern/any/eq/i31/struct/array/..) have been
               converted into
               funcref/externref/anyref/eqref/i31ref/structref/arrayref/..
               when loading */
            bh_assert(0);
        }
    }
    else if (type1 == REF_TYPE_HT_NON_NULLABLE) {
        bh_assert(ref_type1);
        if (wasm_is_refheaptype_typeidx(&ref_type1->ref_ht_common)) {
            bh_assert((uint32)ref_type1->ref_ht_typeidx.type_idx < type_count);
            /* reftype1 is (ref $t) */
            if ((type2 == REF_TYPE_HT_NULLABLE
                 || type2 == REF_TYPE_HT_NON_NULLABLE)
                && ref_type2 != NULL
                && wasm_is_refheaptype_typeidx(&ref_type2->ref_ht_common)) {
                bh_assert((uint32)ref_type2->ref_ht_typeidx.type_idx
                          < type_count);
                return wasm_type_is_supers_of(
                    types[ref_type2->ref_ht_typeidx.type_idx],
                    types[ref_type1->ref_ht_typeidx.type_idx]);
            }
            else if (types[ref_type1->ref_ht_typeidx.type_idx]->type_flag
                     == WASM_TYPE_STRUCT) {
                /* the super type is (ref null struct) or (ref struct) */
                if (type2 == REF_TYPE_HT_NULLABLE
                    || type2 == REF_TYPE_HT_NON_NULLABLE) {
                    bh_assert(ref_type2);
                    uint8 ref_type =
                        (uint8)(ref_type2->ref_ht_common.heap_type
                                + REF_TYPE_FUNCREF - HEAP_TYPE_FUNC);
                    return wasm_is_reftype_supers_of_struct(ref_type);
                }
                else
                    /* the super type is structref or anyref */
                    return wasm_is_reftype_supers_of_struct(type2);
            }
            else if (types[ref_type1->ref_ht_typeidx.type_idx]->type_flag
                     == WASM_TYPE_ARRAY) {
                /* the super type is (ref null array) or (ref array) */
                if (type2 == REF_TYPE_HT_NULLABLE
                    || type2 == REF_TYPE_HT_NON_NULLABLE) {
                    bh_assert(ref_type2);
                    uint8 ref_type =
                        (uint8)(ref_type2->ref_ht_common.heap_type
                                + REF_TYPE_FUNCREF - HEAP_TYPE_FUNC);
                    return wasm_is_reftype_supers_of_array(ref_type);
                }
                else
                    /* the super type is arrayref, eqref or anyref */
                    return wasm_is_reftype_supers_of_array(type2);
            }
            else if (types[ref_type1->ref_ht_typeidx.type_idx]->type_flag
                     == WASM_TYPE_FUNC) {
                /* the super type is (ref null func) or (ref func) */
                if (type2 == REF_TYPE_HT_NULLABLE
                    || type2 == REF_TYPE_HT_NON_NULLABLE) {
                    bh_assert(ref_type2);
                    uint8 ref_type =
                        (uint8)(ref_type2->ref_ht_common.heap_type
                                + REF_TYPE_FUNCREF - HEAP_TYPE_FUNC);
                    return wasm_is_reftype_supers_of_func(ref_type);
                }
                else
                    /* the super type is funcref */
                    return wasm_is_reftype_supers_of_func(type2);
            }
            else if (types[ref_type1->ref_ht_typeidx.type_idx]->type_flag
                     == REF_TYPE_I31REF) {
                /* the super type is (ref null i31) or (ref i31) */
                if (type2 == REF_TYPE_HT_NULLABLE
                    || type2 == REF_TYPE_HT_NON_NULLABLE) {
                    bh_assert(ref_type2);
                    uint8 ref_type =
                        (uint8)(ref_type2->ref_ht_common.heap_type
                                + REF_TYPE_FUNCREF - HEAP_TYPE_FUNC);
                    return wasm_is_reftype_supers_of_i31(ref_type);
                }
                else
                    /* the super type is i31ref, eqref or anyref */
                    return wasm_is_reftype_supers_of_i31(type2);
            }
            else {
                return false;
            }
        }
        else if (wasm_is_refheaptype_common(&ref_type1->ref_ht_common)) {
            /* reftype1 is (ref func/extern/any/eq/i31/struct/array/..) */
            if (wasm_reftype_equal(type1, ref_type1, type2, ref_type2, types,
                                   type_count))
                return true;
            else {
                int32 heap_type = ref_type1->ref_ht_common.heap_type;
                // We don't care whether type2 is nullable or not. So
                // we normalize it into its related one-byte type, or into
                // (ref null $t), a super type of the bottom types only.
                if (type2 == REF_TYPE_HT_NULLABLE
                    || type2 == REF_TYPE_HT_NON_NULLABLE) {
                    bh_assert(ref_type2);
                    if (wasm_is_refheaptype_typeidx(&ref_type2->ref_ht_common))
                        type2 = REF_TYPE_HT_NULLABLE;
                    else
                        type2 = (uint8)(ref_type2->ref_ht_common.heap_type
                                        + REF_TYPE_FUNCREF - HEAP_TYPE_FUNC);
                }
                if (heap_type == HEAP_TYPE_ANY) {
                    /* (ref any) <: anyref */
                    return type2 == REF_TYPE_ANYREF ? true : false;
                }
                else if (heap_type == HEAP_TYPE_EXTERN) {
                    /* (ref extern) <: externref */
                    return type2 == REF_TYPE_EXTERNREF ? true : false;
                }
                else if (heap_type == HEAP_TYPE_EQ) {
                    /* (ref eq) <: [eqref, anyref] */
                    return wasm_is_reftype_supers_of_eq(type2);
                }
                else if (heap_type == HEAP_TYPE_I31) {
                    /* (ref i31) <: [i31ref, eqref, anyref] */
                    return wasm_is_reftype_supers_of_i31(type2);
                }
                else if (heap_type == HEAP_TYPE_STRUCT) {
                    /* (ref struct) <: [structref, eqref, anyref] */
                    return wasm_is_reftype_supers_of_struct(type2);
                }
                else if (heap_type == HEAP_TYPE_ARRAY) {
                    /* (ref array) <: [arrayref, eqref, anyref] */
                    return wasm_is_reftype_supers_of_array(type2);
                }
                else if (heap_type == HEAP_TYPE_FUNC) {
                    /* (ref func) <: [funcref] */
                    return wasm_is_reftype_supers_of_func(type2);
                }
#if WASM_ENABLE_STRINGREF != 0
                else if (heap_type == HEAP_TYPE_STRINGREF) {
                    return wasm_is_reftype_supers_of_string(type2);
                }
                else if (heap_type == HEAP_TYPE_STRINGVIEWWTF8) {
                    return type2 == REF_TYPE_STRINGVIEWWTF8 ? true : false;
                }
                else if (heap_type == HEAP_TYPE_STRINGVIEWWTF16) {
                    return type2 == REF_TYPE_STRINGVIEWWTF16 ? true : false;
                }
                else if (heap_type == HEAP_TYPE_STRINGVIEWITER) {
                    return type2 == REF_TYPE_STRINGVIEWITER ? true : false;
                }
#endif
                else if (heap_type == HEAP_TYPE_NONE) {
                    return wasm_is_reftype_supers_of_none(type2, ref_type2,
                                                          types, type_count);
                }
                else if (heap_type == HEAP_TYPE_NOEXTERN) {
                    return wasm_is_reftype_supers_of_noextern(type2);
                }
                else if (heap_type == HEAP_TYPE_EXN) {
                    /* (ref exn) <: exnref */
                    return type2 == REF_TYPE_EXNREF ? true : false;
                }
                else if (heap_type == HEAP_TYPE_NOEXN) {
                    return wasm_is_reftype_supers_of_noexn(type2);
                }
                else if (heap_type == HEAP_TYPE_NOFUNC) {
                    return wasm_is_reftype_supers_of_nofunc(type2, ref_type2,
                                                            types, type_count);
                }
                else {
                    bh_assert(0);
                }
            }
        }
        else {
            /* unknown type detected */
            LOG_ERROR("unknown sub type 0x%02x", type1);
            bh_assert(0);
        }
    }
    else {
        bh_assert(0);
    }

    return false;
}

bool
wasm_reftype_is_subtype_of_across_modules(
    uint8 type1, const WASMRefType *ref_type1, const WASMTypePtr *types1,
    uint32 type_count1, uint8 type2, const WASMRefType *ref_type2,
    const WASMTypePtr *types2, uint32 type_count2)
{
    bool is_typeidx1 =
        ref_type1 && wasm_is_refheaptype_typeidx(&ref_type1->ref_ht_common);
    bool is_typeidx2 =
        ref_type2 && wasm_is_refheaptype_typeidx(&ref_type2->ref_ht_common);

    if (is_typeidx1 && is_typeidx2) {
        /* (ref null? $t1) <: (ref null? $t2) */
        if (type1 == REF_TYPE_HT_NULLABLE && type2 == REF_TYPE_HT_NON_NULLABLE)
            return false;
        return wasm_type_is_subtype_of_across_modules(
            types1[ref_type1->ref_ht_typeidx.type_idx], types1, type_count1,
            types2[ref_type2->ref_ht_typeidx.type_idx], types2, type_count2);
    }

    /* At most one side refers to a type index, and only its table is read */
    if (is_typeidx2)
        return wasm_reftype_is_subtype_of(type1, ref_type1, type2, ref_type2,
                                          types2, type_count2);
    return wasm_reftype_is_subtype_of(type1, ref_type1, type2, ref_type2,
                                      types1, type_count1);
}

bool
wasm_reftype_equal_across_modules(uint8 type1, const WASMRefType *ref_type1,
                                  const WASMTypePtr *types1, uint32 type_count1,
                                  uint8 type2, const WASMRefType *ref_type2,
                                  const WASMTypePtr *types2, uint32 type_count2)
{
    return wasm_reftype_is_subtype_of_across_modules(
               type1, ref_type1, types1, type_count1, type2, ref_type2, types2,
               type_count2)
           && wasm_reftype_is_subtype_of_across_modules(
               type2, ref_type2, types2, type_count2, type1, ref_type1, types1,
               type_count1);
}

static uint32
reftype_hash(const void *key)
{
    WASMRefType *reftype = (WASMRefType *)key;

    switch (reftype->ref_type) {
        case (uint8)REF_TYPE_HT_NULLABLE:
        case (uint8)REF_TYPE_HT_NON_NULLABLE:
        {
            RefHeapType_Common *ref_heap_type = (RefHeapType_Common *)reftype;

            if (wasm_is_refheaptype_common(ref_heap_type)
                /* type indexes of defined type are same */
                || wasm_is_refheaptype_typeidx(ref_heap_type)) {
                return (uint32)reftype->ref_type
                       ^ (uint32)ref_heap_type->heap_type;
            }

            break;
        }

        default:
            break;
    }

    bh_assert(0);
    return 0;
}

static bool
reftype_equal(void *type1, void *type2)
{
    WASMRefType *reftype1 = (WASMRefType *)type1;
    WASMRefType *reftype2 = (WASMRefType *)type2;

    return wasm_reftype_equal(reftype1->ref_type, reftype1, reftype2->ref_type,
                              reftype2, NULL, 0);
}

WASMRefType *
wasm_reftype_dup(const WASMRefType *ref_type)
{
    if (wasm_is_reftype_htref_nullable(ref_type->ref_type)
        || wasm_is_reftype_htref_non_nullable(ref_type->ref_type)) {
        if (wasm_is_refheaptype_common(&ref_type->ref_ht_common)
            || wasm_is_refheaptype_typeidx(&ref_type->ref_ht_common)) {
            RefHeapType_Common *ht_common;
            if (!(ht_common = wasm_runtime_malloc(sizeof(RefHeapType_Common))))
                return NULL;

            ht_common->ref_type = ref_type->ref_ht_common.ref_type;
            ht_common->nullable = ref_type->ref_ht_common.nullable;
            ht_common->heap_type = ref_type->ref_ht_common.heap_type;
            return (WASMRefType *)ht_common;
        }
    }

    bh_assert(0);
    return NULL;
}

void
wasm_set_refheaptype_typeidx(RefHeapType_TypeIdx *ref_ht_typeidx, bool nullable,
                             int32 type_idx)
{
    ref_ht_typeidx->ref_type =
        nullable ? REF_TYPE_HT_NULLABLE : REF_TYPE_HT_NON_NULLABLE;
    ref_ht_typeidx->nullable = nullable;
    ref_ht_typeidx->type_idx = type_idx;
}

void
wasm_set_refheaptype_common(RefHeapType_Common *ref_ht_common, bool nullable,
                            int32 heap_type)
{
    ref_ht_common->ref_type =
        nullable ? REF_TYPE_HT_NULLABLE : REF_TYPE_HT_NON_NULLABLE;
    ref_ht_common->nullable = nullable;
    ref_ht_common->heap_type = heap_type;
}

WASMRefType *
wasm_reftype_map_find(WASMRefTypeMap *ref_type_maps, uint32 ref_type_map_count,
                      uint32 index_to_find)
{
    int low = 0, mid;
    int high = (int32)ref_type_map_count - 1;
    uint32 index;

    while (low <= high) {
        mid = (low + high) / 2;
        index = ref_type_maps[mid].index;
        if (index_to_find == index) {
            return ref_type_maps[mid].ref_type;
        }
        else if (index_to_find < index)
            high = mid - 1;
        else
            low = mid + 1;
    }

    return NULL;
}

HashMap *
wasm_reftype_set_create(uint32 size)
{
    HashMap *ref_type_set = bh_hash_map_create(
        size, false, reftype_hash, reftype_equal, NULL, wasm_runtime_free);

    return ref_type_set;
}

WASMRefType *
wasm_reftype_set_insert(HashMap *ref_type_set, const WASMRefType *ref_type)
{
    WASMRefType *ref_type_ret;

    if ((ref_type_ret = bh_hash_map_find(ref_type_set, (void *)ref_type)))
        return ref_type_ret;

    if (!(ref_type_ret = wasm_reftype_dup(ref_type)))
        return NULL;

    if (!bh_hash_map_insert(ref_type_set, ref_type_ret, ref_type_ret)) {
        wasm_runtime_free(ref_type_ret);
        return NULL;
    }

    return ref_type_ret;
}
