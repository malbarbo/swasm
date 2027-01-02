/*
 * Copyright (C) 2019 Intel Corporation.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 * Changed by the authors of swasm from the file of WAMR
 */

#include "threads/thread_manager.h"
#include "capi/wasm_c_api_internal.h"

#include "interp/wasm_runtime.h"

typedef struct {
    bh_list_link l;
    void (*destroy_cb)(WASMCluster *);
} DestroyCallBackNode;

static bh_list destroy_callback_list_head;
static bh_list *const destroy_callback_list = &destroy_callback_list_head;

static bh_list cluster_list_head;
static bh_list *const cluster_list = &cluster_list_head;
static korp_mutex cluster_list_lock;

typedef void (*list_visitor)(void *, void *);

static uint32 cluster_max_thread_num = CLUSTER_MAX_THREAD_NUM;

/* Set the maximum thread number, if this function is not called,
    the max thread num is defined by CLUSTER_MAX_THREAD_NUM */
void
wasm_cluster_set_max_thread_num(uint32 num)
{
    if (num > 0)
        cluster_max_thread_num = num;
}

bool
thread_manager_init()
{
    if (bh_list_init(cluster_list) != 0)
        return false;
    if (os_mutex_init(&cluster_list_lock) != 0)
        return false;
    return true;
}

void
thread_manager_destroy()
{
    WASMCluster *cluster = bh_list_first_elem(cluster_list);
    WASMCluster *next;
    while (cluster) {
        next = bh_list_elem_next(cluster);
        wasm_cluster_destroy(cluster);
        cluster = next;
    }
    wasm_cluster_cancel_all_callbacks();
    os_mutex_destroy(&cluster_list_lock);
}

static void
traverse_list(bh_list *l, list_visitor visitor, void *user_data)
{
    void *next, *node = bh_list_first_elem(l);
    while (node) {
        next = bh_list_elem_next(node);
        visitor(node, user_data);
        node = next;
    }
}

/* The first exec_env that came into the cluster after the one of the number.
   Assumes cluster->lock is locked */
static WASMExecEnv *
next_exec_env(WASMCluster *cluster, uint64 number)
{
    WASMExecEnv *next = NULL, *node;

    for (node = bh_list_first_elem(&cluster->exec_env_list); node;
         node = bh_list_elem_next(node)) {
        if (node->cluster_number > number
            && (!next || node->cluster_number < next->cluster_number))
            next = node;
    }
    return next;
}

/* Visits each exec_env with no lock, so that a thread can end and delete its
   own meanwhile. It can not fail, as who waits for the threads goes on to free
   what they use. Assumes cluster->lock is locked */
static void
safe_traverse_exec_env_list(WASMCluster *cluster, list_visitor visitor,
                            void *user_data)
{
    WASMExecEnv *node;
    uint64 number = 0;

    while ((node = next_exec_env(cluster, number))) {
        number = node->cluster_number;
        os_mutex_unlock(&cluster->lock);
        visitor(node, user_data);
        os_mutex_lock(&cluster->lock);
    }
}

/* Whether a thread of wasm_cluster_create_thread is in the cluster, besides the
   one of exec_env and the one that calls. Assumes cluster->lock is locked */
static bool
has_other_thread(WASMCluster *cluster, const WASMExecEnv *exec_env)
{
    WASMExecEnv *node;

    for (node = bh_list_first_elem(&cluster->exec_env_list); node;
         node = bh_list_elem_next(node)) {
        if (node != exec_env && node->thread_start_routine
            && node->handle != os_self_thread())
            return true;
    }
    return false;
}

/* Visits each exec_env with a visitor that joins its thread, and waits for the
   threads that it can not join: the detached ones, and the ones that another
   thread joins. Assumes cluster->lock is locked */
static void
join_threads(WASMCluster *cluster, list_visitor visitor, WASMExecEnv *exec_env)
{
    cluster->processing = true;

    safe_traverse_exec_env_list(cluster, visitor, exec_env);
    /* a thread has the lock from when it leaves the list until it freed what
       it used */
    while (has_other_thread(cluster, exec_env))
        os_cond_wait(&cluster->exec_env_left, &cluster->lock);

    cluster->processing = false;
}

/* The caller must not have any locks */
bool
wasm_cluster_allocate_aux_stack(WASMExecEnv *exec_env, uint64 *p_start,
                                uint32 *p_size)
{
    WASMCluster *cluster = wasm_exec_env_get_cluster(exec_env);
#if WASM_ENABLE_HEAP_AUX_STACK_ALLOCATION != 0
    WASMModuleInstanceCommon *module_inst =
        wasm_exec_env_get_module_inst(exec_env);
    uint64 stack_end;

    stack_end = wasm_runtime_module_malloc_internal(module_inst, exec_env,
                                                    cluster->stack_size, NULL);
    *p_start = stack_end + cluster->stack_size;
    *p_size = cluster->stack_size;

    return stack_end != 0;
#else
    uint32 i;

    /* If the module doesn't have aux stack info,
        it can't create any threads */

    os_mutex_lock(&cluster->lock);
    if (!cluster->stack_segment_occupied) {
        os_mutex_unlock(&cluster->lock);
        return false;
    }

    for (i = 0; i < cluster_max_thread_num; i++) {
        if (!cluster->stack_segment_occupied[i]) {
            if (p_start)
                *p_start = cluster->stack_tops[i];
            if (p_size)
                *p_size = cluster->stack_size;
            cluster->stack_segment_occupied[i] = true;
            os_mutex_unlock(&cluster->lock);
            return true;
        }
    }
    os_mutex_unlock(&cluster->lock);

    return false;
#endif
}

/* The caller must not have any locks */
bool
wasm_cluster_free_aux_stack(WASMExecEnv *exec_env, uint64 start)
{
    WASMCluster *cluster = wasm_exec_env_get_cluster(exec_env);

#if WASM_ENABLE_HEAP_AUX_STACK_ALLOCATION != 0
    WASMModuleInstanceCommon *module_inst =
        wasm_exec_env_get_module_inst(exec_env);

    if (!wasm_exec_env_is_aux_stack_managed_by_runtime(exec_env)) {
        return true;
    }

    bh_assert(start >= cluster->stack_size);

    wasm_runtime_module_free_internal(module_inst, exec_env,
                                      start - cluster->stack_size);

    return true;
#else
    uint32 i;

    os_mutex_lock(&cluster->lock);
    for (i = 0; i < cluster_max_thread_num; i++) {
        if (start == cluster->stack_tops[i]) {
            cluster->stack_segment_occupied[i] = false;
            os_mutex_unlock(&cluster->lock);
            return true;
        }
    }
    os_mutex_unlock(&cluster->lock);
    return false;
#endif
}

WASMCluster *
wasm_cluster_create(WASMExecEnv *exec_env)
{
    WASMCluster *cluster;
    uint32 aux_stack_size;
    uint64 aux_stack_start;

    bh_assert(exec_env->cluster == NULL);
    if (!(cluster = wasm_runtime_malloc(sizeof(WASMCluster)))) {
        LOG_ERROR("thread manager error: failed to allocate memory");
        return NULL;
    }
    memset(cluster, 0, sizeof(WASMCluster));

    exec_env->cluster = cluster;

    bh_list_init(&cluster->exec_env_list);
    bh_list_insert(&cluster->exec_env_list, exec_env);
    exec_env->cluster_number = ++cluster->last_number;
    if (os_mutex_init(&cluster->lock) != 0) {
        wasm_runtime_free(cluster);
        LOG_ERROR("thread manager error: failed to init mutex");
        return NULL;
    }
    if (os_cond_init(&cluster->exec_env_left) != 0) {
        os_mutex_destroy(&cluster->lock);
        wasm_runtime_free(cluster);
        LOG_ERROR("thread manager error: failed to init condition");
        return NULL;
    }

    /* Prepare the aux stack top and size for every thread */
    if (!wasm_exec_env_get_aux_stack(exec_env, &aux_stack_start,
                                     &aux_stack_size)) {
#if WASM_ENABLE_LIB_WASI_THREADS == 0
        LOG_VERBOSE("No aux stack info for this module, can't create thread");
#endif

        /* If the module don't have aux stack info, don't throw error here,
            but remain stack_tops and stack_segment_occupied as NULL */
        os_mutex_lock(&cluster_list_lock);
        if (bh_list_insert(cluster_list, cluster) != 0) {
            os_mutex_unlock(&cluster_list_lock);
            goto fail;
        }
        os_mutex_unlock(&cluster_list_lock);

        return cluster;
    }

#if WASM_ENABLE_HEAP_AUX_STACK_ALLOCATION != 0
    cluster->stack_size = aux_stack_size;
#else
    cluster->stack_size = aux_stack_size / (cluster_max_thread_num + 1);
    if (cluster->stack_size < WASM_THREAD_AUX_STACK_SIZE_MIN) {
        goto fail;
    }
    /* Make stack size 16-byte aligned */
    cluster->stack_size = cluster->stack_size & (~15);
#endif

    /* Set initial aux stack top to the instance and
        aux stack boundary to the main exec_env */
    if (!wasm_exec_env_set_aux_stack(exec_env, aux_stack_start,
                                     cluster->stack_size))
        goto fail;

#if WASM_ENABLE_HEAP_AUX_STACK_ALLOCATION == 0
    if (cluster_max_thread_num != 0) {
        uint64 total_size = cluster_max_thread_num * sizeof(uint64);
        uint32 i;
        if (total_size >= UINT32_MAX
            || !(cluster->stack_tops =
                     wasm_runtime_malloc((uint32)total_size))) {
            goto fail;
        }
        memset(cluster->stack_tops, 0, (uint32)total_size);

        if (!(cluster->stack_segment_occupied =
                  wasm_runtime_malloc(cluster_max_thread_num * sizeof(bool)))) {
            goto fail;
        }
        memset(cluster->stack_segment_occupied, 0,
               cluster_max_thread_num * sizeof(bool));

        /* Reserve space for main instance */
        aux_stack_start -= cluster->stack_size;

        for (i = 0; i < cluster_max_thread_num; i++) {
            cluster->stack_tops[i] =
                aux_stack_start - (uint64)cluster->stack_size * i;
        }
    }
#endif

    os_mutex_lock(&cluster_list_lock);
    if (bh_list_insert(cluster_list, cluster) != 0) {
        os_mutex_unlock(&cluster_list_lock);
        goto fail;
    }
    os_mutex_unlock(&cluster_list_lock);

    return cluster;

fail:
    if (cluster)
        wasm_cluster_destroy(cluster);

    return NULL;
}

static void
destroy_cluster_visitor(void *node, void *user_data)
{
    DestroyCallBackNode *destroy_node = (DestroyCallBackNode *)node;
    WASMCluster *cluster = (WASMCluster *)user_data;

    destroy_node->destroy_cb(cluster);
}

void
wasm_cluster_destroy(WASMCluster *cluster)
{
    traverse_list(destroy_callback_list, destroy_cluster_visitor,
                  (void *)cluster);

    /* Remove the cluster from the cluster list */
    os_mutex_lock(&cluster_list_lock);
    bh_list_remove(cluster_list, cluster);
    os_mutex_unlock(&cluster_list_lock);

    os_cond_destroy(&cluster->exec_env_left);
    os_mutex_destroy(&cluster->lock);

#if WASM_ENABLE_HEAP_AUX_STACK_ALLOCATION == 0
    if (cluster->stack_tops)
        wasm_runtime_free(cluster->stack_tops);
    if (cluster->stack_segment_occupied)
        wasm_runtime_free(cluster->stack_segment_occupied);
#endif

#if WASM_ENABLE_DUMP_CALL_STACK != 0
    bh_vector_destroy(&cluster->exception_frames);
#endif

    wasm_runtime_free(cluster);
}

static void
free_node_visitor(void *node, void *user_data)
{
    wasm_runtime_free(node);
}

void
wasm_cluster_cancel_all_callbacks()
{
    traverse_list(destroy_callback_list, free_node_visitor, NULL);
    bh_list_init(destroy_callback_list);
}

WASMCluster *
wasm_exec_env_get_cluster(WASMExecEnv *exec_env)
{
    return exec_env->cluster;
}

/* The caller must lock cluster->lock */
static bool
wasm_cluster_add_exec_env(WASMCluster *cluster, WASMExecEnv *exec_env)
{
    bool ret = true;

    exec_env->cluster = cluster;
    exec_env->cluster_number = ++cluster->last_number;

    if (cluster->exec_env_list.len == cluster_max_thread_num + 1) {
        LOG_ERROR("thread manager error: "
                  "maximum number of threads exceeded");
        ret = false;
    }

    if (ret && bh_list_insert(&cluster->exec_env_list, exec_env) != 0)
        ret = false;

    return ret;
}

static bool
wasm_cluster_del_exec_env_internal(WASMCluster *cluster, WASMExecEnv *exec_env,
                                   bool can_destroy_cluster)
{
    bool ret = true;
    bh_assert(exec_env->cluster == cluster);

    if (bh_list_remove(&cluster->exec_env_list, exec_env) != 0)
        ret = false;
    os_cond_broadcast(&cluster->exec_env_left);

    if (can_destroy_cluster) {
        if (cluster->exec_env_list.len == 0) {
            /* exec_env_list empty, destroy the cluster */
            wasm_cluster_destroy(cluster);
        }
    }
    else {
        /* Don't destroy cluster as cluster->lock is being used */
    }

    return ret;
}

/* The caller should lock cluster->lock for thread safety */
bool
wasm_cluster_del_exec_env(WASMCluster *cluster, WASMExecEnv *exec_env)
{
    return wasm_cluster_del_exec_env_internal(cluster, exec_env, true);
}

/* Find an exec_env that runs in the instance, and lock its cluster and the list
   of clusters, with which it is not deleted: unlock_cluster ends both. Gives
   NULL, and locks nothing, if there is none. */
static WASMExecEnv *
lock_exec_env_of(const WASMModuleInstanceCommon *module_inst)
{
    WASMCluster *cluster;
    WASMExecEnv *exec_env;

    os_mutex_lock(&cluster_list_lock);
    for (cluster = bh_list_first_elem(cluster_list); cluster;
         cluster = bh_list_elem_next(cluster)) {
        os_mutex_lock(&cluster->lock);
        for (exec_env = bh_list_first_elem(&cluster->exec_env_list); exec_env;
             exec_env = bh_list_elem_next(exec_env)) {
            if (exec_env->module_inst == module_inst)
                return exec_env;
        }
        os_mutex_unlock(&cluster->lock);
    }
    os_mutex_unlock(&cluster_list_lock);
    return NULL;
}

static void
unlock_cluster(WASMCluster *cluster)
{
    os_mutex_unlock(&cluster->lock);
    os_mutex_unlock(&cluster_list_lock);
}

/* search the global cluster list to find if the given
   module instance have a corresponding exec_env */
WASMExecEnv *
wasm_clusters_search_exec_env(WASMModuleInstanceCommon *module_inst)
{
    WASMExecEnv *exec_env = lock_exec_env_of(module_inst);

    if (exec_env)
        unlock_cluster(exec_env->cluster);
    return exec_env;
}

WASMExecEnv *
wasm_cluster_spawn_exec_env(WASMExecEnv *exec_env)
{
    WASMCluster *cluster = wasm_exec_env_get_cluster(exec_env);
    wasm_module_inst_t module_inst = get_module_inst(exec_env);
    wasm_module_t module;
    wasm_module_inst_t new_module_inst;
    WASMExecEnv *new_exec_env;
    uint32 aux_stack_size;
    uint64 aux_stack_start;
    uint32 stack_size = 8192;
    struct InstantiationArgs2 args;

    if (!module_inst || !(module = wasm_exec_env_get_module(exec_env))) {
        return NULL;
    }

    wasm_runtime_instantiation_args_set_defaults(&args);
    wasm_runtime_instantiation_args_set_default_stack_size(&args, stack_size);
    wasm_runtime_instantiation_args_set_custom_data(
        &args, wasm_runtime_get_custom_data(module_inst));
    if (!(new_module_inst = wasm_runtime_instantiate_internal(
              module, module_inst, exec_env, &args, NULL))) {
        return NULL;
    }

    wasm_native_inherit_contexts(new_module_inst, module_inst);

    if (!(wasm_cluster_dup_c_api_imports(new_module_inst, module_inst))) {
        goto fail1;
    }

    if (!wasm_cluster_allocate_aux_stack(exec_env, &aux_stack_start,
                                         &aux_stack_size)) {
        LOG_ERROR("thread manager error: "
                  "failed to allocate aux stack space for new thread");
        goto fail1;
    }

    os_mutex_lock(&cluster->lock);

    if (cluster->has_exception || cluster->processing) {
        goto fail2;
    }

    if (module_inst->module_type == Wasm_Module_Bytecode) {
        stack_size =
            ((WASMModuleInstance *)module_inst)->default_wasm_stack_size;
    }

    new_exec_env = wasm_exec_env_create_internal(new_module_inst,
                                                 exec_env->wasm_stack_size);
    if (!new_exec_env) {
        goto fail2;
    }

    /* Set aux stack for current thread */
    if (!wasm_exec_env_set_aux_stack(new_exec_env, aux_stack_start,
                                     aux_stack_size)) {
        goto fail3;
    }
    new_exec_env->is_aux_stack_allocated = true;

    /* Inherit suspend_flags of parent thread */
    new_exec_env->suspend_flags.flags =
        (exec_env->suspend_flags.flags & WASM_SUSPEND_FLAG_INHERIT_MASK);

    if (!wasm_cluster_add_exec_env(cluster, new_exec_env)) {
        goto fail3;
    }

    os_mutex_unlock(&cluster->lock);

    return new_exec_env;

fail3:
    wasm_exec_env_destroy_internal(new_exec_env);
fail2:
    os_mutex_unlock(&cluster->lock);
    /* free the allocated aux stack space */
    wasm_cluster_free_aux_stack(exec_env, aux_stack_start);
fail1:
    wasm_runtime_deinstantiate_internal(new_module_inst, true);

    return NULL;
}

/* Free the sub modules of a thread's instance before the cluster locks;
   only the thread uses them. A sub module that the thread called has an
   exec_env singleton with a cluster of its own, and destroying that cluster
   takes cluster_list_lock, which comes before the lock of a cluster
   everywhere else. */
static void
free_thread_sub_modules(WASMModuleInstanceCommon *module_inst)
{
#if WASM_ENABLE_MULTI_MODULE != 0
    wasm_runtime_sub_module_deinstantiate(module_inst);
#else
    (void)module_inst;
#endif
}

void
wasm_cluster_destroy_spawned_exec_env(WASMExecEnv *exec_env)
{
    WASMCluster *cluster = wasm_exec_env_get_cluster(exec_env);
    wasm_module_inst_t module_inst = wasm_runtime_get_module_inst(exec_env);
    bh_assert(cluster != NULL);
    WASMExecEnv *exec_env_tls = NULL;

#ifdef OS_ENABLE_HW_BOUND_CHECK
    /* Note: free_aux_stack can execute the module's "free" function
     * using the specified exec_env. In case of OS_ENABLE_HW_BOUND_CHECK,
     * it needs to match the TLS exec_env if available. (Consider a native
     * function which calls wasm_cluster_destroy_spawned_exec_env.)
     */
    exec_env_tls = wasm_runtime_get_exec_env_tls();
#endif
    if (exec_env_tls == NULL) {
        exec_env_tls = exec_env;
    }

    /* Free aux stack space which was allocated in
       wasm_cluster_spawn_exec_env */
    bh_assert(exec_env_tls->is_aux_stack_allocated);
    wasm_cluster_free_aux_stack(exec_env_tls,
                                (uint64)exec_env->aux_stack_bottom);
    free_thread_sub_modules(module_inst);

    os_mutex_lock(&cluster->lock);

    /* Remove exec_env */
    wasm_cluster_del_exec_env_internal(cluster, exec_env, false);
    /* Destroy exec_env */
    wasm_exec_env_destroy_internal(exec_env);
    /* Routine exit, destroy instance */
    wasm_runtime_deinstantiate_internal(module_inst, true);

    os_mutex_unlock(&cluster->lock);
}

/* start routine of thread manager */
static void *
thread_manager_start_routine(void *arg)
{
    void *ret;
    WASMExecEnv *exec_env = (WASMExecEnv *)arg;
    WASMCluster *cluster = wasm_exec_env_get_cluster(exec_env);
    WASMModuleInstanceCommon *module_inst =
        wasm_exec_env_get_module_inst(exec_env);

    bh_assert(cluster != NULL);
    bh_assert(module_inst != NULL);

    os_mutex_lock(&exec_env->wait_lock);
    exec_env->handle = os_self_thread();
    /* Notify the parent thread to continue running */
    os_cond_signal(&exec_env->wait_cond);
    os_mutex_unlock(&exec_env->wait_lock);

    ret = exec_env->thread_start_routine(exec_env);

#ifdef OS_ENABLE_HW_BOUND_CHECK
    os_mutex_lock(&exec_env->wait_lock);
    if (WASM_SUSPEND_FLAGS_GET(exec_env->suspend_flags)
        & WASM_SUSPEND_FLAG_EXIT)
        ret = exec_env->thread_ret_value;
    os_mutex_unlock(&exec_env->wait_lock);
#endif

    /* Routine exit */

    /* Free aux stack space */
    if (exec_env->is_aux_stack_allocated)
        wasm_cluster_free_aux_stack(exec_env,
                                    (uint64)exec_env->aux_stack_bottom);
    free_thread_sub_modules(module_inst);

    os_mutex_lock(&cluster_list_lock);

    os_mutex_lock(&cluster->lock);

    /* Detach the native thread here to ensure the resources are freed */
    if (exec_env->wait_count == 0 && !exec_env->thread_is_detached) {
        /* Only detach current thread when there is no other thread
           joining it, otherwise let the system resources for the
           thread be released after joining */
        os_thread_detach(exec_env->handle);
        /* No need to set exec_env->thread_is_detached to true here
           since we will exit soon */
    }

#if WASM_ENABLE_PERF_PROFILING != 0
    os_printf("============= Spawned thread ===========\n");
    wasm_runtime_dump_perf_profiling(module_inst);
    os_printf("========================================\n");
#endif

    /* Remove exec_env */
    wasm_cluster_del_exec_env_internal(cluster, exec_env, false);
    /* Destroy exec_env */
    wasm_exec_env_destroy_internal(exec_env);
    /* Routine exit, destroy instance */
    wasm_runtime_deinstantiate_internal(module_inst, true);

    os_mutex_unlock(&cluster->lock);

    os_mutex_unlock(&cluster_list_lock);

    os_thread_exit(ret);
    return ret;
}

int32
wasm_cluster_create_thread(WASMExecEnv *exec_env,
                           wasm_module_inst_t module_inst,
                           bool is_aux_stack_allocated, uint64 aux_stack_start,
                           uint32 aux_stack_size,
                           void *(*thread_routine)(void *), void *arg)
{
    WASMCluster *cluster;
    WASMExecEnv *new_exec_env;
    korp_tid tid;

    cluster = wasm_exec_env_get_cluster(exec_env);
    bh_assert(cluster);

    os_mutex_lock(&cluster->lock);

    if (cluster->has_exception || cluster->processing) {
        goto fail1;
    }

    new_exec_env =
        wasm_exec_env_create_internal(module_inst, exec_env->wasm_stack_size);
    if (!new_exec_env)
        goto fail1;

    if (is_aux_stack_allocated) {
        /* Set aux stack for current thread */
        if (!wasm_exec_env_set_aux_stack(new_exec_env, aux_stack_start,
                                         aux_stack_size)) {
            goto fail2;
        }
        new_exec_env->is_aux_stack_allocated = true;
    }
    else {
        /* Disable aux stack */
        new_exec_env->aux_stack_boundary = 0;
        new_exec_env->aux_stack_bottom = UINTPTR_MAX;
        new_exec_env->is_aux_stack_allocated = false;
    }

    /* Inherit suspend_flags of parent thread */
    new_exec_env->suspend_flags.flags =
        (exec_env->suspend_flags.flags & WASM_SUSPEND_FLAG_INHERIT_MASK);

    if (!wasm_cluster_add_exec_env(cluster, new_exec_env))
        goto fail2;

    new_exec_env->thread_start_routine = thread_routine;
    new_exec_env->thread_arg = arg;

    os_mutex_lock(&new_exec_env->wait_lock);

    if (0
        != os_thread_create(&tid, thread_manager_start_routine,
                            (void *)new_exec_env,
                            APP_THREAD_STACK_SIZE_DEFAULT)) {
        os_mutex_unlock(&new_exec_env->wait_lock);
        goto fail3;
    }

    /* Wait until the new_exec_env->handle is set to avoid it is
       illegally accessed after unlocking cluster->lock */
    os_cond_wait(&new_exec_env->wait_cond, &new_exec_env->wait_lock);
    os_mutex_unlock(&new_exec_env->wait_lock);

    os_mutex_unlock(&cluster->lock);

    return 0;

fail3:
    wasm_cluster_del_exec_env_internal(cluster, new_exec_env, false);
fail2:
    wasm_exec_env_destroy_internal(new_exec_env);
fail1:
    os_mutex_unlock(&cluster->lock);

    return -1;
}

bool
wasm_cluster_dup_c_api_imports(WASMModuleInstanceCommon *module_inst_dst,
                               const WASMModuleInstanceCommon *module_inst_src)
{
    /* workaround about passing instantiate-linking information */
    CApiFuncImport **new_c_api_func_imports = NULL;
    CApiFuncImport *c_api_func_imports = NULL;
    uint32 import_func_count = 0;
    uint32 size_in_bytes = 0;

    if (module_inst_src->module_type == Wasm_Module_Bytecode) {
        new_c_api_func_imports =
            &(((WASMModuleInstance *)module_inst_dst)->c_api_func_imports);
        c_api_func_imports =
            ((const WASMModuleInstance *)module_inst_src)->c_api_func_imports;
        import_func_count =
            ((WASMModule *)(((const WASMModuleInstance *)module_inst_src)
                                ->module))
                ->import_function_count;
    }

    if (import_func_count != 0 && c_api_func_imports) {
        size_in_bytes = sizeof(CApiFuncImport) * import_func_count;
        *new_c_api_func_imports = wasm_runtime_malloc(size_in_bytes);
        if (!(*new_c_api_func_imports))
            return false;

        bh_memcpy_s(*new_c_api_func_imports, size_in_bytes, c_api_func_imports,
                    size_in_bytes);
    }
    return true;
}

/* Check whether the exec_env is in one of all clusters, the caller
   should add lock to the cluster list before calling us */
static bool
clusters_have_exec_env(WASMExecEnv *exec_env)
{
    WASMCluster *cluster = bh_list_first_elem(cluster_list);
    WASMExecEnv *node;

    while (cluster) {
        os_mutex_lock(&cluster->lock);
        node = bh_list_first_elem(&cluster->exec_env_list);

        while (node) {
            if (node == exec_env) {
                bh_assert(exec_env->cluster == cluster);
                os_mutex_unlock(&cluster->lock);
                return true;
            }
            node = bh_list_elem_next(node);
        }
        os_mutex_unlock(&cluster->lock);

        cluster = bh_list_elem_next(cluster);
    }

    return false;
}

int32
wasm_cluster_join_thread(WASMExecEnv *exec_env, void **ret_val)
{
    korp_tid handle;

    os_mutex_lock(&cluster_list_lock);

    if (!clusters_have_exec_env(exec_env) || exec_env->thread_is_detached) {
        /* Invalid thread, thread has exited or thread has been detached */
        if (ret_val)
            *ret_val = NULL;
        os_mutex_unlock(&cluster_list_lock);
        return 0;
    }

    /* A failed self-join must not register a waiter: it would suppress the
     * worker's automatic detach on exit without anyone owning join cleanup.
     * Check while exec_env is protected; it may be destroyed by native join.
     */
    if (exec_env->handle == os_self_thread()) {
        os_mutex_unlock(&cluster_list_lock);
        return -1;
    }

    os_mutex_lock(&exec_env->wait_lock);
    exec_env->wait_count++;
    handle = exec_env->handle;
    os_mutex_unlock(&exec_env->wait_lock);

    os_mutex_unlock(&cluster_list_lock);

    return os_thread_join(handle, ret_val);
}

int32
wasm_cluster_detach_thread(WASMExecEnv *exec_env)
{
    int32 ret = 0;

    os_mutex_lock(&cluster_list_lock);
    if (!clusters_have_exec_env(exec_env)) {
        /* Invalid thread or the thread has exited */
        os_mutex_unlock(&cluster_list_lock);
        return 0;
    }
    if (exec_env->wait_count == 0 && !exec_env->thread_is_detached) {
        /* Only detach current thread when there is no other thread
           joining it, otherwise let the system resources for the
           thread be released after joining */
        ret = os_thread_detach(exec_env->handle);
        exec_env->thread_is_detached = true;
    }
    os_mutex_unlock(&cluster_list_lock);
    return ret;
}

void
wasm_cluster_exit_thread(WASMExecEnv *exec_env, void *retval)
{
    WASMCluster *cluster;
    WASMModuleInstanceCommon *module_inst;

#ifdef OS_ENABLE_HW_BOUND_CHECK
    if (exec_env->jmpbuf_stack_top) {
        /* Store the return value in exec_env */
        exec_env->thread_ret_value = retval;

        WASM_SUSPEND_FLAGS_FETCH_OR(exec_env->suspend_flags,
                                    WASM_SUSPEND_FLAG_EXIT);

        /* Pop all jmpbuf_node except the last one */
        while (exec_env->jmpbuf_stack_top->prev) {
            wasm_exec_env_pop_jmpbuf(exec_env);
        }
        os_longjmp(exec_env->jmpbuf_stack_top->jmpbuf, 1);
        return;
    }
#endif

    cluster = wasm_exec_env_get_cluster(exec_env);
    bh_assert(cluster);

    /* Free aux stack space */
    if (exec_env->is_aux_stack_allocated)
        wasm_cluster_free_aux_stack(exec_env,
                                    (uint64)exec_env->aux_stack_bottom);

    /* App exit the thread, free the resources before exit native thread */
    free_thread_sub_modules(exec_env->module_inst);

    os_mutex_lock(&cluster_list_lock);

    os_mutex_lock(&cluster->lock);

    /* Detach the native thread here to ensure the resources are freed */
    if (exec_env->wait_count == 0 && !exec_env->thread_is_detached) {
        /* Only detach current thread when there is no other thread
           joining it, otherwise let the system resources for the
           thread be released after joining */
        os_thread_detach(exec_env->handle);
        /* No need to set exec_env->thread_is_detached to true here
           since we will exit soon */
    }

    module_inst = exec_env->module_inst;

    /* Remove exec_env */
    wasm_cluster_del_exec_env_internal(cluster, exec_env, false);
    /* Destroy exec_env */
    wasm_exec_env_destroy_internal(exec_env);
    /* Routine exit, destroy instance */
    wasm_runtime_deinstantiate_internal(module_inst, true);

    os_mutex_unlock(&cluster->lock);

    os_mutex_unlock(&cluster_list_lock);

    os_thread_exit(retval);
}

static void
set_thread_end_flags(WASMExecEnv *exec_env, uint32 flags)
{
    os_mutex_lock(&exec_env->wait_lock);

    WASM_SUSPEND_FLAGS_FETCH_OR(exec_env->suspend_flags, flags);

    os_mutex_unlock(&exec_env->wait_lock);
}

/* Whether exec_env is one that `ended` names. It may have been freed, so it
   serves only to compare. Assumes that the lock of its cluster is locked */
typedef bool (*ended_test)(const WASMExecEnv *exec_env, const void *ended);

#ifdef OS_ENABLE_WAKEUP_BLOCKING_OP
static bool
interrupt_blocked_threads(ended_test test, const void *ended)
{
    WASMCluster *cluster;
    WASMExecEnv *exec_env;
    bool any = false;

    os_mutex_lock(&cluster_list_lock);
    for (cluster = bh_list_first_elem(cluster_list); cluster;
         cluster = bh_list_elem_next(cluster)) {
        os_mutex_lock(&cluster->lock);
        for (exec_env = bh_list_first_elem(&cluster->exec_env_list); exec_env;
             exec_env = bh_list_elem_next(exec_env)) {
            if (test(exec_env, ended)
                && wasm_runtime_interrupt_blocking_op(exec_env))
                any = true;
        }
        os_mutex_unlock(&cluster->lock);
    }
    os_mutex_unlock(&cluster_list_lock);
    return any;
}
#endif

/* Wait until the threads whose end flags were set leave their blocking
   operations. One may take long to leave, so the caller must not have any
   locks: the other threads need them. */
static void
wake_ended_threads(ended_test test, const void *ended)
{
#ifdef OS_ENABLE_WAKEUP_BLOCKING_OP
    /* POSIX has no way to unmask a signal and block atomically, so one that
       comes between the two is lost, and it is sent again */
    while (interrupt_blocked_threads(test, ended))
        os_usleep(50 * 1000);
#else
    (void)test;
    (void)ended;
#endif
}

static bool
is_exec_env(const WASMExecEnv *exec_env, const void *ended)
{
    return exec_env == ended;
}

static bool
is_in_cluster(const WASMExecEnv *exec_env, const void *ended)
{
    return exec_env->cluster == ended;
}

static void
clear_thread_trap_flag(WASMExecEnv *exec_env)
{
    os_mutex_lock(&exec_env->wait_lock);
    WASM_SUSPEND_FLAGS_FETCH_AND(exec_env->suspend_flags,
                                 ~WASM_SUSPEND_FLAG_TRAP);
    os_mutex_unlock(&exec_env->wait_lock);
}

int32
wasm_cluster_cancel_thread(WASMExecEnv *exec_env)
{
    os_mutex_lock(&cluster_list_lock);

    if (!exec_env->cluster) {
        os_mutex_unlock(&cluster_list_lock);
        return 0;
    }

    if (!clusters_have_exec_env(exec_env)) {
        /* Invalid thread or the thread has exited */
        goto final;
    }

    set_thread_end_flags(exec_env, WASM_SUSPEND_FLAG_TERMINATE);

final:
    os_mutex_unlock(&cluster_list_lock);
    wake_ended_threads(is_exec_env, exec_env);

    return 0;
}

static void
terminate_thread_visitor(void *node, void *user_data)
{
    WASMExecEnv *curr_exec_env = (WASMExecEnv *)node;
    WASMExecEnv *exec_env = (WASMExecEnv *)user_data;

    if (curr_exec_env == exec_env)
        return;

    wasm_cluster_cancel_thread(curr_exec_env);
    wasm_cluster_join_thread(curr_exec_env, NULL);
}

void
wasm_cluster_terminate_all(WASMCluster *cluster)
{
    os_mutex_lock(&cluster->lock);
    join_threads(cluster, terminate_thread_visitor, NULL);
    os_mutex_unlock(&cluster->lock);
}

void
wasm_cluster_terminate_all_except_self(WASMCluster *cluster,
                                       WASMExecEnv *exec_env)
{
    os_mutex_lock(&cluster->lock);
    join_threads(cluster, terminate_thread_visitor, exec_env);
    os_mutex_unlock(&cluster->lock);
}

static void
wait_for_thread_visitor(void *node, void *user_data)
{
    WASMExecEnv *curr_exec_env = (WASMExecEnv *)node;
    WASMExecEnv *exec_env = (WASMExecEnv *)user_data;

    if (curr_exec_env == exec_env)
        return;

    wasm_cluster_join_thread(curr_exec_env, NULL);
}

void
wasm_cluster_wait_for_all(WASMCluster *cluster)
{
    os_mutex_lock(&cluster->lock);
    join_threads(cluster, wait_for_thread_visitor, NULL);
    os_mutex_unlock(&cluster->lock);
}

void
wasm_cluster_wait_for_all_except_self(WASMCluster *cluster,
                                      WASMExecEnv *exec_env)
{
    os_mutex_lock(&cluster->lock);
    join_threads(cluster, wait_for_thread_visitor, exec_env);
    os_mutex_unlock(&cluster->lock);
}

bool
wasm_cluster_register_destroy_callback(void (*callback)(WASMCluster *))
{
    DestroyCallBackNode *node;

    if (!(node = wasm_runtime_malloc(sizeof(DestroyCallBackNode)))) {
        LOG_ERROR("thread manager error: failed to allocate memory");
        return false;
    }
    node->destroy_cb = callback;
    bh_list_insert(destroy_callback_list, node);
    return true;
}

void
wasm_cluster_suspend_thread(WASMExecEnv *exec_env)
{
    /* Set the suspend flag */
    WASM_SUSPEND_FLAGS_FETCH_OR(exec_env->suspend_flags,
                                WASM_SUSPEND_FLAG_SUSPEND);
}

static void
suspend_thread_visitor(void *node, void *user_data)
{
    WASMExecEnv *curr_exec_env = (WASMExecEnv *)node;
    WASMExecEnv *exec_env = (WASMExecEnv *)user_data;

    if (curr_exec_env == exec_env)
        return;

    wasm_cluster_suspend_thread(curr_exec_env);
}

void
wasm_cluster_suspend_all(WASMCluster *cluster)
{
    os_mutex_lock(&cluster->lock);
    traverse_list(&cluster->exec_env_list, suspend_thread_visitor, NULL);
    os_mutex_unlock(&cluster->lock);
}

void
wasm_cluster_suspend_all_except_self(WASMCluster *cluster,
                                     WASMExecEnv *exec_env)
{
    os_mutex_lock(&cluster->lock);
    traverse_list(&cluster->exec_env_list, suspend_thread_visitor,
                  (void *)exec_env);
    os_mutex_unlock(&cluster->lock);
}

void
wasm_cluster_resume_thread(WASMExecEnv *exec_env)
{
    WASM_SUSPEND_FLAGS_FETCH_AND(exec_env->suspend_flags,
                                 ~WASM_SUSPEND_FLAG_SUSPEND);
    os_cond_signal(&exec_env->wait_cond);
}

static void
resume_thread_visitor(void *node, void *user_data)
{
    WASMExecEnv *curr_exec_env = (WASMExecEnv *)node;

    wasm_cluster_resume_thread(curr_exec_env);
}

void
wasm_cluster_resume_all(WASMCluster *cluster)
{
    os_mutex_lock(&cluster->lock);
    traverse_list(&cluster->exec_env_list, resume_thread_visitor, NULL);
    os_mutex_unlock(&cluster->lock);
}

struct spread_exception_data {
    const WASMException *exception;
    /* what the exception sets in each exec_env */
    uint32 flags;
};

static void
set_exception_visitor(void *node, void *user_data)
{
    const struct spread_exception_data *data = user_data;
    WASMExecEnv *exec_env = (WASMExecEnv *)node;

    WASMModuleInstance *wasm_inst =
        (WASMModuleInstance *)get_module_inst(exec_env);

    wasm_store_exception(wasm_inst, data->exception);

    /* End the code of the thread, which may be in a loop */
    if (data->exception->id != WASM_EXCE_NONE) {
        set_thread_end_flags(exec_env, data->flags);
    }
    else {
        clear_thread_trap_flag(exec_env);
    }
}

/* Assumes cluster->lock is locked */
static void
spread_exception(WASMCluster *cluster, const WASMException *exception,
                 uint32 flags)
{
    struct spread_exception_data data = { exception, flags };

    cluster->has_exception = exception->id != WASM_EXCE_NONE;
    traverse_list(&cluster->exec_env_list, set_exception_visitor, &data);
}

#if WASM_ENABLE_DUMP_CALL_STACK != 0
/* Save the stack frames of the crashed thread into the cluster. exec_env may be
   the one of another thread, which goes on and changes its frames: that one
   writes them when it ends. Assumes cluster->lock is locked. */
static void
keep_exception_frames(WASMCluster *cluster, WASMExecEnv *exec_env)
{
    WASMModuleInstance *module_inst =
        (WASMModuleInstance *)get_module_inst(exec_env);

    bh_vector_destroy(&cluster->exception_frames);
    /* With a callback, nothing reads these frames */
    if (module_inst->module_type != Wasm_Module_Bytecode
        || wasm_interp_has_failed_call_callback())
        return;

    /* A call of another thread sets the handle before its first frame, and
       waits for this lock to do it */
    os_mutex_lock(&exec_env->wait_lock);
    if (exec_env->handle == os_self_thread()
        && wasm_interp_create_call_stack(exec_env)) {
        exception_lock(module_inst);
        wasm_frame_vec_clone_internal(module_inst->frames,
                                      &cluster->exception_frames);
        exception_unlock(module_inst);
    }
    os_mutex_unlock(&exec_env->wait_lock);
}
#endif

bool
wasm_clusters_set_exception(WASMModuleInstanceCommon *module_inst,
                            const WASMException *exception)
{
    WASMExecEnv *exec_env = lock_exec_env_of(module_inst);
    WASMCluster *cluster;

    if (!exec_env)
        return false;
    cluster = exec_env->cluster;
#if WASM_ENABLE_DUMP_CALL_STACK != 0
    if (exception->id != WASM_EXCE_NONE)
        keep_exception_frames(cluster, exec_env);
#endif
    spread_exception(cluster, exception, WASM_SUSPEND_FLAG_TRAP);
    unlock_cluster(cluster);
    if (exception->id != WASM_EXCE_NONE)
        wake_ended_threads(is_in_cluster, cluster);
    return true;
}

typedef bool (*exec_env_test)(const WASMExecEnv *exec_env,
                              const WASMModuleInstanceCommon *module_inst);

static bool
is_owned(const WASMExecEnv *exec_env,
         const WASMModuleInstanceCommon *module_inst)
{
    return exec_env->owner_inst == module_inst;
}

static bool
runs_in(const WASMExecEnv *exec_env,
        const WASMModuleInstanceCommon *module_inst)
{
    return exec_env->module_inst == module_inst;
}

/* Assumes cluster->lock is locked */
static bool
any_exec_env(WASMCluster *cluster, exec_env_test test,
             const WASMModuleInstanceCommon *module_inst)
{
    WASMExecEnv *exec_env = bh_list_first_elem(&cluster->exec_env_list);

    while (exec_env && !test(exec_env, module_inst))
        exec_env = bh_list_elem_next(exec_env);
    return exec_env != NULL;
}

static bool
is_in_cluster_of_instance(const WASMExecEnv *exec_env, const void *ended)
{
    return any_exec_env(exec_env->cluster, is_owned, ended)
           || any_exec_env(exec_env->cluster, runs_in, ended);
}

void
wasm_clusters_stop(WASMModuleInstanceCommon *module_inst, WASMExceptionId id)
{
    const WASMException exception = wasm_make_exception(id, NULL);
    WASMCluster *cluster;

    os_mutex_lock(&cluster_list_lock);
    for (cluster = bh_list_first_elem(cluster_list); cluster;
         cluster = bh_list_elem_next(cluster)) {
        uint32 flags = 0;

        os_mutex_lock(&cluster->lock);
        if (any_exec_env(cluster, is_owned, module_inst))
            flags = WASM_SUSPEND_FLAG_TRAP | WASM_SUSPEND_FLAG_STOP;
        /* the call from another instance traps, and that one goes on */
        else if (any_exec_env(cluster, runs_in, module_inst))
            flags = WASM_SUSPEND_FLAG_TRAP;
        if (flags) {
#if WASM_ENABLE_DUMP_CALL_STACK != 0
            /* Each thread that ends writes its own */
            bh_vector_destroy(&cluster->exception_frames);
#endif
            spread_exception(cluster, &exception, flags);
        }
        os_mutex_unlock(&cluster->lock);
    }
    os_mutex_unlock(&cluster_list_lock);
    wake_ended_threads(is_in_cluster_of_instance, module_inst);
}

void
wasm_clusters_clear_trap(WASMModuleInstanceCommon *module_inst)
{
    const WASMException none = { .id = WASM_EXCE_NONE };
    WASMCluster *cluster;

    os_mutex_lock(&cluster_list_lock);
    for (cluster = bh_list_first_elem(cluster_list); cluster;
         cluster = bh_list_elem_next(cluster)) {
        os_mutex_lock(&cluster->lock);
        if (any_exec_env(cluster, is_owned, module_inst))
            spread_exception(cluster, &none, 0);
        os_mutex_unlock(&cluster->lock);
    }
    os_mutex_unlock(&cluster_list_lock);
}

static void
set_custom_data_visitor(void *node, void *user_data)
{
    WASMExecEnv *curr_exec_env = (WASMExecEnv *)node;
    WASMModuleInstanceCommon *module_inst = get_module_inst(curr_exec_env);

    wasm_runtime_set_custom_data_internal(module_inst, user_data);
}

void
wasm_cluster_spread_custom_data(WASMModuleInstanceCommon *module_inst,
                                void *custom_data)
{
    WASMExecEnv *exec_env = lock_exec_env_of(module_inst);

    if (exec_env == NULL) {
        /* Maybe threads have not been started yet. */
        wasm_runtime_set_custom_data_internal(module_inst, custom_data);
    }
    else {
        traverse_list(&exec_env->cluster->exec_env_list,
                      set_custom_data_visitor, custom_data);
        unlock_cluster(exec_env->cluster);
    }
}

#if WASM_ENABLE_MODULE_INST_CONTEXT != 0
struct inst_set_context_data {
    void *key;
    void *ctx;
};

static void
set_context_visitor(void *node, void *user_data)
{
    WASMExecEnv *curr_exec_env = (WASMExecEnv *)node;
    WASMModuleInstanceCommon *module_inst = get_module_inst(curr_exec_env);
    const struct inst_set_context_data *data = user_data;

    wasm_runtime_set_context(module_inst, data->key, data->ctx);
}

void
wasm_cluster_set_context(WASMModuleInstanceCommon *module_inst, void *key,
                         void *ctx)
{
    WASMExecEnv *exec_env = lock_exec_env_of(module_inst);

    if (exec_env == NULL) {
        /* Maybe threads have not been started yet. */
        wasm_runtime_set_context(module_inst, key, ctx);
    }
    else {
        struct inst_set_context_data data = { key, ctx };

        traverse_list(&exec_env->cluster->exec_env_list, set_context_visitor,
                      &data);
        unlock_cluster(exec_env->cluster);
    }
}
#endif /* WASM_ENABLE_MODULE_INST_CONTEXT != 0 */

static bool
has_any_flag(WASMExecEnv *exec_env, uint32 mask)
{
    os_mutex_lock(&exec_env->wait_lock);
    bool has_any =
        (WASM_SUSPEND_FLAGS_GET(exec_env->suspend_flags) & mask) != 0;
    os_mutex_unlock(&exec_env->wait_lock);

    return has_any;
}

bool
wasm_cluster_is_thread_terminated(WASMExecEnv *exec_env)
{
    return has_any_flag(exec_env, WASM_SUSPEND_FLAG_END_MASK);
}

bool
wasm_cluster_is_ended_for_good(WASMExecEnv *exec_env)
{
    return has_any_flag(exec_env, WASM_SUSPEND_FLAG_FOR_GOOD_MASK);
}

/* Whether this thread is in a call of the exec_env. A call of another one sets
   the handle, with the lock, before its first frame. */
static bool
runs_here(WASMExecEnv *exec_env)
{
    os_mutex_lock(&exec_env->wait_lock);
    bool runs = exec_env->handle == os_self_thread()
                && wasm_exec_env_get_cur_frame(exec_env);
    os_mutex_unlock(&exec_env->wait_lock);

    return runs;
}

bool
wasm_clusters_find_exec_env_to_call(WASMModuleInstanceCommon *module_inst,
                                    WASMExecEnv **p_exec_env)
{
    WASMModuleInstance *wasm_inst = (WASMModuleInstance *)module_inst;
    WASMCluster *cluster;
    WASMExecEnv *exec_env;
    bool any_ended = false, any_stopped = false, any_goes_on = false;

    *p_exec_env = NULL;
    os_mutex_lock(&cluster_list_lock);
    for (cluster = bh_list_first_elem(cluster_list); cluster && !*p_exec_env;
         cluster = bh_list_elem_next(cluster)) {
        os_mutex_lock(&cluster->lock);
        for (exec_env = bh_list_first_elem(&cluster->exec_env_list); exec_env;
             exec_env = bh_list_elem_next(exec_env)) {
            if (exec_env->module_inst != module_inst)
                continue;
            if (runs_here(exec_env)) {
                *p_exec_env = exec_env;
                break;
            }
            if (!wasm_cluster_is_ended_for_good(exec_env))
                any_goes_on = true;
            else
                any_ended = true;
            any_stopped |= has_any_flag(exec_env, WASM_SUSPEND_FLAG_STOP);
        }
        os_mutex_unlock(&cluster->lock);
    }
    os_mutex_unlock(&cluster_list_lock);

    if (*p_exec_env || any_goes_on || !any_ended)
        return true;
    if (any_stopped && !wasm_copy_exception(wasm_inst, NULL))
        wasm_set_exception_local(wasm_inst, WASM_STOP_EXCEPTION);
    return false;
}

void
exception_lock(WASMModuleInstance *module_inst)
{
    os_mutex_lock(&GetModuleInstanceExtraCommon(module_inst)->exception_lock);
}

void
exception_unlock(WASMModuleInstance *module_inst)
{
    os_mutex_unlock(&GetModuleInstanceExtraCommon(module_inst)->exception_lock);
}

void
wasm_cluster_traverse_lock(WASMExecEnv *exec_env)
{
    WASMCluster *cluster = wasm_exec_env_get_cluster(exec_env);
    bh_assert(cluster);
    os_mutex_lock(&cluster->lock);
}

void
wasm_cluster_traverse_unlock(WASMExecEnv *exec_env)
{
    WASMCluster *cluster = wasm_exec_env_get_cluster(exec_env);
    bh_assert(cluster);
    os_mutex_unlock(&cluster->lock);
}
