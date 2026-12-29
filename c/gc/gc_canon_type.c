/*
 * Copyright (C) 2026 Intel Corporation. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#include "gc/gc_canon_type.h"
#include "runtime/wasm_loader_common.h"
#include "runtime/wasm_runtime_common.h"

#if WASM_ENABLE_MULTI_MODULE != 0

/* What a reference to a type is, in the words of a rec group */
enum {
    REF_NONE,
    /* a position in the group */
    REF_IN_GROUP,
    /* the canon_id of a type outside it */
    REF_CANON_ID,
    /* an abstract heap type */
    REF_ABSTRACT,
};

typedef struct CanonGroup {
    /* the next one of the same bucket, by hash and by number */
    struct CanonGroup *next_by_hash;
    struct CanonGroup *next_by_id;
    uint32 hash;
    /* the canon_id of the first type; the others follow it */
    uint32 first_id;
    /* how many modules have the group */
    uint32 module_count;
    uint32 word_count;
    /* what the group is, with no address nor index of a module: equal groups
       have equal words */
    uint32 words[1];
} CanonGroup;

typedef struct GroupWriter {
    /* NULL to only count the words */
    uint32 *words;
    uint64 count;
} GroupWriter;

static korp_mutex canon_lock;
/* bucket_count buckets by hash, then as many by number; bucket_count is a
   power of two */
static CanonGroup **buckets;
static uint32 bucket_count;
static uint32 group_count;
/* 0 is of the types with no number */
static uint32 next_id;

static void
write_u32(GroupWriter *writer, uint32 value)
{
    if (writer->words)
        writer->words[writer->count] = value;
    writer->count++;
}

static void
write_type_idx(GroupWriter *writer, uint32 type_idx, WASMType *const *types,
               const WASMType *type)
{
    uint32 begin = type->rec_begin_type_idx;

    if (type_idx >= begin && type_idx < begin + type->rec_count) {
        write_u32(writer, REF_IN_GROUP);
        write_u32(writer, type_idx - begin);
    }
    else {
        bh_assert(types[type_idx]->canon_id);
        write_u32(writer, REF_CANON_ID);
        write_u32(writer, types[type_idx]->canon_id);
    }
}

/* Write a value type; ref_type is its full type if one byte is not enough */
static void
write_value_type(GroupWriter *writer, uint8 value_type,
                 const WASMRefType *ref_type, WASMType *const *types,
                 const WASMType *type)
{
    write_u32(writer, value_type);
    if (!wasm_is_type_multi_byte_type(value_type))
        return;
    if (wasm_is_refheaptype_typeidx(&ref_type->ref_ht_common))
        write_type_idx(writer, (uint32)ref_type->ref_ht_typeidx.type_idx, types,
                       type);
    else {
        write_u32(writer, REF_ABSTRACT);
        write_u32(writer, (uint32)ref_type->ref_ht_common.heap_type);
    }
}

static void
write_type(GroupWriter *writer, WASMType *const *types, const WASMType *type)
{
    uint32 i, j = 0;

    write_u32(writer, type->type_flag);
    write_u32(writer, type->is_sub_final);
    if (type->parent_type_idx == (uint32)-1)
        write_u32(writer, REF_NONE);
    else
        write_type_idx(writer, type->parent_type_idx, types, type);

    if (wasm_type_is_func_type(type)) {
        const WASMFuncType *func_type = (const WASMFuncType *)type;
        uint32 count = (uint32)func_type->param_count + func_type->result_count;

        write_u32(writer, func_type->param_count);
        write_u32(writer, func_type->result_count);
        for (i = 0; i < count; i++) {
            const WASMRefType *ref_type = NULL;

            if (wasm_is_type_multi_byte_type(func_type->types[i]))
                ref_type = func_type->ref_type_maps[j++].ref_type;
            write_value_type(writer, func_type->types[i], ref_type, types,
                             type);
        }
    }
    else if (wasm_type_is_struct_type(type)) {
        const WASMStructType *struct_type = (const WASMStructType *)type;

        write_u32(writer, struct_type->field_count);
        for (i = 0; i < struct_type->field_count; i++) {
            const WASMStructFieldType *field = struct_type->fields + i;
            const WASMRefType *ref_type = NULL;

            if (wasm_is_type_multi_byte_type(field->field_type))
                ref_type = struct_type->ref_type_maps[j++].ref_type;
            write_u32(writer, field->field_flags);
            write_value_type(writer, field->field_type, ref_type, types, type);
        }
    }
    else {
        const WASMArrayType *array_type = (const WASMArrayType *)type;

        bh_assert(wasm_type_is_array_type(type));
        write_u32(writer, array_type->elem_flags);
        write_value_type(writer, array_type->elem_type,
                         array_type->elem_ref_type, types, type);
    }
}

static void
write_group(GroupWriter *writer, WASMType *const *types, uint32 begin)
{
    uint32 rec_count = types[begin]->rec_count, i;

    write_u32(writer, rec_count);
    for (i = 0; i < rec_count; i++)
        write_type(writer, types, types[begin + i]);
}

static uint32
hash_words(const uint32 *words, uint32 count)
{
    uint32 hash = 0x811c9dc5u, i;

    for (i = 0; i < count; i++) {
        hash = (hash ^ words[i]) * 0x01000193u;
        /* the multiplication takes no high bit to the low ones, which choose
           the bucket */
        hash ^= hash >> 15;
    }
    return hash;
}

static void
link_group(CanonGroup *group)
{
    uint32 mask = bucket_count - 1;
    CanonGroup **by_hash = &buckets[group->hash & mask];
    CanonGroup **by_id = &buckets[bucket_count + (group->first_id & mask)];

    group->next_by_hash = *by_hash;
    *by_hash = group;
    group->next_by_id = *by_id;
    *by_id = group;
}

/* Make room for one more group */
static bool
grow_buckets(void)
{
    CanonGroup **old_buckets = buckets, *group, *next;
    uint32 old_count = bucket_count, new_count, i;
    uint64 size;

    if (group_count < old_count)
        return true;

    new_count = old_count ? old_count * 2 : 64;
    size = sizeof(CanonGroup *) * 2 * (uint64)new_count;
    if (size > UINT32_MAX || !(buckets = wasm_runtime_malloc((uint32)size))) {
        buckets = old_buckets;
        /* the chains only get longer */
        return old_buckets != NULL;
    }
    memset(buckets, 0, (uint32)size);
    bucket_count = new_count;

    for (i = 0; i < old_count; i++) {
        for (group = old_buckets[i]; group; group = next) {
            next = group->next_by_hash;
            link_group(group);
        }
    }
    if (old_buckets)
        wasm_runtime_free(old_buckets);
    return true;
}

bool
wasm_canon_types_init(void)
{
    buckets = NULL;
    bucket_count = 0;
    group_count = 0;
    next_id = 1;
    return os_mutex_init(&canon_lock) == BHT_OK;
}

void
wasm_canon_types_destroy(void)
{
    CanonGroup *group, *next;
    uint32 i;

    /* a module that the host did not unload leaves its groups */
    for (i = 0; i < bucket_count; i++) {
        for (group = buckets[i]; group; group = next) {
            next = group->next_by_hash;
            wasm_runtime_free(group);
        }
    }
    if (buckets)
        wasm_runtime_free(buckets);
    os_mutex_destroy(&canon_lock);
}

bool
wasm_canon_types_add_group(WASMType *const *types, uint32 begin,
                           char *error_buf, uint32 error_buf_size)
{
    uint32 rec_count = types[begin]->rec_count, i;
    GroupWriter writer = { 0 };
    CanonGroup *group, *found;
    uint64 total_size;

    write_group(&writer, types, begin);
    total_size = offsetof(CanonGroup, words) + sizeof(uint32) * writer.count;
    if (total_size > UINT32_MAX
        || !(group = wasm_runtime_malloc((uint32)total_size))) {
        wasm_loader_set_error_buf(error_buf, error_buf_size,
                                  "allocate memory failed", false);
        return false;
    }
    group->word_count = (uint32)writer.count;
    writer.words = group->words;
    writer.count = 0;
    write_group(&writer, types, begin);
    group->hash = hash_words(group->words, group->word_count);

    os_mutex_lock(&canon_lock);
    found = bucket_count ? buckets[group->hash & (bucket_count - 1)] : NULL;
    while (found
           && !(found->hash == group->hash
                && found->word_count == group->word_count
                && !memcmp(found->words, group->words,
                           sizeof(uint32) * group->word_count)))
        found = found->next_by_hash;

    if (found) {
        wasm_runtime_free(group);
        group = found;
        group->module_count++;
    }
    else {
        const char *error = NULL;

        /* a number used again could be the one of a type that is gone */
        if (next_id > UINT32_MAX - rec_count)
            error = "too many types";
        else if (!grow_buckets())
            error = "allocate memory failed";
        if (error) {
            os_mutex_unlock(&canon_lock);
            wasm_runtime_free(group);
            wasm_loader_set_error_buf(error_buf, error_buf_size, error, false);
            return false;
        }
        group->first_id = next_id;
        next_id += rec_count;
        group->module_count = 1;
        link_group(group);
        group_count++;
    }

    for (i = 0; i < rec_count; i++)
        types[begin + i]->canon_id = group->first_id + i;
    os_mutex_unlock(&canon_lock);
    return true;
}

void
wasm_canon_types_remove_group(const WASMType *type)
{
    CanonGroup **p_group, *group;

    os_mutex_lock(&canon_lock);
    p_group = &buckets[bucket_count + (type->canon_id & (bucket_count - 1))];
    while ((*p_group)->first_id != type->canon_id)
        p_group = &(*p_group)->next_by_id;
    group = *p_group;

    if (--group->module_count == 0) {
        *p_group = group->next_by_id;
        p_group = &buckets[group->hash & (bucket_count - 1)];
        while (*p_group != group)
            p_group = &(*p_group)->next_by_hash;
        *p_group = group->next_by_hash;
        wasm_runtime_free(group);
        group_count--;
    }
    os_mutex_unlock(&canon_lock);
}

uint32
wasm_canon_types_get_group_count(void)
{
    uint32 count;

    os_mutex_lock(&canon_lock);
    count = group_count;
    os_mutex_unlock(&canon_lock);
    return count;
}

#endif /* end of WASM_ENABLE_MULTI_MODULE != 0 */
