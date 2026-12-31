/*
 * Copyright (C) 2019 Intel Corporation.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 * Changed by the authors of swasm from the file of WAMR
 */

#include "runtime/wasm_exec_env.h"
#include "runtime/wasm_memory.h"
#include "runtime/wasm_runtime_common.h"
#if WASM_ENABLE_GC != 0
#include "util/mem_alloc.h"
#endif
#include "interp/wasm_runtime.h"
#include "interp/wasm_interp.h"

#if WASM_ENABLE_THREAD_MGR != 0
#include "threads/thread_manager.h"
#endif

/* The bytes of an exec env besides the ones of its stack that a module can
   use: the start of the stack moves to align the frames */
#define EXEC_ENV_OVERHEAD \
    (offsetof(WASMExecEnv, wasm_stack_u.bottom) + WASM_INTERP_FRAME_ALIGN)

/* A stack from this size on is mapped, and not of the allocator: the free of
   macOS walks a large block, and the malloc of musl clears its pages. A small
   one, as that of an instantiation, is faster from the allocator. */
#define MAPPED_STACK_SIZE_MIN BH_MB

/* ASan sees an access past a block of the allocator, and not of a mapping */
#if defined(__SANITIZE_ADDRESS__)
#define STACK_IS_MAPPED 0
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define STACK_IS_MAPPED 0
#endif
#endif
#ifndef STACK_IS_MAPPED
#define STACK_IS_MAPPED 1
#endif

static bool
is_stack_mapped(uint32 stack_size)
{
    /* with a pool, all the memory comes from it */
    return STACK_IS_MAPPED && stack_size >= MAPPED_STACK_SIZE_MIN
           && !wasm_runtime_memory_is_pool();
}

static WASMExecEnv *
alloc_exec_env(uint32 stack_size)
{
    uint64 total_size = EXEC_ENV_OVERHEAD + (uint64)stack_size;

    if (total_size >= UINT32_MAX)
        return NULL;
    if (is_stack_mapped(stack_size))
        /* few calls use the whole stack, and a huge page would take memory
           that they do not touch */
        return os_mmap(NULL, total_size, MMAP_PROT_READ | MMAP_PROT_WRITE,
                       MMAP_MAP_NO_HUGEPAGE_HINT, os_get_invalid_handle());
    return wasm_runtime_malloc((uint32)total_size);
}

static void
free_exec_env(WASMExecEnv *exec_env, uint32 stack_size)
{
    if (is_stack_mapped(stack_size))
        os_munmap(exec_env, EXEC_ENV_OVERHEAD + (uint64)stack_size);
    else
        wasm_runtime_free(exec_env);
}

/* Where the first frame starts */
static uint8 *
get_stack_bottom(WASMExecEnv *exec_env, uint32 module_type)
{
    uint8 *bottom = exec_env->wasm_stack_u.bottom;

    /* the frames of AOT have a layout of their own */
    if (module_type == Wasm_Module_Bytecode) {
        uintptr_t cells = (uintptr_t)bottom + WASM_INTERP_FRAME_CELLS_OFFSET;

        bottom += align_uint64(cells, WASM_INTERP_FRAME_ALIGN) - cells;
    }
    return bottom;
}

WASMExecEnv *
wasm_exec_env_create_internal(struct WASMModuleInstanceCommon *module_inst,
                              uint32 stack_size)
{
    WASMExecEnv *exec_env = alloc_exec_env(stack_size);

    if (!exec_env)
        return NULL;

    /* Only the header: an interpreter's frame writes every part of the stack
       it reads, and zeroing the stack would touch every page of it (64 MB
       for jwonder) */
    memset(exec_env, 0, offsetof(WASMExecEnv, wasm_stack_u.bottom));

#if WASM_ENABLE_THREAD_MGR != 0
    if (os_mutex_init(&exec_env->wait_lock) != 0)
        goto fail2;

    if (os_cond_init(&exec_env->wait_cond) != 0)
        goto fail3;

    exec_env->owner_inst = module_inst;
#endif

#ifdef OS_ENABLE_HW_BOUND_CHECK
    if (!(exec_env->exce_check_guard_page =
              os_mmap(NULL, os_getpagesize(), MMAP_PROT_NONE, MMAP_MAP_NONE,
                      os_get_invalid_handle())))
        goto fail5;
#endif

    exec_env->module_inst = module_inst;
    exec_env->wasm_stack_size = stack_size;
    exec_env->wasm_stack.bottom =
        get_stack_bottom(exec_env, module_inst->module_type);
    exec_env->wasm_stack.top_boundary =
        exec_env->wasm_stack.bottom + stack_size;
    exec_env->wasm_stack.top = exec_env->wasm_stack.bottom;

#if WASM_ENABLE_MEMORY_TRACING != 0
    wasm_runtime_dump_exec_env_mem_consumption(exec_env);
#endif

#if WASM_ENABLE_INSTRUCTION_METERING != 0
    exec_env->instructions_to_execute = -1;
#endif

#if WASM_ENABLE_GC != 0
    /* also an exec_env of a thread, which the thread manager creates here:
       its heap collects only with the exec_env in its list */
    wasm_runtime_add_gc_exec_env(exec_env);
#endif

    return exec_env;

#ifdef OS_ENABLE_HW_BOUND_CHECK
fail5:
#endif
#if WASM_ENABLE_THREAD_MGR != 0
fail3:
    os_mutex_destroy(&exec_env->wait_lock);
fail2:
#endif
    free_exec_env(exec_env, stack_size);
    return NULL;
}

void
wasm_exec_env_destroy_internal(WASMExecEnv *exec_env)
{
#if WASM_ENABLE_GC != 0
    wasm_runtime_remove_gc_exec_env(exec_env);
#endif
#ifdef OS_ENABLE_HW_BOUND_CHECK
    os_munmap(exec_env->exce_check_guard_page, os_getpagesize());
#endif
#if WASM_ENABLE_THREAD_MGR != 0
    os_mutex_destroy(&exec_env->wait_lock);
    os_cond_destroy(&exec_env->wait_cond);
#endif
#if WASM_ENABLE_EXCE_HANDLING != 0
    if (exec_env->exception_cells)
        wasm_runtime_free(exec_env->exception_cells);
#if WASM_ENABLE_FAST_INTERP == 0
    wasm_drop_caught_exceptions(exec_env, NULL);
#endif
#endif
    free_exec_env(exec_env, exec_env->wasm_stack_size);
}

WASMExecEnv *
wasm_exec_env_create(struct WASMModuleInstanceCommon *module_inst,
                     uint32 stack_size)
{
#if WASM_ENABLE_THREAD_MGR != 0
    WASMCluster *cluster;
#endif
    WASMExecEnv *exec_env =
        wasm_exec_env_create_internal(module_inst, stack_size);

    if (!exec_env)
        return NULL;

    /* Set the aux_stack_boundary and aux_stack_bottom */
    if (module_inst->module_type == Wasm_Module_Bytecode) {
        WASMModule *module = ((WASMModuleInstance *)module_inst)->module;
        exec_env->aux_stack_bottom = (uintptr_t)module->aux_stack_bottom;
        exec_env->aux_stack_boundary =
            (uintptr_t)module->aux_stack_bottom - module->aux_stack_size;
    }

#if WASM_ENABLE_THREAD_MGR != 0
    /* Create a new cluster for this exec_env */
    if (!(cluster = wasm_cluster_create(exec_env))) {
        wasm_exec_env_destroy_internal(exec_env);
        return NULL;
    }
#endif /* end of WASM_ENABLE_THREAD_MGR */

    return exec_env;
}

void
wasm_exec_env_destroy(WASMExecEnv *exec_env)
{
#if WASM_ENABLE_THREAD_MGR != 0
    /* Wait for all sub-threads */
    WASMCluster *cluster = wasm_exec_env_get_cluster(exec_env);
    if (cluster) {
        wasm_cluster_wait_for_all_except_self(cluster, exec_env);
        /* We have waited for other threads, this is the only alive thread, so
         * we don't acquire cluster->lock because the cluster will be destroyed
         * inside this function */
        wasm_cluster_del_exec_env(cluster, exec_env);
    }
#endif /* end of WASM_ENABLE_THREAD_MGR */

    wasm_exec_env_destroy_internal(exec_env);
}

WASMModuleInstanceCommon *
wasm_exec_env_get_module_inst(WASMExecEnv *exec_env)
{
    return exec_env->module_inst;
}

void
wasm_exec_env_set_module_inst(WASMExecEnv *exec_env,
                              WASMModuleInstanceCommon *const module_inst)
{
#if WASM_ENABLE_THREAD_MGR != 0
    wasm_cluster_traverse_lock(exec_env);
#endif
    exec_env->module_inst = module_inst;
#if WASM_ENABLE_THREAD_MGR != 0
    wasm_cluster_traverse_unlock(exec_env);
#endif
}

void
wasm_exec_env_restore_module_inst(
    WASMExecEnv *exec_env, WASMModuleInstanceCommon *const module_inst_common)
{
    WASMModuleInstanceCommon *old_module_inst_common = exec_env->module_inst;
    WASMModuleInstance *old_module_inst =
        (WASMModuleInstance *)old_module_inst_common;
    WASMModuleInstance *module_inst = (WASMModuleInstance *)module_inst_common;
    char cur_exception[EXCEPTION_BUF_LEN];

#if WASM_ENABLE_THREAD_MGR != 0
    wasm_cluster_traverse_lock(exec_env);
#endif
    exec_env->module_inst = module_inst_common;
    /*
     * propagate an exception if any.
     */
    exception_lock(old_module_inst);
    if (old_module_inst->cur_exception[0] != '\0') {
        bh_memcpy_s(cur_exception, sizeof(cur_exception),
                    old_module_inst->cur_exception,
                    sizeof(old_module_inst->cur_exception));
    }
    else {
        cur_exception[0] = '\0';
    }
    exception_unlock(old_module_inst);
#if WASM_ENABLE_THREAD_MGR != 0
    wasm_cluster_traverse_unlock(exec_env);
#endif
    if (cur_exception[0] != '\0') {
        exception_lock(module_inst);
        bh_memcpy_s(module_inst->cur_exception,
                    sizeof(module_inst->cur_exception), cur_exception,
                    sizeof(cur_exception));
        exception_unlock(module_inst);
    }
}

void
wasm_exec_env_set_thread_info(WASMExecEnv *exec_env)
{
#if WASM_ENABLE_THREAD_MGR != 0
    os_mutex_lock(&exec_env->wait_lock);
#endif
    exec_env->handle = os_self_thread();
    if (exec_env->user_native_stack_boundary)
        /* WASM_STACK_GUARD_SIZE isn't added for flexibility to developer,
           he must ensure that enough guard bytes are kept. */
        exec_env->native_stack_boundary = exec_env->user_native_stack_boundary;
    else {
        uint8 *stack_boundary = os_thread_get_stack_boundary();
        exec_env->native_stack_boundary =
            stack_boundary ? stack_boundary + WASM_STACK_GUARD_SIZE : NULL;
    }
    exec_env->native_stack_top_min = (void *)UINTPTR_MAX;
#if WASM_ENABLE_THREAD_MGR != 0
    os_mutex_unlock(&exec_env->wait_lock);
#endif
}

#if WASM_ENABLE_THREAD_MGR != 0
void *
wasm_exec_env_get_thread_arg(WASMExecEnv *exec_env)
{
    return exec_env->thread_arg;
}

void
wasm_exec_env_set_thread_arg(WASMExecEnv *exec_env, void *thread_arg)
{
    exec_env->thread_arg = thread_arg;
}
#endif

#ifdef OS_ENABLE_HW_BOUND_CHECK
void
wasm_exec_env_push_jmpbuf(WASMExecEnv *exec_env, WASMJmpBuf *jmpbuf)
{
    jmpbuf->prev = exec_env->jmpbuf_stack_top;
    exec_env->jmpbuf_stack_top = jmpbuf;
}

WASMJmpBuf *
wasm_exec_env_pop_jmpbuf(WASMExecEnv *exec_env)
{
    WASMJmpBuf *stack_top = exec_env->jmpbuf_stack_top;

    if (stack_top) {
        exec_env->jmpbuf_stack_top = stack_top->prev;
        return stack_top;
    }

    return NULL;
}
#endif

#if WASM_ENABLE_STOP != 0 && WASM_ENABLE_THREAD_MGR == 0
void
wasm_exec_env_stop(WASMExecEnv *exec_env)
{
    WASM_SUSPEND_FLAGS_FETCH_OR(exec_env->suspend_flags,
                                WASM_SUSPEND_FLAG_STOP);
}
#endif

#if WASM_ENABLE_STOP != 0
bool
wasm_exec_env_is_stopped(WASMExecEnv *exec_env)
{
    uint32 flags;

    WASM_SUSPEND_FLAGS_LOCK(exec_env->wait_lock);
    flags = WASM_SUSPEND_FLAGS_GET(exec_env->suspend_flags);
    WASM_SUSPEND_FLAGS_UNLOCK(exec_env->wait_lock);
    return (flags & WASM_SUSPEND_FLAG_END_MASK) != 0;
}
#endif
