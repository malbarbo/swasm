/*
 * Copyright (C) 2019 Intel Corporation.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 * Changed by the authors of swasm from the file of WAMR
 */

#ifndef _WASM_C_API_INTERNAL_H
#define _WASM_C_API_INTERNAL_H

#include "include/wasm_c_api.h"
#include "runtime/wasm_runtime_common.h"

#ifndef own
#define own
#endif

/* Vectors */
/* we will malloc resource for the vector's data field */
/* we will release resource of data */
/* caller needs to take care resource for the vector itself */
#define DEFAULT_VECTOR_INIT_LENGTH (64)

WASM_DECLARE_VEC(instance, *)
WASM_DECLARE_VEC(module, *)
WASM_DECLARE_VEC(store, *)

/* Runtime Environment */
struct wasm_engine_t {
    uint32 ref_count;
    /* list of wasm_module_ex_t */
    Vector modules;
    /* list of stores which are classified according to tids */
    Vector stores_by_tid;
};

struct wasm_store_t {
    /* maybe should remove the list */
    wasm_module_vec_t *modules;
    wasm_instance_vec_t *instances;
    Vector *foreigns;
};

/* Type Representations */
struct wasm_valtype_t {
    wasm_valkind_t kind;
};

struct wasm_functype_t {
    uint32 extern_kind;
    /* gona to new and delete own */
    wasm_valtype_vec_t *params;
    wasm_valtype_vec_t *results;
};

struct wasm_globaltype_t {
    uint32 extern_kind;
    /* gona to new and delete own */
    wasm_valtype_t *val_type;
    wasm_mutability_t mutability;
};

struct wasm_tabletype_t {
    uint32 extern_kind;
    wasm_valtype_t *val_type;
    wasm_limits_t limits;
};

struct wasm_memorytype_t {
    uint32 extern_kind;
    wasm_limits_t limits;
};

struct wasm_externtype_t {
    uint32 extern_kind;
    /* reserved space */
    uint8 data[1];
};

struct wasm_importtype_t {
    wasm_name_t *module_name;
    wasm_name_t *name;
    wasm_externtype_t *extern_type;
};

struct wasm_exporttype_t {
    wasm_name_t *name;
    wasm_externtype_t *extern_type;
};

/* Runtime Objects */
enum wasm_reference_kind {
    WASM_REF_foreign,
    WASM_REF_func,
    WASM_REF_global,
    WASM_REF_memory,
    WASM_REF_table,
};

struct wasm_host_info {
    void *info;
    void (*finalizer)(void *);
};

struct wasm_host_global;

struct wasm_ref_t {
    wasm_store_t *store;
    enum wasm_reference_kind kind;
    struct wasm_host_info host_info;
    uint32 ref_idx_rt;
    WASMModuleInstanceCommon *inst_comm_rt;
    /* of a WASM_REF_global, as in wasm_global_t */
    uint8 *global_data;
    struct wasm_host_global *host_global;
    /* the object a ref of WASM_REF_foreign counts, which may outlive the
       store; NULL for the other kinds */
    wasm_foreign_t *foreign;
};

struct wasm_trap_t {
    /* WASM_EXCE_HOST if the host made it */
    WASMExceptionId exception;
    wasm_byte_vec_t *message;
    Vector *frames;
};

struct wasm_foreign_t {
    wasm_store_t *store;
    enum wasm_reference_kind kind;
    struct wasm_host_info host_info;
    int32 ref_cnt;
    uint32 foreign_idx_rt;
    WASMModuleInstanceCommon *inst_comm_rt;
};

/* An import that becomes the one of an instance when nothing else can fail. The
   start function runs before, and the host may delete the import in it: so the
   object of an import has the list of these, and its delete makes `import`
   NULL in each one. The start function may also make another instance with the
   same import, so there may be more than one. */
struct wasm_import_to_fill {
    /* NULL too for a global that has a value */
    wasm_extern_t *import;
    /* among the imports of its kind */
    uint32 idx;
    struct wasm_import_to_fill *next;
};

/* The env of a host function that has a finalizer, which the function, its
   copies and the instances that import it share. The last one runs it. */
struct wasm_func_env {
    void *env;
    void (*finalizer)(void *);
    uint32 ref_cnt;
};

struct wasm_func_t {
    wasm_store_t *store;
    wasm_name_t *module_name;
    wasm_name_t *name;
    struct wasm_import_to_fill *to_fill;
    uint16 kind;

    struct wasm_host_info host_info;
    wasm_functype_t *type;
    uint16 param_count;
    uint16 result_count;

    bool with_env;
    union {
        wasm_func_callback_t cb;
        struct callback_ext {
            void *env;
            wasm_func_callback_with_env_t cb;
            /* NULL if env has no finalizer */
            struct wasm_func_env *shared;
        } cb_env;
    } u;
    /*
     * an index in both functions runtime instance lists
     * of interpreter mode and aot mode
     */
    uint32 func_idx_rt;
    WASMModuleInstanceCommon *inst_comm_rt;
    WASMFunctionInstanceCommon *func_comm_rt;
};

/* The value of a global of the host, which the global, its copies, its refs
   and the instances that import it share. The last one frees it. */
struct wasm_host_global {
    uint32 ref_cnt;
    wasm_mutability_t mutability;
    wasm_val_t value;
};

struct wasm_global_t {
    wasm_store_t *store;
    wasm_name_t *module_name;
    wasm_name_t *name;
    struct wasm_import_to_fill *to_fill;
    uint16 kind;

    struct wasm_host_info host_info;
    wasm_globaltype_t *type;
    /* where its value is, which says what global it is; NULL for a
       placeholder that no instance has */
    uint8 *data;
    /* NULL for the one of an instance */
    struct wasm_host_global *host;
    /*
     * an index in both global runtime instance lists
     * of interpreter mode and aot mode
     */
    uint32 global_idx_rt;
    WASMModuleInstanceCommon *inst_comm_rt;
};

struct wasm_memory_t {
    wasm_store_t *store;
    wasm_name_t *module_name;
    wasm_name_t *name;
    struct wasm_import_to_fill *to_fill;
    uint16 kind;

    struct wasm_host_info host_info;
    wasm_memorytype_t *type;
    /*
     * an index in both memory runtime instance lists
     * of interpreter mode and aot mode
     */
    uint32 memory_idx_rt;
    WASMModuleInstanceCommon *inst_comm_rt;
};

struct wasm_table_t {
    wasm_store_t *store;
    wasm_name_t *module_name;
    wasm_name_t *name;
    struct wasm_import_to_fill *to_fill;
    uint16 kind;

    struct wasm_host_info host_info;
    wasm_tabletype_t *type;
    /*
     * an index in both table runtime instance lists
     * of interpreter mode and aot mode
     */
    uint32 table_idx_rt;
    WASMModuleInstanceCommon *inst_comm_rt;
};

struct wasm_extern_t {
    wasm_store_t *store;
    wasm_name_t *module_name;
    wasm_name_t *name;
    struct wasm_import_to_fill *to_fill;
    wasm_externkind_t kind;
    /* reserved space */
    uint8 data[1];
};

/* What an instance shares with an import, which the host may delete before it:
   the env of a function, the value of a global, or nothing */
struct wasm_kept_import {
    struct wasm_func_env *env;
    struct wasm_host_global *global;
};

struct wasm_instance_t {
    wasm_store_t *store;
    wasm_extern_vec_t *exports;
    struct wasm_host_info host_info;
    WASMModuleInstanceCommon *inst_comm_rt;
    /* one of each import */
    struct wasm_kept_import *kept_imports;
    uint32 kept_import_count;
};

wasm_ref_t *
wasm_ref_new_internal(wasm_store_t *store, enum wasm_reference_kind kind,
                      uint32 obj_idx_rt,
                      WASMModuleInstanceCommon *inst_comm_rt);

wasm_func_t *
wasm_func_new_internal(wasm_store_t *store, uint32 func_idx_rt,
                       WASMModuleInstanceCommon *inst_comm_rt);

wasm_global_t *
wasm_global_new_internal(wasm_store_t *store, uint32 global_idx_rt,
                         WASMModuleInstanceCommon *inst_comm_rt);

wasm_memory_t *
wasm_memory_new_internal(wasm_store_t *store, uint32 memory_idx_rt,
                         WASMModuleInstanceCommon *inst_comm_rt);

wasm_table_t *
wasm_table_new_internal(wasm_store_t *store, uint32 table_idx_rt,
                        WASMModuleInstanceCommon *inst_comm_rt);

void
wasm_frame_vec_clone_internal(Vector *src, Vector *out);
#endif /* _WASM_C_API_INTERNAL_H */
