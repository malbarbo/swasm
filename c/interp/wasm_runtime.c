/*
 * Copyright (C) 2019 Intel Corporation.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 * Changed by the authors of swasm from the file of WAMR
 */

#include "interp/wasm_runtime.h"
#include "interp/wasm.h"
#include "interp/wasm_loader.h"
#include "interp/wasm_interp.h"
#include "util/bh_common.h"
#include "util/bh_log.h"
#include "util/mem_alloc.h"
#include "runtime/wasm_loader_common.h"
#include "runtime/wasm_runtime_common.h"
#include "runtime/wasm_memory.h"
#if WASM_ENABLE_GC != 0
#include "gc/gc_object.h"
#endif
#if WASM_ENABLE_SHARED_MEMORY != 0
#include "runtime/wasm_shared_memory.h"
#endif
#if WASM_ENABLE_THREAD_MGR != 0
#include "threads/thread_manager.h"
#endif

static void
set_error_buf(char *error_buf, uint32 error_buf_size, const char *string)
{
    if (error_buf != NULL) {
        snprintf(error_buf, error_buf_size,
                 "WASM module instantiate failed: %s", string);
    }
}

static void
set_error_buf_v(char *error_buf, uint32 error_buf_size, const char *format, ...)
{
    va_list args;
    char buf[128];

    if (error_buf != NULL) {
        va_start(args, format);
        vsnprintf(buf, sizeof(buf), format, args);
        va_end(args);
        snprintf(error_buf, error_buf_size,
                 "WASM module instantiate failed: %s", buf);
    }
}

WASMModule *
wasm_load(uint8 *buf, uint32 size,
#if WASM_ENABLE_MULTI_MODULE != 0
          bool main_module,
#endif
          const LoadArgs *name, char *error_buf, uint32 error_buf_size)
{
    return wasm_loader_load(buf, size,
#if WASM_ENABLE_MULTI_MODULE != 0
                            main_module,
#endif
                            name, error_buf, error_buf_size);
}

WASMModule *
wasm_load_from_sections(WASMSection *section_list, char *error_buf,
                        uint32 error_buf_size)
{
    return wasm_loader_load_from_sections(section_list, error_buf,
                                          error_buf_size);
}

void
wasm_unload(WASMModule *module)
{
    wasm_loader_unload(module);
}

bool
wasm_resolve_symbols(WASMModule *module)
{
    bool ret = true;
    uint32 idx;
    for (idx = 0; idx < module->import_function_count; ++idx) {
        WASMFunctionImport *import = &module->import_functions[idx].u.function;
        bool linked = import->func_ptr_linked;
#if WASM_ENABLE_MULTI_MODULE != 0
        if (import->import_func_linked) {
            linked = true;
        }
#endif
        if (!linked && !wasm_resolve_import_func(module, import)) {
            ret = false;
        }
    }
    return ret;
}

#if WASM_ENABLE_MULTI_MODULE != 0
/* How many imports of other modules one resolution goes through, which
   bounds its recursion */
#define MAX_RESOLVING_DEPTH 32

/* An import being resolved, the one whose resolution started it, and how
   many imports the resolution went through to it */
typedef struct ResolvingImport {
    const WASMFunctionImport *function;
    const struct ResolvingImport *prev;
    uint32 depth;
} ResolvingImport;

static bool
resolve_import_func(const WASMModule *module, WASMFunctionImport *function,
                    const ResolvingImport *resolving);

/* Find the function a registered module exports with the name, where it is
   defined, through the modules that import it and export it again. A wasm
   function goes to *p_function and its module to *p_defining_module; a
   native function the defining module imports goes to *p_native. An import
   of the way not linked yet, as one of a native function registered after
   the load, is resolved first, unless resolving already started there or
   went through MAX_RESOLVING_DEPTH imports. */
static bool
wasm_resolve_function(const WASMModule *parent_module, const char *module_name,
                      const char *function_name,
                      const WASMFuncType *expected_function_type,
                      const ResolvingImport *resolving,
                      WASMFunction **p_function,
                      const WASMFunctionImport **p_native,
                      const WASMModule **p_defining_module, char *error_buf,
                      uint32 error_buf_size)
{
    WASMModuleCommon *module_reg;
    WASMFunction *function = NULL;
    const WASMFunctionImport *native = NULL;
    WASMExport *export = NULL;
    WASMModule *module = NULL;
    WASMFuncType *target_function_type = NULL;

    module_reg = wasm_runtime_find_module_registered(module_name);
    if (!module_reg || module_reg->module_type != Wasm_Module_Bytecode) {
        LOG_DEBUG("can not find a module named %s for function %s", module_name,
                  function_name);
        set_error_buf(error_buf, error_buf_size, "unknown import");
        return false;
    }

    module = (WASMModule *)module_reg;
    export = loader_find_export((WASMModuleCommon *)module, module_name,
                                function_name, EXPORT_KIND_FUNC, error_buf,
                                error_buf_size);
    if (!export) {
        return false;
    }

    /* A function the module imports and exports again is checked with the
       type and in the module it is defined with */
    while (export->index < module->import_function_count) {
        WASMFunctionImport *import =
            &module->import_functions[export->index].u.function;

        if (!import->import_module && !import->func_ptr_linked) {
            const ResolvingImport *r = resolving;

            while (r && r->function != import)
                r = r->prev;
            if (!r && resolving->depth < MAX_RESOLVING_DEPTH)
                resolve_import_func(module, import, resolving);
        }
        /* a native function, or one not linked: its declared type is
           checked below */
        if (!import->import_module)
            break;
        module = import->import_module;
        export = loader_find_export(
            (WASMModuleCommon *)module, import->module_name, import->field_name,
            EXPORT_KIND_FUNC, error_buf, error_buf_size);
        if (!export) {
            return false;
        }
    }

    /* resolve function type and function */
    if (export->index < module->import_function_count) {
        const WASMFunctionImport *import =
            &module->import_functions[export->index].u.function;

        if (import->native_import) {
            module = (WASMModule *)import->native_module;
            import = import->native_import;
        }
        target_function_type = import->func_type;
        /* one of the C API is found by its index in the instance that
           calls it, and is left unlinked */
        if (import->func_ptr_linked && !import->call_conv_wasm_c_api)
            native = import;
    }
    else {
        function =
            module->functions[export->index - module->import_function_count];
        target_function_type = function->func_type;
    }

    /* check function type */
#if WASM_ENABLE_GC != 0
    if (!wasm_type_is_subtype_of_across_modules(
            (const WASMType *)target_function_type, module->types,
            module->type_count, (const WASMType *)expected_function_type,
            parent_module->types, parent_module->type_count)) {
#else
    (void)parent_module;
    if (!wasm_type_equal((WASMType *)expected_function_type,
                         (WASMType *)target_function_type, module->types,
                         module->type_count)) {
#endif
        LOG_DEBUG("%s.%s failed the type check", module_name, function_name);
        set_error_buf(error_buf, error_buf_size, "incompatible import type");
        return false;
    }

    if (!function && !native) {
        set_error_buf(error_buf, error_buf_size, "unknown import");
        return false;
    }

    *p_function = function;
    *p_native = native;
    *p_defining_module = module;
    return true;
}

#if WASM_ENABLE_GC != 0
/* Gives an imported function the type a call_indirect or a cast sees it
   with: the most specific type of the importing module that is the type,
   or a declared super type, of the function linked to, of type linked_type
   in defining_module. The imported type is one of them. */
static void
link_import_func_type(const WASMModule *module, WASMFunctionImport *function,
                      const WASMFuncType *linked_type,
                      const WASMModule *defining_module)
{
    int32 type_idx = wasm_type_find_super_type_across_modules(
        (const WASMType *)linked_type, defining_module->types,
        defining_module->type_count, module->types, module->type_count);

    if (type_idx >= 0) {
        function->linked_func_type = (WASMFuncType *)module->types[type_idx];
        function->linked_type_idx = (uint32)type_idx;
    }
}
#endif
#endif

#if WASM_ENABLE_MULTI_MODULE != 0
/* Writes what resolved an import of a registered module, reached through
   another module's import, unless another thread linked it first */
static bool
link_registered_import(const WASMModule *module, WASMFunctionImport *function,
                       const WASMFunctionImport *resolved)
{
    bool ret = true;

    wasm_runtime_lock_registered_modules();
    if (!function->import_module && !function->func_ptr_linked) {
        /* its instances make one of the module that defines it */
        if (resolved->import_module
            && !wasm_runtime_register_sub_module(
                (const WASMModuleCommon *)module, function->module_name,
                (WASMModuleCommon *)resolved->import_module))
            ret = false;
        else
            *function = *resolved;
    }
    wasm_runtime_unlock_registered_modules();
    return ret;
}

/* Resolves the import of module, or, with resolving set, the import of a
   registered module that the resolution of another import goes through:
   that one is resolved in a copy, from the modules already loaded, and
   written under the lock */
static bool
resolve_import_func(const WASMModule *module, WASMFunctionImport *function,
                    const ResolvingImport *resolving)
{
    ResolvingImport resolving_function = { function, resolving,
                                           resolving ? resolving->depth + 1
                                                     : 1 };
    WASMFunctionImport resolved = *function;
    char error_buf[128];
    WASMModule *sub_module = NULL;
    WASMFunction *linked = NULL;
    const WASMFunctionImport *native = NULL;
    const WASMModule *defining_module = NULL;

    resolved.func_ptr_linked = wasm_native_resolve_symbol(
        resolved.module_name, resolved.field_name, resolved.func_type,
        &resolved.signature, &resolved.attachment, &resolved.call_conv_raw);
    if (resolved.func_ptr_linked)
        goto link;

    /* a module the load of this one could not read is not read again for
       each module that imports through it */
    if (resolving) {
        sub_module = (WASMModule *)wasm_runtime_find_module_registered(
            resolved.module_name);
    }
    else if (!wasm_runtime_is_built_in_module(resolved.module_name)) {
        sub_module = (WASMModule *)wasm_runtime_load_depended_module(
            (WASMModuleCommon *)module, resolved.module_name, error_buf,
            sizeof(error_buf));
        if (!sub_module) {
            LOG_WARNING("failed to load sub module: %s", error_buf);
            return false;
        }
    }
    if (!wasm_resolve_function(
            module, resolved.module_name, resolved.field_name,
            resolved.func_type, &resolving_function, &linked, &native,
            &defining_module, error_buf, sizeof(error_buf))) {
        LOG_WARNING("failed to link function (%s, %s): %s",
                    resolved.module_name, resolved.field_name, error_buf);
        return false;
    }

    if (native) {
        /* as if this module imported it: like any native function, it gets
           the instance that calls it */
        resolved.func_ptr_linked = native->func_ptr_linked;
        resolved.signature = native->signature;
        resolved.attachment = native->attachment;
        resolved.call_conv_raw = native->call_conv_raw;
        resolved.native_import = native;
        resolved.native_module = defining_module;
    }
    else {
        resolved.import_func_linked = linked;
        resolved.import_module = sub_module;
    }
#if WASM_ENABLE_GC != 0
    link_import_func_type(module, &resolved,
                          native ? native->func_type : linked->func_type,
                          defining_module);
#endif

link:
    if (resolving)
        return link_registered_import(module, function, &resolved);
    *function = resolved;
    return true;
}

bool
wasm_resolve_import_func(const WASMModule *module, WASMFunctionImport *function)
{
    return resolve_import_func(module, function, NULL);
}
#else
bool
wasm_resolve_import_func(const WASMModule *module, WASMFunctionImport *function)
{
    function->func_ptr_linked = wasm_native_resolve_symbol(
        function->module_name, function->field_name, function->func_type,
        &function->signature, &function->attachment, &function->call_conv_raw);
    return function->func_ptr_linked != NULL;
}
#endif

static void *
runtime_malloc(uint64 size, char *error_buf, uint32 error_buf_size)
{
    void *mem;

    if (size >= UINT32_MAX || !(mem = wasm_runtime_malloc((uint32)size))) {
        set_error_buf(error_buf, error_buf_size, "allocate memory failed");
        return NULL;
    }

    memset(mem, 0, (uint32)size);
    return mem;
}

#if WASM_ENABLE_MULTI_MODULE != 0
static WASMModuleInstance *
get_sub_module_inst(const WASMModuleInstance *parent_module_inst,
                    const WASMModule *sub_module)
{
    bh_list *sub_module_inst_list = parent_module_inst->e->sub_module_inst_list;
    WASMSubModInstNode *node = bh_list_first_elem(sub_module_inst_list);

    while (node && sub_module != node->module_inst->module) {
        node = bh_list_elem_next(node);
    }
    return node ? node->module_inst : NULL;
}
#endif

/**
 * Destroy memory instances.
 */
static void
memories_deinstantiate(WASMModuleInstance *module_inst,
                       WASMMemoryInstance **memories, uint32 count)
{
    uint32 i;
    if (memories) {
        for (i = 0; i < count; i++) {
            if (memories[i]) {
#if WASM_ENABLE_MULTI_MODULE != 0
                WASMModule *module = module_inst->module;
                if (i < module->import_memory_count
                    && module->import_memories[i].u.memory.import_module) {
                    continue;
                }
#endif
#if WASM_ENABLE_SHARED_MEMORY != 0
                if (shared_memory_is_shared(memories[i])) {
                    uint32 ref_count = shared_memory_dec_reference(memories[i]);
                    /* if the reference count is not zero,
                        don't free the memory */
                    if (ref_count > 0)
                        continue;
                }
#endif
                if (memories[i]->heap_handle) {
                    mem_allocator_destroy(memories[i]->heap_handle);
                    wasm_runtime_free(memories[i]->heap_handle);
                    memories[i]->heap_handle = NULL;
                }
                if (memories[i]->memory_data) {
                    wasm_deallocate_linear_memory(memories[i]);
                }
            }
        }
        wasm_runtime_free(memories);
    }
    (void)module_inst;
}

static WASMMemoryInstance *
memory_instantiate(WASMModuleInstance *module_inst, WASMModuleInstance *parent,
                   WASMMemoryInstance *memory, uint32 memory_idx,
                   uint32 num_bytes_per_page, uint32 init_page_count,
                   uint32 max_page_count, uint32 heap_size, uint32 flags,
                   char *error_buf, uint32 error_buf_size)
{
    WASMModule *module = module_inst->module;
    uint32 inc_page_count, global_idx, default_max_page;
    uint32 bytes_of_last_page, bytes_to_page_end;
    uint64 aux_heap_base,
        heap_offset = (uint64)num_bytes_per_page * init_page_count;
    uint64 memory_data_size, max_memory_data_size;
    uint8 *global_addr;

    bool is_shared_memory = false;
#if WASM_ENABLE_MULTI_MEMORY != 0
    bool has_heap = memory_idx == module->default_memory_index;
#else
    bool has_heap = memory_idx == 0;
#endif
#if WASM_ENABLE_SHARED_MEMORY != 0
    is_shared_memory = flags & SHARED_MEMORY_FLAG ? true : false;

    /* shared memory */
    if (is_shared_memory && parent != NULL) {
        bh_assert(parent->memory_count > memory_idx);
        memory = parent->memories[memory_idx];
        shared_memory_inc_reference(memory);
        return memory;
    }
#else
    (void)parent;
    (void)flags;
#endif /* end of WASM_ENABLE_SHARED_MEMORY */

#if WASM_ENABLE_MEMORY64 != 0
    if (flags & MEMORY64_FLAG) {
        memory->is_memory64 = 1;
    }
#endif
    default_max_page =
        memory->is_memory64 ? DEFAULT_MEM64_MAX_PAGES : DEFAULT_MAX_PAGES;

    /* The app heap should be in the default memory */
    if (has_heap) {
        if (heap_size > 0 && module_inst->module->malloc_function != (uint32)-1
            && module_inst->module->free_function != (uint32)-1) {
            /* Disable app heap, use malloc/free function exported
               by wasm app to allocate/free memory instead */
            heap_size = 0;
        }

        /* If initial memory is the largest size allowed, disallowing insert
         * host managed heap */
        if (heap_size > 0
            && heap_offset == GET_MAX_LINEAR_MEMORY_SIZE(memory->is_memory64)) {
            set_error_buf(error_buf, error_buf_size,
                          "failed to insert app heap into linear memory, "
                          "try using `--heap-size=0` option");
            return NULL;
        }

        if (init_page_count == max_page_count && init_page_count == 1) {
            /* If only one page and at most one page, we just append
               the app heap to the end of linear memory, enlarge the
               num_bytes_per_page, and don't change the page count */
            if (heap_size > UINT32_MAX - num_bytes_per_page) {
                set_error_buf(error_buf, error_buf_size,
                              "failed to insert app heap into linear memory, "
                              "try using `--heap-size=0` option");
                return NULL;
            }
            heap_offset = num_bytes_per_page;
            num_bytes_per_page += heap_size;
        }
        else if (heap_size > 0) {
            if (init_page_count == max_page_count && init_page_count == 0) {
                /* If the memory data size is always 0, we resize it to
                   one page for app heap */
                num_bytes_per_page = heap_size;
                heap_offset = 0;
                inc_page_count = 1;
            }
            else if (module->aux_heap_base_global_index != (uint32)-1
                     && module->aux_heap_base
                            < (uint64)num_bytes_per_page * init_page_count) {
                /* Insert app heap before __heap_base */
                aux_heap_base = module->aux_heap_base;
                bytes_of_last_page = aux_heap_base % num_bytes_per_page;
                if (bytes_of_last_page == 0)
                    bytes_of_last_page = num_bytes_per_page;
                bytes_to_page_end = num_bytes_per_page - bytes_of_last_page;
                inc_page_count =
                    (heap_size - bytes_to_page_end + num_bytes_per_page - 1)
                    / num_bytes_per_page;
                heap_offset = aux_heap_base;
                aux_heap_base += heap_size;

                bytes_of_last_page = aux_heap_base % num_bytes_per_page;
                if (bytes_of_last_page == 0)
                    bytes_of_last_page = num_bytes_per_page;
                bytes_to_page_end = num_bytes_per_page - bytes_of_last_page;
                if (bytes_to_page_end < 1 * BH_KB) {
                    aux_heap_base += 1 * BH_KB;
                    inc_page_count++;
                }

                /* Adjust __heap_base global value */
                global_idx = module->aux_heap_base_global_index;
                bh_assert(module_inst->e->globals
                          && global_idx < module_inst->e->global_count);
                global_addr = module_inst->global_data
                              + module_inst->e->globals[global_idx].data_offset;
#if WASM_ENABLE_MEMORY64 != 0
                if (memory->is_memory64) {
                    /* For memory64, the global value should be i64 */
                    *(uint64 *)global_addr = aux_heap_base;
                }
                else
#endif
                {
                    /* For memory32, the global value should be i32 */
                    *(uint32 *)global_addr = (uint32)aux_heap_base;
                }
                LOG_VERBOSE("Reset __heap_base global to %" PRIu64,
                            aux_heap_base);
            }
            else {
                /* Insert app heap before new page */
                inc_page_count =
                    (heap_size + num_bytes_per_page - 1) / num_bytes_per_page;
                heap_offset = (uint64)num_bytes_per_page * init_page_count;
                heap_size = (uint64)num_bytes_per_page * inc_page_count;
                if (heap_size > 0)
                    heap_size -= 1 * BH_KB;
            }
            init_page_count += inc_page_count;
            max_page_count += inc_page_count;
            if (init_page_count > default_max_page) {
                set_error_buf(error_buf, error_buf_size,
                              "failed to insert app heap into linear memory, "
                              "try using `--heap-size=0` option");
                return NULL;
            }

            if (max_page_count > default_max_page)
                max_page_count = default_max_page;
        }
    }

    LOG_VERBOSE("Memory instantiate:");
    LOG_VERBOSE("  page bytes: %u, init pages: %u, max pages: %u",
                num_bytes_per_page, init_page_count, max_page_count);
    if (has_heap)
        LOG_VERBOSE("  heap offset: %" PRIu64 ", heap size: %u\n", heap_offset,
                    heap_size);

    max_memory_data_size = (uint64)num_bytes_per_page * max_page_count;
    bh_assert(max_memory_data_size
              <= GET_MAX_LINEAR_MEMORY_SIZE(memory->is_memory64));
    (void)max_memory_data_size;

    bh_assert(memory != NULL);

    if (wasm_allocate_linear_memory(&memory->memory_data, is_shared_memory,
                                    memory->is_memory64, num_bytes_per_page,
                                    init_page_count, max_page_count,
                                    &memory_data_size)
        != BHT_OK) {
        set_error_buf(error_buf, error_buf_size,
                      "allocate linear memory failed");
        return NULL;
    }

    memory->module_type = Wasm_Module_Bytecode;
    memory->num_bytes_per_page = num_bytes_per_page;
    memory->cur_page_count = init_page_count;
    memory->max_page_count = max_page_count;
    memory->memory_data_size = memory_data_size;
    memory->memory_data_end = memory->memory_data + memory_data_size;

    if (has_heap) {
        memory->heap_data = memory->memory_data + heap_offset;
        memory->heap_data_end = memory->heap_data + heap_size;
    }

    /* Initialize heap */
    if (has_heap && heap_size > 0) {
        uint32 heap_struct_size = mem_allocator_get_heap_struct_size();

        if (!(memory->heap_handle = runtime_malloc(
                  (uint64)heap_struct_size, error_buf, error_buf_size))) {
            goto fail1;
        }
        if (!mem_allocator_create_with_struct_and_pool(
                memory->heap_handle, heap_struct_size, memory->heap_data,
                heap_size)) {
            set_error_buf(error_buf, error_buf_size, "init app heap failed");
            goto fail2;
        }
    }

    if (memory_data_size > 0) {
        wasm_runtime_set_mem_bound_check_bytes(memory, memory_data_size);
    }

#if WASM_ENABLE_SHARED_MEMORY != 0
    if (is_shared_memory) {
        memory->is_shared_memory = 1;
        memory->ref_count = 1;
    }
#endif

    LOG_VERBOSE("Memory instantiate success.");
    return memory;

fail2:
    if (has_heap && heap_size > 0)
        wasm_runtime_free(memory->heap_handle);
fail1:
    if (memory->memory_data)
        wasm_deallocate_linear_memory(memory);

    return NULL;
}

/**
 * Instantiate memories in a module.
 */
static WASMMemoryInstance **
memories_instantiate(const WASMModule *module, WASMModuleInstance *module_inst,
                     WASMModuleInstance *parent, uint32 heap_size,
                     uint32 max_memory_pages, char *error_buf,
                     uint32 error_buf_size)
{
    WASMImport *import;
    uint32 mem_index = 0, i,
           memory_count = module->import_memory_count + module->memory_count;
    uint64 total_size;
    WASMMemoryInstance **memories, *memory;

    total_size = sizeof(WASMMemoryInstance *) * (uint64)memory_count;

    if (!(memories = runtime_malloc(total_size, error_buf, error_buf_size))) {
        return NULL;
    }

    memory = module_inst->global_table_data.memory_instances;

    /* instantiate memories from import section */
    import = module->import_memories;
    for (i = 0; i < module->import_memory_count; i++, import++, memory++) {
        uint32 num_bytes_per_page =
            import->u.memory.mem_type.num_bytes_per_page;
        uint32 init_page_count = import->u.memory.mem_type.init_page_count;
        uint32 max_page_count = wasm_runtime_get_max_mem(
            max_memory_pages, import->u.memory.mem_type.init_page_count,
            import->u.memory.mem_type.max_page_count);
        uint32 flags = import->u.memory.mem_type.flags;
        uint32 actual_heap_size = heap_size;

#if WASM_ENABLE_MULTI_MODULE != 0
        if (import->u.memory.import_module != NULL) {
            WASMModuleInstance *module_inst_linked;

            if (!(module_inst_linked = get_sub_module_inst(
                      module_inst, import->u.memory.import_module))) {
                set_error_buf(error_buf, error_buf_size, "unknown memory");
                memories_deinstantiate(module_inst, memories, memory_count);
                return NULL;
            }

            if (!(memories[mem_index++] = wasm_lookup_memory(
                      module_inst_linked, import->u.memory.field_name))) {
                set_error_buf(error_buf, error_buf_size, "unknown memory");
                memories_deinstantiate(module_inst, memories, memory_count);
                return NULL;
            }
        }
        else
#endif
        {
            if (!(memories[mem_index] = memory_instantiate(
                      module_inst, parent, memory, mem_index,
                      num_bytes_per_page, init_page_count, max_page_count,
                      actual_heap_size, flags, error_buf, error_buf_size))) {
                memories_deinstantiate(module_inst, memories, memory_count);
                return NULL;
            }
            mem_index++;
        }
    }

    /* instantiate memories from memory section */
    for (i = 0; i < module->memory_count; i++, memory++) {
        uint32 max_page_count = wasm_runtime_get_max_mem(
            max_memory_pages, module->memories[i].init_page_count,
            module->memories[i].max_page_count);
        if (!(memories[mem_index] = memory_instantiate(
                  module_inst, parent, memory, mem_index,
                  module->memories[i].num_bytes_per_page,
                  module->memories[i].init_page_count, max_page_count,
                  heap_size, module->memories[i].flags, error_buf,
                  error_buf_size))) {
            memories_deinstantiate(module_inst, memories, memory_count);
            return NULL;
        }
        mem_index++;
    }

    bh_assert(mem_index == memory_count);
    (void)module_inst;
    return memories;
}

/**
 * Destroy table instances.
 */
static void
tables_deinstantiate(WASMModuleInstance *module_inst)
{
    if (module_inst->tables) {
        wasm_runtime_free(module_inst->tables);
    }
}

/**
 * Instantiate tables in a module.
 */
static WASMTableInstance **
tables_instantiate(const WASMModule *module, WASMModuleInstance *module_inst,
                   WASMTableInstance *first_table, char *error_buf,
                   uint32 error_buf_size)
{
    WASMImport *import;
    uint32 table_index = 0, i;
    uint32 table_count = module->import_table_count + module->table_count;
    uint64 total_size = (uint64)sizeof(WASMTableInstance *) * table_count;
    WASMTableInstance **tables, *table = first_table;

    if (!(tables = runtime_malloc(total_size, error_buf, error_buf_size))) {
        return NULL;
    }

    /* instantiate tables from import section */
    import = module->import_tables;
    for (i = 0; i < module->import_table_count; i++, import++) {
        uint32 max_size_fixed = 0;
#if WASM_ENABLE_MULTI_MODULE != 0
        WASMTableInstance *table_inst_linked = NULL;
        WASMModuleInstance *module_inst_linked = NULL;

        if (import->u.table.import_module) {
            if (!(module_inst_linked = get_sub_module_inst(
                      module_inst, import->u.table.import_module))) {
                set_error_buf(error_buf, error_buf_size, "unknown table");
                goto fail;
            }

            if (!(table_inst_linked = wasm_lookup_table(
                      module_inst_linked, import->u.table.field_name))) {
                set_error_buf(error_buf, error_buf_size, "unknown table");
                goto fail;
            }

            /* the table of the other instance itself */
            tables[table_index++] = table_inst_linked;
            continue;
        }
#endif

        /* in order to save memory, alloc resource as few as possible */
        max_size_fixed = import->u.table.table_type.possible_grow
                             ? import->u.table.table_type.max_size
                             : import->u.table.table_type.init_size;

        /* it is a built-in table, every module has its own */
        total_size = offsetof(WASMTableInstance, elems);
        /* store function indexes for non-gc, object pointers for gc */
        total_size += (uint64)sizeof(table_elem_type_t) * max_size_fixed;

        tables[table_index++] = table;

#if WASM_ENABLE_GC == 0
        /* Set all elements to -1 to mark them as uninitialized elements.
         * NOTE: `table` points to the WASMTableInstance header, so this
         * memset also touches the header (not only elems[]); the header
         * fields are assigned right after. On 64-bit each element becomes
         * 0xFF..FF, not equal to NULL_REF, use is_table_elem_null() to test.
         * TODO: memset only table->elems; (uint32)total_size may truncate */
        memset(table, -1, (uint32)total_size);
#else
        /* For GC, all elements have already been set to NULL_REF (0) as
           uninitialized elements */
#endif

        table->is_table64 = import->u.table.table_type.flags & TABLE64_FLAG;

        table->elem_type = import->u.table.table_type.elem_type;
#if WASM_ENABLE_GC != 0
        table->elem_ref_type.elem_ref_type =
            import->u.table.table_type.elem_ref_type;
#endif
        table->cur_size = import->u.table.table_type.init_size;
        table->max_size = max_size_fixed;

        table = (WASMTableInstance *)((uint8 *)table + (uint32)total_size);
    }

    /* instantiate tables from table section */
    for (i = 0; i < module->table_count; i++) {
        uint32 max_size_fixed = 0;

        total_size = offsetof(WASMTableInstance, elems);
#if WASM_ENABLE_MULTI_MODULE != 0
        /* in case, a module which imports this table will grow it */
        max_size_fixed = module->tables[i].table_type.max_size;
#else
        max_size_fixed = module->tables[i].table_type.possible_grow
                             ? module->tables[i].table_type.max_size
                             : module->tables[i].table_type.init_size;
#endif
#if WASM_ENABLE_GC == 0
        /* Store function indexes */
        total_size += sizeof(uintptr_t) * (uint64)max_size_fixed;
#else
        /* Store object pointers */
        total_size += sizeof(uintptr_t) * (uint64)max_size_fixed;
#endif

        tables[table_index++] = table;

#if WASM_ENABLE_GC == 0
        /* Set all elements to -1 to mark them as uninitialized elements.
         * NOTE: `table` points to the WASMTableInstance header, so this
         * memset also touches the header (not only elems[]); the header
         * fields are assigned right after. On 64-bit each element becomes
         * 0xFF..FF, not equal to NULL_REF, use is_table_elem_null() to test.
         * TODO: memset only table->elems; (uint32)total_size may truncate */
        memset(table, -1, (uint32)total_size);
#else
        /* For GC, all elements have already been set to NULL_REF (0) as
           uninitialized elements */
#endif
        table->is_table64 = module->tables[i].table_type.flags & TABLE64_FLAG;
        table->elem_type = module->tables[i].table_type.elem_type;
#if WASM_ENABLE_GC != 0
        table->elem_ref_type.elem_ref_type =
            module->tables[i].table_type.elem_ref_type;
#endif
        table->cur_size = module->tables[i].table_type.init_size;
        table->max_size = max_size_fixed;

        table = (WASMTableInstance *)((uint8 *)table + (uint32)total_size);
    }

    bh_assert(table_index == table_count);
    (void)module_inst;
    return tables;
#if WASM_ENABLE_MULTI_MODULE != 0
fail:
    wasm_runtime_free(tables);
    return NULL;
#endif
}

/**
 * Destroy function instances.
 */
static void
functions_deinstantiate(WASMFunctionInstance *functions)
{
    if (functions) {
        wasm_runtime_free(functions);
    }
}

#if WASM_ENABLE_FAST_INTERP != 0
static void
set_call_info(WASMFunctionInstance *function, const WASMFuncType *type)
{
    uint32 wide;

    function->result_count = type->result_count;
    if (!wasm_get_wide_params(type->types, type->param_count,
                              sizeof(function->wide_params) * 8, &wide))
        return;
    function->wide_params = (uint16)wide;
    function->wide_params_valid = true;
}
#endif

/**
 * Instantiate functions in a module.
 */
static WASMFunctionInstance *
functions_instantiate(const WASMModule *module, WASMModuleInstance *module_inst,
                      char *error_buf, uint32 error_buf_size)
{
    WASMImport *import;
    uint32 i,
        function_count = module->import_function_count + module->function_count;
    uint64 total_size = sizeof(WASMFunctionInstance) * (uint64)function_count;
    WASMFunctionInstance *functions, *function;

    if (!(functions = runtime_malloc(total_size, error_buf, error_buf_size))) {
        return NULL;
    }

    total_size = sizeof(void *) * (uint64)module->import_function_count;
    if (total_size > 0
        && !(module_inst->import_func_ptrs =
                 runtime_malloc(total_size, error_buf, error_buf_size))) {
        wasm_runtime_free(functions);
        return NULL;
    }

    /* instantiate functions from import section */
    function = functions;
    import = module->import_functions;
    for (i = 0; i < module->import_function_count; i++, import++) {
        function->is_import_func = true;

#if WASM_ENABLE_MULTI_MODULE != 0
        function->module_inst = module_inst;
        if (import->u.function.import_module) {
            function->import_module_inst = get_sub_module_inst(
                module_inst, import->u.function.import_module);

            if (function->import_module_inst) {
                function->import_func_inst =
                    wasm_lookup_function(function->import_module_inst,
                                         import->u.function.field_name);
            }
            /* A function the sub module imports and exports again is
               called in the module it is defined in */
            while (function->import_func_inst
                   && function->import_func_inst->is_import_func) {
                WASMFunctionInstance *reexported = function->import_func_inst;

                function->import_module_inst = reexported->import_module_inst;
                function->import_func_inst = reexported->import_func_inst;
            }
        }
#endif /* WASM_ENABLE_MULTI_MODULE */
        function->u.func_import = &import->u.function;
        function->param_cell_num = import->u.function.func_type->param_cell_num;
        function->ret_cell_num = import->u.function.func_type->ret_cell_num;
        function->param_count =
            (uint16)function->u.func_import->func_type->param_count;
        function->param_types = function->u.func_import->func_type->types;
#if WASM_ENABLE_FAST_INTERP == 0
        function->local_cell_num = 0;
#endif
        function->local_count = 0;
        function->local_types = NULL;
#if WASM_ENABLE_FAST_INTERP != 0
        set_call_info(function, import->u.function.func_type);
#endif

        /* Copy the function pointer to current instance */
        module_inst->import_func_ptrs[i] =
            function->u.func_import->func_ptr_linked;

        function++;
    }

    /* instantiate functions from function section */
    for (i = 0; i < module->function_count; i++) {
        function->is_import_func = false;
        function->u.func = module->functions[i];
#if WASM_ENABLE_MULTI_MODULE != 0
        function->module_inst = module_inst;
#endif

        function->param_cell_num = function->u.func->param_cell_num;
        function->ret_cell_num = function->u.func->ret_cell_num;
#if WASM_ENABLE_FAST_INTERP == 0
        function->local_cell_num = function->u.func->local_cell_num;
#endif

        function->param_count =
            (uint16)function->u.func->func_type->param_count;
        function->local_count = (uint16)function->u.func->local_count;
        function->param_types = function->u.func->func_type->types;
        function->local_types = function->u.func->local_types;

        function->local_offsets = function->u.func->local_offsets;

#if WASM_ENABLE_FAST_INTERP != 0
        set_call_info(function, function->u.func->func_type);
#endif
#if WASM_ENABLE_FAST_INTERP != 0 && WASM_ENABLE_MULTI_MEMORY != 0
        if (module_inst->memory_count > 0)
            function->hot_memory =
                module_inst->memories[function->u.func->hot_memidx];
#endif

        function++;
    }
    bh_assert((uint32)(function - functions) == function_count);

    return functions;
}

#if WASM_ENABLE_EXCE_HANDLING != 0
bool
wasm_hold_exception(WASMModuleInstance *module_inst, WASMExecEnv *exec_env,
                    const WASMTagInstance *tag)
{
    uint32 cell_num = wasm_tag_type(tag)->param_cell_num;

    if (cell_num > exec_env->exception_cell_capacity) {
        uint32 *cells = wasm_runtime_malloc(sizeof(uint32) * cell_num);

        if (!cells) {
            wasm_set_exception(module_inst, "allocate memory failed");
            return false;
        }
        if (exec_env->exception_cells)
            wasm_runtime_free(exec_env->exception_cells);
        exec_env->exception_cells = cells;
        exec_env->exception_cell_capacity = cell_num;
    }
    exec_env->exception_tag = wasm_tag_defining_instance(tag);
    return true;
}

/* Whether the exception of module_inst is a wasm exception that nothing
   caught, which exec_env holds if it was thrown there, rather than a trap */
static bool
has_uncaught_wasm_exception(WASMModuleInstance *module_inst)
{
    char exception[EXCEPTION_BUF_LEN];

    return wasm_copy_exception(module_inst, exception)
           && strstr(exception, "uncaught wasm exception");
}

bool
wasm_take_exception(WASMModuleInstance *module_inst, WASMExecEnv *exec_env)
{
    char exception[EXCEPTION_BUF_LEN];

    if (exec_env->exception_tag && has_uncaught_wasm_exception(module_inst)) {
        wasm_set_exception_local(module_inst, NULL);
        return true;
    }
    wasm_copy_exception(module_inst, exception);
    if (strstr(exception, "exception thrown by stdc++")
        && module_inst->module->import_tag_count
                   + module_inst->module->tag_count
               > 0) {
        WASMTagInstance *tag = module_inst->e->tags;

        if (!wasm_hold_exception(module_inst, exec_env, tag))
            return false;
        wasm_tag_default_values(tag, exec_env->exception_cells);
        wasm_set_exception(module_inst, NULL);
        return true;
    }
    return false;
}

void
wasm_trap_held_exception(WASMModuleInstance *module_inst, WASMExecEnv *exec_env)
{
#if WASM_ENABLE_FAST_INTERP == 0
    wasm_drop_caught_exceptions(exec_env, NULL);
#endif
    if (!exec_env->exception_tag)
        return;
    exec_env->exception_tag = NULL;
    /* a trap now, which the other threads see too */
    if (has_uncaught_wasm_exception(module_inst))
        wasm_set_exception(module_inst, "uncaught wasm exception");
}

void
wasm_save_held_exception(WASMExecEnv *exec_env, WASMSavedException *saved)
{
    saved->tag = exec_env->exception_tag;
    saved->cells = exec_env->exception_cells;
    saved->cell_capacity = exec_env->exception_cell_capacity;
    saved->next = exec_env->saved_exceptions;
    exec_env->saved_exceptions = saved;
    exec_env->exception_tag = NULL;
    exec_env->exception_cells = NULL;
    exec_env->exception_cell_capacity = 0;
}

void
wasm_restore_held_exception(WASMModuleInstance *module_inst,
                            WASMExecEnv *exec_env, WASMSavedException *saved)
{
    bh_assert(exec_env->saved_exceptions == saved);
    exec_env->saved_exceptions = saved->next;
    /* a call that ended with a trap has no exception of its own, though one
       raised in it may be left */
    if (exec_env->exception_tag && has_uncaught_wasm_exception(module_inst)) {
        /* the native function gets the exception of its call */
        if (saved->cells)
            wasm_runtime_free(saved->cells);
        return;
    }
    if (exec_env->exception_cells)
        wasm_runtime_free(exec_env->exception_cells);
    exec_env->exception_tag = saved->tag;
    exec_env->exception_cells = saved->cells;
    exec_env->exception_cell_capacity = saved->cell_capacity;
}

#if WASM_ENABLE_FAST_INTERP == 0
void
wasm_drop_caught_exceptions(WASMExecEnv *exec_env, const void *block)
{
    WASMCaughtException *caught;

    while ((caught = exec_env->caught_exceptions)
           && (uintptr_t)caught->block >= (uintptr_t)block) {
        exec_env->caught_exceptions = caught->next;
        exec_env->caught_exceptions_size -= caught->size;
        wasm_runtime_free(caught);
    }
}

bool
wasm_save_caught_exception(WASMModuleInstance *module_inst,
                           WASMExecEnv *exec_env, const void *block)
{
    const WASMFuncType *type = wasm_tag_type(exec_env->exception_tag);
    uint32 cell_num = type->param_cell_num, size;
    WASMCaughtException *caught;

    /* a branch out of a handler, or a trap, leaves what it caught */
    wasm_drop_caught_exceptions(exec_env, block);

    /* a type has at most UINT16_MAX parameters, so this doesn't overflow */
    size = (uint32)offsetof(WASMCaughtException, cells)
           + (uint32)sizeof(uint32) * cell_num;
#if WASM_ENABLE_GC != 0
    size += (uint32)sizeof(uint32) * type->param_count;
#endif
    if (size > exec_env->wasm_stack_size - exec_env->caught_exceptions_size) {
        wasm_set_exception(module_inst, "wasm operand stack overflow");
        return false;
    }
    if (!(caught = wasm_runtime_malloc(size))) {
        wasm_set_exception(module_inst, "allocate memory failed");
        return false;
    }
    caught->block = block;
    caught->tag = exec_env->exception_tag;
    caught->size = size;
    caught->cell_num = cell_num;
    caught->ref_count = 0;
    if (cell_num > 0)
        bh_memcpy_s(caught->cells, sizeof(uint32) * cell_num,
                    exec_env->exception_cells, sizeof(uint32) * cell_num);
#if WASM_ENABLE_GC != 0
    {
        uint32 *refs = caught->cells + cell_num, cell_idx = 0, i;

        for (i = 0; i < type->param_count; i++) {
            if (wasm_is_type_reftype(type->types[i]))
                refs[caught->ref_count++] = cell_idx;
            cell_idx += wasm_value_type_cell_num(type->types[i]);
        }
    }
#endif
    caught->next = exec_env->caught_exceptions;
    exec_env->caught_exceptions = caught;
    exec_env->caught_exceptions_size += size;
    return true;
}

bool
wasm_rethrow_caught_exception(WASMModuleInstance *module_inst,
                              WASMExecEnv *exec_env, const void *block)
{
    const WASMCaughtException *caught = exec_env->caught_exceptions;
    uint32 size;

    /* the handlers further in may have left theirs */
    while (caught->block != block)
        caught = caught->next;

    if (!wasm_hold_exception(module_inst, exec_env, caught->tag))
        return false;
    size = (uint32)sizeof(uint32) * caught->cell_num;
    if (size > 0)
        bh_memcpy_s(exec_env->exception_cells, size, caught->cells, size);
    return true;
}
#endif

#if WASM_ENABLE_GC != 0
/* Whether the tag, not an imported one, is of an instance that shares the GC
   heap of module_inst, and so lives as long as the heap */
static bool
is_tag_of_heap(WASMModuleInstance *module_inst, const WASMTagInstance *tag)
{
    WASMModuleInstance *inst =
        (WASMModuleInstance *)module_inst->e->common.gc_heap_owner;

    for (; inst; inst = (WASMModuleInstance *)inst->e->common.gc_heap_next_inst)
        if ((uintptr_t)tag >= (uintptr_t)inst->e->tags
            && (uintptr_t)tag < (uintptr_t)(inst->e->tags + inst->e->tag_count))
            return true;
    return false;
}

WASMObjectRef
wasm_create_exn_obj(WASMModuleInstance *module_inst, WASMExecEnv *exec_env)
{
    const WASMTagInstance *tag = exec_env->exception_tag;
    WASMExnObjectRef exn_obj;

    /* A native function may pass on an exception of an instance with another
       heap, which may free the tag and the values before this heap frees the
       object */
    if (!is_tag_of_heap(module_inst, tag)) {
        exec_env->exception_tag = NULL;
        wasm_set_exception(module_inst, "exception of another GC heap");
        return NULL_REF;
    }

    /* the GC may run: the exception is still pending, so its values are
       roots */
    exn_obj = wasm_exn_obj_new(exec_env, tag, wasm_tag_type(tag),
                               exec_env->exception_cells);
    if (!exn_obj) {
        exec_env->exception_tag = NULL;
        wasm_set_exception(module_inst, "create exception object failed");
    }
    return (WASMObjectRef)exn_obj;
}

bool
wasm_hold_exn_obj(WASMModuleInstance *module_inst, WASMExecEnv *exec_env,
                  WASMObjectRef obj)
{
    WASMExnObjectRef exn_obj = (WASMExnObjectRef)obj;
    uint32 size;

    if (obj == NULL_REF) {
        wasm_set_exception(module_inst, "null exception reference");
        return false;
    }
    if (!wasm_hold_exception(module_inst, exec_env, exn_obj->tag))
        return false;
    size = (uint32)sizeof(uint32) * exn_obj->cell_num;
    if (size > 0)
        bh_memcpy_s(exec_env->exception_cells, size,
                    wasm_exn_obj_cells(exn_obj), size);
    return true;
}

static bool
add_exception_root(uint32 *cell, void *heap)
{
    WASMObjectRef obj = GET_REF_FROM_ADDR(cell);

    /* a native function may pass on an exception of an instance with another
       heap, where this one doesn't keep the object */
    return !wasm_obj_is_created_from_heap(obj)
           || !mem_allocator_is_in_heap((mem_allocator_t)heap, obj)
           || !mem_allocator_add_root((mem_allocator_t)heap, obj);
}

static bool
add_held_exception_roots(const WASMTagInstance *tag, uint32 *cell, void *heap)
{
    const WASMFuncType *type;
    uint32 i;

    if (!tag)
        return true;
    type = wasm_tag_type(tag);
    for (i = 0; i < type->param_count; i++) {
        if (wasm_is_type_reftype(type->types[i])
            && !add_exception_root(cell, heap))
            return false;
        cell += wasm_value_type_cell_num(type->types[i]);
    }
    return true;
}

bool
wasm_add_exception_roots(WASMExecEnv *exec_env, void *heap)
{
    WASMSavedException *saved;
#if WASM_ENABLE_FAST_INTERP == 0
    WASMCaughtException *caught;
    uint32 i;

    /* the ones of the frames that were left */
    wasm_drop_caught_exceptions(exec_env, exec_env->wasm_stack.top);
    for (caught = exec_env->caught_exceptions; caught; caught = caught->next) {
        const uint32 *refs = caught->cells + caught->cell_num;

        for (i = 0; i < caught->ref_count; i++) {
            if (!add_exception_root(caught->cells + refs[i], heap))
                return false;
        }
    }
#endif
    /* a pending exception, which a native function may hold while it calls
       into wasm again, and those of the native functions further out */
    if (!add_held_exception_roots(exec_env->exception_tag,
                                  exec_env->exception_cells, heap))
        return false;
    for (saved = exec_env->saved_exceptions; saved; saved = saved->next) {
        if (!add_held_exception_roots(saved->tag, saved->cells, heap))
            return false;
    }
    return true;
}
#endif
#endif /* end of WASM_ENABLE_EXCE_HANDLING != 0 */

#if WASM_ENABLE_GC != 0
static bool
add_gc_root(void *heap, uint32 *cell)
{
    WASMObjectRef gc_obj = GET_REF_FROM_ADDR(cell);

    return !wasm_obj_is_created_from_heap(gc_obj)
           || !mem_allocator_add_root((mem_allocator_t)heap, gc_obj);
}

/* The stack map of the instruction a frame stopped at, the one whose span
   (code_start, code_end] holds offset, where the frame's ip is in the code the
   interpreter runs, or NULL if it has none: no reference is on its operand
   stack then. With WASM_CHECK_GC_STACK_MAPS, every instruction that can run
   the GC has a map, even an empty one. */
static const WASMGCStackMap *
find_gc_stack_map(const WASMFunction *func, uint32 offset)
{
    const WASMGCStackMap *maps = func->gc_stack_maps;
    uint32 low = 0, high = func->gc_stack_map_count, mid;

    /* find the first map that starts at offset or later */
    while (low < high) {
        mid = low + (high - low) / 2;
        if (maps[mid].code_start < offset)
            low = mid + 1;
        else
            high = mid;
    }
    if (low == 0 || offset > maps[low - 1].code_end)
        return NULL;
    return maps + low - 1;
}

/* The GC roots of the frames of exec_env, for both interpreters: the
   params and locals by their marks, the operands by the stack map of the
   instruction each frame is at. The cells of a map count from lp in the fast
   interpreter, and from the bottom of the operand stack in the classic one */
bool
wasm_interp_traverse_gc_rootset(WASMExecEnv *exec_env, void *heap)
{
    WASMInterpFrame *frame;
    WASMFunctionInstance *cur_func;
    const WASMGCStackMap *map;
    const uint16 *cells;
    uint32 *cell_base;
    uint8 *frame_ref, *ip;
    uint32 local_cell_num, i;

    frame = wasm_exec_env_get_cur_frame(exec_env);
    for (; frame; frame = frame->prev_frame) {
        cur_func = frame->function;

        /* a glue frame of wasm_interp_call_wasm holds no object */
        if (!cur_func)
            continue;

        /* the params of a native function, or the params and locals of a
           wasm one: their marks come from their types; a wasm function
           without references among them has none */
        frame_ref = wasm_interp_get_frame_ref(frame);
        local_cell_num = cur_func->param_cell_num;
        if (!cur_func->is_import_func)
            local_cell_num += cur_func->u.func->local_cell_num;

        if (frame_ref) {
            for (i = 0; i < local_cell_num; i++) {
                if (frame_ref[i]) {
                    if (!add_gc_root(heap, frame->lp + i))
                        return false;
#if UINTPTR_MAX == UINT64_MAX
                    bh_assert(frame_ref[i + 1]);
                    i++;
#endif
                }
            }
        }

        if (cur_func->is_import_func)
            continue;

        /* the operands, from the map of the instruction the frame is at */
        ip = frame->ip;
#if WASM_ENABLE_MULTI_MODULE != 0
        if (!ip)
            ip = frame->import_call_ip;
#endif
        if (!ip)
            continue;
        map = find_gc_stack_map(cur_func->u.func,
                                (uint32)(ip - wasm_get_func_code(cur_func)));
#if WASM_CHECK_GC_STACK_MAPS != 0
        /* if this fails, is_gc_safepoint lacks an instruction, or its handler
           doesn't store the ip */
        bh_assert(map);
#endif
        if (!map)
            continue;
#if WASM_ENABLE_FAST_INTERP != 0
        cell_base = frame->lp;
#else
        cell_base = frame->sp_bottom;
#endif
        cells = cur_func->u.func->gc_stack_map_cells + map->first;
        for (i = 0; i < map->count; i++) {
            if (!add_gc_root(heap, cell_base + cells[i]))
                return false;
        }
    }

#if WASM_ENABLE_EXCE_HANDLING != 0
    if (!wasm_add_exception_roots(exec_env, heap))
        return false;
#endif
    return true;
}
#endif /* end of WASM_ENABLE_GC != 0 */

#if WASM_ENABLE_TAGS != 0
/**
 * Destroy tags instances.
 */
static void
tags_deinstantiate(WASMTagInstance *tags, void **import_tag_ptrs)
{
    if (tags) {
        wasm_runtime_free(tags);
    }
    if (import_tag_ptrs) {
        wasm_runtime_free(import_tag_ptrs);
    }
}

/**
 * Instantiate tags in a module.
 */
static WASMTagInstance *
tags_instantiate(const WASMModule *module, WASMModuleInstance *module_inst,
                 char *error_buf, uint32 error_buf_size)
{
    WASMImport *import;
    uint32 i, tag_count = module->import_tag_count + module->tag_count;
    uint64 total_size = sizeof(WASMTagInstance) * (uint64)tag_count;
    WASMTagInstance *tags, *tag;

    if (!(tags = runtime_malloc(total_size, error_buf, error_buf_size))) {
        return NULL;
    }

    total_size = sizeof(void *) * (uint64)module->import_tag_count;
    if (total_size > 0
        && !(module_inst->e->import_tag_ptrs =
                 runtime_malloc(total_size, error_buf, error_buf_size))) {
        wasm_runtime_free(tags);
        return NULL;
    }

    /* instantiate tags from import section */
    tag = tags;
    import = module->import_tags;
    for (i = 0; i < module->import_tag_count; i++, import++) {
        tag->is_import_tag = true;
        tag->u.tag_import = &import->u.tag;
        tag->type = import->u.tag.type;
        tag->attribute = import->u.tag.attribute;
#if WASM_ENABLE_MULTI_MODULE != 0
        if (import->u.tag.import_module) {
            if (!(tag->import_module_inst = get_sub_module_inst(
                      module_inst, import->u.tag.import_module))) {
                set_error_buf(error_buf, error_buf_size, "unknown tag");
                goto fail;
            }

            if (!(tag->import_tag_inst =
                      wasm_lookup_tag(tag->import_module_inst,
                                      import->u.tag.field_name, NULL))) {
                set_error_buf(error_buf, error_buf_size, "unknown tag");
                goto fail;
            }

            /* Copy the imported tag to current instance */
            module_inst->e->import_tag_ptrs[i] =
                tag->u.tag_import->import_tag_linked;
        }
#endif
        tag++;
    }

    /* instantiate tags from tag section */
    for (i = 0; i < module->tag_count; i++) {
        tag->is_import_tag = false;
        tag->type = module->tags[i]->type;
        tag->u.tag = module->tags[i];

#if WASM_ENABLE_FAST_INTERP != 0
        /* tag->const_cell_num = function->u.func->const_cell_num; */
#endif
        tag++;
    }
    bh_assert((uint32)(tag - tags) == tag_count);

    return tags;

#if WASM_ENABLE_MULTI_MODULE != 0
fail:
    tags_deinstantiate(tags, module_inst->e->import_tag_ptrs);
    /* clean up */
    module_inst->e->import_tag_ptrs = NULL;
    return NULL;
#endif
}
#endif /* end of WASM_ENABLE_TAGS != 0 */

#if WASM_ENABLE_MULTI_MODULE != 0
static bool
is_func_type_expected(const WASMModule *module,
                      const WASMFuncType *expected_type,
                      const WASMModule *func_module, const WASMFuncType *type)
{
#if WASM_ENABLE_GC == 0
    (void)module;
    (void)func_module;
    return wasm_type_equal((const WASMType *)type,
                           (const WASMType *)expected_type, NULL, 0);
#else
    /* two instances may be of the same module */
    return module == func_module
               ? wasm_func_type_is_super_of(expected_type, type)
               : wasm_type_is_subtype_of_across_modules(
                     (const WASMType *)type, func_module->types,
                     func_module->type_count, (const WASMType *)expected_type,
                     module->types, module->type_count);
#endif
}

/* See wasm_link_func_obj */
static WASMFunctionInstance *
link_func(WASMModuleInstance *module_inst, WASMModuleInstance *func_inst,
          uint32 func_idx, const WASMFuncType *expected_type,
          WASMFunctionInstance *linked)
{
    WASMFunctionInstance *func = func_inst->e->functions + func_idx;

    bh_assert(func_idx < func_inst->e->function_count);

    if (func->import_func_inst) {
        func_inst = func->import_module_inst;
        func = func->import_func_inst;
    }

    if (expected_type) {
        const WASMFuncType *type;

        if (!func->is_import_func)
            type = func->u.func->func_type;
        else
#if WASM_ENABLE_GC != 0
            type = func->u.func_import->linked_func_type;
#else
            type = func->u.func_import->func_type;
#endif

        if (!is_func_type_expected(module_inst->module, expected_type,
                                   func_inst->module, type)) {
            wasm_set_exception(module_inst, "indirect call type mismatch");
            return NULL;
        }
    }

    if (func_inst == module_inst)
        return func;

    *linked = *func;
    linked->is_import_func = true;
    linked->import_module_inst = func_inst;
    linked->import_func_inst = func;
    return linked;
}
#endif

#if WASM_ENABLE_GC == 0
table_elem_type_t
wasm_get_elem_seg_item(const WASMModuleInstance *module_inst,
                       const InitializerExpression *item)
{
    const WASMValue *value = &item->u.unary.v;

    switch (item->init_expr_type) {
        case INIT_EXPR_TYPE_FUNCREF_CONST:
            return wasm_get_func_ref(module_inst, value->ref_index);
        case INIT_EXPR_TYPE_GET_GLOBAL:
            /* an imported global that is not mutable */
            return module_inst->e->globals[value->global_index]
                .initial_value.ref_index;
        default:
            bh_assert(item->init_expr_type == INIT_EXPR_TYPE_REFNULL_CONST);
            return NULL_REF;
    }
}

#if WASM_ENABLE_MULTI_MODULE != 0
/* Give the functions of module_inst their references. root is NULL for the
   first of the linked instances. */
static bool
number_funcs(WASMModuleInstance *module_inst, WASMModuleInstance *root,
             char *error_buf, uint32 error_buf_size)
{
    const WASMModule *module = module_inst->module;
    uint32 function_count =
        module->import_function_count + module->function_count;

    if (!root)
        root = module_inst;

    if (function_count > NULL_REF - root->e->func_ref_end) {
        set_error_buf(error_buf, error_buf_size, "too many linked functions");
        return false;
    }

    module_inst->e->func_ref_base = root->e->func_ref_end;
    root->e->func_ref_end += function_count;
    return true;
}
#endif
#endif /* end of WASM_ENABLE_GC == 0 */

#if WASM_ENABLE_MULTI_MODULE != 0
WASMFunctionInstance *
wasm_link_table_elem(WASMModuleInstance *module_inst, table_elem_type_t elem,
                     const WASMFuncType *expected_type,
                     WASMFunctionInstance *linked)
{
#if WASM_ENABLE_GC == 0
    WASMModuleInstance *func_inst =
        (WASMModuleInstance *)module_inst->e->common.link_root;

    while (func_inst && wasm_table_elem_is_of_other_inst(func_inst, elem))
        func_inst = (WASMModuleInstance *)func_inst->e->common.next_linked_inst;
    if (!func_inst) {
        wasm_set_exception(module_inst, "unknown function");
        return NULL;
    }

    return link_func(module_inst, func_inst,
                     wasm_func_ref_to_idx(func_inst, (uint32)elem),
                     expected_type, linked);
#else
    return wasm_link_func_obj(module_inst, (WASMFuncObjectRef)elem,
                              expected_type, linked);
#endif
}
#endif

/**
 * Destroy global instances.
 */
static void
globals_deinstantiate(WASMGlobalInstance *globals)
{
    if (globals)
        wasm_runtime_free(globals);
}

static bool
check_global_init_expr(const WASMModule *module, uint32 global_index,
                       char *error_buf, uint32 error_buf_size)
{
    if (global_index >= module->import_global_count + module->global_count) {
        set_error_buf_v(error_buf, error_buf_size, "unknown global %d",
                        global_index);
        return false;
    }

#if WASM_ENABLE_GC == 0
    /**
     * Currently, constant expressions occurring as initializers of
     * globals are further constrained in that contained global.get
     * instructions are only allowed to refer to imported globals.
     *
     * And initializer expression cannot reference a mutable global.
     */
    if (global_index >= module->import_global_count
        || (module->import_globals + global_index)->u.global.type.is_mutable) {
        set_error_buf(error_buf, error_buf_size,
                      "constant expression required");
        return false;
    }
#endif

    return true;
}

#if WASM_ENABLE_GC != 0
static WASMObjectRef
new_struct_of_const_expr(WASMModule *module, WASMModuleInstance *module_inst,
                         uint32 type_idx, char *error_buf,
                         uint32 error_buf_size)
{
    WASMRttType *rtt_type;
    WASMStructObjectRef struct_obj;

    if (!(rtt_type = wasm_rtt_type_new(module->types[type_idx], type_idx,
                                       module->rtt_types, module->type_count,
                                       &module->rtt_type_lock))) {
        set_error_buf(error_buf, error_buf_size, "create rtt object failed");
        return NULL;
    }

    if (!(struct_obj = wasm_struct_obj_new_internal(
              module_inst->e->common.gc_heap_handle, rtt_type))) {
        set_error_buf(error_buf, error_buf_size, "create struct object failed");
        return NULL;
    }
    return (WASMObjectRef)struct_obj;
}

static WASMObjectRef
new_array_of_const_expr(WASMModule *module, WASMModuleInstance *module_inst,
                        uint32 type_idx, uint32 len, WASMValue *fill_value,
                        char *error_buf, uint32 error_buf_size)
{
    WASMRttType *rtt_type;
    WASMArrayObjectRef array_obj;

    if (!(rtt_type = wasm_rtt_type_new(module->types[type_idx], type_idx,
                                       module->rtt_types, module->type_count,
                                       &module->rtt_type_lock))) {
        set_error_buf(error_buf, error_buf_size, "create rtt object failed");
        return NULL;
    }

    if (!(array_obj =
              wasm_array_obj_new_internal(module_inst->e->common.gc_heap_handle,
                                          rtt_type, len, fill_value))) {
        set_error_buf(error_buf, error_buf_size, "create array object failed");
        return NULL;
    }
    return (WASMObjectRef)array_obj;
}
#endif /* end of WASM_ENABLE_GC != 0 */

/* Evaluate an operation of a constant expression that has no operands. An
   INIT_EXPR_TYPE_XXX not listed is of a value that is already there. */
static bool
eval_const_expr_leaf(WASMModule *module, WASMModuleInstance *module_inst,
                     const WASMGlobalInstance *globals, uint8 flag,
                     const WASMValue *value, WASMValue *out_value,
                     char *error_buf, uint32 error_buf_size)
{
    (void)module_inst;

    switch (flag) {
        case INIT_EXPR_TYPE_GET_GLOBAL:
            if (!check_global_init_expr(module, value->global_index, error_buf,
                                        error_buf_size)) {
                return false;
            }
            *out_value = globals[value->global_index].initial_value;
            return true;
#if WASM_ENABLE_GC != 0
        case INIT_EXPR_TYPE_STRUCT_NEW_DEFAULT:
            out_value->gc_obj =
                new_struct_of_const_expr(module, module_inst, value->type_index,
                                         error_buf, error_buf_size);
            return out_value->gc_obj != NULL;
        case INIT_EXPR_TYPE_I31_NEW:
            out_value->gc_obj = (WASMObjectRef)wasm_i31_obj_new(value->i32);
            return true;
        case INIT_EXPR_TYPE_FUNCREF_CONST:
            /* UINT32_MAX indicates that it is a null reference */
            if (value->ref_index == UINT32_MAX) {
                out_value->gc_obj = NULL_REF;
                return true;
            }
            out_value->gc_obj = (WASMObjectRef)wasm_create_func_obj(
                module_inst, value->ref_index, false, error_buf,
                error_buf_size);
            return out_value->gc_obj != NULL;
#endif
        default:
            *out_value = *value;
            return true;
    }
}

#if WASM_ENABLE_GC != 0 || WASM_ENABLE_EXTENDED_CONST_EXPR != 0
/* An operand of a constant expression, as the loader keeps it: the
   INIT_EXPR_TYPE_XXX says what the rest means */
typedef struct ConstExprOperand {
    uint8 flag;
    /* the two sides of a binary operation */
    const InitializerExpression *binary;
    /* what any other operation has */
    const WASMValue *value;
} ConstExprOperand;

/* An operation of a constant expression whose operands are being evaluated */
typedef struct ConstExprFrame {
    ConstExprOperand op;
    /* the number of times it asked for an operand, or passed one that it does
       not have */
    uint32 step;
#if WASM_ENABLE_GC != 0
    /* the struct or the array being filled */
    WASMObjectRef obj;
    uint32 array_len;
#endif
#if WASM_ENABLE_EXTENDED_CONST_EXPR != 0
    WASMValue l_value;
#endif
} ConstExprFrame;

typedef enum ConstExprStep {
    CONST_EXPR_FAILED,
    /* the next operand is to be evaluated */
    CONST_EXPR_OPERAND,
    /* the value of the operation is ready */
    CONST_EXPR_VALUE,
} ConstExprStep;

static ConstExprOperand
const_expr_operand(const InitializerExpression *expr)
{
    ConstExprOperand operand = { expr->init_expr_type, expr, &expr->u.unary.v };

    return operand;
}

#if WASM_ENABLE_GC != 0
/* The operand of a struct.new or an array.new */
static ConstExprOperand
const_expr_init_value(const uint8 *flags, const WASMValue *values, uint32 i)
{
    ConstExprOperand operand = { flags[i], NULL, &values[i] };

    /* a binary operation is kept where its value would be */
    if (is_expr_binary_op(operand.flag))
        operand.binary = (const InitializerExpression *)values[i].data;
    return operand;
}
#endif

static bool
const_expr_has_operands(uint8 flag)
{
    switch (flag) {
#if WASM_ENABLE_GC != 0
        case INIT_EXPR_TYPE_STRUCT_NEW:
        case INIT_EXPR_TYPE_ARRAY_NEW:
        case INIT_EXPR_TYPE_ARRAY_NEW_DEFAULT:
        case INIT_EXPR_TYPE_ARRAY_NEW_FIXED:
            return true;
#endif
        default:
            return is_expr_binary_op(flag) || is_expr_with_nested_operand(flag);
    }
}

#if WASM_ENABLE_GC != 0
static ConstExprStep
step_const_expr_array(WASMModule *module, WASMModuleInstance *module_inst,
                      ConstExprFrame *frame, WASMValue *value,
                      ConstExprOperand *operand, char *error_buf,
                      uint32 error_buf_size)
{
    const WASMArrayNewInitValues *init_values =
        (const WASMArrayNewInitValues *)frame->op.value->data;
    bool is_fixed = frame->op.flag == INIT_EXPR_TYPE_ARRAY_NEW_FIXED;
    uint32 elem_idx;

    if (frame->step == 0) {
        frame->step++;
        if (init_values->length_flag != INIT_EXPR_NONE) {
            /* the length was an operand the loader could not reduce to a
               number: a global.get, or arithmetic */
            *operand = const_expr_init_value(&init_values->length_flag,
                                             &init_values->length_value, 0);
            return CONST_EXPR_OPERAND;
        }
        value->i32 = (int32)init_values->length;
    }

    if (frame->step == 1) {
        frame->step++;
        frame->array_len = (uint32)value->i32;
        if (frame->op.flag == INIT_EXPR_TYPE_ARRAY_NEW) {
            /* one operand, repeated over the whole array */
            *operand = const_expr_init_value(init_values->elem_flags,
                                             init_values->elem_data, 0);
            return CONST_EXPR_OPERAND;
        }
        memset(value, 0, sizeof(*value));
    }

    if (frame->step == 2) {
        if (!(frame->obj = new_array_of_const_expr(
                  module, module_inst, init_values->type_idx, frame->array_len,
                  value, error_buf, error_buf_size))) {
            return CONST_EXPR_FAILED;
        }
        elem_idx = 0;
    }
    else {
        elem_idx = frame->step - 2;
        wasm_array_obj_set_elem((WASMArrayObjectRef)frame->obj, elem_idx - 1,
                                value);
    }

    if (is_fixed && elem_idx < frame->array_len) {
        frame->step++;
        *operand = const_expr_init_value(init_values->elem_flags,
                                         init_values->elem_data, elem_idx);
        return CONST_EXPR_OPERAND;
    }

    value->gc_obj = frame->obj;
    return CONST_EXPR_VALUE;
}
#endif /* end of WASM_ENABLE_GC != 0 */

/* Go on with the operation of the frame. value has the last operand that it
   asked for, and gets the value of the operation. */
static ConstExprStep
step_const_expr(WASMModule *module, WASMModuleInstance *module_inst,
                ConstExprFrame *frame, WASMValue *value,
                ConstExprOperand *operand, char *error_buf,
                uint32 error_buf_size)
{
    uint8 flag = frame->op.flag;

    switch (flag) {
#if WASM_ENABLE_GC != 0
        case INIT_EXPR_TYPE_STRUCT_NEW:
        {
            const WASMStructNewInitValues *init_values =
                (const WASMStructNewInitValues *)frame->op.value->data;

            if (frame->step == 0) {
                if (!(frame->obj = new_struct_of_const_expr(
                          module, module_inst, init_values->type_idx, error_buf,
                          error_buf_size))) {
                    return CONST_EXPR_FAILED;
                }
            }
            else {
                wasm_struct_obj_set_field((WASMStructObjectRef)frame->obj,
                                          frame->step - 1, value);
            }

            if (frame->step < init_values->count) {
                *operand =
                    const_expr_init_value(init_values->field_flags,
                                          init_values->fields, frame->step++);
                return CONST_EXPR_OPERAND;
            }
            value->gc_obj = frame->obj;
            return CONST_EXPR_VALUE;
        }
        case INIT_EXPR_TYPE_ARRAY_NEW:
        case INIT_EXPR_TYPE_ARRAY_NEW_DEFAULT:
        case INIT_EXPR_TYPE_ARRAY_NEW_FIXED:
            return step_const_expr_array(module, module_inst, frame, value,
                                         operand, error_buf, error_buf_size);
        case INIT_EXPR_TYPE_I31_NEW_EXPR:
        case INIT_EXPR_TYPE_ANY_CONVERT_EXTERN:
        case INIT_EXPR_TYPE_EXTERN_CONVERT_ANY:
        {
            if (frame->step++ == 0) {
                const InitializerExpression *expr =
                    (const InitializerExpression *)frame->op.value->data;

                *operand = const_expr_init_value(&expr->init_expr_type,
                                                 &expr->u.unary.v, 0);
                return CONST_EXPR_OPERAND;
            }

            if (flag == INIT_EXPR_TYPE_I31_NEW_EXPR) {
                value->gc_obj = (WASMObjectRef)wasm_i31_obj_new(value->i32);
                return CONST_EXPR_VALUE;
            }

            /* both conversions map null to null */
            if (value->gc_obj == NULL_REF)
                return CONST_EXPR_VALUE;

            if (flag == INIT_EXPR_TYPE_ANY_CONVERT_EXTERN) {
                value->gc_obj = wasm_externref_obj_to_internal_obj(
                    (WASMExternrefObjectRef)value->gc_obj);
                return CONST_EXPR_VALUE;
            }

            /* extern.externalize wraps, so unlike every other conversion this
               one allocates -- and it runs at instantiation, where there is a
               GC heap but no exec_env to reach it through */
            if (!(value->gc_obj = (WASMObjectRef)
                      wasm_internal_obj_to_externref_obj_internal(
                          module_inst->e->common.gc_heap_handle,
                          value->gc_obj))) {
                set_error_buf(error_buf, error_buf_size,
                              "create externref object failed");
                return CONST_EXPR_FAILED;
            }
            return CONST_EXPR_VALUE;
        }
#endif /* end of WASM_ENABLE_GC != 0 */
#if WASM_ENABLE_EXTENDED_CONST_EXPR != 0
        case INIT_EXPR_TYPE_I32_ADD:
        case INIT_EXPR_TYPE_I32_SUB:
        case INIT_EXPR_TYPE_I32_MUL:
        case INIT_EXPR_TYPE_I64_ADD:
        case INIT_EXPR_TYPE_I64_SUB:
        case INIT_EXPR_TYPE_I64_MUL:
        {
            if (frame->step == 0) {
                frame->step++;
                *operand =
                    const_expr_operand(frame->op.binary->u.binary.l_expr);
                return CONST_EXPR_OPERAND;
            }
            if (frame->step == 1) {
                frame->step++;
                frame->l_value = *value;
                *operand =
                    const_expr_operand(frame->op.binary->u.binary.r_expr);
                return CONST_EXPR_OPERAND;
            }

            /* unsigned, whose overflow wraps */
            if (flag == INIT_EXPR_TYPE_I32_ADD)
                value->u32 = frame->l_value.u32 + value->u32;
            else if (flag == INIT_EXPR_TYPE_I32_SUB)
                value->u32 = frame->l_value.u32 - value->u32;
            else if (flag == INIT_EXPR_TYPE_I32_MUL)
                value->u32 = frame->l_value.u32 * value->u32;
            else if (flag == INIT_EXPR_TYPE_I64_ADD)
                value->u64 = frame->l_value.u64 + value->u64;
            else if (flag == INIT_EXPR_TYPE_I64_SUB)
                value->u64 = frame->l_value.u64 - value->u64;
            else
                value->u64 = frame->l_value.u64 * value->u64;
            return CONST_EXPR_VALUE;
        }
#endif /* end of WASM_ENABLE_EXTENDED_CONST_EXPR != 0 */
        default:
            bh_assert(0);
            return CONST_EXPR_FAILED;
    }
}

/**
 * Evaluate a constant expression. The operations whose operands are being
 * evaluated are in a stack of its own.
 */
static bool
eval_const_expr(WASMModule *module, WASMModuleInstance *module_inst,
                const WASMGlobalInstance *globals,
                const InitializerExpression *expr, WASMValue *out_value,
                char *error_buf, uint32 error_buf_size)
{
    ConstExprFrame data[WASM_CONST_EXPR_STACK_SIZE];
    ConstExprFrame *frames = data;
    uint32 frame_count = 0, frame_size = WASM_CONST_EXPR_STACK_SIZE;
    ConstExprOperand operand = const_expr_operand(expr);
    ConstExprStep step = CONST_EXPR_OPERAND;
    WASMValue value = { 0 };

    do {
        if (step == CONST_EXPR_VALUE) {
            /* the last operand of the last frame is ready */
        }
        else if (!const_expr_has_operands(operand.flag)) {
            if (!eval_const_expr_leaf(module, module_inst, globals,
                                      operand.flag, operand.value, &value,
                                      error_buf, error_buf_size)) {
                step = CONST_EXPR_FAILED;
                break;
            }
            step = CONST_EXPR_VALUE;
        }
        else {
            if (frame_count == frame_size) {
                uint64 size = (uint64)sizeof(ConstExprFrame) * frame_size;
                ConstExprFrame *new_frames =
                    runtime_malloc(size * 2, error_buf, error_buf_size);

                if (!new_frames) {
                    step = CONST_EXPR_FAILED;
                    break;
                }
                bh_memcpy_s(new_frames, (uint32)(size * 2), frames,
                            (uint32)size);
                if (frames != data)
                    wasm_runtime_free(frames);
                frames = new_frames;
                frame_size *= 2;
            }
            memset(&frames[frame_count], 0, sizeof(ConstExprFrame));
            frames[frame_count++].op = operand;
        }

        if (frame_count > 0) {
            step =
                step_const_expr(module, module_inst, &frames[frame_count - 1],
                                &value, &operand, error_buf, error_buf_size);
            if (step == CONST_EXPR_VALUE)
                frame_count--;
        }
    } while (step == CONST_EXPR_OPERAND
             || (step == CONST_EXPR_VALUE && frame_count > 0));

    if (frames != data)
        wasm_runtime_free(frames);

    if (step == CONST_EXPR_FAILED)
        return false;
    *out_value = value;
    return true;
}
#else
static bool
eval_const_expr(WASMModule *module, WASMModuleInstance *module_inst,
                const WASMGlobalInstance *globals,
                const InitializerExpression *expr, WASMValue *out_value,
                char *error_buf, uint32 error_buf_size)
{
    return eval_const_expr_leaf(module, module_inst, globals,
                                expr->init_expr_type, &expr->u.unary.v,
                                out_value, error_buf, error_buf_size);
}
#endif /* end of WASM_ENABLE_GC != 0 || WASM_ENABLE_EXTENDED_CONST_EXPR != 0 \
        */

#if WASM_ENABLE_GC != 0
/*
 * Evaluate every element segment item, once, and keep the results on the
 * instance.
 *
 * An item is a constant expression, and instantiation evaluates it exactly
 * once: what a segment offers from then on is a vector of references, not a
 * vector of expressions. The expressions themselves stay on the module, which
 * every instance shares, so re-reading them is not the same thing -- an item
 * that allocates, `(item (array.new_default $a (i32.const 0)))` say, would
 * hand back a fresh object at every read where the spec promises one object
 * for the life of the instance.
 *
 * The references go into a single block: the per-segment pointer table first,
 * the references after it. Dropping a segment nulls its pointer, which is
 * both what makes the segment read as empty and what stops the collector from
 * treating what it held as a root.
 */
bool
wasm_resolve_elem_segments(WASMModuleInstance *module_inst,
                           WASMGlobalInstance *globals, char *error_buf,
                           uint32 error_buf_size)
{
    WASMModule *module = module_inst->module;
    uint32 seg_count = module->table_seg_count, i, j;
    uint64 total_values = 0, total_size;
    WASMObjectRef **seg_refs, *refs;

    if (seg_count == 0)
        return true;

    for (i = 0; i < seg_count; i++)
        total_values += module->table_segments[i].value_count;

    total_size = (uint64)sizeof(WASMObjectRef *) * seg_count
                 + (uint64)sizeof(WASMObjectRef) * total_values;
    if (!(seg_refs = runtime_malloc(total_size, error_buf, error_buf_size)))
        return false;
    module_inst->e->common.elem_seg_refs = seg_refs;

    refs = (WASMObjectRef *)(seg_refs + seg_count);
    for (i = 0; i < seg_count; i++) {
        WASMTableSeg *table_seg = module->table_segments + i;

        /* an empty segment gets a slot of its own: a null one would read as
           dropped */
        seg_refs[i] = refs;

        for (j = 0; j < table_seg->value_count; j++) {
            InitializerExpression *init_expr = &table_seg->init_values[j];
            WASMValue value = { 0 };

            /* the kind the loader recorded says how to read the raw
               WASMValue */
            if (init_expr->init_expr_type == INIT_EXPR_TYPE_REFNULL_CONST) {
                refs[j] = NULL_REF;
                continue;
            }

            if (!eval_const_expr(module, module_inst, globals, init_expr,
                                 &value, error_buf, error_buf_size)) {
                return false;
            }
            refs[j] = value.gc_obj;
        }

        refs += table_seg->value_count;
    }

    return true;
}

#endif /* end of WASM_ENABLE_GC != 0 */

static void
set_unlinked_import_error(char *error_buf, uint32 error_buf_size,
                          const char *kind, const char *module_name,
                          const char *field_name)
{
#if WASM_ENABLE_SPEC_TEST != 0
    (void)kind;
    (void)module_name;
    (void)field_name;
    set_error_buf(error_buf, error_buf_size,
                  "unknown import or incompatible import type");
#else
    set_error_buf_v(error_buf, error_buf_size,
                    "failed to link import %s (%s, %s)", kind, module_name,
                    field_name);
#endif
}

/**
 * Instantiate globals in a module. c_api_imports has the ones that the host
 * gave through wasm-c-api, or is NULL. The instance of a thread takes them from
 * its parent.
 */
static WASMGlobalInstance *
globals_instantiate(WASMModule *module, WASMModuleInstance *module_inst,
                    const WASMModuleInstance *parent,
                    const CApiGlobalImport *c_api_imports, char *error_buf,
                    uint32 error_buf_size)
{
    WASMImport *import;
    uint32 global_data_offset = 0;
    uint32 i, global_count = module->import_global_count + module->global_count;
    uint64 total_size = sizeof(WASMGlobalInstance) * (uint64)global_count;
    WASMGlobalInstance *globals, *global;

    if (!(globals = runtime_malloc(total_size, error_buf, error_buf_size))) {
        return NULL;
    }

    /* instantiate globals from import section */
    global = globals;
    import = module->import_globals;
    for (i = 0; i < module->import_global_count; i++, import++) {
        WASMGlobalImport *global_import = &import->u.global;
        global->type = global_import->type.val_type;
        global->is_mutable = global_import->type.is_mutable;
#if WASM_ENABLE_GC != 0
        global->ref_type = global_import->ref_type;
#endif
#if WASM_ENABLE_MULTI_MODULE != 0
        if (global_import->import_module) {
            if (!(global->import_module_inst = get_sub_module_inst(
                      module_inst, global_import->import_module))) {
                set_error_buf(error_buf, error_buf_size, "unknown global");
                goto fail;
            }

            if (!(global->import_global_inst = wasm_lookup_global(
                      global->import_module_inst, global_import->field_name))) {
                set_error_buf(error_buf, error_buf_size, "unknown global");
                goto fail;
            }
            /* A global the sub module imports and exports again is the one
               of the module it is defined in */
            if (global->import_global_inst->import_global_inst) {
                WASMGlobalInstance *reexported = global->import_global_inst;

                global->import_module_inst = reexported->import_module_inst;
                global->import_global_inst = reexported->import_global_inst;
            }

            /* The linked module instance has been initialized, we
               just need to copy the value. */
            bh_memcpy_s(&global->initial_value, sizeof(WASMValue),
                        global->import_module_inst->global_data
                            + global->import_global_inst->data_offset,
                        wasm_value_type_size(global->type));
        }
        else
#endif
        {
            if (parent)
                global->initial_value = parent->e->globals[i].initial_value;
            else if (c_api_imports && c_api_imports[i].is_linked)
                global->initial_value = c_api_imports[i].value;
            else if (global_import->is_linked)
                /* native globals share their initial_values in one module */
                global->initial_value = global_import->global_data_linked;
            else {
                set_unlinked_import_error(error_buf, error_buf_size, "global",
                                          global_import->module_name,
                                          global_import->field_name);
                goto fail;
            }
        }
        global->data_offset = global_data_offset;
        global_data_offset += wasm_value_type_size(global->type);

        global++;
    }

    /* instantiate globals from global section */
    for (i = 0; i < module->global_count; i++) {
        InitializerExpression *init_expr = &(module->globals[i].init_expr);
        uint8 flag = init_expr->init_expr_type;

        global->type = module->globals[i].type.val_type;
        global->is_mutable = module->globals[i].type.is_mutable;
        global->data_offset = global_data_offset;
        global_data_offset += wasm_value_type_size(global->type);
#if WASM_ENABLE_GC != 0
        global->ref_type = module->globals[i].ref_type;
#endif

        switch (flag) {
            case INIT_EXPR_TYPE_I32_CONST:
            case INIT_EXPR_TYPE_I64_CONST:
            case INIT_EXPR_TYPE_GET_GLOBAL:
#if WASM_ENABLE_EXTENDED_CONST_EXPR != 0
            case INIT_EXPR_TYPE_I32_ADD:
            case INIT_EXPR_TYPE_I32_SUB:
            case INIT_EXPR_TYPE_I32_MUL:
            case INIT_EXPR_TYPE_I64_ADD:
            case INIT_EXPR_TYPE_I64_SUB:
            case INIT_EXPR_TYPE_I64_MUL:
#endif
            {
                if (!eval_const_expr(module, module_inst, globals, init_expr,
                                     &global->initial_value, error_buf,
                                     error_buf_size)) {
                    goto fail;
                }
                break;
            }
#if WASM_ENABLE_GC != 0
            case INIT_EXPR_TYPE_STRUCT_NEW:
            case INIT_EXPR_TYPE_STRUCT_NEW_DEFAULT:
            case INIT_EXPR_TYPE_ARRAY_NEW:
            case INIT_EXPR_TYPE_ARRAY_NEW_DEFAULT:
            case INIT_EXPR_TYPE_ARRAY_NEW_FIXED:
            case INIT_EXPR_TYPE_I31_NEW:
            case INIT_EXPR_TYPE_I31_NEW_EXPR:
            case INIT_EXPR_TYPE_ANY_CONVERT_EXTERN:
            case INIT_EXPR_TYPE_EXTERN_CONVERT_ANY:
            {
                /* INIT_EXPR_TYPE_FUNCREF_CONST is deliberately not here: a
                   funcref global is filled in after the functions are
                   instantiated, further down in wasm_instantiate() */
                if (!eval_const_expr(module, module_inst, globals, init_expr,
                                     &global->initial_value, error_buf,
                                     error_buf_size)) {
                    goto fail;
                }
                break;
            }
#else
            case INIT_EXPR_TYPE_FUNCREF_CONST:
                global->initial_value.ref_index = wasm_get_func_ref(
                    module_inst, init_expr->u.unary.v.ref_index);
                break;
#endif /* end of WASM_ENABLE_GC != 0 */
            default:
                global->initial_value = init_expr->u.unary.v;
                break;
        }

        global++;
    }

    bh_assert((uint32)(global - globals) == global_count);
    bh_assert(global_data_offset <= module->global_data_size);
    (void)module_inst;
    return globals;
fail:
    wasm_runtime_free(globals);
    return NULL;
}

/**
 * Return export function count in module export section.
 */
static uint32
get_export_count(const WASMModule *module, uint8 kind)
{
    WASMExport *export = module->exports;
    uint32 count = 0, i;

    for (i = 0; i < module->export_count; i++, export ++)
        if (export->kind == kind)
            count++;

    return count;
}

/**
 * Destroy export function instances.
 */
static void
export_functions_deinstantiate(WASMExportFuncInstance *functions)
{
    if (functions)
        wasm_runtime_free(functions);
}

static int
cmp_export_func_inst(const void *a, const void *b)
{
    const WASMExportFuncInstance *export_func1 =
        (const WASMExportFuncInstance *)a;
    const WASMExportFuncInstance *export_func2 =
        (const WASMExportFuncInstance *)b;

    return strcmp(export_func1->name, export_func2->name);
}

/**
 * Instantiate export functions in a module.
 */
static WASMExportFuncInstance *
export_functions_instantiate(const WASMModule *module,
                             WASMModuleInstance *module_inst,
                             uint32 export_func_count, char *error_buf,
                             uint32 error_buf_size)
{
    WASMExportFuncInstance *export_funcs, *export_func;
    WASMExport *export = module->exports;
    uint32 i;
    uint64 total_size =
        sizeof(WASMExportFuncInstance) * (uint64)export_func_count;

    if (!(export_func = export_funcs =
              runtime_malloc(total_size, error_buf, error_buf_size))) {
        return NULL;
    }

    for (i = 0; i < module->export_count; i++, export ++)
        if (export->kind == EXPORT_KIND_FUNC) {
            export_func->name = export->name;
            export_func->function = &module_inst->e->functions[export->index];
            export_func++;
        }

    bh_assert((uint32)(export_func - export_funcs) == export_func_count);

    qsort(export_funcs, export_func_count, sizeof(WASMExportFuncInstance),
          cmp_export_func_inst);
    return export_funcs;
}

#if WASM_ENABLE_TAGS != 0
/**
 * Destroy export function instances.
 */
static void
export_tags_deinstantiate(WASMExportTagInstance *tags)
{
    if (tags)
        wasm_runtime_free(tags);
}

/**
 * Instantiate export functions in a module.
 */
static WASMExportTagInstance *
export_tags_instantiate(const WASMModule *module,
                        WASMModuleInstance *module_inst,
                        uint32 export_tag_count, char *error_buf,
                        uint32 error_buf_size)
{
    WASMExportTagInstance *export_tags, *export_tag;
    WASMExport *export = module->exports;
    uint32 i;
    uint64 total_size =
        sizeof(WASMExportTagInstance) * (uint64)export_tag_count;

    if (!(export_tag = export_tags =
              runtime_malloc(total_size, error_buf, error_buf_size))) {
        return NULL;
    }

    for (i = 0; i < module->export_count; i++, export ++)
        if (export->kind == EXPORT_KIND_TAG) {
            export_tag->name = export->name;

            bh_assert(module_inst->e->tags);

            export_tag->tag = &module_inst->e->tags[export->index];
            export_tag++;
        }

    bh_assert((uint32)(export_tag - export_tags) == export_tag_count);
    return export_tags;
}
#endif /* end of WASM_ENABLE_TAGS != 0 */

#if WASM_ENABLE_MULTI_MEMORY != 0
static void
export_memories_deinstantiate(WASMExportMemInstance *memories)
{
    if (memories)
        wasm_runtime_free(memories);
}

static WASMExportMemInstance *
export_memories_instantiate(const WASMModule *module,
                            WASMModuleInstance *module_inst,
                            uint32 export_mem_count, char *error_buf,
                            uint32 error_buf_size)
{
    WASMExportMemInstance *export_memories, *export_memory;
    WASMExport *export = module->exports;
    uint32 i;
    uint64 total_size =
        sizeof(WASMExportMemInstance) * (uint64)export_mem_count;

    if (!(export_memory = export_memories =
              runtime_malloc(total_size, error_buf, error_buf_size))) {
        return NULL;
    }

    for (i = 0; i < module->export_count; i++, export ++)
        if (export->kind == EXPORT_KIND_MEMORY) {
            export_memory->name = export->name;
            export_memory->memory = module_inst->memories[export->index];
            export_memory++;
        }

    bh_assert((uint32)(export_memory - export_memories) == export_mem_count);
    return export_memories;
}
#endif /* end of if WASM_ENABLE_MULTI_MEMORY != 0 */

#if WASM_ENABLE_MULTI_MODULE != 0
static void
export_globals_deinstantiate(WASMExportGlobInstance *globals)
{
    if (globals)
        wasm_runtime_free(globals);
}

static WASMExportGlobInstance *
export_globals_instantiate(const WASMModule *module,
                           WASMModuleInstance *module_inst,
                           uint32 export_glob_count, char *error_buf,
                           uint32 error_buf_size)
{
    WASMExportGlobInstance *export_globals, *export_global;
    WASMExport *export = module->exports;
    uint32 i;
    uint64 total_size =
        sizeof(WASMExportGlobInstance) * (uint64)export_glob_count;

    if (!(export_global = export_globals =
              runtime_malloc(total_size, error_buf, error_buf_size))) {
        return NULL;
    }

    for (i = 0; i < module->export_count; i++, export ++)
        if (export->kind == EXPORT_KIND_GLOBAL) {
            export_global->name = export->name;
            export_global->global = &module_inst->e->globals[export->index];
            export_global++;
        }

    bh_assert((uint32)(export_global - export_globals) == export_glob_count);
    return export_globals;
}

#endif /* end of if WASM_ENABLE_MULTI_MODULE != 0 */

static WASMFunctionInstance *
lookup_post_instantiate_func(WASMModuleInstance *module_inst,
                             const char *func_name)
{
    WASMFunctionInstance *func;
    WASMFuncType *func_type;

    if (!(func = wasm_lookup_function(module_inst, func_name)))
        /* Not found */
        return NULL;

    func_type = wasm_runtime_get_function_type(func, Wasm_Module_Bytecode);
    if (!(func_type->param_count == 0 && func_type->result_count == 0))
        /* Not a valid function type, ignore it */
        return NULL;

    return func;
}

static bool
execute_post_instantiate_functions(WASMModuleInstance *module_inst,
                                   bool is_sub_inst, WASMExecEnv *exec_env_main)
{
    WASMFunctionInstance *start_func = module_inst->e->start_function;
    WASMFunctionInstance *initialize_func = NULL;
    WASMFunctionInstance *post_inst_func = NULL;
    WASMFunctionInstance *call_ctors_func = NULL;
#if WASM_ENABLE_LIBC_WASI != 0
    WASMModule *module = module_inst->module;
#endif
    WASMModuleInstanceCommon *module_inst_main = NULL;
#ifdef OS_ENABLE_HW_BOUND_CHECK
    WASMExecEnv *exec_env_tls = wasm_runtime_get_exec_env_tls();
#endif
    WASMExecEnv *exec_env;
    bool ret = false;

#if WASM_ENABLE_LIBC_WASI != 0
    /*
     * WASI reactor instances may assume that _initialize will be called by
     * the environment at most once, and that none of their other exports
     * are accessed before that call.
     */
    if (!is_sub_inst && module->import_wasi_api) {
        initialize_func =
            lookup_post_instantiate_func(module_inst, "_initialize");
    }
#endif

    /* Execute possible "__post_instantiate" function if wasm app is
       compiled by emsdk's early version */
    if (!is_sub_inst) {
        post_inst_func =
            lookup_post_instantiate_func(module_inst, "__post_instantiate");
    }

#if WASM_ENABLE_BULK_MEMORY != 0
    /* Only execute the memory init function for main instance since
       the data segments will be dropped once initialized */
    if (!is_sub_inst
#if WASM_ENABLE_LIBC_WASI != 0
        && !module->import_wasi_api
#endif
    ) {
        call_ctors_func =
            lookup_post_instantiate_func(module_inst, "__wasm_call_ctors");
    }
#endif

    if (!start_func && !initialize_func && !post_inst_func
        && !call_ctors_func) {
        /* No post instantiation functions to call */
        return true;
    }

    if (is_sub_inst) {
        bh_assert(exec_env_main);
#ifdef OS_ENABLE_HW_BOUND_CHECK
        /* May come from pthread_create_wrapper, thread_spawn_wrapper and
           wasm_cluster_spawn_exec_env. If it comes from the former two,
           the exec_env_tls must be not NULL and equal to exec_env_main,
           else if it comes from the last one, it may be NULL. */
        if (exec_env_tls)
            bh_assert(exec_env_tls == exec_env_main);
#endif
        exec_env = exec_env_main;

        /* Temporarily replace parent exec_env's module inst to current
           module inst to avoid checking failure when calling the
           wasm functions, and ensure that the exec_env's module inst
           is the correct one. */
        module_inst_main = exec_env_main->module_inst;
        wasm_exec_env_set_module_inst(exec_env,
                                      (WASMModuleInstanceCommon *)module_inst);
    }
    else {
        /* An instance of its own runs on an exec_env of its own, even when
           a native function of another instance creates it, so that a trap
           ends only its start */
        if (!(exec_env =
                  wasm_exec_env_create((WASMModuleInstanceCommon *)module_inst,
                                       module_inst->default_wasm_stack_size))) {
            wasm_set_exception(module_inst, "allocate memory failed");
            return false;
        }
#ifdef OS_ENABLE_HW_BOUND_CHECK
        /* The signals of the calls below go to exec_env */
        wasm_runtime_set_exec_env_tls(NULL);
#endif
    }

    /* Execute start function for both main instance and sub instance */
    if (start_func && !wasm_call_function(exec_env, start_func, 0, NULL)) {
        goto fail;
    }

#if WASM_ENABLE_LIBC_WASI != 0
    if (initialize_func
        && !wasm_call_function(exec_env, initialize_func, 0, NULL)) {
        goto fail;
    }
#else
    (void)initialize_func;
#endif

    if (post_inst_func
        && !wasm_call_function(exec_env, post_inst_func, 0, NULL)) {
        goto fail;
    }

    if (call_ctors_func
        && !wasm_call_function(exec_env, call_ctors_func, 0, NULL)) {
        goto fail;
    }

    ret = true;

fail:
    if (is_sub_inst) {
        /* Restore the parent exec_env's module inst */
        wasm_exec_env_restore_module_inst(exec_env_main, module_inst_main);
    }
    else {
#ifdef OS_ENABLE_HW_BOUND_CHECK
        wasm_runtime_set_exec_env_tls(exec_env_tls);
#endif
        wasm_exec_env_destroy(exec_env);
    }

    return ret;
}

static bool
execute_malloc_function(WASMModuleInstance *module_inst, WASMExecEnv *exec_env,
                        WASMFunctionInstance *malloc_func,
                        WASMFunctionInstance *retain_func, uint64 size,
                        uint64 *p_result)
{
#ifdef OS_ENABLE_HW_BOUND_CHECK
    WASMExecEnv *exec_env_tls = wasm_runtime_get_exec_env_tls();
#endif
    WASMExecEnv *exec_env_created = NULL;
    WASMModuleInstanceCommon *module_inst_old = NULL;
    union {
        uint32 u32[3];
        uint64 u64;
    } argv;
    uint32 argc;
    bool ret;
#if WASM_ENABLE_MEMORY64 != 0
    bool is_memory64 = wasm_get_default_memory(module_inst)->is_memory64;
    if (is_memory64) {
        argc = 2;
        PUT_I64_TO_ADDR(&argv.u64, size);
    }
    else
#endif
    {
        argc = 1;
        argv.u32[0] = (uint32)size;
    }

    /* if __retain is exported, then this module is compiled by
        assemblyscript, the memory should be managed by as's runtime,
        in this case we need to call the retain function after malloc
        the memory */
    if (retain_func) {
        /* the malloc function from assemblyscript is:
            function __new(size: usize, id: u32)
            id = 0 means this is an ArrayBuffer object */
        argv.u32[argc] = 0;
        argc++;
    }

    if (exec_env) {
#ifdef OS_ENABLE_HW_BOUND_CHECK
        if (exec_env_tls) {
            bh_assert(exec_env_tls == exec_env);
        }
#endif
        bh_assert(exec_env->module_inst
                  == (WASMModuleInstanceCommon *)module_inst);
    }
    else {
        /* Try using the existing exec_env */
#ifdef OS_ENABLE_HW_BOUND_CHECK
        exec_env = exec_env_tls;
#endif
#if WASM_ENABLE_THREAD_MGR != 0
        if (!exec_env)
            exec_env = wasm_clusters_search_exec_env(
                (WASMModuleInstanceCommon *)module_inst);
#endif
        if (!exec_env) {
            if (!(exec_env = exec_env_created = wasm_exec_env_create(
                      (WASMModuleInstanceCommon *)module_inst,
                      module_inst->default_wasm_stack_size))) {
                wasm_set_exception(module_inst, "allocate memory failed");
                return false;
            }
        }
        else {
            /* Temporarily replace exec_env's module inst with current
               module inst to ensure that the exec_env's module inst
               is the correct one. */
            module_inst_old = exec_env->module_inst;
            wasm_exec_env_set_module_inst(
                exec_env, (WASMModuleInstanceCommon *)module_inst);
        }
    }

    ret = wasm_call_function(exec_env, malloc_func, argc, argv.u32);

    if (retain_func && ret)
        ret = wasm_call_function(exec_env, retain_func, 1, argv.u32);

    if (module_inst_old)
        /* Restore the existing exec_env's module inst */
        wasm_exec_env_restore_module_inst(exec_env, module_inst_old);

    if (exec_env_created)
        wasm_exec_env_destroy(exec_env_created);

    if (ret) {
#if WASM_ENABLE_MEMORY64 != 0
        if (is_memory64)
            *p_result = argv.u64;
        else
#endif
        {
            *p_result = argv.u32[0];
        }
    }
    return ret;
}

static bool
execute_free_function(WASMModuleInstance *module_inst, WASMExecEnv *exec_env,
                      WASMFunctionInstance *free_func, uint64 offset)
{
#ifdef OS_ENABLE_HW_BOUND_CHECK
    WASMExecEnv *exec_env_tls = wasm_runtime_get_exec_env_tls();
#endif
    WASMExecEnv *exec_env_created = NULL;
    WASMModuleInstanceCommon *module_inst_old = NULL;
    union {
        uint32 u32[2];
        uint64 u64;
    } argv;
    uint32 argc;
    bool ret;

#if WASM_ENABLE_MEMORY64 != 0
    if (wasm_get_default_memory(module_inst)->is_memory64) {
        PUT_I64_TO_ADDR(&argv.u64, offset);
        argc = 2;
    }
    else
#endif
    {
        argv.u32[0] = (uint32)offset;
        argc = 1;
    }

    if (exec_env) {
#ifdef OS_ENABLE_HW_BOUND_CHECK
        if (exec_env_tls) {
            bh_assert(exec_env_tls == exec_env);
        }
#endif
        bh_assert(exec_env->module_inst
                  == (WASMModuleInstanceCommon *)module_inst);
    }
    else {
        /* Try using the existing exec_env */
#ifdef OS_ENABLE_HW_BOUND_CHECK
        exec_env = exec_env_tls;
#endif
#if WASM_ENABLE_THREAD_MGR != 0
        if (!exec_env)
            exec_env = wasm_clusters_search_exec_env(
                (WASMModuleInstanceCommon *)module_inst);
#endif
        if (!exec_env) {
            if (!(exec_env = exec_env_created = wasm_exec_env_create(
                      (WASMModuleInstanceCommon *)module_inst,
                      module_inst->default_wasm_stack_size))) {
                wasm_set_exception(module_inst, "allocate memory failed");
                return false;
            }
        }
        else {
            /* Temporarily replace exec_env's module inst with current
               module inst to ensure that the exec_env's module inst
               is the correct one. */
            module_inst_old = exec_env->module_inst;
            wasm_exec_env_set_module_inst(
                exec_env, (WASMModuleInstanceCommon *)module_inst);
        }
    }

    ret = wasm_call_function(exec_env, free_func, argc, argv.u32);

    if (module_inst_old)
        /* Restore the existing exec_env's module inst */
        wasm_exec_env_restore_module_inst(exec_env, module_inst_old);

    if (exec_env_created)
        wasm_exec_env_destroy(exec_env_created);

    return ret;
}

/* An import nothing could be linked to.  Every assert_unlinkable in the suite
   asks for "unknown import", whichever kind of import it was, and only the
   global path answered that way -- the others named the kind and the import,
   which is the better message for somebody running a module and the wrong one
   for the assertion. */
static bool
check_linked_symbol(WASMModuleInstance *module_inst, char *error_buf,
                    uint32 error_buf_size)
{
    WASMModule *module = module_inst->module;
    uint32 i;

    for (i = 0; i < module->import_function_count; i++) {
        WASMFunctionImport *func =
            &((module->import_functions + i)->u.function);
        if (!func->func_ptr_linked
#if WASM_ENABLE_MULTI_MODULE != 0
            && !func->import_func_linked
#endif
        ) {
            LOG_WARNING("warning: failed to link import function (%s, %s)",
                        func->module_name, func->field_name);
        }
    }

    for (i = 0; i < module->import_table_count; i++) {
        WASMTableImport *table = &((module->import_tables + i)->u.table);

        if (!wasm_runtime_is_built_in_module(table->module_name)
#if WASM_ENABLE_MULTI_MODULE != 0
            && !table->import_module
#endif
        ) {
            set_unlinked_import_error(error_buf, error_buf_size, "table",
                                      table->module_name, table->field_name);
            return false;
        }
    }

    for (i = 0; i < module->import_memory_count; i++) {
        WASMMemoryImport *memory = &((module->import_memories + i)->u.memory);

        if (!wasm_runtime_is_built_in_module(memory->module_name)
#if WASM_ENABLE_MULTI_MODULE != 0
            && !memory->import_memory_linked
#endif
        ) {
            set_unlinked_import_error(error_buf, error_buf_size, "memory",
                                      memory->module_name, memory->field_name);
            return false;
        }
    }

#if WASM_ENABLE_MULTI_MODULE != 0
#if WASM_ENABLE_TAGS != 0
    for (i = 0; i < module->import_tag_count; i++) {
        WASMTagImport *tag = &((module->import_tags + i)->u.tag);

        if (!tag->import_tag_linked) {
            set_unlinked_import_error(error_buf, error_buf_size, "tag",
                                      tag->module_name, tag->field_name);
            return false;
        }
    }
#endif /* WASM_ENABLE_TAGS != 0 */
#endif

    return true;
}

#if WASM_ENABLE_GC != 0
/* Where a failure to build a function object is reported depends on when it
   happens.  While instantiating, it is an instantiation error and belongs in
   the caller's buffer; from a `ref.func` in the middle of a run it is a trap
   on the instance, and goes through the same door every other trap does  --
   which also reaches the right instance when threads are in play. */
static void
set_func_obj_error(WASMModuleInstance *module_inst, bool throw_exce,
                   char *error_buf, uint32 error_buf_size, const char *format,
                   ...)
{
    va_list args;
    char buf[128];

    va_start(args, format);
    vsnprintf(buf, sizeof(buf), format, args);
    va_end(args);

    if (throw_exce)
        wasm_set_exception(module_inst, buf);
    else
        set_error_buf(error_buf, error_buf_size, buf);
}

void *
wasm_create_func_obj(WASMModuleInstance *module_inst, uint32 func_idx,
                     bool throw_exce, char *error_buf, uint32 error_buf_size)
{
    WASMModule *module = module_inst->module;
    WASMRttTypeRef rtt_type;
    WASMFuncObjectRef *cached =
        module_inst->e->func_obj_cache + func_idx % FUNC_OBJ_CACHE_SIZE;
    WASMFuncObjectRef func_obj = *cached;
    WASMFuncType *func_type;
    WASMFunction *func = NULL;
    uint32 type_idx;

    /* one to which the host gave a finalizer isn't shared: it has only one */
    if (func_obj && func_obj->func_idx_bound == func_idx
        && !(func_obj->header & WASM_OBJ_EXTRA_INFO_FLAG))
        return func_obj;

    if (func_idx >= module->import_function_count + module->function_count) {
        set_func_obj_error(module_inst, throw_exce, error_buf, error_buf_size,
                           "unknown function %d", func_idx);
        return NULL;
    }

    if (func_idx < module->import_function_count) {
        func_type =
            module->import_functions[func_idx].u.function.linked_func_type;
        type_idx =
            module->import_functions[func_idx].u.function.linked_type_idx;
    }
    else {
        func = module->functions[func_idx - module->import_function_count];
        func_type = func->func_type;
        type_idx = func->type_idx;
    }

    if (!(rtt_type = wasm_rtt_type_new((WASMType *)func_type, type_idx,
                                       module->rtt_types, module->type_count,
                                       &module->rtt_type_lock))) {
        set_func_obj_error(module_inst, throw_exce, error_buf, error_buf_size,
                           "create rtt object failed");
        return NULL;
    }

    if (!(func_obj = wasm_func_obj_new_internal(
              module_inst->e->common.gc_heap_handle, rtt_type,
              (WASMModuleInstanceCommon *)module_inst, func_idx))) {
        set_func_obj_error(module_inst, throw_exce, error_buf, error_buf_size,
                           "create func object failed");
        return NULL;
    }

#if WASM_ENABLE_FAST_INTERP != 0
    func_obj->func = func;
#endif

    *cached = func_obj;
    return func_obj;
}

#if WASM_ENABLE_MULTI_MODULE != 0
WASMFunctionInstance *
wasm_link_func_obj(WASMModuleInstance *module_inst, WASMFuncObjectRef func_obj,
                   const WASMFuncType *expected_type,
                   WASMFunctionInstance *linked)
{
    return link_func(module_inst, (WASMModuleInstance *)func_obj->module_inst,
                     func_obj->func_idx_bound, expected_type, linked);
}
#endif

static bool
wasm_global_traverse_gc_rootset(WASMModuleInstance *module_inst, void *heap)
{
    WASMGlobalInstance *global = module_inst->e->globals;
    WASMGlobalInstance *global_end = global + module_inst->e->global_count;
    uint8 *global_data = module_inst->global_data;
    WASMObjectRef gc_obj;

    while (global < global_end) {
        if (wasm_is_type_reftype(global->type)) {
            gc_obj = GET_REF_FROM_ADDR(
                (uint32 *)(global_data + global->data_offset));
            if (wasm_obj_is_created_from_heap(gc_obj)) {
                if (0 != mem_allocator_add_root((mem_allocator_t)heap, gc_obj))
                    return false;
            }
        }
        global++;
    }
    return true;
}

static bool
wasm_table_traverse_gc_rootset(WASMModuleInstance *module_inst, void *heap)
{
    WASMTableInstance **tables = module_inst->tables, *table;
    uint32 table_count = module_inst->table_count, i, j;
    WASMObjectRef gc_obj, *table_elems;

    for (i = 0; i < table_count; i++) {
        table = tables[i];
        table_elems = (WASMObjectRef *)table->elems;
        for (j = 0; j < table->cur_size; j++) {
            gc_obj = table_elems[j];
            if (wasm_obj_is_created_from_heap(gc_obj)) {
                if (0 != mem_allocator_add_root((mem_allocator_t)heap, gc_obj))
                    return false;
            }
        }
    }

    return true;
}

/* The references an element segment holds are roots for as long as the
   segment is alive: a passive segment can still be read, so what its items
   evaluated to at instantiation must survive until it is dropped. */
static bool
wasm_elem_seg_traverse_gc_rootset(WASMModuleInstance *module_inst, void *heap)
{
    WASMObjectRef **seg_refs = module_inst->e->common.elem_seg_refs;
    uint32 seg_count = module_inst->module->table_seg_count, i, j;

    if (!seg_refs)
        return true;

    for (i = 0; i < seg_count; i++) {
        if (!seg_refs[i])
            continue;
        for (j = 0; j < module_inst->module->table_segments[i].value_count;
             j++) {
            WASMObjectRef gc_obj = seg_refs[i][j];
            if (wasm_obj_is_created_from_heap(gc_obj)) {
                if (0 != mem_allocator_add_root((mem_allocator_t)heap, gc_obj))
                    return false;
            }
        }
    }

    return true;
}

static bool
local_object_refs_traverse_gc_rootset(WASMExecEnv *exec_env, void *heap)
{
    WASMLocalObjectRef *r;
    WASMObjectRef gc_obj;

    for (r = exec_env->cur_local_object_ref; r; r = r->prev) {
        gc_obj = r->val;
        if (wasm_obj_is_created_from_heap(gc_obj)) {
            if (0 != mem_allocator_add_root((mem_allocator_t)heap, gc_obj))
                return false;
        }
    }
    return true;
}

bool
wasm_traverse_gc_rootset(WASMModuleInstance *module_inst, void *heap)
{
    memset(module_inst->e->func_obj_cache, 0,
           sizeof(module_inst->e->func_obj_cache));

    return wasm_global_traverse_gc_rootset(module_inst, heap)
           && wasm_table_traverse_gc_rootset(module_inst, heap)
           && wasm_elem_seg_traverse_gc_rootset(module_inst, heap);
}

bool
wasm_traverse_exec_env_gc_rootset(WASMExecEnv *exec_env, void *heap)
{
    return local_object_refs_traverse_gc_rootset(exec_env, heap)
           && wasm_interp_traverse_gc_rootset(exec_env, heap);
}
#endif /* end of WASM_ENABLE_GC != 0 */

static bool
set_running_mode(WASMModuleInstance *module_inst, RunningMode running_mode,
                 bool first_time_set)
{
    WASMModule *module = module_inst->module;

    if (running_mode == Mode_Default) {
        running_mode = Mode_Interp;
    }

    if (!wasm_runtime_is_running_mode_supported(running_mode))
        return false;

    (void)first_time_set;
    module_inst->e->running_mode = running_mode;

    if (running_mode == Mode_Interp) {
        /* Do nothing for Mode_Interp */
    }
    else if (running_mode == Mode_Fast_JIT) {
        /* Do nothing for Mode_Fast_JIT since
           module_inst->fast_jit_func_ptrs is same as
           module->fast_jit_func_ptrs */
    }
    else {
        bh_assert(0);
    }

    (void)module;
    return true;
}

bool
wasm_set_running_mode(WASMModuleInstance *module_inst, RunningMode running_mode)
{
    return set_running_mode(module_inst, running_mode, false);
}

#if WASM_ENABLE_LIBC_WASI != 0
/* Give the instance a context of WASI: its own, or that of the first of the
   instances it is linked to */
static bool
instantiate_wasi(WASMModuleInstance *module_inst, const WASMModule *module,
                 const struct InstantiationArgs2 *args, char *error_buf,
                 uint32 error_buf_size)
{
    const WASIArguments *wasi_args = &args->wasi;

#if WASM_ENABLE_MULTI_MODULE != 0
    WASMModuleInstanceCommon *first = args->first_linked_inst;
    /* The instance of a thread, which can be the first one of its sub modules,
       gets its context only after it is made */
    WASIContext *shared_ctx = first ? wasm_runtime_get_wasi_ctx(first) : NULL;

    /* a sub module that the host configured has a context of its own */
    if (shared_ctx && !module->wasi_args.set_by_user) {
        wasm_runtime_set_wasi_ctx((WASMModuleInstanceCommon *)module_inst,
                                  shared_ctx);
        return true;
    }
#endif

    if (module->wasi_args.set_by_user) {
        if (wasi_args->set_by_user) {
            set_error_buf(error_buf, error_buf_size,
                          "WASI configuration was given via both of module "
                          "and InstantiationArgs2");
            return false;
        }
        wasi_args = &module->wasi_args;
    }
    return wasm_runtime_init_wasi(
        (WASMModuleInstanceCommon *)module_inst, wasi_args->dir_list,
        wasi_args->dir_count, wasi_args->map_dir_list, wasi_args->map_dir_count,
        wasi_args->env, wasi_args->env_count, wasi_args->addr_pool,
        wasi_args->addr_count, wasi_args->ns_lookup_pool,
        wasi_args->ns_lookup_count, wasi_args->argv, wasi_args->argc,
        wasi_args->stdio[0], wasi_args->stdio[1], wasi_args->stdio[2],
        error_buf, error_buf_size);
}
#endif

/**
 * Instantiate module
 */
WASMModuleInstance *
wasm_instantiate(WASMModule *module, WASMModuleInstance *parent,
                 WASMExecEnv *exec_env_main,
                 const struct InstantiationArgs2 *args, char *error_buf,
                 uint32 error_buf_size)
{
    WASMModuleInstance *module_inst;
    WASMGlobalInstance *globals = NULL, *global;
    WASMTableInstance *first_table;
    uint32 global_count, i;
    uint32 length, extra_info_offset;
    mem_offset_t base_offset;
    uint32 module_inst_struct_size =
        offsetof(WASMModuleInstance, global_table_data.bytes);
    uint64 module_inst_mem_inst_size;
    uint64 total_size, table_size = 0;
    uint8 *global_data, *global_data_end;
#if WASM_ENABLE_MULTI_MODULE != 0
    bool ret = false, may_be_reached = false;
#endif
    const bool is_sub_inst = parent != NULL;
    uint32 stack_size = args->v1.default_stack_size;
    uint32 heap_size = args->v1.host_managed_heap_size;
    uint32 max_memory_pages = args->v1.max_memory_pages;
#if WASM_ENABLE_GC != 0
    bool is_gc_paused = false;
#endif

    if (!module)
        return NULL;

    /* Check the heap size */
    heap_size = align_uint(heap_size, 8);
    if (heap_size > APP_HEAP_SIZE_MAX)
        heap_size = APP_HEAP_SIZE_MAX;

    module_inst_mem_inst_size =
        sizeof(WASMMemoryInstance)
        * ((uint64)module->import_memory_count + module->memory_count);

    /* Size of module inst, memory instances and global data */
    total_size = (uint64)module_inst_struct_size + module_inst_mem_inst_size
                 + module->global_data_size;

    /* Calculate the size of table data */
    for (i = 0; i < module->import_table_count; i++) {
        WASMTableImport *import_table = &module->import_tables[i].u.table;

#if WASM_ENABLE_MULTI_MODULE != 0
        /* the table of another instance */
        if (import_table->import_module)
            continue;
#endif
        table_size += offsetof(WASMTableInstance, elems);
        table_size += (uint64)sizeof(table_elem_type_t)
                      * (import_table->table_type.possible_grow
                             ? import_table->table_type.max_size
                             : import_table->table_type.init_size);
    }
    for (i = 0; i < module->table_count; i++) {
        WASMTable *table = module->tables + i;
        table_size += offsetof(WASMTableInstance, elems);
#if WASM_ENABLE_MULTI_MODULE != 0
        table_size +=
            (uint64)sizeof(table_elem_type_t) * table->table_type.max_size;
#else
        table_size +=
            (uint64)sizeof(table_elem_type_t)
            * (table->table_type.possible_grow ? table->table_type.max_size
                                               : table->table_type.init_size);
#endif
    }
    total_size += table_size;

    /* The offset of WASMModuleInstanceExtra, make it 8-byte aligned */
    total_size = (total_size + 7LL) & ~7LL;
    extra_info_offset = (uint32)total_size;
    total_size += sizeof(WASMModuleInstanceExtra);

    /* Allocate the memory for module instance with memory instances,
       global data, table data appended at the end */
    if (!(module_inst =
              runtime_malloc(total_size, error_buf, error_buf_size))) {
        return NULL;
    }

    module_inst->module_type = Wasm_Module_Bytecode;
    module_inst->module = module;
    module_inst->e =
        (WASMModuleInstanceExtra *)((uint8 *)module_inst + extra_info_offset);
    wasm_runtime_set_custom_data_internal(
        (WASMModuleInstanceCommon *)module_inst, args->custom_data);
#if WASM_ENABLE_THREAD_MGR != 0
    if (os_mutex_init(&module_inst->e->common.exception_lock) != 0) {
        wasm_runtime_free(module_inst);
        return NULL;
    }
#endif

#if WASM_ENABLE_GC != 0
    /* before the sub modules, which use it too. A thread's instance has a
       heap of its own: no reference reaches it from another thread, as
       globals and tables are per instance and shared memory holds none */
    if (!wasm_runtime_create_gc_heap((WASMModuleInstanceCommon *)module_inst,
                                     args, error_buf, error_buf_size))
        goto fail;
#endif

#if WASM_ENABLE_MULTI_MODULE != 0
    module_inst->e->sub_module_inst_list =
        &module_inst->e->sub_module_inst_list_head;
#if WASM_ENABLE_GC == 0
    /* before the sub modules, so that those of the root come first */
    if (!number_funcs(module_inst,
                      (WASMModuleInstance *)args->first_linked_inst, error_buf,
                      error_buf_size))
        goto fail;
#endif
#endif
#if WASM_ENABLE_LIBC_WASI != 0
    /* Before the sub modules, whose start functions may use it. Nothing that
       fails goes between them, as the link to the first instance, which tells
       that the context is of that one, is made there. The sub-instance will get
       the wasi_ctx from main-instance. */
    if (!is_sub_inst
        && !instantiate_wasi(module_inst, module, args, error_buf,
                             error_buf_size))
        goto fail;
#endif
#if WASM_ENABLE_MULTI_MODULE != 0
    ret = wasm_runtime_sub_module_instantiate(
        (WASMModuleCommon *)module, (WASMModuleInstanceCommon *)module_inst,
        args, error_buf, error_buf_size);
    if (!ret) {
        LOG_DEBUG("build a sub module list failed");
        goto fail;
    }
#endif
#if WASM_ENABLE_GC != 0
    wasm_runtime_pause_gc((WASMModuleInstanceCommon *)module_inst);
    is_gc_paused = true;
#endif

#if WASM_ENABLE_BULK_MEMORY != 0
    if (module->data_seg_count > 0) {
        module_inst->e->common.data_dropped =
            bh_bitmap_new(0, module->data_seg_count);
        if (module_inst->e->common.data_dropped == NULL) {
            LOG_DEBUG("failed to allocate bitmaps");
            set_error_buf(error_buf, error_buf_size,
                          "failed to allocate bitmaps");
            goto fail;
        }
        for (i = 0; i < module->data_seg_count; i++) {
            if (!module->data_segments[i]->is_passive)
                bh_bitmap_set_bit(module_inst->e->common.data_dropped, i);
        }
    }
#endif
#if WASM_ENABLE_REF_TYPES != 0
    if (module->table_seg_count > 0) {
        module_inst->e->common.elem_dropped =
            bh_bitmap_new(0, module->table_seg_count);
        if (module_inst->e->common.elem_dropped == NULL) {
            LOG_DEBUG("failed to allocate bitmaps");
            set_error_buf(error_buf, error_buf_size,
                          "failed to allocate bitmaps");
            goto fail;
        }
        for (i = 0; i < module->table_seg_count; i++) {
            if (wasm_elem_is_active(module->table_segments[i].mode)
                || wasm_elem_is_declarative(module->table_segments[i].mode))
                bh_bitmap_set_bit(module_inst->e->common.elem_dropped, i);
        }
    }
#endif

#if WASM_ENABLE_DUMP_CALL_STACK != 0
    if (!(module_inst->frames = runtime_malloc((uint64)sizeof(Vector),
                                               error_buf, error_buf_size))) {
        goto fail;
    }
#endif

    /* Instantiate global firstly to get the mutable data size */
    global_count = module->import_global_count + module->global_count;
    if (global_count
        && !(globals = globals_instantiate(module, module_inst, parent,
                                           args->c_api_global_imports,
                                           error_buf, error_buf_size))) {
        goto fail;
    }
    module_inst->e->global_count = global_count;
    module_inst->e->globals = globals;
    module_inst->global_data = (uint8 *)module_inst + module_inst_struct_size
                               + module_inst_mem_inst_size;
    module_inst->global_data_size = module->global_data_size;
    first_table = (WASMTableInstance *)(module_inst->global_data
                                        + module->global_data_size);

    module_inst->memory_count =
        module->import_memory_count + module->memory_count;
    module_inst->table_count = module->import_table_count + module->table_count;
    module_inst->e->function_count =
        module->import_function_count + module->function_count;
#if WASM_ENABLE_TAGS != 0
    module_inst->e->tag_count = module->import_tag_count + module->tag_count;
#endif

    /* export */
    module_inst->export_func_count = get_export_count(module, EXPORT_KIND_FUNC);
#if WASM_ENABLE_MULTI_MEMORY != 0
    module_inst->export_memory_count =
        get_export_count(module, EXPORT_KIND_MEMORY);
#endif
#if WASM_ENABLE_MULTI_MODULE != 0
    module_inst->export_table_count =
        get_export_count(module, EXPORT_KIND_TABLE);
#if WASM_ENABLE_TAGS != 0
    module_inst->e->export_tag_count =
        get_export_count(module, EXPORT_KIND_TAG);
#endif
    module_inst->export_global_count =
        get_export_count(module, EXPORT_KIND_GLOBAL);
#endif

    /* Instantiate memories/tables/functions/tags */
    if ((module_inst->memory_count > 0
         && !(module_inst->memories = memories_instantiate(
                  module, module_inst, parent, heap_size, max_memory_pages,
                  error_buf, error_buf_size)))
        || (module_inst->table_count > 0
            && !(module_inst->tables =
                     tables_instantiate(module, module_inst, first_table,
                                        error_buf, error_buf_size)))
        || (module_inst->e->function_count > 0
            && !(module_inst->e->functions = functions_instantiate(
                     module, module_inst, error_buf, error_buf_size)))
        || (module_inst->export_func_count > 0
            && !(module_inst->export_functions = export_functions_instantiate(
                     module, module_inst, module_inst->export_func_count,
                     error_buf, error_buf_size)))
#if WASM_ENABLE_TAGS != 0
        || (module_inst->e->tag_count > 0
            && !(module_inst->e->tags = tags_instantiate(
                     module, module_inst, error_buf, error_buf_size)))
        || (module_inst->e->export_tag_count > 0
            && !(module_inst->e->export_tags = export_tags_instantiate(
                     module, module_inst, module_inst->e->export_tag_count,
                     error_buf, error_buf_size)))
#endif
#if WASM_ENABLE_MULTI_MODULE != 0
        || (module_inst->export_global_count > 0
            && !(module_inst->export_globals = export_globals_instantiate(
                     module, module_inst, module_inst->export_global_count,
                     error_buf, error_buf_size)))
#endif
#if WASM_ENABLE_MULTI_MEMORY != 0
        || (module_inst->export_memory_count > 0
            && !(module_inst->export_memories = export_memories_instantiate(
                     module, module_inst, module_inst->export_memory_count,
                     error_buf, error_buf_size)))
#endif
    ) {
        goto fail;
    }
    if (global_count > 0) {
        /* Initialize the global data */
        global_data = module_inst->global_data;
        global_data_end = global_data + module->global_data_size;
        global = globals;
        for (i = 0; i < global_count; i++, global++) {
            switch (global->type) {
                case VALUE_TYPE_I32:
                case VALUE_TYPE_F32:
#if WASM_ENABLE_GC == 0 && WASM_ENABLE_REF_TYPES != 0
                case VALUE_TYPE_FUNCREF:
                case VALUE_TYPE_EXTERNREF:
#endif
                    *(int32 *)global_data = global->initial_value.i32;
                    global_data += sizeof(int32);
                    break;
                case VALUE_TYPE_I64:
                case VALUE_TYPE_F64:
                    bh_memcpy_s(global_data,
                                (uint32)(global_data_end - global_data),
                                &global->initial_value.i64, sizeof(int64));
                    global_data += sizeof(int64);
                    break;
#if WASM_ENABLE_SIMD != 0
                case VALUE_TYPE_V128:
                    bh_memcpy_s(global_data, (uint32)sizeof(V128),
                                &global->initial_value.v128, sizeof(V128));
                    global_data += sizeof(V128);
                    break;
#endif
                /* VALUE_TYPE_EXTERNREF is not here under GC:
                   `extern.convert_any` builds one in a constant expression, so
                   it can start non-null. The default case stores it, as any
                   other reference. */
                default:
                {
#if WASM_ENABLE_GC != 0
                    InitializerExpression *global_init = NULL;
                    bh_assert(wasm_is_type_reftype(global->type));

                    if (i >= module->import_global_count) {
                        global_init =
                            &module->globals[i - module->import_global_count]
                                 .init_expr;
                    }

                    if (global->type == REF_TYPE_NULLFUNCREF
                        || global->type == REF_TYPE_NULLEXTERNREF
                        || global->type == REF_TYPE_NULLEXNREF
                        || global->type == REF_TYPE_NULLREF) {
                        STORE_PTR((void **)global_data, NULL_REF);
                        global_data += sizeof(void *);
                        break;
                    }

                    /* We can't create funcref obj during global instantiation
                     * since the functions are not instantiated yet, so we need
                     * to defer the initialization here */
                    if (global_init
                        && (global_init->init_expr_type
                            == INIT_EXPR_TYPE_FUNCREF_CONST)
                        && wasm_reftype_is_subtype_of(
                            global->type, global->ref_type, REF_TYPE_FUNCREF,
                            NULL, module_inst->module->types,
                            module_inst->module->type_count)) {
                        WASMFuncObjectRef func_obj = NULL;
                        /* UINT32_MAX indicates that it is a null reference */
                        if ((uint32)global->initial_value.i32 != UINT32_MAX) {
                            if (!(func_obj = wasm_create_func_obj(
                                      module_inst, global->initial_value.i32,
                                      false, error_buf, error_buf_size)))
                                goto fail;
                        }
                        STORE_PTR((void **)global_data, func_obj);
                        global_data += sizeof(void *);
                        /* Also update the initial_value since other globals may
                         * refer to this */
                        global->initial_value.gc_obj = (wasm_obj_t)func_obj;
                        break;
                    }
                    else {
                        STORE_PTR((void **)global_data,
                                  global->initial_value.gc_obj);
                        global_data += sizeof(void *);
                        break;
                    }
#endif
                    bh_assert(0);
                    break;
                }
            }
        }
        bh_assert(global_data <= global_data_end);
    }

    if (!check_linked_symbol(module_inst, error_buf, error_buf_size)) {
        goto fail;
    }

    /* Initialize the thread related data */
    if (stack_size == 0)
        stack_size = DEFAULT_WASM_STACK_SIZE;

    module_inst->default_wasm_stack_size = stack_size;

    if (module->malloc_function != (uint32)-1) {
        module_inst->e->malloc_function =
            &module_inst->e->functions[module->malloc_function];
    }

    if (module->free_function != (uint32)-1) {
        module_inst->e->free_function =
            &module_inst->e->functions[module->free_function];
    }

    if (module->retain_function != (uint32)-1) {
        module_inst->e->retain_function =
            &module_inst->e->functions[module->retain_function];
    }

    /* Set running mode before executing wasm functions */
    if (!set_running_mode(module_inst, wasm_runtime_get_default_running_mode(),
                          true)) {
        set_error_buf(error_buf, error_buf_size,
                      "set instance running mode failed");
        goto fail;
    }

    if (args->c_api_func_imports) {
        module_inst->c_api_func_imports = *args->c_api_func_imports;
        *args->c_api_func_imports = NULL;
    }

#if WASM_ENABLE_MULTI_MODULE != 0
    /* From here on it may write to another instance, which can call its
       functions even if the instantiation fails, so what they need is above */
    may_be_reached = true;
#endif

#if WASM_ENABLE_GC != 0
    /* Initialize the table data with init expr */
    for (i = 0; i < module->table_count; i++) {
        WASMTable *table = module->tables + i;
        WASMTableInstance *table_inst =
            module_inst->tables[module->import_table_count + i];
        table_elem_type_t *table_data;
        WASMValue init_value = { 0 };
        uint32 j;

        if (table->init_expr.init_expr_type == 0) {
            /* No table initializer */
            continue;
        }

        table_data = table_inst->elems;

        /* The initializer is any constant expression of reference type -- a
           ref.i31 or an extern conversion as much as a ref.func -- and only
           the kind the loader recorded says what its raw WASMValue means. */
        if (!eval_const_expr(module, module_inst, globals, &table->init_expr,
                             &init_value, error_buf, error_buf_size)) {
            goto fail;
        }

        LOG_DEBUG("Init table [%d] elements from [%d] to [%d] as: %p", i, 0,
                  table_inst->cur_size, (void *)init_value.gc_obj);
        for (j = 0; j < table_inst->cur_size; j++) {
            *(table_data + j) = init_value.gc_obj;
        }
    }
#endif /* end of WASM_ENABLE_GC != 0 */

#if WASM_ENABLE_GC != 0
    /* Every element segment is evaluated here, once, before any of it is laid
       down: what the segments offer from now on is references, and an active
       segment reads its own out of the same place `table.init` would. */
    if (!wasm_resolve_elem_segments(module_inst, globals, error_buf,
                                    error_buf_size)) {
        goto fail;
    }
#endif

    /* Initialize the table data with table segment section */
    for (i = 0; module_inst->table_count > 0 && i < module->table_seg_count;
         i++) {
        WASMTableSeg *table_seg = module->table_segments + i;
        WASMTableInstance *table;
        table_elem_type_t *table_data;
        WASMValue offset_value;
        uint32 j;
#if WASM_ENABLE_REF_TYPES != 0 || WASM_ENABLE_GC != 0
        uint8 tbl_elem_type;
        uint32 tbl_init_size, tbl_max_size;
#endif
#if WASM_ENABLE_GC != 0
        WASMRefType *tbl_elem_ref_type;
#endif

#if WASM_ENABLE_REF_TYPES != 0 || WASM_ENABLE_GC != 0
        /* A passive or declarative segment belongs to no table, so there is
           nothing to lay down here and nothing to check it against: the
           loader leaves `table_index` at 0 for those modes, and it is
           `table.init` that type-checks a passive segment, against the table
           its own operand names. */
        if (!wasm_elem_is_active(table_seg->mode))
            continue;
#endif

        /* has check it in loader */
        table = module_inst->tables[table_seg->table_index];
        bh_assert(table);

#if WASM_ENABLE_REF_TYPES != 0 || WASM_ENABLE_GC != 0
        (void)wasm_runtime_get_table_inst_elem_type(
            (WASMModuleInstanceCommon *)module_inst, table_seg->table_index,
            &tbl_elem_type,
#if WASM_ENABLE_GC != 0
            &tbl_elem_ref_type,
#endif
            &tbl_init_size, &tbl_max_size);

#if WASM_ENABLE_GC == 0
        if (tbl_elem_type != VALUE_TYPE_FUNCREF
            && tbl_elem_type != VALUE_TYPE_EXTERNREF) {
            set_error_buf(error_buf, error_buf_size,
                          "type mismatch: elements segment does not fit");
            goto fail;
        }
#elif WASM_ENABLE_GC != 0
        if (!wasm_reftype_is_subtype_of(
                table_seg->elem_type, table_seg->elem_ref_type, tbl_elem_type,
                tbl_elem_ref_type, module->types, module->type_count)) {
            set_error_buf(error_buf, error_buf_size,
                          "type mismatch: elements segment does not fit");
            goto fail;
        }
#endif
        (void)tbl_init_size;
        (void)tbl_max_size;
#endif /* end of WASM_ENABLE_REF_TYPES != 0 || WASM_ENABLE_GC != 0 */

        table_data = table->elems;
        bh_assert(table_data);

        uint8 offset_flag = table_seg->base_offset.init_expr_type;
#if WASM_ENABLE_REF_TYPES != 0 || WASM_ENABLE_GC != 0
        bh_assert(offset_flag == INIT_EXPR_TYPE_GET_GLOBAL
                  || offset_flag == INIT_EXPR_TYPE_FUNCREF_CONST
                  || offset_flag == INIT_EXPR_TYPE_REFNULL_CONST
                  || is_valid_i32_offset(offset_flag));
#else
        bh_assert(offset_flag == INIT_EXPR_TYPE_GET_GLOBAL
                  || is_valid_i32_offset(offset_flag));
#endif

        if (!eval_const_expr(module, module_inst, globals,
                             &table_seg->base_offset, &offset_value, error_buf,
                             error_buf_size)) {
            goto fail;
        }

        if (offset_flag == INIT_EXPR_TYPE_GET_GLOBAL) {
            if (!globals
                || globals[table_seg->base_offset.u.unary.v.global_index].type
                       != VALUE_TYPE_I32) {
                set_error_buf(error_buf, error_buf_size,
                              "type mismatch: elements segment does not fit");
                goto fail;
            }
        }

        /* check offset since length might negative */
        if ((uint32)offset_value.i32 > table->cur_size) {
            LOG_DEBUG("base_offset(%d) > table->cur_size(%d)", offset_value.i32,
                      table->cur_size);
#if WASM_ENABLE_REF_TYPES != 0 || WASM_ENABLE_GC != 0
            set_error_buf(error_buf, error_buf_size,
                          "out of bounds table access");
#else
            set_error_buf(error_buf, error_buf_size,
                          "type mismatch: elements segment does not fit");
#endif
            goto fail;
        }

        /* check offset + length(could be zero) */
        length = table_seg->value_count;
        if ((uint32)offset_value.i32 + length > table->cur_size) {
            LOG_DEBUG("base_offset(%d) + length(%d)> table->cur_size(%d)",
                      offset_value.i32, length, table->cur_size);
#if WASM_ENABLE_REF_TYPES != 0 || WASM_ENABLE_GC != 0
            set_error_buf(error_buf, error_buf_size,
                          "out of bounds table access");
#else
            set_error_buf(error_buf, error_buf_size,
                          "type mismatch: elements segment does not fit");
#endif
            goto fail;
        }

#if WASM_ENABLE_GC != 0
        /* the items were evaluated once, above; laying an active segment down
           is a copy of what that produced */
        for (j = 0; j < length; j++) {
            *(table_data + offset_value.i32 + j) =
                (table_elem_type_t)module_inst->e->common.elem_seg_refs[i][j];
        }
#else
        for (j = 0; j < length; j++) {
            *(table_data + offset_value.i32 + j) =
                wasm_get_elem_seg_item(module_inst, &table_seg->init_values[j]);
        }
#endif
    }

#if WASM_ENABLE_GC != 0
    /* An active segment is spent by the act of laying it down, and a
       declarative one offers nothing to begin with: instantiation drops both,
       and only a passive segment is left for `table.init` and the array
       instructions to read. */
    for (i = 0; i < module->table_seg_count; i++) {
        if (wasm_elem_is_active(module->table_segments[i].mode)
            || wasm_elem_is_declarative(module->table_segments[i].mode))
            wasm_drop_elem_seg_refs(&module_inst->e->common, i);
    }
#endif

    /* Initialize the memory data with data segment section. The elements came
       first, as in the specification: they stay in an imported table when the
       data does not fit. */
    for (i = 0; i < module->data_seg_count; i++) {
        WASMMemoryInstance *memory = NULL;
        uint8 *memory_data = NULL;
        uint64 memory_size = 0;
        WASMDataSeg *data_seg = module->data_segments[i];
        WASMValue offset_value;

#if WASM_ENABLE_BULK_MEMORY != 0
        if (data_seg->is_passive)
            continue;
#endif
        if (is_sub_inst)
            /* Ignore setting memory init data if the memory has been
               initialized */
            continue;

        /* has check it in loader */
        memory = module_inst->memories[data_seg->memory_index];
        bh_assert(memory);

        memory_data = memory->memory_data;
        memory_size =
            (uint64)memory->num_bytes_per_page * memory->cur_page_count;
        bh_assert(memory_data || memory_size == 0);

        uint8 offset_flag = data_seg->base_offset.init_expr_type;
        bh_assert(offset_flag == INIT_EXPR_TYPE_GET_GLOBAL
                  || (memory->is_memory64 ? is_valid_i64_offset(offset_flag)
                                          : is_valid_i32_offset(offset_flag)));

        if (!eval_const_expr(module, module_inst, globals,
                             &data_seg->base_offset, &offset_value, error_buf,
                             error_buf_size)) {
            goto fail;
        }

        if (offset_flag == INIT_EXPR_TYPE_GET_GLOBAL) {
            if (!globals
                || globals[data_seg->base_offset.u.unary.v.global_index].type
                       != (memory->is_memory64 ? VALUE_TYPE_I64
                                               : VALUE_TYPE_I32)) {
                set_error_buf(error_buf, error_buf_size,
                              "data segment does not fit");
                goto fail;
            }
        }

#if WASM_ENABLE_MEMORY64 != 0
        if (memory->is_memory64) {
            base_offset = (uint64)offset_value.i64;
        }
        else
#endif
        {
            base_offset = (uint32)offset_value.i32;
        }
        /* check offset */
        if (base_offset > memory_size) {
#if WASM_ENABLE_MEMORY64 != 0
            LOG_DEBUG("base_offset(%" PRIu64 ") > memory_size(%" PRIu64 ")",
                      base_offset, memory_size);
#else
            LOG_DEBUG("base_offset(%u) > memory_size(%" PRIu64 ")", base_offset,
                      memory_size);
#endif
#if WASM_ENABLE_REF_TYPES != 0 || WASM_ENABLE_GC != 0
            set_error_buf(error_buf, error_buf_size,
                          "out of bounds memory access");
#else
            set_error_buf(error_buf, error_buf_size,
                          "data segment does not fit");
#endif
            goto fail;
        }

        /* check offset + length(could be zero) */
        length = data_seg->data_length;
        if ((uint64)base_offset + length > memory_size) {
#if WASM_ENABLE_MEMORY64 != 0
            LOG_DEBUG("base_offset(%" PRIu64
                      ") + length(%d) > memory_size(%" PRIu64 ")",
                      base_offset, length, memory_size);
#else
            LOG_DEBUG("base_offset(%u) + length(%d) > memory_size(%" PRIu64 ")",
                      base_offset, length, memory_size);
#endif
#if WASM_ENABLE_REF_TYPES != 0 || WASM_ENABLE_GC != 0
            set_error_buf(error_buf, error_buf_size,
                          "out of bounds memory access");
#else
            set_error_buf(error_buf, error_buf_size,
                          "data segment does not fit");
#endif
            goto fail;
        }

        if (memory_data) {
            bh_memcpy_s(memory_data + base_offset,
                        CLAMP_U64_TO_U32(memory_size - base_offset),
                        data_seg->data, length);
        }
    }

    if (module->start_function != (uint32)-1)
        module_inst->e->start_function =
            &module_inst->e->functions[module->start_function];

#if WASM_ENABLE_GC != 0
    /* the objects of the constant expressions are roots now */
    wasm_runtime_resume_gc((WASMModuleInstanceCommon *)module_inst);
    is_gc_paused = false;
#endif
    if (!execute_post_instantiate_functions(module_inst, is_sub_inst,
                                            exec_env_main)) {
        set_error_buf(error_buf, error_buf_size, module_inst->cur_exception);
        goto fail;
    }

#if WASM_ENABLE_MEMORY_TRACING != 0
    wasm_runtime_dump_module_inst_mem_consumption(
        (WASMModuleInstanceCommon *)module_inst);
#endif

    (void)global_data_end;
    return module_inst;

fail:
#if WASM_ENABLE_GC != 0
    /* the heap may be of other instances too, which go on */
    if (is_gc_paused)
        wasm_runtime_resume_gc((WASMModuleInstanceCommon *)module_inst);
#endif
#if WASM_ENABLE_MULTI_MODULE != 0
    if (may_be_reached
        && wasm_runtime_keep_failed_inst(
            (WASMModuleInstanceCommon *)module_inst)) {
        /* the host has no instance to clear it in */
        wasm_set_exception(module_inst, NULL);
        return NULL;
    }
#endif
    wasm_deinstantiate(module_inst, false);
    return NULL;
}

#if WASM_ENABLE_DUMP_CALL_STACK != 0
static void
destroy_c_api_frames(Vector *frames)
{
    WASMCApiFrame frame = { 0 };
    uint32 i, total_frames, ret;

    total_frames = (uint32)bh_vector_size(frames);

    for (i = 0; i < total_frames; i++) {
        ret = bh_vector_get(frames, i, &frame);
        bh_assert(ret);

        if (frame.lp)
            wasm_runtime_free(frame.lp);
    }

    ret = bh_vector_destroy(frames);
    bh_assert(ret);
    (void)ret;
}
#endif

void
wasm_deinstantiate(WASMModuleInstance *module_inst, bool is_sub_inst)
{
    if (!module_inst)
        return;

    if (module_inst->exec_env_singleton) {
        /* wasm_exec_env_destroy will call
           wasm_cluster_wait_for_all_except_self to wait for other
           threads, so as to destroy their exec_envs and module
           instances first, and avoid accessing the shared resources
           of current module instance after it is deinstantiated. */
        wasm_exec_env_destroy(module_inst->exec_env_singleton);
    }

#if WASM_ENABLE_MULTI_MODULE != 0
    wasm_runtime_sub_module_deinstantiate(
        (WASMModuleInstanceCommon *)module_inst);
#endif

    if (module_inst->memory_count > 0)
        memories_deinstantiate(module_inst, module_inst->memories,
                               module_inst->memory_count);

    if (module_inst->import_func_ptrs) {
        wasm_runtime_free(module_inst->import_func_ptrs);
    }

    tables_deinstantiate(module_inst);
    functions_deinstantiate(module_inst->e->functions);
#if WASM_ENABLE_TAGS != 0
    tags_deinstantiate(module_inst->e->tags, module_inst->e->import_tag_ptrs);
#endif
    globals_deinstantiate(module_inst->e->globals);
    export_functions_deinstantiate(module_inst->export_functions);
#if WASM_ENABLE_TAGS != 0
    export_tags_deinstantiate(module_inst->e->export_tags);
#endif

#if WASM_ENABLE_MULTI_MODULE != 0
    export_globals_deinstantiate(module_inst->export_globals);
#endif

#if WASM_ENABLE_MULTI_MEMORY != 0
    export_memories_deinstantiate(module_inst->export_memories);
#endif

#if WASM_ENABLE_GC == 0 && WASM_ENABLE_REF_TYPES != 0
    wasm_externref_cleanup((WASMModuleInstanceCommon *)module_inst);
#endif

#if WASM_ENABLE_GC != 0
    wasm_runtime_destroy_gc_heap((WASMModuleInstanceCommon *)module_inst);
#endif

#if WASM_ENABLE_DUMP_CALL_STACK != 0
    if (module_inst->frames) {
        destroy_c_api_frames(module_inst->frames);
        wasm_runtime_free(module_inst->frames);
        module_inst->frames = NULL;
    }
#endif

    if (module_inst->c_api_func_imports)
        wasm_runtime_free(module_inst->c_api_func_imports);

    if (!is_sub_inst) {
        wasm_native_call_context_dtors((WASMModuleInstanceCommon *)module_inst);
    }

#if WASM_ENABLE_BULK_MEMORY != 0
    bh_bitmap_delete(module_inst->e->common.data_dropped);
#endif
#if WASM_ENABLE_REF_TYPES != 0
    bh_bitmap_delete(module_inst->e->common.elem_dropped);
#endif
#if WASM_ENABLE_GC != 0
    if (module_inst->e->common.elem_seg_refs)
        wasm_runtime_free(module_inst->e->common.elem_seg_refs);
#endif

#if WASM_ENABLE_THREAD_MGR != 0
    os_mutex_destroy(&module_inst->e->common.exception_lock);
#endif
    wasm_runtime_free(module_inst);
}

WASMFunctionInstance *
wasm_lookup_function(const WASMModuleInstance *module_inst, const char *name)
{
    WASMExportFuncInstance key = { .name = (char *)name };
    WASMExportFuncInstance *export_func_inst;

    if (!module_inst->export_functions)
        return NULL;

    export_func_inst = bsearch(
        &key, module_inst->export_functions, module_inst->export_func_count,
        sizeof(WASMExportFuncInstance), cmp_export_func_inst);

    if (!export_func_inst)
        return NULL;

    return export_func_inst->function;
}

WASMMemoryInstance *
wasm_lookup_memory(const WASMModuleInstance *module_inst, const char *name)
{
#if WASM_ENABLE_MULTI_MEMORY != 0
    uint32 i;
    for (i = 0; i < module_inst->export_memory_count; i++)
        if (!strcmp(module_inst->export_memories[i].name, name))
            return module_inst->export_memories[i].memory;
    return NULL;
#else
    (void)module_inst->export_memories;
    if (!module_inst->memories)
        return NULL;
    return module_inst->memories[0];
#endif
}

#if WASM_ENABLE_MULTI_MODULE != 0
WASMGlobalInstance *
wasm_lookup_global(const WASMModuleInstance *module_inst, const char *name)
{
    uint32 i;
    for (i = 0; i < module_inst->export_global_count; i++)
        if (!strcmp(module_inst->export_globals[i].name, name))
            return module_inst->export_globals[i].global;
    return NULL;
}

WASMTableInstance *
wasm_lookup_table(const WASMModuleInstance *module_inst, const char *name)
{
    const WASMExport *export =
        loader_find_export((WASMModuleCommon *)module_inst->module, "", name,
                           EXPORT_KIND_TABLE, NULL, 0);

    return export ? module_inst->tables[export->index] : NULL;
}

#if WASM_ENABLE_TAGS != 0
WASMTagInstance *
wasm_lookup_tag(const WASMModuleInstance *module_inst, const char *name,
                const char *signature)
{
    uint32 i;
    for (i = 0; i < module_inst->e->export_tag_count; i++)
        if (!strcmp(module_inst->e->export_tags[i].name, name))
            return module_inst->e->export_tags[i].tag;
    (void)signature;
    return NULL;
}
#endif

#endif

#ifdef OS_ENABLE_HW_BOUND_CHECK
static void
call_wasm_with_hw_bound_check(WASMModuleInstance *module_inst,
                              WASMExecEnv *exec_env,
                              WASMFunctionInstance *function, unsigned argc,
                              uint32 argv[])
{
    WASMExecEnv *exec_env_tls = wasm_runtime_get_exec_env_tls();
    WASMJmpBuf jmpbuf_node = { 0 }, *jmpbuf_node_pop;
    WASMRuntimeFrame *prev_frame = wasm_exec_env_get_cur_frame(exec_env);
    uint8 *prev_top = exec_env->wasm_stack.top;
#if WASM_ENABLE_MULTI_MODULE != 0
    uintptr_t prev_aux_stack_boundary = exec_env->aux_stack_boundary;
    uintptr_t prev_aux_stack_bottom = exec_env->aux_stack_bottom;
#endif
    bool ret = true;

    if (!exec_env_tls) {
        if (!os_thread_signal_inited()) {
            wasm_set_exception(module_inst, "thread signal env not inited");
            return;
        }

        /* Set thread handle and stack boundary if they haven't been set */
        wasm_exec_env_set_thread_info(exec_env);

        wasm_runtime_set_exec_env_tls(exec_env);
    }
    else {
        if (exec_env_tls != exec_env) {
            wasm_set_exception(module_inst, "invalid exec env");
            return;
        }
    }

    /* Check native stack overflow firstly to ensure we have enough
       native stack to run the following codes before actually calling
       the aot function in invokeNative function. */
    if (!wasm_runtime_detect_native_stack_overflow(exec_env)) {
        wasm_runtime_set_exec_env_tls(NULL);
        return;
    }

    wasm_exec_env_push_jmpbuf(exec_env, &jmpbuf_node);

    if (os_setjmp(jmpbuf_node.jmpbuf) == 0) {
        wasm_interp_call_wasm(module_inst, exec_env, function, argc, argv);
    }
    else {
        /* Exception has been set in signal handler before calling longjmp */
        ret = false;
    }

    /* Note: can't check wasm_get_exception(module_inst) here, there may be
     * exception which is not caught by hardware (e.g. uninitialized elements),
     * then the stack-frame is already freed inside wasm_interp_call_wasm */
    if (!ret) {
#if WASM_ENABLE_MULTI_MODULE != 0
        WASMModuleInstance *cur_inst =
            (WASMModuleInstance *)exec_env->module_inst;

        /* The jump may have left calls between modules: do what
           wasm_interp_call_func_import does when it returns */
        exec_env->aux_stack_boundary = prev_aux_stack_boundary;
        exec_env->aux_stack_bottom = prev_aux_stack_bottom;
        if (cur_inst != module_inst) {
            wasm_exec_env_restore_module_inst(
                exec_env, (WASMModuleInstanceCommon *)module_inst);
            wasm_set_exception_local(cur_inst, NULL);
        }
#endif
#if WASM_ENABLE_DUMP_CALL_STACK != 0
        wasm_interp_report_failed_call(exec_env);
#endif
        /* Restore operand frames */
        wasm_exec_env_set_cur_frame(exec_env, prev_frame);
        exec_env->wasm_stack.top = prev_top;
    }

    jmpbuf_node_pop = wasm_exec_env_pop_jmpbuf(exec_env);
    bh_assert(&jmpbuf_node == jmpbuf_node_pop);
    if (!exec_env->jmpbuf_stack_top) {
        wasm_runtime_set_exec_env_tls(NULL);
    }
    if (!ret) {
        os_sigreturn();
        os_signal_unmask();
    }
    (void)jmpbuf_node_pop;
}
#define call_wasm_checked call_wasm_with_hw_bound_check
#else
#define call_wasm_checked wasm_interp_call_wasm
#endif

/* Every call from the host into wasm code comes here */
static void
interp_call_wasm(WASMModuleInstance *module_inst, WASMExecEnv *exec_env,
                 WASMFunctionInstance *function, unsigned argc, uint32 argv[])
{
#if WASM_ENABLE_GC != 0
    WASMModuleInstanceCommon *paused = wasm_runtime_pause_borrowed_gc_heap(
        exec_env, (WASMModuleInstanceCommon *)module_inst);
#endif

#if WASM_ENABLE_EXCE_HANDLING != 0
    WASMSavedException saved;
    bool held = exec_env->exception_tag != NULL;

    if (held)
        wasm_save_held_exception(exec_env, &saved);
#endif

    call_wasm_checked(module_inst, exec_env, function, argc, argv);
#if WASM_ENABLE_EXCE_HANDLING != 0
    if (held)
        wasm_restore_held_exception(module_inst, exec_env, &saved);
#endif
#if WASM_ENABLE_GC != 0
    wasm_runtime_resume_borrowed_gc_heap(paused);
#endif
}

bool
wasm_call_function(WASMExecEnv *exec_env, WASMFunctionInstance *function,
                   unsigned argc, uint32 argv[])
{
    WASMModuleInstance *module_inst =
        (WASMModuleInstance *)exec_env->module_inst;

#ifndef OS_ENABLE_HW_BOUND_CHECK
    /* Set thread handle and stack boundary */
    wasm_exec_env_set_thread_info(exec_env);
#else
    /* Set thread info in call_wasm_with_hw_bound_check when
       hw bound check is enabled */
#endif

    /* Set exec env, so it can be later retrieved from instance */
    module_inst->cur_exec_env = exec_env;

    interp_call_wasm(module_inst, exec_env, function, argc, argv);
    return !wasm_copy_exception(module_inst, NULL);
}

#if WASM_ENABLE_PERF_PROFILING != 0 || WASM_ENABLE_DUMP_CALL_STACK != 0
/* look for the function name */
static char *
get_func_name_from_index(const WASMModuleInstance *inst, uint32 func_index)
{
    char *func_name = NULL;
    WASMFunctionInstance *func_inst = inst->e->functions + func_index;

    if (func_inst->is_import_func) {
        func_name = func_inst->u.func_import->field_name;
    }
    else {
#if WASM_ENABLE_CUSTOM_NAME_SECTION != 0
        func_name = func_inst->u.func->field_name;
#endif
        /* if custom name section is not generated,
            search symbols from export table */
        if (!func_name) {
            unsigned j;
            for (j = 0; j < inst->export_func_count; j++) {
                WASMExportFuncInstance *export_func =
                    inst->export_functions + j;
                if (export_func->function == func_inst) {
                    func_name = export_func->name;
                    break;
                }
            }
        }
    }

    return func_name;
}
#endif /*WASM_ENABLE_PERF_PROFILING != 0 || WASM_ENABLE_DUMP_CALL_STACK != 0*/

#if WASM_ENABLE_PERF_PROFILING != 0
void
wasm_dump_perf_profiling(const WASMModuleInstance *module_inst)
{
    WASMFunctionInstance *func_inst;
    char *func_name;
    uint32 i;

    os_printf("Performance profiler data:\n");
    for (i = 0; i < module_inst->e->function_count; i++) {
        func_inst = module_inst->e->functions + i;

        if (func_inst->total_exec_cnt == 0)
            continue;

        func_name = get_func_name_from_index(module_inst, i);
        if (func_name)
            os_printf(
                "  func %s, execution time: %.3f ms, execution count: %" PRIu32
                " times, children execution time: %.3f ms\n",
                func_name, func_inst->total_exec_time / 1000.0,
                func_inst->total_exec_cnt,
                func_inst->children_exec_time / 1000.0);
        else
            os_printf("  func %" PRIu32
                      ", execution time: %.3f ms, execution count: %" PRIu32
                      " times, children execution time: %.3f ms\n",
                      i, func_inst->total_exec_time / 1000.0,
                      func_inst->total_exec_cnt,
                      func_inst->children_exec_time / 1000.0);
    }
}

double
wasm_summarize_wasm_execute_time(const WASMModuleInstance *inst)
{
    double ret = 0;

    unsigned i;
    for (i = 0; i < inst->e->function_count; i++) {
        WASMFunctionInstance *func = inst->e->functions + i;
        ret += (func->total_exec_time - func->children_exec_time) / 1000.0;
    }

    return ret;
}

double
wasm_get_wasm_func_exec_time(const WASMModuleInstance *inst,
                             const char *func_name)
{
    unsigned i;
    for (i = 0; i < inst->e->function_count; i++) {
        char *name_in_wasm = get_func_name_from_index(inst, i);
        if (name_in_wasm && strcmp(name_in_wasm, func_name) == 0) {
            WASMFunctionInstance *func = inst->e->functions + i;
            return (func->total_exec_time - func->children_exec_time) / 1000.0;
        }
    }

    return -1.0;
}
#endif /*WASM_ENABLE_PERF_PROFILING != 0*/

uint64
wasm_module_malloc_internal(WASMModuleInstance *module_inst,
                            WASMExecEnv *exec_env, uint64 size,
                            void **p_native_addr)
{
    WASMMemoryInstance *memory = wasm_get_default_memory(module_inst);
    uint8 *addr = NULL;
    uint64 offset = 0;

    /* TODO: Memory64 size check based on memory idx type */
    bh_assert(size <= UINT32_MAX);

    if (!memory) {
        wasm_set_exception(module_inst, "uninitialized memory");
        return 0;
    }

    if (memory->heap_handle) {
        addr = mem_allocator_malloc(memory->heap_handle, (uint32)size);
    }
    else if (module_inst->e->malloc_function && module_inst->e->free_function) {
        if (!execute_malloc_function(
                module_inst, exec_env, module_inst->e->malloc_function,
                module_inst->e->retain_function, size, &offset)) {
            return 0;
        }

        if (!offset) {
            LOG_WARNING("warning: allocate %" PRIu64 " bytes memory failed",
                        size);
            wasm_set_exception_with_id(module_inst, EXCE_OUT_OF_MEMORY);
            return 0;
        }

        /* If we use app's malloc function,
           the default memory may be changed while memory growing */
        memory = wasm_get_default_memory(module_inst);
        if (offset > memory->memory_data_size
            || size > memory->memory_data_size - offset) {
            LOG_ERROR("error: malloc returned offset %" PRIu64
                      " out of linear memory of size %" PRIu64,
                      offset, memory->memory_data_size);
            wasm_set_exception_with_id(module_inst, EXCE_OUT_OF_MEMORY);
            return 0;
        }
        addr = memory->memory_data + offset;
    }

    if (!addr) {
        if (memory->heap_handle
            && mem_allocator_is_heap_corrupted(memory->heap_handle)) {
            wasm_runtime_show_app_heap_corrupted_prompt();
            wasm_set_exception(module_inst, "app heap corrupted");
        }
        else {
            LOG_WARNING("warning: allocate %" PRIu64 " bytes memory failed",
                        size);
        }
        return 0;
    }
    if (p_native_addr)
        *p_native_addr = addr;

    return (uint64)(addr - memory->memory_data);
}

uint64
wasm_module_realloc_internal(WASMModuleInstance *module_inst,
                             WASMExecEnv *exec_env, uint64 ptr, uint64 size,
                             void **p_native_addr)
{
    WASMMemoryInstance *memory = wasm_get_default_memory(module_inst);
    uint8 *addr = NULL;

    /* TODO: Memory64 ptr and size check based on memory idx type */
    bh_assert(ptr <= UINT32_MAX);
    bh_assert(size <= UINT32_MAX);

    if (!memory) {
        wasm_set_exception(module_inst, "uninitialized memory");
        return 0;
    }

    if (memory->heap_handle) {
        addr = ptr ? memory->memory_data + (uint32)ptr : NULL;

        /* Only realloc a block that lives in the app heap: the guest may
           pass an arbitrary offset, and the heap may have moved on grow */
        if (addr) {
            uint8 *heap_data, *heap_data_end;

            SHARED_MEMORY_LOCK(memory);
            heap_data = memory->heap_data;
            heap_data_end = memory->heap_data_end;
            SHARED_MEMORY_UNLOCK(memory);

            if (!(heap_data <= addr && addr < heap_data_end))
                return 0;
        }

        addr = mem_allocator_realloc(memory->heap_handle, addr, (uint32)size);
    }

    /* Only support realloc in the app heap */
    (void)exec_env;

    if (!addr) {
        if (memory->heap_handle
            && mem_allocator_is_heap_corrupted(memory->heap_handle)) {
            wasm_set_exception(module_inst, "app heap corrupted");
        }
        else {
            wasm_set_exception(module_inst, "out of memory");
        }
        return 0;
    }
    if (p_native_addr)
        *p_native_addr = addr;

    return (uint64)(addr - memory->memory_data);
}

void
wasm_module_free_internal(WASMModuleInstance *module_inst,
                          WASMExecEnv *exec_env, uint64 ptr)
{
    WASMMemoryInstance *memory = wasm_get_default_memory(module_inst);

    /* TODO: Memory64 ptr and size check based on memory idx type */
    bh_assert(ptr <= UINT32_MAX);

    if (!memory) {
        return;
    }

    if (ptr) {
        uint8 *addr = memory->memory_data + (uint32)ptr;
        uint8 *memory_data_end;

        /* memory->memory_data_end may be changed in memory grow */
        SHARED_MEMORY_LOCK(memory);
        memory_data_end = memory->memory_data_end;
        SHARED_MEMORY_UNLOCK(memory);

        if (memory->heap_handle && memory->heap_data <= addr
            && addr < memory->heap_data_end) {
            mem_allocator_free(memory->heap_handle, addr);
        }
        else if (module_inst->e->malloc_function
                 && module_inst->e->free_function && memory->memory_data <= addr
                 && addr < memory_data_end) {
            execute_free_function(module_inst, exec_env,
                                  module_inst->e->free_function, ptr);
        }
    }
}

uint64
wasm_module_malloc(WASMModuleInstance *module_inst, uint64 size,
                   void **p_native_addr)
{
    return wasm_module_malloc_internal(module_inst, NULL, size, p_native_addr);
}

uint64
wasm_module_realloc(WASMModuleInstance *module_inst, uint64 ptr, uint64 size,
                    void **p_native_addr)
{
    return wasm_module_realloc_internal(module_inst, NULL, ptr, size,
                                        p_native_addr);
}

void
wasm_module_free(WASMModuleInstance *module_inst, uint64 ptr)
{
    wasm_module_free_internal(module_inst, NULL, ptr);
}

uint64
wasm_module_dup_data(WASMModuleInstance *module_inst, const char *src,
                     uint64 size)
{
    char *buffer;
    uint64 buffer_offset;

    /* TODO: Memory64 size check based on memory idx type */
    bh_assert(size <= UINT32_MAX);

    buffer_offset = wasm_module_malloc(module_inst, size, (void **)&buffer);

    if (buffer_offset != 0) {
        buffer = wasm_runtime_addr_app_to_native(
            (WASMModuleInstanceCommon *)module_inst, buffer_offset);
        bh_memcpy_s(buffer, (uint32)size, src, (uint32)size);
    }
    return buffer_offset;
}

#if WASM_ENABLE_REF_TYPES != 0 || WASM_ENABLE_GC != 0
bool
wasm_enlarge_table(WASMModuleInstance *module_inst, uint32 table_idx,
                   uint32 inc_size, table_elem_type_t init_val)
{
    uint32 total_size, i;
    table_elem_type_t *new_table_data_start;
    WASMTableInstance *table_inst;

    if (!inc_size) {
        return true;
    }

    bh_assert(table_idx < module_inst->table_count);
    table_inst = wasm_get_table_inst(module_inst, table_idx);
    if (!table_inst) {
        return false;
    }

    if (inc_size > UINT32_MAX - table_inst->cur_size) {
        return false;
    }

    total_size = table_inst->cur_size + inc_size;
    if (total_size > table_inst->max_size) {
        return false;
    }

    /* fill in */
    new_table_data_start = table_inst->elems + table_inst->cur_size;
    for (i = 0; i < inc_size; ++i) {
        new_table_data_start[i] = init_val;
    }

    table_inst->cur_size = total_size;
    return true;
}
#endif /* end of WASM_ENABLE_REF_TYPES != 0 || WASM_ENABLE_GC != 0 */

static bool
call_indirect(WASMExecEnv *exec_env, uint32 tbl_idx, uint32 tbl_elem_idx,
              uint32 argc, uint32 argv[], bool check_type_idx, uint32 type_idx)
{
    WASMModuleInstance *module_inst = NULL;
    WASMTableInstance *table_inst = NULL;
    table_elem_type_t tbl_elem_val = NULL_REF;
    uint32 func_idx = 0;
    WASMFunctionInstance *func_inst = NULL;
#if WASM_ENABLE_MULTI_MODULE != 0
    WASMFunctionInstance linked_func;
#endif

    module_inst = (WASMModuleInstance *)exec_env->module_inst;
    bh_assert(module_inst);

    table_inst = module_inst->tables[tbl_idx];
    if (!table_inst) {
        wasm_set_exception(module_inst, "unknown table");
        goto got_exception;
    }

    if (tbl_elem_idx >= table_inst->cur_size) {
        wasm_set_exception(module_inst, "undefined element");
        goto got_exception;
    }

    tbl_elem_val = ((table_elem_type_t *)table_inst->elems)[tbl_elem_idx];
    if (is_table_elem_null(tbl_elem_val)) {
        wasm_set_exception(module_inst, "uninitialized element");
        goto got_exception;
    }

#if WASM_ENABLE_GC == 0
    func_idx = wasm_func_ref_to_idx(module_inst, (uint32)tbl_elem_val);
#else
    /* the table may hold i31ref/anyref/..., check before dereferencing */
    if (!wasm_obj_is_func_obj((WASMObjectRef)tbl_elem_val)) {
        wasm_set_exception(module_inst, "indirect call type mismatch");
        goto got_exception;
    }
    func_idx =
        wasm_func_obj_get_func_idx_bound((WASMFuncObjectRef)tbl_elem_val);
#endif

#if WASM_ENABLE_MULTI_MODULE != 0
    if (wasm_table_elem_is_of_other_inst(module_inst, tbl_elem_val)) {
        /* only the fast JIT checks it, and it has no multi-module */
        bh_assert(!check_type_idx);
        if (!(func_inst = wasm_link_table_elem(module_inst, tbl_elem_val, NULL,
                                               &linked_func)))
            goto got_exception;
        interp_call_wasm(module_inst, exec_env, func_inst, argc, argv);
        return !wasm_copy_exception(module_inst, NULL);
    }
#endif

    /**
     * we insist to call functions owned by the module itself
     **/
    if (func_idx >= module_inst->e->function_count) {
        wasm_set_exception(module_inst, "unknown function");
        goto got_exception;
    }

    func_inst = module_inst->e->functions + func_idx;

    if (check_type_idx) {
        WASMType *cur_type = module_inst->module->types[type_idx];
        WASMType *cur_func_type;

        if (func_inst->is_import_func)
            cur_func_type = (WASMType *)func_inst->u.func_import->func_type;
        else
            cur_func_type = (WASMType *)func_inst->u.func->func_type;

        if (cur_type != cur_func_type) {
            wasm_set_exception(module_inst, "indirect call type mismatch");
            goto got_exception;
        }
    }

    interp_call_wasm(module_inst, exec_env, func_inst, argc, argv);

    return !wasm_copy_exception(module_inst, NULL);

got_exception:
    return false;
}

bool
wasm_call_indirect(WASMExecEnv *exec_env, uint32 tbl_idx, uint32 elem_idx,
                   uint32 argc, uint32 argv[])
{
    return call_indirect(exec_env, tbl_idx, elem_idx, argc, argv, false, 0);
}

#if WASM_ENABLE_THREAD_MGR != 0
bool
wasm_set_aux_stack(WASMExecEnv *exec_env, uint64 start_offset, uint32 size)
{
    WASMModuleInstance *module_inst =
        (WASMModuleInstance *)exec_env->module_inst;
    uint32 stack_top_idx = module_inst->module->aux_stack_top_global_index;

#if WASM_ENABLE_HEAP_AUX_STACK_ALLOCATION == 0
    /* Check the aux stack space */
    uint64 data_end = module_inst->module->aux_data_end;
    uint64 stack_bottom = module_inst->module->aux_stack_bottom;
    bool is_stack_before_data = stack_bottom < data_end ? true : false;
    if ((is_stack_before_data && (size > start_offset))
        || ((!is_stack_before_data) && (start_offset - data_end < size)))
        return false;
#endif

    if (stack_top_idx != (uint32)-1) {
        /* The aux stack top is a wasm global,
            set the initial value for the global */
        uint8 *global_addr =
            module_inst->global_data
            + module_inst->e->globals[stack_top_idx].data_offset;
        *(int32 *)global_addr = (uint32)start_offset;
        /* The aux stack boundary is a constant value,
            set the value to exec_env */
        exec_env->aux_stack_boundary = (uintptr_t)start_offset - size;
        exec_env->aux_stack_bottom = (uintptr_t)start_offset;
        return true;
    }

    return false;
}

bool
wasm_get_aux_stack(WASMExecEnv *exec_env, uint64 *start_offset, uint32 *size)
{
    WASMModuleInstance *module_inst =
        (WASMModuleInstance *)exec_env->module_inst;

    /* The aux stack information is resolved in loader
        and store in module */
    uint64 stack_bottom = module_inst->module->aux_stack_bottom;
    uint32 total_aux_stack_size = module_inst->module->aux_stack_size;

    if (stack_bottom != 0 && total_aux_stack_size != 0) {
        if (start_offset)
            *start_offset = stack_bottom;
        if (size)
            *size = total_aux_stack_size;
        return true;
    }
    return false;
}
#endif

#if (WASM_ENABLE_MEMORY_PROFILING != 0) || (WASM_ENABLE_MEMORY_TRACING != 0)
void
wasm_get_module_mem_consumption(const WASMModule *module,
                                WASMModuleMemConsumption *mem_conspn)
{
    uint32 i, size;

    memset(mem_conspn, 0, sizeof(*mem_conspn));

    mem_conspn->module_struct_size = sizeof(WASMModule);

    mem_conspn->types_size = sizeof(WASMFuncType *) * module->type_count;
    for (i = 0; i < module->type_count; i++) {
        WASMFuncType *type = module->types[i];
        size = offsetof(WASMFuncType, types)
               + sizeof(uint8) * (type->param_count + type->result_count);
        mem_conspn->types_size += size;
    }

    mem_conspn->imports_size = sizeof(WASMImport) * module->import_count;

    mem_conspn->functions_size =
        sizeof(WASMFunction *) * module->function_count;
    for (i = 0; i < module->function_count; i++) {
        WASMFunction *func = module->functions[i];
        WASMFuncType *type = func->func_type;
        size = sizeof(WASMFunction) + func->local_count
               + sizeof(uint16) * (type->param_count + func->local_count);
#if WASM_ENABLE_FAST_INTERP != 0
        size +=
            func->code_compiled_size + sizeof(uint32) * func->const_cell_num;
#endif
        mem_conspn->functions_size += size;
    }

    mem_conspn->tables_size = sizeof(WASMTable) * module->table_count;
    mem_conspn->memories_size = sizeof(WASMMemory) * module->memory_count;
    mem_conspn->globals_size = sizeof(WASMGlobal) * module->global_count;
    mem_conspn->exports_size = sizeof(WASMExport) * module->export_count;

    mem_conspn->table_segs_size =
        sizeof(WASMTableSeg) * module->table_seg_count;
    for (i = 0; i < module->table_seg_count; i++) {
        WASMTableSeg *table_seg = &module->table_segments[i];
        mem_conspn->tables_size +=
            sizeof(InitializerExpression *) * table_seg->value_count;
    }

    mem_conspn->data_segs_size = sizeof(WASMDataSeg *) * module->data_seg_count;
    for (i = 0; i < module->data_seg_count; i++) {
        mem_conspn->data_segs_size += sizeof(WASMDataSeg);
    }

    if (module->const_str_list) {
        StringNode *node = module->const_str_list, *node_next;
        while (node) {
            node_next = node->next;
            mem_conspn->const_strs_size +=
                sizeof(StringNode) + strlen(node->str) + 1;
            node = node_next;
        }
    }

#if WASM_ENABLE_LOAD_CUSTOM_SECTION != 0
    {
        WASMCustomSection *section = module->custom_section_list;
        while (section) {
            mem_conspn->custom_sections_size +=
                sizeof(WASMCustomSection) + section->content_len;
            section = section->next;
        }
    }
#endif

    mem_conspn->total_size += mem_conspn->module_struct_size;
    mem_conspn->total_size += mem_conspn->types_size;
    mem_conspn->total_size += mem_conspn->imports_size;
    mem_conspn->total_size += mem_conspn->functions_size;
    mem_conspn->total_size += mem_conspn->tables_size;
    mem_conspn->total_size += mem_conspn->memories_size;
    mem_conspn->total_size += mem_conspn->globals_size;
    mem_conspn->total_size += mem_conspn->exports_size;
    mem_conspn->total_size += mem_conspn->table_segs_size;
    mem_conspn->total_size += mem_conspn->data_segs_size;
    mem_conspn->total_size += mem_conspn->const_strs_size;
#if WASM_ENABLE_LOAD_CUSTOM_SECTION != 0
    mem_conspn->total_size += mem_conspn->custom_sections_size;
#endif
}

void
wasm_get_module_inst_mem_consumption(const WASMModuleInstance *module_inst,
                                     WASMModuleInstMemConsumption *mem_conspn)
{
    uint32 i;
    uint64 size;

    memset(mem_conspn, 0, sizeof(*mem_conspn));

    mem_conspn->module_inst_struct_size = (uint8 *)module_inst->e
                                          - (uint8 *)module_inst
                                          + sizeof(WASMModuleInstanceExtra);

    mem_conspn->memories_size =
        sizeof(WASMMemoryInstance *) * module_inst->memory_count;
    for (i = 0; i < module_inst->memory_count; i++) {
        WASMMemoryInstance *memory = module_inst->memories[i];
        size = (uint64)memory->num_bytes_per_page * memory->cur_page_count;
        mem_conspn->memories_size += size;
        mem_conspn->app_heap_size += memory->heap_data_end - memory->heap_data;
        /* size of app heap structure */
        mem_conspn->memories_size += mem_allocator_get_heap_struct_size();
        /* Module instance structures have been appended into the end of
           module instance */
    }

    mem_conspn->tables_size =
        sizeof(WASMTableInstance *) * module_inst->table_count;
    /* Table instance structures and table elements have been appended into
       the end of module instance */

    mem_conspn->functions_size =
        sizeof(WASMFunctionInstance) * module_inst->e->function_count;

    mem_conspn->globals_size =
        sizeof(WASMGlobalInstance) * module_inst->e->global_count;
    /* Global data has been appended into the end of module instance */

    mem_conspn->exports_size =
        sizeof(WASMExportFuncInstance) * module_inst->export_func_count;

    mem_conspn->total_size += mem_conspn->module_inst_struct_size;
    mem_conspn->total_size += mem_conspn->memories_size;
    mem_conspn->total_size += mem_conspn->functions_size;
    mem_conspn->total_size += mem_conspn->tables_size;
    mem_conspn->total_size += mem_conspn->globals_size;
    mem_conspn->total_size += mem_conspn->exports_size;
}
#endif /* end of (WASM_ENABLE_MEMORY_PROFILING != 0) \
                 || (WASM_ENABLE_MEMORY_TRACING != 0) */

#if WASM_ENABLE_COPY_CALL_STACK != 0
uint32
wasm_interp_copy_callstack(WASMExecEnv *exec_env, WASMCApiFrame *buffer,
                           uint32 length, uint32 skip_n, char *error_buf,
                           uint32_t error_buf_size)
{
    /*
     * Note for devs: please refrain from such modifications inside of
     * wasm_interp_copy_callstack
     * - any allocations/freeing memory
     * - dereferencing any pointers other than: exec_env, exec_env->module_inst,
     * exec_env->module_inst->module, pointers between stack's bottom and
     * top_boundary, and with multi-module the functions of the frames, for
     * their instances. For more details check wasm_copy_callstack in
     * wasm_export.h
     */
    WASMModuleInstance *module_inst =
        (WASMModuleInstance *)wasm_exec_env_get_module_inst(exec_env);
    WASMInterpFrame *cur_frame = wasm_exec_env_get_cur_frame(exec_env);
    uint8 *top_boundary = exec_env->wasm_stack.top_boundary;
    uint8 *bottom = exec_env->wasm_stack.bottom;
    uint32 count = 0;

    WASMCApiFrame record_frame;
    while (cur_frame && (uint8_t *)cur_frame >= bottom
           && (uint8_t *)cur_frame + sizeof(WASMInterpFrame) <= top_boundary
           && count < (skip_n + length)) {
        if (!cur_frame->function) {
            cur_frame = cur_frame->prev_frame;
            continue;
        }
        if (count < skip_n) {
            ++count;
            cur_frame = cur_frame->prev_frame;
            continue;
        }
#if WASM_ENABLE_MULTI_MODULE != 0
        // It's set before the frame is linked, and lives as long as the
        // instance
        module_inst = cur_frame->function->module_inst;
#endif
        record_frame.instance = module_inst;
        record_frame.module_offset = 0;
        // It's safe to dereference module_inst->e because "e" is asigned only
        // once in wasm_instantiate
        record_frame.func_index =
            (uint32)(cur_frame->function - module_inst->e->functions);
        buffer[count - skip_n] = record_frame;
        cur_frame = cur_frame->prev_frame;
        ++count;
    }
    return count >= skip_n ? count - skip_n : 0;
}
#endif // WASM_ENABLE_COPY_CALL_STACK

#if WASM_ENABLE_DUMP_CALL_STACK != 0
bool
wasm_interp_create_call_stack(struct WASMExecEnv *exec_env)
{
    WASMModuleInstance *module_inst =
        (WASMModuleInstance *)wasm_exec_env_get_module_inst(exec_env);
    WASMInterpFrame *first_frame,
        *cur_frame = wasm_exec_env_get_cur_frame(exec_env);
    uint32 n = 0;

    /* count frames includes a function */
    first_frame = cur_frame;
    while (cur_frame) {
        if (cur_frame->function) {
            n++;
        }
        cur_frame = cur_frame->prev_frame;
    }

    /* release previous stack frames and create new ones */
    destroy_c_api_frames(module_inst->frames);
    if (!bh_vector_init(module_inst->frames, n, sizeof(WASMCApiFrame), false)) {
        return false;
    }

    cur_frame = first_frame;
    n = 0;

    while (cur_frame) {
        WASMCApiFrame frame = { 0 };
        WASMFunctionInstance *func_inst = cur_frame->function;
        /* the instance the function is in */
        WASMModuleInstance *frame_inst = module_inst;
        const char *func_name = NULL;
        const uint8 *func_code_base = NULL;
        uint32 max_local_cell_num, max_stack_cell_num;
        uint32 all_cell_num, lp_size;
        bool is_wasm_func;

        if (!func_inst) {
            cur_frame = cur_frame->prev_frame;
            continue;
        }
#if WASM_ENABLE_MULTI_MODULE != 0
        frame_inst = func_inst->module_inst;
#endif

        /* place holder, will overwrite it in wasm_c_api */
        frame.instance = module_inst;
        frame.module_offset = 0;
        frame.func_index = (uint32)(func_inst - frame_inst->e->functions);

        func_code_base = wasm_get_func_code(func_inst);
        if (!cur_frame->ip || !func_code_base) {
            frame.func_offset = 0;
        }
        else {
#if WASM_ENABLE_FAST_INTERP == 0
            frame.func_offset =
                (uint32)(cur_frame->ip - frame_inst->module->load_addr);
#else
            frame.func_offset = (uint32)(cur_frame->ip - func_code_base);
#endif
        }

        func_name = get_func_name_from_index(frame_inst, frame.func_index);
        frame.func_name_wp = func_name;
        is_wasm_func = !func_inst->is_import_func;

        if (is_wasm_func) {
            const WASMFunction *func = func_inst->u.func;

            max_local_cell_num = func->param_cell_num + func->local_cell_num;
            max_stack_cell_num = func->max_stack_cell_num;
            /* the cells from lp on: a frame of the fast interpreter has
               its constants before lp */
            all_cell_num = max_local_cell_num + max_stack_cell_num;
        }
        else {
            max_local_cell_num = wasm_native_frame_cell_num(func_inst);
            max_stack_cell_num = 0;
            all_cell_num = max_local_cell_num + max_stack_cell_num;
        }

#if WASM_ENABLE_GC == 0
        lp_size = all_cell_num * 4;
#else
        /* a wasm function's frame points at the marks of its function, a
           native one's has them after its cells */
        if (is_wasm_func)
            lp_size = all_cell_num * 4;
        else
            lp_size = align_uint(all_cell_num * 5, 4);
#endif
        if (lp_size > 0) {
            if (!(frame.lp = wasm_runtime_malloc(lp_size))) {
                destroy_c_api_frames(module_inst->frames);
                return false;
            }
            bh_memcpy_s(frame.lp, lp_size, cur_frame->lp, lp_size);

#if WASM_ENABLE_GC != 0
#if WASM_ENABLE_FAST_INTERP == 0
            frame.sp = frame.lp + (cur_frame->sp - cur_frame->lp);
#else
            /* for fast-interp, let frame sp point to the end of the frame */
            frame.sp = frame.lp + all_cell_num;
#endif
            if (is_wasm_func)
                frame.frame_ref = wasm_interp_get_frame_ref(cur_frame);
            else
                frame.frame_ref = (uint8 *)frame.lp
                                  + (wasm_interp_get_frame_ref(cur_frame)
                                     - (uint8 *)cur_frame->lp);
#endif
        }

        if (!bh_vector_append(module_inst->frames, &frame)) {
            if (frame.lp)
                wasm_runtime_free(frame.lp);
            destroy_c_api_frames(module_inst->frames);
            return false;
        }

        cur_frame = cur_frame->prev_frame;
        n++;
    }

    return true;
}

#define PRINT_OR_DUMP()                                                   \
    do {                                                                  \
        total_len +=                                                      \
            wasm_runtime_dump_line_buf_impl(line_buf, print, &buf, &len); \
        if ((!print) && buf && (len == 0)) {                              \
            exception_unlock(module_inst);                                \
            return total_len;                                             \
        }                                                                 \
    } while (0)

uint32
wasm_interp_dump_call_stack(struct WASMExecEnv *exec_env, bool print, char *buf,
                            uint32 len)
{
    WASMModuleInstance *module_inst =
        (WASMModuleInstance *)wasm_exec_env_get_module_inst(exec_env);
    uint32 n = 0, total_len = 0, total_frames;
    /* reserve 256 bytes for line buffer, any line longer than 256 bytes
     * will be truncated */
    char line_buf[256];

    if (!module_inst->frames) {
        return 0;
    }

    total_frames = (uint32)bh_vector_size(module_inst->frames);
    if (total_frames == 0) {
        return 0;
    }

    exception_lock(module_inst);
    snprintf(line_buf, sizeof(line_buf), "\n");
    PRINT_OR_DUMP();

    while (n < total_frames) {
        WASMCApiFrame frame = { 0 };
        uint32 line_length, i;

        if (!bh_vector_get(module_inst->frames, n, &frame)) {
            exception_unlock(module_inst);
            return 0;
        }

        {
            /* function name not exported, print number instead */
            if (frame.func_name_wp == NULL) {
                line_length =
                    snprintf(line_buf, sizeof(line_buf),
                             "#%02" PRIu32 ": 0x%04x - $f%" PRIu32 "\n", n,
                             frame.func_offset, frame.func_index);
            }
            else {
                line_length = snprintf(line_buf, sizeof(line_buf),
                                       "#%02" PRIu32 ": 0x%04x - %s\n", n,
                                       frame.func_offset, frame.func_name_wp);
            }
        }

        if (line_length >= sizeof(line_buf)) {
            uint32 line_buffer_len = sizeof(line_buf);
            /* If line too long, ensure the last character is '\n' */
            for (i = line_buffer_len - 5; i < line_buffer_len - 2; i++) {
                line_buf[i] = '.';
            }
            line_buf[line_buffer_len - 2] = '\n';
        }

        PRINT_OR_DUMP();

        n++;
    }
    snprintf(line_buf, sizeof(line_buf), "\n");
    PRINT_OR_DUMP();
    exception_unlock(module_inst);

    return total_len + 1;
}

static wasm_failed_call_callback_t failed_call_callback = NULL;

void
wasm_runtime_set_failed_call_callback(wasm_failed_call_callback_t callback)
{
    failed_call_callback = callback;
}

bool
wasm_interp_has_failed_call_callback(void)
{
    return failed_call_callback != NULL;
}

void
wasm_interp_report_failed_call(struct WASMExecEnv *exec_env)
{
    if (failed_call_callback) {
        failed_call_callback(exec_env);
    }
    else if (wasm_interp_create_call_stack(exec_env)) {
        wasm_interp_dump_call_stack(exec_env, true, NULL, 0);
    }
}
#endif /* end of WASM_ENABLE_DUMP_CALL_STACK */

#if WASM_ENABLE_GC != 0
bool
wasm_array_init_data(WASMModuleInstance *module_inst, uint32 seg_index,
                     uint32 array_offset, uint32 data_seg_offset,
                     WASMArrayObjectRef array_obj, uint32 elem_size, uint32 len)
{
    uint8 *array_elem_base, *data;
    uint32 seg_len;
    uint64 total_size = (uint64)elem_size * len;

    if (!array_obj) {
        wasm_set_exception(module_inst, "null array reference");
        return false;
    }

    wasm_get_data_seg_view(module_inst, seg_index, &data, &seg_len);

    if (offset_len_out_of_bounds(array_offset, len,
                                 wasm_array_obj_length(array_obj))) {
        wasm_set_exception(module_inst, "out of bounds array access");
        return false;
    }

    /* the segment offset counts bytes, not elements */
    if ((uint64)data_seg_offset + total_size > (uint64)seg_len) {
        wasm_set_exception(module_inst, "out of bounds memory access");
        return false;
    }

    array_elem_base =
        (uint8 *)wasm_array_obj_elem_addr(array_obj, array_offset);
    bh_memcpy_s(array_elem_base, (uint32)total_size, data + data_seg_offset,
                (uint32)total_size);

    return true;
}

bool
wasm_array_init_elem(WASMModuleInstance *module_inst, uint32 seg_index,
                     uint32 array_offset, uint32 elem_seg_offset,
                     WASMArrayObjectRef array_obj, uint32 len)
{
    WASMObjectRef *seg_refs;
    uint32 seg_len;

    if (!array_obj) {
        wasm_set_exception(module_inst, "null array reference");
        return false;
    }

    wasm_get_elem_seg_view(module_inst, seg_index, &seg_refs, &seg_len);

    if (offset_len_out_of_bounds(array_offset, len,
                                 wasm_array_obj_length(array_obj))) {
        wasm_set_exception(module_inst, "out of bounds array access");
        return false;
    }
    if (offset_len_out_of_bounds(elem_seg_offset, len, seg_len)) {
        wasm_set_exception(module_inst, "out of bounds table access");
        return false;
    }

    wasm_array_obj_set_refs(array_obj, array_offset, seg_refs + elem_seg_offset,
                            len);
    return true;
}
#endif /* end of WASM_ENABLE_GC != 0 */

#if WASM_ENABLE_LIBC_WASI != 0 && WASM_ENABLE_MULTI_MODULE != 0
void
wasm_propagate_wasi_args(WASMModule *module)
{
    if (!module->import_count)
        return;

    bh_assert(&module->import_module_list_head);

    WASMRegisteredModule *node =
        bh_list_first_elem(&module->import_module_list_head);
    while (node) {
        WASIArguments *wasi_args_impt_mod =
            &((WASMModule *)(node->module))->wasi_args;
        bh_assert(wasi_args_impt_mod);

        bh_memcpy_s(wasi_args_impt_mod, sizeof(WASIArguments),
                    &module->wasi_args, sizeof(WASIArguments));
        node = bh_list_elem_next(node);
    }
}
#endif

bool
wasm_check_utf8_str(const uint8 *str, uint32 len)
{
    /* The valid ranges are taken from page 125, below link
       https://www.unicode.org/versions/Unicode9.0.0/ch03.pdf */
    const uint8 *p = str, *p_end = str + len;
    uint8 chr;

    while (p < p_end) {
        chr = *p;

        if (chr == 0) {
            LOG_WARNING(
                "LIMITATION: a string which contains '\\00' is unsupported");
            return false;
        }
        else if (chr < 0x80) {
            p++;
        }
        else if (chr >= 0xC2 && chr <= 0xDF && p + 1 < p_end) {
            if (p[1] < 0x80 || p[1] > 0xBF) {
                return false;
            }
            p += 2;
        }
        else if (chr >= 0xE0 && chr <= 0xEF && p + 2 < p_end) {
            if (chr == 0xE0) {
                if (p[1] < 0xA0 || p[1] > 0xBF || p[2] < 0x80 || p[2] > 0xBF) {
                    return false;
                }
            }
            else if (chr == 0xED) {
                if (p[1] < 0x80 || p[1] > 0x9F || p[2] < 0x80 || p[2] > 0xBF) {
                    return false;
                }
            }
            else { /* chr >= 0xE1 && chr <= 0xEF */
                if (p[1] < 0x80 || p[1] > 0xBF || p[2] < 0x80 || p[2] > 0xBF) {
                    return false;
                }
            }
            p += 3;
        }
        else if (chr >= 0xF0 && chr <= 0xF4 && p + 3 < p_end) {
            if (chr == 0xF0) {
                if (p[1] < 0x90 || p[1] > 0xBF || p[2] < 0x80 || p[2] > 0xBF
                    || p[3] < 0x80 || p[3] > 0xBF) {
                    return false;
                }
            }
            else if (chr <= 0xF3) { /* and also chr >= 0xF1 */
                if (p[1] < 0x80 || p[1] > 0xBF || p[2] < 0x80 || p[2] > 0xBF
                    || p[3] < 0x80 || p[3] > 0xBF) {
                    return false;
                }
            }
            else { /* chr == 0xF4 */
                if (p[1] < 0x80 || p[1] > 0x8F || p[2] < 0x80 || p[2] > 0xBF
                    || p[3] < 0x80 || p[3] > 0xBF) {
                    return false;
                }
            }
            p += 4;
        }
        else {
            return false;
        }
    }
    return (p == p_end);
}

/* Put a copy of the string at the head of the list */
static char *
add_const_str(const uint8 *str, uint32 len, WASMModule *module, char *error_buf,
              uint32 error_buf_size)
{
    StringNode *node;

    if (!(node = runtime_malloc(sizeof(StringNode) + len + 1, error_buf,
                                error_buf_size))) {
        return NULL;
    }

    node->str = ((char *)node) + sizeof(StringNode);
    bh_memcpy_s(node->str, len + 1, str, len);
    node->str[len] = '\0';

    node->next = module->const_str_list;
    module->const_str_list = node;

    return node->str;
}

char *
wasm_const_str_list_insert(const uint8 *str, uint32 len, WASMModule *module,
                           bool is_load_from_file_buf, char *error_buf,
                           uint32 error_buf_size)
{
    StringNode *node, *node_next;

    if (!wasm_check_utf8_str(str, len)) {
        wasm_loader_set_error_buf(error_buf, error_buf_size,
                                  "invalid UTF-8 encoding", false);
        return NULL;
    }

    if (len == 0) {
        return "";
    }
    else if (is_load_from_file_buf) {
        /* As the file buffer can be referred to after loading, we use
           the previous byte of leb encoded size to adjust the string:
           move string 1 byte backward and then append '\0' */
        char *c_str = (char *)str - 1;
        bh_memmove_s(c_str, len + 1, c_str + 1, len);
        c_str[len] = '\0';
        return c_str;
    }

    /* Search const str list */
    node = module->const_str_list;
    while (node) {
        node_next = node->next;
        if (strlen(node->str) == len && !memcmp(node->str, str, len))
            break;
        node = node_next;
    }

    if (node) {
        return node->str;
    }

    return add_const_str(str, len, module, error_buf, error_buf_size);
}

char *
wasm_const_str_list_copy(const uint8 *str, uint32 len, WASMModule *module,
                         char *error_buf, uint32 error_buf_size)
{
    if (!wasm_check_utf8_str(str, len)) {
        wasm_loader_set_error_buf(error_buf, error_buf_size,
                                  "invalid UTF-8 encoding", false);
        return NULL;
    }

    return add_const_str(str, len, module, error_buf, error_buf_size);
}

bool
wasm_set_module_name(WASMModule *module, const char *name, char *error_buf,
                     uint32_t error_buf_size)
{
    if (!name)
        return false;

    module->name =
        wasm_const_str_list_insert((const uint8 *)name, (uint32)strlen(name),
                                   module, false, error_buf, error_buf_size);
    return module->name != NULL;
}

const char *
wasm_get_module_name(WASMModule *module)
{
    return module->name;
}

#if WASM_ENABLE_STRINGREF != 0
/* Give in *p_addr the native address of the units, of unit_size bytes each,
   that a stringref instruction reads or writes at addr in memory mem_idx, or
   return false with the exception set if they are not all in it, or if a
   unit of 2 bytes is not aligned. The address may be NULL: a memory of no
   pages may have no data. The address
   goes through a pointer of the caller's case, not the interpreter's maddr,
   which would leave its register. */
bool
wasm_string_memory_range(WASMModuleInstance *module_inst, uint32 mem_idx,
                         uint32 addr, uint32 units, uint32 unit_size,
                         uint8 **p_addr)
{
    WASMMemoryInstance *memory = module_inst->memories[mem_idx];
    uint64 bytes = (uint64)units * unit_size;

    {
        if ((uint64)addr + bytes > GET_LINEAR_MEMORY_SIZE(memory)) {
            wasm_set_exception(module_inst, "out of bounds memory access");
            return false;
        }
        *p_addr = memory->memory_data + addr;
    }
    if (unit_size == 2 && (addr & 1) != 0) {
        wasm_set_exception(module_inst, "unaligned memory access");
        return false;
    }
    return true;
}

/* An int32 length or position of the implementation, none if it fails */
static uint32
string_offset(int32 offset)
{
    return offset < 0 ? 0 : (uint32)offset;
}

/* The length that the positions of a WTF-8 or WTF-16 view count to: its
   WTF-8 measure, or its code units */
uint32
wasm_string_view_length(WASMString view, StringViewType type)
{
    return type == STRING_VIEW_WTF8
               ? string_offset(wasm_string_measure(view, WTF8))
               : string_offset(wasm_string_wtf16_get_length(view));
}

/* The slice of a WTF-8 or WTF-16 view from start to end, both clamped to
   the view as the proposal says, and empty if it ends before it starts:
   the implementation trusts them */
WASMString
wasm_string_view_slice(WASMString view, uint32 start, uint32 end,
                       StringViewType type)
{
    uint32 length = wasm_string_view_length(view, type);

    if (end > length)
        end = length;
    if (start > end)
        start = end;
    return wasm_string_slice(view, start, end, type);
}

/* The slice of an iterator of count code points from pos, its position,
   or those up to the end; empty if the implementation fails to advance */
WASMString
wasm_string_view_iter_slice(WASMString view, uint32 pos, uint32 count)
{
    uint32 consumed;
    int32 end = wasm_string_advance(view, pos, count, &consumed);

    return wasm_string_slice(view, pos, end < 0 ? pos : (uint32)end,
                             STRING_VIEW_ITER);
}

/* The code point at an iterator's position, or -1 at the end; the iterator
   moves past it, to the position wasm_string_advance gives one code point on */
uint32
wasm_string_view_iter_next(WASMStringviewIterObjectRef iter)
{
    WASMString view = (WASMString)wasm_stringview_iter_obj_get_value(iter);
    uint32 pos = (uint32)wasm_stringview_iter_obj_get_pos(iter), consumed;
    uint32 code_point = wasm_string_next_codepoint(view, pos);
    int32 next;

    if (code_point != (uint32)-1) {
        next = wasm_string_advance(view, pos, 1, &consumed);
        if (next >= 0)
            wasm_stringview_iter_obj_update_pos(iter, next);
    }
    return code_point;
}

/* The position of a WTF-8 view bytes after pos, which is clamped to the
   view as the proposal says */
uint32
wasm_string_view_wtf8_advance(WASMString view, uint32 pos, uint32 bytes)
{
    uint32 length = wasm_string_view_length(view, STRING_VIEW_WTF8);

    if (pos > length)
        pos = length;
    return string_offset(wasm_string_advance(view, pos, bytes, NULL));
}
#endif
