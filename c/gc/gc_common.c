/*
 * Copyright (C) 2019 Intel Corporation.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 * Changed by the authors of swasm from the file of WAMR
 */

#include "runtime/wasm_runtime_common.h"
#include "include/gc_export.h"
#include "util/mem_alloc.h"
#include "runtime/wasm_memory.h"
#include "interp/wasm_runtime.h"

static bool
wasm_ref_type_normalize(wasm_ref_type_t *ref_type)
{
    wasm_value_type_t value_type = ref_type->value_type;
    int32 heap_type = ref_type->heap_type;

    if (!((value_type >= VALUE_TYPE_I16 && value_type <= VALUE_TYPE_I32)
          || wasm_is_type_reftype(value_type))) {
        return false;
    }
    if (value_type == VALUE_TYPE_HT_NULLABLE_REF
        || value_type == VALUE_TYPE_HT_NON_NULLABLE_REF) {
        if (heap_type < 0 && !wasm_is_valid_heap_type(heap_type)) {
            return false;
        }
    }

    if (value_type != REF_TYPE_HT_NULLABLE) {
        ref_type->nullable = false;
    }
    else {
        if (wasm_is_valid_heap_type(heap_type)) {
            ref_type->value_type =
#if WASM_ENABLE_STRINGREF != 0
                (uint8)(REF_TYPE_STRINGVIEWITER + heap_type
                        - HEAP_TYPE_STRINGVIEWITER);
#else
                (uint8)(REF_TYPE_ARRAYREF + heap_type - HEAP_TYPE_ARRAY);
#endif
            ref_type->nullable = false;
            ref_type->heap_type = 0;
        }
        else {
            ref_type->nullable = true;
        }
    }

    return true;
}

uint32
wasm_get_defined_type_count(WASMModuleCommon *const module)
{
    uint32 type_count = 0;

    if (module->module_type == Wasm_Module_Bytecode) {
        WASMModule *wasm_module = (WASMModule *)module;
        type_count = wasm_module->type_count;
    }

    return type_count;
}

WASMType *
wasm_get_defined_type(WASMModuleCommon *const module, uint32 index)
{
    WASMType *type = NULL;

    if (module->module_type == Wasm_Module_Bytecode) {
        WASMModule *wasm_module = (WASMModule *)module;

        bh_assert(index < wasm_module->type_count);
        type = wasm_module->types[index];
    }

    return type;
}

WASMType *
wasm_obj_get_defined_type(const WASMObjectRef obj)
{
    if ((!wasm_obj_is_struct_obj(obj)) && (!wasm_obj_is_array_obj(obj))
        && (!wasm_obj_is_func_obj(obj))) {
        bh_assert(false);
    }

    return ((WASMRttTypeRef)(obj->header))->defined_type;
}

/* The index in the module of its type that is the same as this one, which may
   be of another module, or -1 if it has none */
static uint32
find_defined_type_idx(const WASMModuleCommon *module, const WASMType *type)
{
    WASMType **types = NULL;
    uint32 type_count = 0, i;

    if (module->module_type == Wasm_Module_Bytecode) {
        types = ((WASMModule *)module)->types;
        type_count = ((WASMModule *)module)->type_count;
    }

    for (i = 0; i < type_count; i++) {
        if (wasm_type_is_same(type, types[i]))
            return i;
    }
    return (uint32)-1;
}

int32
wasm_obj_get_defined_type_idx(WASMModuleCommon *const module,
                              const WASMObjectRef obj)
{
    return find_defined_type_idx(module, wasm_obj_get_defined_type(obj));
}

bool
wasm_defined_type_is_func_type(WASMType *const def_type)
{
    return wasm_type_is_func_type(def_type);
}

bool
wasm_defined_type_is_struct_type(WASMType *const def_type)
{
    return wasm_type_is_struct_type(def_type);
}

bool
wasm_defined_type_is_array_type(WASMType *const def_type)
{
    return wasm_type_is_array_type(def_type);
}

wasm_ref_type_t
wasm_func_type_get_param_type(WASMFuncType *const func_type, uint32 param_idx)
{
    wasm_ref_type_t ref_type = { 0 };

    bh_assert(param_idx < func_type->param_count);

    ref_type.value_type = func_type->types[param_idx];

    if (wasm_is_type_multi_byte_type(func_type->types[param_idx])) {
        WASMRefType *param_ref_type = wasm_reftype_map_find(
            func_type->ref_type_maps, func_type->ref_type_map_count, param_idx);
        bh_assert(param_ref_type);
        ref_type.nullable = param_ref_type->ref_ht_common.nullable;
        ref_type.heap_type = param_ref_type->ref_ht_common.heap_type;
    }

    return ref_type;
}

wasm_ref_type_t
wasm_func_type_get_result_type(WASMFuncType *const func_type, uint32 result_idx)
{
    wasm_ref_type_t ref_type = { 0 };
    uint32 result_idx_with_param;

    result_idx_with_param = func_type->param_count + result_idx;
    bh_assert(result_idx < func_type->result_count);

    ref_type.value_type = func_type->types[result_idx_with_param];

    if (wasm_is_type_multi_byte_type(func_type->types[result_idx_with_param])) {
        WASMRefType *result_ref_type = wasm_reftype_map_find(
            func_type->ref_type_maps, func_type->ref_type_map_count,
            result_idx_with_param);
        bh_assert(result_ref_type);
        ref_type.nullable = result_ref_type->ref_ht_common.nullable;
        ref_type.heap_type = result_ref_type->ref_ht_common.heap_type;
    }

    return ref_type;
}

uint32
wasm_struct_type_get_field_count(WASMStructType *const struct_type)
{
    bh_assert(struct_type->base_type.type_flag == WASM_TYPE_STRUCT);
    return struct_type->field_count;
}

wasm_ref_type_t
wasm_struct_type_get_field_type(WASMStructType *const struct_type,
                                uint32 field_idx, bool *p_is_mutable)
{
    wasm_ref_type_t ref_type = { 0 };
    WASMStructFieldType field;

    bh_assert(struct_type->base_type.type_flag == WASM_TYPE_STRUCT);
    bh_assert(field_idx < struct_type->field_count);

    field = struct_type->fields[field_idx];
    ref_type.value_type = field.field_type;

    if (wasm_is_type_multi_byte_type(field.field_type)) {
        WASMRefType *field_ref_type =
            wasm_reftype_map_find(struct_type->ref_type_maps,
                                  struct_type->ref_type_map_count, field_idx);
        bh_assert(field_ref_type);
        ref_type.nullable = field_ref_type->ref_ht_common.nullable;
        ref_type.heap_type = field_ref_type->ref_ht_common.heap_type;
    }

    if (p_is_mutable) {
        *p_is_mutable = field.field_flags & 1;
    }

    return ref_type;
}

wasm_ref_type_t
wasm_array_type_get_elem_type(WASMArrayType *const array_type,
                              bool *p_is_mutable)
{
    wasm_ref_type_t ref_type = { 0 };

    ref_type.value_type = array_type->elem_type;

    if (wasm_is_type_multi_byte_type(array_type->elem_type)) {
        WASMRefType *elem_ref_type = array_type->elem_ref_type;
        ref_type.nullable = elem_ref_type->ref_ht_common.nullable;
        ref_type.heap_type = elem_ref_type->ref_ht_common.heap_type;
    }

    if (p_is_mutable) {
        *p_is_mutable = array_type->elem_flags & 1;
    }

    return ref_type;
}

bool
wasm_defined_type_equal(WASMType *const def_type1, WASMType *const def_type2,
                        WASMModuleCommon *const module)
{
    WASMTypePtr *types = NULL;
    uint32 type_count = 0;

    if (module->module_type == Wasm_Module_Bytecode) {
        WASMModule *wasm_module = (WASMModule *)module;

        types = wasm_module->types;
        type_count = wasm_module->type_count;
    }

    bh_assert(types);

    return wasm_type_equal(def_type1, def_type2, types, type_count);
}

bool
wasm_defined_type_is_subtype_of(WASMType *const def_type1,
                                WASMType *const def_type2,
                                WASMModuleCommon *const module)
{
    WASMTypePtr *types = NULL;
    uint32 type_count = 0;

    if (module->module_type == Wasm_Module_Bytecode) {
        WASMModule *wasm_module = (WASMModule *)module;

        types = wasm_module->types;
        type_count = wasm_module->type_count;
    }

    bh_assert(types);

    return wasm_type_is_subtype_of(def_type1, def_type2, types, type_count);
}

void
wasm_ref_type_set_type_idx(wasm_ref_type_t *ref_type, bool nullable,
                           int32 type_idx)
{
    bh_assert(type_idx >= 0);
    ref_type->value_type =
        nullable ? VALUE_TYPE_HT_NULLABLE_REF : VALUE_TYPE_HT_NON_NULLABLE_REF;
    ref_type->nullable = nullable;
    ref_type->heap_type = type_idx;
}

void
wasm_ref_type_set_heap_type(wasm_ref_type_t *ref_type, bool nullable,
                            int32 heap_type)
{
    bool ret;

    bh_assert(wasm_is_valid_heap_type(heap_type));

    ref_type->value_type =
        nullable ? VALUE_TYPE_HT_NULLABLE_REF : VALUE_TYPE_HT_NON_NULLABLE_REF;
    ref_type->nullable = nullable;
    ref_type->heap_type = heap_type;
    ret = wasm_ref_type_normalize(ref_type);
    bh_assert(ret);
    (void)ret;
}

bool
wasm_ref_type_equal(const wasm_ref_type_t *ref_type1,
                    const wasm_ref_type_t *ref_type2,
                    WASMModuleCommon *const module)
{
    wasm_ref_type_t ref_type1_norm = { 0 };
    wasm_ref_type_t ref_type2_norm = { 0 };
    uint32 type_count = 0;
    WASMTypePtr *types = NULL;
    uint8 type1;
    uint8 type2;

    bh_memcpy_s(&ref_type1_norm, (uint32)sizeof(wasm_ref_type_t), ref_type1,
                (uint32)sizeof(wasm_ref_type_t));
    bh_memcpy_s(&ref_type2_norm, (uint32)sizeof(wasm_ref_type_t), ref_type2,
                (uint32)sizeof(wasm_ref_type_t));
    if (!wasm_ref_type_normalize(&ref_type1_norm)) {
        return false;
    }
    if (!wasm_ref_type_normalize(&ref_type2_norm)) {
        return false;
    }
    type1 = ref_type1_norm.value_type;
    type2 = ref_type2_norm.value_type;

    if (module->module_type == Wasm_Module_Bytecode) {
        types = ((WASMModule *)module)->types;
        type_count = wasm_get_defined_type_count(module);
    }

    return wasm_reftype_equal(type1, (WASMRefType *)&ref_type1_norm, type2,
                              (WASMRefType *)&ref_type2_norm, types,
                              type_count);
}

bool
wasm_ref_type_is_subtype_of(const wasm_ref_type_t *ref_type1,
                            const wasm_ref_type_t *ref_type2,
                            WASMModuleCommon *const module)
{
    wasm_ref_type_t ref_type1_norm = { 0 };
    wasm_ref_type_t ref_type2_norm = { 0 };
    uint8 type1;
    uint8 type2;
    WASMTypePtr *types = NULL;
    uint32 type_count = 0;

    bh_memcpy_s(&ref_type1_norm, (uint32)sizeof(wasm_ref_type_t), ref_type1,
                (uint32)sizeof(wasm_ref_type_t));
    bh_memcpy_s(&ref_type2_norm, (uint32)sizeof(wasm_ref_type_t), ref_type2,
                (uint32)sizeof(wasm_ref_type_t));
    if (!wasm_ref_type_normalize(&ref_type1_norm)) {
        return false;
    }
    if (!wasm_ref_type_normalize(&ref_type2_norm)) {
        return false;
    }
    type1 = ref_type1_norm.value_type;
    type2 = ref_type2_norm.value_type;

    if (module->module_type == Wasm_Module_Bytecode) {
        types = ((WASMModule *)module)->types;
        type_count = wasm_get_defined_type_count(module);
    }

    bh_assert(types);

    return wasm_reftype_is_subtype_of(type1, (WASMRefType *)&ref_type1_norm,
                                      type2, (WASMRefType *)&ref_type2_norm,
                                      types, type_count);
}

WASMStructObjectRef
wasm_struct_obj_new_with_typeidx(WASMExecEnv *exec_env, uint32 type_idx)
{
    WASMStructObjectRef struct_obj;
    WASMModuleInstanceCommon *module_inst =
        wasm_runtime_get_module_inst(exec_env);
    WASMType *type = NULL;
    WASMRttTypeRef rtt_type = NULL;

    if (module_inst->module_type == Wasm_Module_Bytecode) {
        WASMModule *module = ((WASMModuleInstance *)module_inst)->module;

        bh_assert(type_idx < module->type_count);
        type = module->types[type_idx];
        bh_assert(wasm_defined_type_is_struct_type(type));
        rtt_type =
            wasm_rtt_type_new(type, type_idx, module->rtt_types,
                              module->type_count, &module->rtt_type_lock);
    }

    if (!rtt_type) {
        return NULL;
    }
    struct_obj = wasm_struct_obj_new(exec_env, rtt_type);

    return struct_obj;
}

WASMStructObjectRef
wasm_struct_obj_new_with_type(WASMExecEnv *exec_env, WASMStructType *type)
{
    uint32 type_idx = find_defined_type_idx(wasm_exec_env_get_module(exec_env),
                                            (WASMType *)type);

    bh_assert(type->base_type.type_flag == WASM_TYPE_STRUCT);

    if (type_idx == (uint32)-1)
        return NULL;
    return wasm_struct_obj_new_with_typeidx(exec_env, type_idx);
}

WASMArrayObjectRef
wasm_array_obj_new_with_typeidx(WASMExecEnv *exec_env, uint32 type_idx,
                                uint32 length, wasm_value_t *init_value)
{
    WASMArrayObjectRef array_obj;
    WASMModuleCommon *module = wasm_exec_env_get_module(exec_env);
    WASMType *defined_type = wasm_get_defined_type(module, type_idx);
    WASMRttTypeRef rtt_type = NULL;

    bh_assert(wasm_defined_type_is_array_type(defined_type));

    if (module->module_type == Wasm_Module_Bytecode) {
        WASMModule *wasm_module = (WASMModule *)module;

        rtt_type = wasm_rtt_type_new(
            defined_type, type_idx, wasm_module->rtt_types,
            wasm_module->type_count, &wasm_module->rtt_type_lock);
    }

    if (!rtt_type) {
        return NULL;
    }
    array_obj = wasm_array_obj_new(exec_env, rtt_type, length, init_value);

    return array_obj;
}

WASMArrayObjectRef
wasm_array_obj_new_with_type(WASMExecEnv *exec_env, WASMArrayType *type,
                             uint32 length, wasm_value_t *init_value)
{
    uint32 type_idx = find_defined_type_idx(wasm_exec_env_get_module(exec_env),
                                            (WASMType *)type);

    bh_assert(type->base_type.type_flag == WASM_TYPE_ARRAY);

    if (type_idx == (uint32)-1)
        return NULL;
    return wasm_array_obj_new_with_typeidx(exec_env, type_idx, length,
                                           init_value);
}

WASMFuncObjectRef
wasm_func_obj_new_with_typeidx(WASMExecEnv *exec_env, uint32 type_idx,
                               uint32 func_idx_bound)
{
    WASMFuncObjectRef func_obj;
    WASMRttTypeRef rtt_type = NULL;
    WASMModuleCommon *module = wasm_exec_env_get_module(exec_env);
    WASMType *defined_type = wasm_get_defined_type(module, type_idx);

    if (module->module_type == Wasm_Module_Bytecode) {
        WASMModule *wasm_module = (WASMModule *)module;

        rtt_type = wasm_rtt_type_new(
            defined_type, type_idx, wasm_module->rtt_types,
            wasm_module->type_count, &wasm_module->rtt_type_lock);
    }

    if (!rtt_type) {
        return NULL;
    }
    func_obj = wasm_func_obj_new(exec_env, rtt_type, func_idx_bound);

    return func_obj;
}

WASMFuncObjectRef
wasm_func_obj_new_with_type(WASMExecEnv *exec_env, WASMFuncType *type,
                            uint32 func_idx_bound)
{
    uint32 type_idx = find_defined_type_idx(wasm_exec_env_get_module(exec_env),
                                            (WASMType *)type);

    bh_assert(type->base_type.type_flag == WASM_TYPE_FUNC);

    if (type_idx == (uint32)-1)
        return NULL;
    return wasm_func_obj_new_with_typeidx(exec_env, type_idx, func_idx_bound);
}

bool
wasm_runtime_call_func_ref(WASMExecEnv *exec_env,
                           const WASMFuncObjectRef func_obj, uint32 argc,
                           uint32 argv[])
{
    WASMFunctionInstanceCommon *func_inst = NULL;
    uint32 func_idx = wasm_func_obj_get_func_idx_bound(func_obj);
#if WASM_ENABLE_MULTI_MODULE != 0
    WASMFunctionInstance linked_func;
#endif

    if (exec_env->module_inst->module_type == Wasm_Module_Bytecode) {
        WASMFunctionInstance *wasm_func_inst;
        WASMModuleInstance *module_inst =
            (WASMModuleInstance *)exec_env->module_inst;

#if WASM_ENABLE_MULTI_MODULE != 0
        if (wasm_func_obj_is_of_other_inst(func_obj, module_inst))
            wasm_func_inst =
                wasm_link_func_obj(module_inst, func_obj, NULL, &linked_func);
        else
#endif
        {
            bh_assert(func_idx < module_inst->e->function_count);
            wasm_func_inst = module_inst->e->functions + func_idx;
        }
        func_inst = (WASMFunctionInstanceCommon *)wasm_func_inst;
    }

    bh_assert(func_inst);
    return wasm_runtime_call_wasm(exec_env, func_inst, argc, argv);
}

bool
wasm_runtime_call_func_ref_a(WASMExecEnv *exec_env,
                             const WASMFuncObjectRef func_obj,
                             uint32 num_results, wasm_val_t results[],
                             uint32 num_args, wasm_val_t *args)
{
    /* TODO */
    return false;
}

bool
wasm_runtime_call_func_ref_v(wasm_exec_env_t exec_env,
                             const WASMFuncObjectRef func_obj,
                             uint32 num_results, wasm_val_t results[],
                             uint32 num_args, ...)
{
    /* TODO */
    return false;
}

bool
wasm_obj_is_instance_of_defined_type(WASMObjectRef obj, WASMType *defined_type,
                                     WASMModuleCommon *const module)
{
    /* the type says it all, also if it is of another module */
    (void)module;
    return wasm_obj_is_instance_of_type(obj, defined_type);
}

bool
wasm_obj_is_instance_of_type_idx(WASMObjectRef obj, uint32 type_idx,
                                 WASMModuleCommon *const module)
{
    WASMType **types = NULL;
    uint32 type_count = 0;

    if (module->module_type == Wasm_Module_Bytecode) {
        WASMModule *wasm_module = (WASMModule *)module;

        types = wasm_module->types;
    }

    bh_assert(types);

    return wasm_obj_is_instance_of(obj, type_idx, types, type_count);
}

bool
wasm_obj_is_instance_of_ref_type(const WASMObjectRef obj,
                                 const wasm_ref_type_t *ref_type)
{
    int32 heap_type = ref_type->heap_type;
    return wasm_obj_is_type_of(obj, heap_type);
}

void
wasm_runtime_push_local_obj_ref(WASMExecEnv *exec_env, WASMLocalObjectRef *ref)
{
    ref->val = NULL;
    ref->prev = exec_env->cur_local_object_ref;
    exec_env->cur_local_object_ref = ref;
}

WASMLocalObjectRef *
wasm_runtime_pop_local_obj_ref(WASMExecEnv *exec_env)
{
    WASMLocalObjectRef *local_ref = exec_env->cur_local_object_ref;
    exec_env->cur_local_object_ref = exec_env->cur_local_object_ref->prev;
    return local_ref;
}

void
wasm_runtime_pop_local_obj_refs(WASMExecEnv *exec_env, uint32 n)
{
    bh_assert(n > 0);

    do {
        exec_env->cur_local_object_ref = exec_env->cur_local_object_ref->prev;
    } while (--n > 0);
}

WASMLocalObjectRef *
wasm_runtime_get_cur_local_obj_ref(WASMExecEnv *exec_env)
{
    WASMLocalObjectRef *local_ref = exec_env->cur_local_object_ref;

    bh_assert(local_ref);
    return local_ref;
}

void
wasm_runtime_gc_prepare(WASMExecEnv *exec_env)
{
#if 0
    /* TODO: implement wasm_runtime_gc_prepare for multi-thread */
    exec_env->is_gc_reclaiming = false;
    wasm_thread_suspend_all();
    exec_env->is_gc_reclaim = 1;
    exec_env->requesting_suspend = 0;
#endif
}

void
wasm_runtime_gc_finalize(WASMExecEnv *exec_env)
{
#if 0
    /* TODO: implement wasm_runtime_gc_finalize for multi-thread */
    wasm_thread_resume_all();
    exec_env->doing_gc_reclaim = 0;
#endif
}

bool
wasm_runtime_get_wasm_object_ref_list(WASMObjectRef obj,
                                      bool *p_is_compact_mode,
                                      uint32 *p_ref_num, uint32 **p_ref_list,
                                      uint32 *p_ref_start_offset)
{
    return wasm_object_get_ref_list(obj, p_is_compact_mode, p_ref_num,
                                    p_ref_list, p_ref_start_offset);
}

static bool
traverse_gc_rootset(WASMModuleInstanceCommon *inst, void *heap)
{
    WASMModuleInstanceExtraCommon *owner = get_extra_common(inst);
    WASMExecEnv *exec_env = owner->gc_heap_exec_envs;

    /* without an exec_env, only the host can be using the heap */
    if (owner->gc_heap_pause_count > 0 || !exec_env)
        return false;

    /* linked modules are all bytecode or all AOT */
    if (inst->module_type == Wasm_Module_Bytecode) {
        for (; inst; inst = get_extra_common(inst)->gc_heap_next_inst)
            if (!wasm_traverse_gc_rootset((WASMModuleInstance *)inst, heap))
                return false;
        for (; exec_env; exec_env = exec_env->gc_heap_next_exec_env)
            if (!wasm_traverse_exec_env_gc_rootset(exec_env, heap))
                return false;
        return true;
    }
    return false;
}

/* The heap passes back what wasm_runtime_create_gc_heap gave it, its owner */
bool
wasm_runtime_traverse_gc_rootset(void *heap_owner, void *heap)
{
    WASMModuleInstanceExtraCommon *owner = get_extra_common(heap_owner);
    bool ret;

    os_mutex_lock(&owner->gc_heap_lock);
    ret = traverse_gc_rootset(heap_owner, heap);
    os_mutex_unlock(&owner->gc_heap_lock);
    return ret;
}

#if WASM_ENABLE_GC_HEAP_RESERVE != 0 && defined(OS_ENABLE_MEM_RESERVE)
/* Make the pages from addr to addr + size usable */
static bool
commit_gc_heap(void *addr, uint32 size)
{
    uint64 page = (uint64)os_getpagesize();
    uintptr_t start = (uintptr_t)addr & ~(uintptr_t)(page - 1);
    uintptr_t end = (uintptr_t)align_uint64((uintptr_t)addr + size, page);

    return os_mprotect((void *)start, end - start,
                       MMAP_PROT_READ | MMAP_PROT_WRITE)
           == 0;
}

/* Reserve gc_heap_size bytes of address space for a heap that starts with
   GC_HEAP_SIZE_INIT of them and grows in place */
static bool
reserve_gc_heap(WASMModuleInstanceExtraCommon *common, uint32 gc_heap_size)
{
    uint64 page = (uint64)os_getpagesize();
    /* gc_heap_size is at most GC_HEAP_SIZE_MAX, a multiple of the page */
    uint32 reserved = (uint32)align_uint64(gc_heap_size, page);
    uint32 committed =
        GC_HEAP_SIZE_INIT < reserved ? GC_HEAP_SIZE_INIT : reserved;
    /* advised huge pages stall each fault on compaction when the kernel
       defragments only for advised regions, as it does by default */
    uint8 *pool = os_mmap(NULL, reserved, MMAP_PROT_NONE,
                          MMAP_MAP_NO_HUGEPAGE_HINT, os_get_invalid_handle());

    if (!pool)
        return false;
    if (!commit_gc_heap(pool, committed)
        || !(common->gc_heap_handle = mem_allocator_create(pool, committed))) {
        os_munmap(pool, reserved);
        return false;
    }
    mem_allocator_enable_growth(common->gc_heap_handle, pool + reserved,
                                commit_gc_heap);
    common->gc_heap_pool = pool;
    common->gc_heap_reserved = reserved;
    return true;
}
#endif

bool
wasm_runtime_create_gc_heap(WASMModuleInstanceCommon *module_inst,
                            const struct InstantiationArgs2 *args,
                            char *error_buf, uint32 error_buf_size)
{
    WASMModuleInstanceExtraCommon *common = get_extra_common(module_inst);
    /* 0 when the embedder asked for no size */
    uint32 gc_heap_size = wasm_runtime_get_gc_heap_size_default();

#if WASM_ENABLE_MULTI_MODULE != 0
    if (args->first_linked_inst) {
        WASMModuleInstanceExtraCommon *owner =
            get_extra_common(args->first_linked_inst);

        common->gc_heap_handle = owner->gc_heap_handle;
        common->gc_heap_owner = args->first_linked_inst;
        os_mutex_lock(&owner->gc_heap_lock);
        common->gc_heap_next_inst = owner->gc_heap_next_inst;
        owner->gc_heap_next_inst = module_inst;
        os_mutex_unlock(&owner->gc_heap_lock);
        return true;
    }
#endif
    (void)args;

    if (gc_heap_size > 0 && gc_heap_size < GC_HEAP_SIZE_MIN)
        gc_heap_size = GC_HEAP_SIZE_MIN;
    if (gc_heap_size > GC_HEAP_SIZE_MAX)
        gc_heap_size = GC_HEAP_SIZE_MAX;

#if WASM_ENABLE_GC_HEAP_RESERVE != 0 && defined(OS_ENABLE_MEM_RESERVE)
    /* with a pool, all the memory comes from it */
    if (!wasm_runtime_memory_is_pool())
        (void)reserve_gc_heap(common, gc_heap_size > 0 ? gc_heap_size
                                                       : GC_HEAP_SIZE_MAX);
#endif
    if (gc_heap_size == 0)
        gc_heap_size = GC_HEAP_SIZE_DEFAULT;

    /* Not zeroed: the GC heap clears every object it hands out */
    if (!common->gc_heap_handle
        && (common->gc_heap_pool = wasm_runtime_malloc(gc_heap_size)))
        common->gc_heap_handle =
            mem_allocator_create(common->gc_heap_pool, gc_heap_size);
    if (!common->gc_heap_handle || os_mutex_init(&common->gc_heap_lock) != 0) {
        if (error_buf)
            snprintf(error_buf, error_buf_size,
                     "%s module instantiate failed: allocate memory failed",
                     module_inst->module_type == Wasm_Module_AoT ? "AOT"
                                                                 : "WASM");
        return false;
    }
    common->gc_heap_owner = module_inst;
    mem_allocator_enable_gc_reclaim(common->gc_heap_handle, module_inst);
    return true;
}

void
wasm_runtime_destroy_gc_heap(WASMModuleInstanceCommon *module_inst)
{
    WASMModuleInstanceExtraCommon *common = get_extra_common(module_inst);
    WASMExecEnv *exec_env;

#if WASM_ENABLE_MULTI_MODULE != 0
    if (common->gc_heap_owner && common->gc_heap_owner != module_inst) {
        WASMModuleInstanceExtraCommon *owner =
            get_extra_common(common->gc_heap_owner);
        WASMModuleInstanceCommon **p_next = &owner->gc_heap_next_inst;

        os_mutex_lock(&owner->gc_heap_lock);
        while (*p_next != module_inst)
            p_next = &get_extra_common(*p_next)->gc_heap_next_inst;
        *p_next = common->gc_heap_next_inst;
        os_mutex_unlock(&owner->gc_heap_lock);
        return;
    }
#endif

    /* the host may destroy an exec_env after the instance */
    for (exec_env = common->gc_heap_exec_envs; exec_env;
         exec_env = exec_env->gc_heap_next_exec_env)
        exec_env->gc_heap_owner = NULL;
    if (common->gc_heap_owner)
        os_mutex_destroy(&common->gc_heap_lock);
    if (common->gc_heap_handle)
        mem_allocator_destroy(common->gc_heap_handle);
#if WASM_ENABLE_GC_HEAP_RESERVE != 0 && defined(OS_ENABLE_MEM_RESERVE)
    if (common->gc_heap_reserved) {
        os_munmap(common->gc_heap_pool, common->gc_heap_reserved);
        common->gc_heap_pool = NULL;
    }
#endif
    if (common->gc_heap_pool)
        wasm_runtime_free(common->gc_heap_pool);
}

static void
add_gc_pause(WASMModuleInstanceCommon *owner_inst, int32 delta)
{
    WASMModuleInstanceExtraCommon *owner = get_extra_common(owner_inst);

    os_mutex_lock(&owner->gc_heap_lock);
    owner->gc_heap_pause_count += delta;
    os_mutex_unlock(&owner->gc_heap_lock);
}

void
wasm_runtime_pause_gc(WASMModuleInstanceCommon *module_inst)
{
    add_gc_pause(get_extra_common(module_inst)->gc_heap_owner, 1);
}

void
wasm_runtime_resume_gc(WASMModuleInstanceCommon *module_inst)
{
    add_gc_pause(get_extra_common(module_inst)->gc_heap_owner, -1);
}

WASMModuleInstanceCommon *
wasm_runtime_pause_borrowed_gc_heap(const WASMExecEnv *exec_env,
                                    WASMModuleInstanceCommon *inst)
{
    WASMModuleInstanceCommon *owner = get_extra_common(inst)->gc_heap_owner;

    if (!owner || owner == exec_env->gc_heap_owner)
        return NULL;
    add_gc_pause(owner, 1);
    return owner;
}

void
wasm_runtime_resume_borrowed_gc_heap(WASMModuleInstanceCommon *owner)
{
    if (owner)
        add_gc_pause(owner, -1);
}

void
wasm_runtime_add_gc_exec_env(WASMExecEnv *exec_env)
{
    WASMModuleInstanceExtraCommon *owner;

    exec_env->gc_heap_owner =
        get_extra_common(exec_env->module_inst)->gc_heap_owner;
    if (!exec_env->gc_heap_owner)
        return;
    owner = get_extra_common(exec_env->gc_heap_owner);
    os_mutex_lock(&owner->gc_heap_lock);
    exec_env->gc_heap_next_exec_env = owner->gc_heap_exec_envs;
    owner->gc_heap_exec_envs = exec_env;
    os_mutex_unlock(&owner->gc_heap_lock);
}

void
wasm_runtime_remove_gc_exec_env(WASMExecEnv *exec_env)
{
    WASMModuleInstanceExtraCommon *owner;
    WASMExecEnv **p_next;

    if (!exec_env->gc_heap_owner)
        return;
    owner = get_extra_common(exec_env->gc_heap_owner);
    os_mutex_lock(&owner->gc_heap_lock);
    for (p_next = &owner->gc_heap_exec_envs; *p_next != exec_env;)
        p_next = &(*p_next)->gc_heap_next_exec_env;
    *p_next = exec_env->gc_heap_next_exec_env;
    os_mutex_unlock(&owner->gc_heap_lock);
}

void *
wasm_runtime_get_gc_heap_handle(WASMModuleInstanceCommon *module_inst)
{
    return get_extra_common(module_inst)->gc_heap_handle;
}

bool
wasm_runtime_get_wasm_object_extra_info_flag(WASMObjectRef obj)
{
    return obj->header & WASM_OBJ_EXTRA_INFO_FLAG;
}

void
wasm_runtime_set_wasm_object_extra_info_flag(WASMObjectRef obj, bool set)
{
    if (set) {
        obj->header |= WASM_OBJ_EXTRA_INFO_FLAG;
    }
    else {
        obj->header &= ~WASM_OBJ_EXTRA_INFO_FLAG;
    }
}
