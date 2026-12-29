/*
 * Copyright (C) 2019 Intel Corporation.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 * Changed by the authors of swasm from the file of WAMR
 */

#ifndef _WASM_RUNTIME_H
#define _WASM_RUNTIME_H

#include "interp/wasm.h"
#include "util/bh_atomic.h"
#include "util/bh_bitmap.h"
#include "util/bh_hashmap.h"
#include "runtime/wasm_runtime_common.h"
#include "runtime/wasm_exec_env.h"

#if WASM_ENABLE_STRINGREF != 0
#include "gc/string_object.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define EXCEPTION_BUF_LEN 128

typedef struct WASMModuleInstance WASMModuleInstance;
typedef struct WASMFunctionInstance WASMFunctionInstance;
typedef struct WASMMemoryInstance WASMMemoryInstance;
typedef struct WASMTableInstance WASMTableInstance;
typedef struct WASMGlobalInstance WASMGlobalInstance;
#if WASM_ENABLE_TAGS != 0
typedef struct WASMTagInstance WASMTagInstance;
#endif

/**
 * AOT code reads the instances of the interpreter and those of an AOT module
 * at the same offsets, which must not depend on the size of a pointer.
 * Same for the memory instance and table instance.
 * We use the macro DefPointer to define some related pointer fields.
 */
#define DefPointer(type, field) type field

typedef enum WASMExceptionID {
    EXCE_UNREACHABLE = 0,
    EXCE_OUT_OF_MEMORY,
    EXCE_OUT_OF_BOUNDS_MEMORY_ACCESS,
    EXCE_INTEGER_OVERFLOW,
    EXCE_INTEGER_DIVIDE_BY_ZERO,
    EXCE_INVALID_CONVERSION_TO_INTEGER,
    EXCE_INVALID_FUNCTION_TYPE_INDEX,
    EXCE_INVALID_FUNCTION_INDEX,
    EXCE_UNDEFINED_ELEMENT,
    EXCE_UNINITIALIZED_ELEMENT,
    EXCE_CALL_UNLINKED_IMPORT_FUNC,
    EXCE_NATIVE_STACK_OVERFLOW,
    EXCE_UNALIGNED_ATOMIC,
    EXCE_AUX_STACK_OVERFLOW,
    EXCE_AUX_STACK_UNDERFLOW,
    EXCE_OUT_OF_BOUNDS_TABLE_ACCESS,
    EXCE_OPERAND_STACK_OVERFLOW,
    EXCE_FAILED_TO_COMPILE_FAST_JIT_FUNC,
    /* GC related exceptions */
    EXCE_NULL_FUNC_OBJ,
    EXCE_NULL_STRUCT_OBJ,
    EXCE_NULL_ARRAY_OBJ,
    EXCE_NULL_I31_OBJ,
    EXCE_NULL_REFERENCE,
    EXCE_FAILED_TO_CREATE_RTT_TYPE,
    EXCE_FAILED_TO_CREATE_STRUCT_OBJ,
    EXCE_FAILED_TO_CREATE_ARRAY_OBJ,
    EXCE_FAILED_TO_CREATE_EXTERNREF_OBJ,
    EXCE_CAST_FAILURE,
    EXCE_ARRAY_IDX_OOB,
    EXCE_FAILED_TO_CREATE_STRING,
    EXCE_FAILED_TO_CREATE_STRINGREF,
    EXCE_FAILED_TO_CREATE_STRINGVIEW,
    EXCE_FAILED_TO_ENCODE_STRING,
    EXCE_ALREADY_THROWN,
    EXCE_NUM,
} WASMExceptionID;

typedef union {
    uint64 u64;
    uint32 u32[2];
} MemBound;

struct WASMMemoryInstance {
    /* Module type */
    uint32 module_type;

    /* Whether the memory is shared */
    uint8 is_shared_memory;

    /* Whether the memory has 64-bit memory addresses */
    uint8 is_memory64;

    /* Reference count of the memory instance:
         0: non-shared memory, > 0: shared memory */
    bh_atomic_16_t ref_count;

    /* Four-byte paddings to ensure the layout of WASMMemoryInstance is the same
     * in both 64-bit and 32-bit */
    uint8 _paddings[4];

    /* Number bytes per page */
    uint32 num_bytes_per_page;
    /* Current page count */
    uint32 cur_page_count;
    /* Maximum page count */
    uint32 max_page_count;
    /* Memory data size */
    uint64 memory_data_size;
    /**
     * Memory data begin address, Note:
     *   the app-heap might be inserted in to the linear memory,
     *   when memory is re-allocated, the heap data and memory data
     *   must be copied to new memory also
     */
    DefPointer(uint8 *, memory_data);
    /* Memory data end address */
    DefPointer(uint8 *, memory_data_end);

    /* Heap data base address */
    DefPointer(uint8 *, heap_data);
    /* Heap data end address */
    DefPointer(uint8 *, heap_data_end);
    /* The heap created */
    DefPointer(void *, heap_handle);
    /* TODO: use it to replace the g_shared_memory_lock */
    DefPointer(korp_mutex *, memory_lock);
};

/* WASMTableInstance is used to represent table instance in
 * runtime, to compute the table element address with index
 * we need to know the element type and the element ref type.
 * For pointer type, it's 32-bit or 64-bit, align up to 8 bytes
 * to simplify the computation.
 * And each struct member should be 4-byte or 8-byte aligned.
 */
struct WASMTableInstance {
    /* The element type */
    uint8 elem_type;
    uint8 is_table64;
    uint8 __padding__[6];
    union {
#if WASM_ENABLE_GC != 0
        WASMRefType *elem_ref_type;
#endif
        uint64 __padding__;
    } elem_ref_type;
    /* Current size */
    uint32 cur_size;
    /* Maximum size */
    uint32 max_size;
    /* Table elements */
    table_elem_type_t elems[1];
};

struct WASMGlobalInstance {
    /* value type, VALUE_TYPE_I32/I64/F32/F64 */
    uint8 type;
    /* mutable or constant */
    bool is_mutable;
    /* data offset to the address of initial_value, started from the end of
     * WASMMemoryInstance(start of WASMGlobalInstance)*/
    uint32 data_offset;
    /* initial value */
    WASMValue initial_value;
#if WASM_ENABLE_GC != 0
    WASMRefType *ref_type;
#endif
#if WASM_ENABLE_MULTI_MODULE != 0
    /* just for import, keep the reference here */
    WASMModuleInstance *import_module_inst;
    WASMGlobalInstance *import_global_inst;
#endif
};

struct WASMFunctionInstance {
    /* whether it is import function or WASM function */
    bool is_import_func;
#if WASM_ENABLE_FAST_INTERP != 0
    bool wide_params_valid;
#endif
    /* parameter count */
    uint16 param_count;
    /* local variable count, 0 for import function */
    uint16 local_count;
    /* cell num of parameters */
    uint16 param_cell_num;
    /* cell num of return type */
    uint16 ret_cell_num;
#if WASM_ENABLE_FAST_INTERP == 0
    /* cell num of local variables, 0 for import function. The fast interpreter
       may change the one of the WASMFunction when it translates the function,
       so it has no copy here. */
    uint16 local_cell_num;
#endif
#if WASM_ENABLE_FAST_INTERP != 0
    uint16 result_count;
    /* Which parameters take two cells, the first one in the lowest bit. Only
       if wide_params_valid, which is false with a v128 or with more parameters
       than there are bits. */
    uint16 wide_params;
#endif
    uint16 *local_offsets;
#if WASM_ENABLE_FAST_INTERP != 0 && WASM_ENABLE_MULTI_MEMORY != 0
    /* The instance of the hot memory of the function (see
       WASMFunction.hot_memidx), NULL for an import or with no memory */
    WASMMemoryInstance *hot_memory;
#endif
    /* parameter types */
    uint8 *param_types;
    /* local types, NULL for import function */
    uint8 *local_types;
    union {
        WASMFunctionImport *func_import;
        WASMFunction *func;
    } u;
#if WASM_ENABLE_MULTI_MODULE != 0
    /* The instance whose functions this one is in: a frame of the stack may
       be of any of the linked modules */
    WASMModuleInstance *module_inst;
    WASMModuleInstance *import_module_inst;
    WASMFunctionInstance *import_func_inst;
#endif
#if WASM_ENABLE_PERF_PROFILING != 0
    /* total execution time */
    uint64 total_exec_time;
    /* total execution count */
    uint32 total_exec_cnt;
    /* children execution time */
    uint64 children_exec_time;
#endif
};

/* The cells of the frame of a native function, which the marks of the GC
   follow: its params and its results share them */
static inline uint32
wasm_native_frame_cell_num(const WASMFunctionInstance *func)
{
    return func->param_cell_num > func->ret_cell_num ? func->param_cell_num
                                                     : func->ret_cell_num;
}

#if WASM_ENABLE_TAGS != 0
struct WASMTagInstance {
    bool is_import_tag;
    /* tag attribute */
    uint8 attribute;
    /* tag type index */
    uint32 type;
    union {
        WASMTagImport *tag_import;
        WASMTag *tag;
    } u;

#if WASM_ENABLE_MULTI_MODULE != 0
    WASMModuleInstance *import_module_inst;
    WASMTagInstance *import_tag_inst;
#endif
};
#endif

#if WASM_ENABLE_EXCE_HANDLING != 0
/* The instance that defines a tag: an imported tag is the one it was linked
   to, so the modules that share a tag catch each other's throws of it */
static inline const WASMTagInstance *
wasm_tag_defining_instance(const WASMTagInstance *tag)
{
#if WASM_ENABLE_MULTI_MODULE != 0
    while (tag->is_import_tag && tag->import_tag_inst)
        tag = tag->import_tag_inst;
#endif
    return tag;
}

static inline WASMFuncType *
wasm_tag_type(const WASMTagInstance *tag)
{
    return tag->is_import_tag ? tag->u.tag_import->tag_type
                              : tag->u.tag->tag_type;
}

/* Write default values, zeroes and null references, for an exception of the
   tag */
static inline void
wasm_tag_default_values(const WASMTagInstance *tag, uint32 *cells)
{
    const WASMFuncType *type = wasm_tag_type(tag);
    uint32 i, cell_num;

    for (i = 0; i < type->param_count; i++) {
        cell_num = wasm_value_type_cell_num(type->types[i]);
#if WASM_ENABLE_GC == 0 && WASM_ENABLE_REF_TYPES != 0
        if (type->types[i] == VALUE_TYPE_FUNCREF
            || type->types[i] == VALUE_TYPE_EXTERNREF)
            *cells = NULL_REF;
        else
#endif
            memset(cells, 0, sizeof(uint32) * cell_num);
        cells += cell_num;
    }
}

/* Each instance has tags of its own */
static inline bool
wasm_is_same_tag(const WASMTagInstance *tag1, const WASMTagInstance *tag2)
{
    tag1 = wasm_tag_defining_instance(tag1);
    tag2 = wasm_tag_defining_instance(tag2);
#if WASM_ENABLE_MULTI_MODULE != 0 && WASM_ENABLE_GC != 0 \
    && WASM_ENABLE_THREAD_MGR != 0
    /* The sub modules of a thread's instance don't share theirs (see
       get_linked_inst), so two instances of a module share its tags */
    return tag1->u.tag == tag2->u.tag;
#else
    return tag1 == tag2;
#endif
}
#endif
typedef struct WASMExportFuncInstance {
    char *name;
    WASMFunctionInstance *function;
} WASMExportFuncInstance;

typedef struct WASMExportGlobInstance {
    char *name;
    WASMGlobalInstance *global;
} WASMExportGlobInstance;

typedef struct WASMExportTabInstance {
    char *name;
    WASMTableInstance *table;
} WASMExportTabInstance;

typedef struct WASMExportMemInstance {
    char *name;
    WASMMemoryInstance *memory;
} WASMExportMemInstance;

#if WASM_ENABLE_TAGS != 0
typedef struct WASMExportTagInstance {
    char *name;
    WASMTagInstance *tag;
} WASMExportTagInstance;
#endif

/* wasm-c-api import function info */
typedef struct CApiFuncImport {
    /* host func pointer after linked */
    void *func_ptr_linked;
    /* whether the host func has env argument */
    bool with_env_arg;
    /* the env argument of the host func */
    void *env_arg;
} CApiFuncImport;

/* wasm-c-api import global info */
typedef struct CApiGlobalImport {
    WASMValue value;
    /* whether the host gave it */
    bool is_linked;
} CApiGlobalImport;

/* The common part of WASMModuleInstanceExtra and AOTModuleInstanceExtra */
typedef struct WASMModuleInstanceExtraCommon {
#if WASM_ENABLE_MODULE_INST_CONTEXT != 0
    void *contexts[WASM_MAX_INSTANCE_CONTEXTS];
#endif
#if WASM_CONFIGURABLE_BOUNDS_CHECKS != 0
    /* Disable bounds checks or not */
    bool disable_bounds_checks;
#endif
#if WASM_ENABLE_BULK_MEMORY != 0
    bh_bitmap *data_dropped;
#endif
#if WASM_ENABLE_REF_TYPES != 0
    bh_bitmap *elem_dropped;
#endif

#if WASM_ENABLE_GC != 0
    /* The gc heap memory pool */
    uint8 *gc_heap_pool;
    /* The size of the address space reserved for the pool, where the heap
       grows; 0 when it was allocated and keeps its size */
    uint32 gc_heap_reserved;
    /* The gc heap created */
    void *gc_heap_handle;
    /* The instance that owns the gc heap: this one, or the first of those
       linked to it, since a reference can go from any of them to any other.
       NULL in the instance of a thread. */
    struct WASMModuleInstanceCommon *gc_heap_owner;
    /* The next of the instances that use the owner's gc heap, the owner
       being the first */
    struct WASMModuleInstanceCommon *gc_heap_next_inst;
    /* In the owner, the exec_envs created for those instances */
    struct WASMExecEnv *gc_heap_exec_envs;
    /* In the owner, how many times the GC is paused */
    uint32 gc_heap_pause_count;
    /* In the owner, the lock of the three fields above */
    korp_mutex gc_heap_lock;
    /* The references of the element segments, resolved once when the instance
       is created. An item of a segment is a constant expression, and the spec
       evaluates it exactly once, at instantiation; every later read of the
       segment -- `table.init`, `array.new_elem`, `array.init_elem` -- must
       hand back that same reference rather than evaluate the expression
       again. Slot i points at segment i's `value_count` references, and is
       nulled when the segment is dropped. */
    WASMObjectRef **elem_seg_refs;
#endif
#if WASM_ENABLE_MULTI_MODULE != 0
    /* Whether its instantiation failed, and it lives only for the references
       that the others may have to it */
    bool is_failed;
#if WASM_ENABLE_GC == 0
    /* The first of the linked instances, NULL until this one is linked. With
       GC, gc_heap_owner and gc_heap_next_inst are the same list. */
    struct WASMModuleInstanceCommon *link_root;
    /* The next of the linked instances, link_root being the first */
    struct WASMModuleInstanceCommon *next_linked_inst;
#endif
#endif
#if WASM_ENABLE_THREAD_MGR != 0
    korp_mutex exception_lock;
#endif
} WASMModuleInstanceExtraCommon;

#if WASM_ENABLE_GC != 0
/* a power of 2, so that the modulo is a mask */
#define FUNC_OBJ_CACHE_SIZE 64
#endif

/* Extra info of WASM module instance for interpreter/jit mode */
typedef struct WASMModuleInstanceExtra {
    WASMModuleInstanceExtraCommon common;

    WASMGlobalInstance *globals;
    WASMFunctionInstance *functions;

    uint32 global_count;
    uint32 function_count;

#if WASM_ENABLE_MULTI_MODULE != 0 && WASM_ENABLE_GC == 0
    /* A function reference is an index in the functions of all the linked
       instances, and those of the first one come first. This is the index of
       the first function of this one. */
    uint32 func_ref_base;
    /* In the first of them, the index after the last function */
    uint32 func_ref_end;
#endif

    WASMFunctionInstance *start_function;
    WASMFunctionInstance *malloc_function;
    WASMFunctionInstance *free_function;
    WASMFunctionInstance *retain_function;

    RunningMode running_mode;

#if WASM_ENABLE_MULTI_MODULE != 0
    bh_list sub_module_inst_list_head;
    bh_list *sub_module_inst_list;
#endif

#if WASM_ENABLE_TAGS != 0
    uint32 tag_count;
    uint32 export_tag_count;
    WASMTagInstance *tags;
    WASMExportTagInstance *export_tags;
    void **import_tag_ptrs;
#endif

#if WASM_ENABLE_MEMORY_PROFILING != 0
    uint32 max_aux_stack_used;
#endif

#if WASM_ENABLE_GC != 0
    /* The last objects ref.func made, each at the index of its function modulo
       the size, or NULL. They aren't roots: a reclaim empties the cache. */
    WASMFuncObjectRef func_obj_cache[FUNC_OBJ_CACHE_SIZE];
#endif
} WASMModuleInstanceExtra;

struct AOTFuncPerfProfInfo;

struct WASMModuleInstance {
    /* Module instance type, for module instance loaded from
       WASM bytecode binary, this field is Wasm_Module_Bytecode;
       for module instance loaded from AOT file, this field is
       Wasm_Module_AoT, and this structure should be treated as
       AOTModuleInstance structure. */
    uint32 module_type;

    uint32 memory_count;
    DefPointer(WASMMemoryInstance **, memories);

    /* global and table info */
    uint32 global_data_size;
    uint32 table_count;
    DefPointer(uint8 *, global_data);
    /* For AOTModuleInstance, it denotes `AOTTableInstance *` */
    DefPointer(WASMTableInstance **, tables);

    /* import func ptrs + llvm jit func ptrs */
    DefPointer(void **, func_ptrs);

    /* function type indexes */
    DefPointer(uint32 *, func_type_indexes);

    uint32 export_func_count;
    uint32 export_global_count;
    uint32 export_memory_count;
    uint32 export_table_count;
    /* For AOTModuleInstance, it denotes `AOTFunctionInstance *` */
    DefPointer(WASMExportFuncInstance *, export_functions);
    DefPointer(WASMExportGlobInstance *, export_globals);
    DefPointer(WASMExportMemInstance *, export_memories);
    DefPointer(WASMExportTabInstance *, export_tables);

    /* The exception buffer of wasm interpreter for current thread. */
    char cur_exception[EXCEPTION_BUF_LEN];

    /* The WASM module or AOT module, for AOTModuleInstance,
       it denotes `AOTModule *` */
    DefPointer(WASMModule *, module);

    DefPointer(WASMExecEnv *, exec_env_singleton);
    /* Array of function pointers to import functions,
       not available in AOTModuleInstance */
    DefPointer(void **, import_func_ptrs);
    /* Array of function pointers to fast jit functions,
       not available in AOTModuleInstance:
       Only when the multi-tier JIT macros are all enabled and the running
       mode of current module instance is set to Mode_Fast_JIT, runtime
       will allocate new memory for it, otherwise it always points to the
       module->fast_jit_func_ptrs */
    DefPointer(void **, fast_jit_func_ptrs);
    /* The custom data that can be set/get by wasm_{get|set}_custom_data */
    DefPointer(void *, custom_data);
    /* Stack frames, used in call stack dump and perf profiling */
    DefPointer(Vector *, frames);
    /* Function performance profiling info list, only available
       in AOTModuleInstance */
    DefPointer(struct AOTFuncPerfProfInfo *, func_perf_profilings);
    DefPointer(CApiFuncImport *, c_api_func_imports);
    /* Pointer to the exec env currently used */
    DefPointer(WASMExecEnv *, cur_exec_env);
    /* WASM/AOT module extra info, for AOTModuleInstance,
       it denotes `AOTModuleInstanceExtra *` */
    DefPointer(WASMModuleInstanceExtra *, e);

    /* Default WASM operand stack size */
    uint32 default_wasm_stack_size;
    uint32 reserved[7];

    /*
     * +------------------------------+ <-- memories
     * | WASMMemoryInstance[mem_count], mem_count is always 1 for LLVM JIT/AOT
     * +------------------------------+ <-- global_data
     * | global data
     * +------------------------------+ <-- tables
     * | WASMTableInstance[table_count]
     * +------------------------------+ <-- e
     * | WASMModuleInstanceExtra
     * +------------------------------+
     */
    union {
        uint64 _make_it_8_byte_aligned_;
        WASMMemoryInstance memory_instances[1];
        uint8 bytes[1];
    } global_table_data;
};

struct WASMInterpFrame;
typedef struct WASMInterpFrame WASMRuntimeFrame;

#if WASM_ENABLE_MULTI_MODULE != 0
typedef struct WASMSubModInstNode {
    bh_list_link l;
    /* point to a string pool */
    const char *module_name;
    WASMModuleInstance *module_inst;
} WASMSubModInstNode;
#endif

/**
 * Return the code block of a function.
 *
 * @param func the WASM function instance
 *
 * @return the code block of the function
 */
static inline uint8 *
wasm_get_func_code(WASMFunctionInstance *func)
{
#if WASM_ENABLE_FAST_INTERP == 0
    return func->is_import_func ? NULL : func->u.func->code;
#else
    return func->is_import_func ? NULL : func->u.func->code_compiled;
#endif
}

/**
 * Return the code block end of a function.
 *
 * @param func the WASM function instance
 *
 * @return the code block end of the function
 */
static inline uint8 *
wasm_get_func_code_end(WASMFunctionInstance *func)
{
#if WASM_ENABLE_FAST_INTERP == 0
    return func->is_import_func ? NULL
                                : func->u.func->code + func->u.func->code_size;
#else
    return func->is_import_func
               ? NULL
               : func->u.func->code_compiled + func->u.func->code_compiled_size;
#endif
}

WASMModule *
wasm_load(uint8 *buf, uint32 size,
#if WASM_ENABLE_MULTI_MODULE != 0
          bool main_module,
#endif
          const LoadArgs *args, char *error_buf, uint32 error_buf_size);

WASMModule *
wasm_load_from_sections(WASMSection *section_list, char *error_buf,
                        uint32 error_buf_size);

void
wasm_unload(WASMModule *module);

bool
wasm_resolve_symbols(WASMModule *module);

bool
wasm_resolve_import_func(const WASMModule *module,
                         WASMFunctionImport *function);

WASMModuleInstance *
wasm_instantiate(WASMModule *module, WASMModuleInstance *parent,
                 WASMExecEnv *exec_env_main,
                 const struct InstantiationArgs2 *args, char *error_buf,
                 uint32 error_buf_size);

void
wasm_dump_perf_profiling(const WASMModuleInstance *module_inst);

double
wasm_summarize_wasm_execute_time(const WASMModuleInstance *inst);

double
wasm_get_wasm_func_exec_time(const WASMModuleInstance *inst,
                             const char *func_name);

void
wasm_deinstantiate(WASMModuleInstance *module_inst, bool is_sub_inst);

bool
wasm_set_running_mode(WASMModuleInstance *module_inst,
                      RunningMode running_mode);

WASMFunctionInstance *
wasm_lookup_function(const WASMModuleInstance *module_inst, const char *name);

WASMMemoryInstance *
wasm_lookup_memory(const WASMModuleInstance *module_inst, const char *name);

#if WASM_ENABLE_MULTI_MODULE != 0
WASMGlobalInstance *
wasm_lookup_global(const WASMModuleInstance *module_inst, const char *name);

WASMTableInstance *
wasm_lookup_table(const WASMModuleInstance *module_inst, const char *name);

#if WASM_ENABLE_TAGS != 0
WASMTagInstance *
wasm_lookup_tag(const WASMModuleInstance *module_inst, const char *name,
                const char *signature);
#endif

#endif

bool
wasm_call_function(WASMExecEnv *exec_env, WASMFunctionInstance *function,
                   unsigned argc, uint32 argv[]);

/* The paths that lead to a call of it are unlikely: the interpreter keeps
   registers and the code of its handlers for the others */
#ifdef __GNUC__
__attribute__((cold))
#endif
void
wasm_set_exception(WASMModuleInstance *module, const char *exception);

/* Set the exception of this instance only, not of the other threads of its
   cluster as wasm_set_exception does */
void
wasm_set_exception_local(WASMModuleInstance *module, const char *exception);

void
wasm_set_exception_with_id(WASMModuleInstance *module_inst, uint32 id);

const char *
wasm_get_exception(WASMModuleInstance *module);

/**
 * @brief Copy exception in buffer passed as parameter. Thread-safe version of
 * `wasm_get_exception()`
 * @note Buffer size must be no smaller than EXCEPTION_BUF_LEN
 * @return true if exception found
 */
bool
wasm_copy_exception(WASMModuleInstance *module_inst, char *exception_buf);

uint64
wasm_module_malloc_internal(WASMModuleInstance *module_inst,
                            WASMExecEnv *exec_env, uint64 size,
                            void **p_native_addr);

uint64
wasm_module_realloc_internal(WASMModuleInstance *module_inst,
                             WASMExecEnv *exec_env, uint64 ptr, uint64 size,
                             void **p_native_addr);

void
wasm_module_free_internal(WASMModuleInstance *module_inst,
                          WASMExecEnv *exec_env, uint64 ptr);

uint64
wasm_module_malloc(WASMModuleInstance *module_inst, uint64 size,
                   void **p_native_addr);

uint64
wasm_module_realloc(WASMModuleInstance *module_inst, uint64 ptr, uint64 size,
                    void **p_native_addr);

void
wasm_module_free(WASMModuleInstance *module_inst, uint64 ptr);

uint64
wasm_module_dup_data(WASMModuleInstance *module_inst, const char *src,
                     uint64 size);

/**
 * Check whether the app address and the buf is inside the linear memory,
 * and convert the app address into native address
 */
bool
wasm_check_app_addr_and_convert(WASMModuleInstance *module_inst, bool is_str,
                                uint64 app_buf_addr, uint64 app_buf_size,
                                void **p_native_addr);

/* The memory that native functions and the app heap use: the one exported as
   "memory", as in WASI, or else memory 0 */
WASMMemoryInstance *
wasm_get_default_memory(WASMModuleInstance *module_inst);

WASMMemoryInstance *
wasm_get_memory_with_idx(WASMModuleInstance *module_inst, uint32 index);

bool
wasm_enlarge_memory(WASMModuleInstance *module_inst, uint32 inc_page_count);

/* p_prev_page_count, if not NULL, gets the size that the growth started from,
   which another thread can change until the lock of the memory is taken */
bool
wasm_enlarge_memory_with_idx(WASMModuleInstance *module_inst,
                             uint32 inc_page_count, uint32 memidx,
                             uint32 *p_prev_page_count);

bool
wasm_call_indirect(WASMExecEnv *exec_env, uint32 tbl_idx, uint32 elem_idx,
                   uint32 argc, uint32 argv[]);

#if WASM_ENABLE_THREAD_MGR != 0
bool
wasm_set_aux_stack(WASMExecEnv *exec_env, uint64 start_offset, uint32 size);

bool
wasm_get_aux_stack(WASMExecEnv *exec_env, uint64 *start_offset, uint32 *size);
#endif

void
wasm_get_module_mem_consumption(const WASMModule *module,
                                WASMModuleMemConsumption *mem_conspn);

void
wasm_get_module_inst_mem_consumption(const WASMModuleInstance *module,
                                     WASMModuleInstMemConsumption *mem_conspn);

#if WASM_ENABLE_REF_TYPES != 0 || WASM_ENABLE_GC != 0
static inline bool
wasm_elem_is_active(uint32 mode)
{
    return (mode & 0x1) == 0x0;
}

static inline bool
wasm_elem_is_passive(uint32 mode)
{
    return (mode & 0x1) == 0x1;
}

static inline bool
wasm_elem_is_declarative(uint32 mode)
{
    return (mode & 0x3) == 0x3;
}

bool
wasm_enlarge_table(WASMModuleInstance *module_inst, uint32 table_idx,
                   uint32 inc_entries, table_elem_type_t init_val);
#endif /* WASM_ENABLE_REF_TYPES != 0 || WASM_ENABLE_GC != 0 */

#if WASM_ENABLE_EXCE_HANDLING != 0
/* Hold an exception of tag as the pending one of exec_env, with room for its
   values in exec_env->exception_cells */
bool
wasm_hold_exception(WASMModuleInstance *module_inst,
                    struct WASMExecEnv *exec_env, const WASMTagInstance *tag);

/* Whether the exception a call came back with is one its caller can catch:
   a wasm exception nothing caught below it, or the C++ exception that
   libc_builtin raises, which is tag 0. The exception is cleared if so, and
   exec_env holds it. */
bool
wasm_take_exception(WASMModuleInstance *module_inst,
                    struct WASMExecEnv *exec_env);

/* The outermost call into wasm returns: the exception that exec_env holds, if
   any, becomes a trap */
void
wasm_trap_held_exception(WASMModuleInstance *module_inst,
                         struct WASMExecEnv *exec_env);

/* An exception that a native function holds while it calls into wasm, which
   may throw and catch others */
typedef struct WASMSavedException {
    struct WASMSavedException *next;
    const WASMTagInstance *tag;
    uint32 *cells;
    uint32 cell_capacity;
} WASMSavedException;

/* A call into wasm begins: if exec_env holds an exception, keep it in saved
   and hold none */
void
wasm_save_held_exception(struct WASMExecEnv *exec_env,
                         WASMSavedException *saved);

/* The call, into module_inst, returns: unless it ended with an exception of
   its own, hold again the one kept in saved */
void
wasm_restore_held_exception(WASMModuleInstance *module_inst,
                            struct WASMExecEnv *exec_env,
                            WASMSavedException *saved);

#if WASM_ENABLE_FAST_INTERP == 0
typedef struct WASMCaughtException {
    struct WASMCaughtException *next;
    /* the block of the handler, on the wasm stack: one further in has a higher
       address */
    const void *block;
    const WASMTagInstance *tag;
    uint32 size;
    /* The values, and after them the indexes of the cells with a reference,
       ref_count of them: a branch out of the handler leaves this behind, and
       the instance of the tag may be gone when the GC comes */
    uint32 cell_num;
    uint32 ref_count;
    uint32 cells[1];
} WASMCaughtException;

/* Forget the exceptions caught by the handler of block and by the ones
   further in */
void
wasm_drop_caught_exceptions(struct WASMExecEnv *exec_env, const void *block);

/* Keep the exception that exec_env holds as the one the handler of block
   caught */
bool
wasm_save_caught_exception(WASMModuleInstance *module_inst,
                           struct WASMExecEnv *exec_env, const void *block);

/* Hold again the exception that the handler of block caught */
bool
wasm_rethrow_caught_exception(WASMModuleInstance *module_inst,
                              struct WASMExecEnv *exec_env, const void *block);
#endif

#if WASM_ENABLE_GC != 0
/* The object for the exception that exec_env holds, which catch_ref and
   catch_all_ref push, or NULL with an exception set. This may run the GC. */
WASMObjectRef
wasm_create_exn_obj(WASMModuleInstance *module_inst,
                    struct WASMExecEnv *exec_env);

/* Hold the exception of obj, the operand of throw_ref, which may be null */
bool
wasm_hold_exn_obj(WASMModuleInstance *module_inst, struct WASMExecEnv *exec_env,
                  WASMObjectRef obj);

/* Add the references among the exceptions of exec_env to the roots of heap */
bool
wasm_add_exception_roots(struct WASMExecEnv *exec_env, void *heap);
#endif
#endif

#if WASM_ENABLE_GC == 0
/* Get the reference to a function of the instance */
static inline uint32
wasm_get_func_ref(const WASMModuleInstance *module_inst, uint32 func_idx)
{
#if WASM_ENABLE_MULTI_MODULE != 0
    return module_inst->e->func_ref_base + func_idx;
#else
    (void)module_inst;
    return func_idx;
#endif
}

/* Get the index of the function a reference that isn't null refers to. It is
   not less than function_count if the function is of another instance. */
static inline uint32
wasm_func_ref_to_idx(const WASMModuleInstance *module_inst, uint32 func_ref)
{
#if WASM_ENABLE_MULTI_MODULE != 0
    return func_ref - module_inst->e->func_ref_base;
#else
    (void)module_inst;
    return func_ref;
#endif
}

/* Evaluate an item of an element segment */
table_elem_type_t
wasm_get_elem_seg_item(const WASMModuleInstance *module_inst,
                       const InitializerExpression *item);
#endif /* end of WASM_ENABLE_GC == 0 */

#if WASM_ENABLE_MULTI_MODULE != 0
/* Whether an element of a table, a function reference that isn't null, was
   made by another instance */
static inline bool
wasm_table_elem_is_of_other_inst(const WASMModuleInstance *module_inst,
                                 table_elem_type_t elem)
{
#if WASM_ENABLE_GC == 0
    return wasm_func_ref_to_idx(module_inst, (uint32)elem)
           >= module_inst->e->function_count;
#else
    return wasm_func_obj_is_of_other_inst((WASMFuncObjectRef)elem, module_inst);
#endif
}

/* The same as wasm_link_func_obj below, for such an element. Without GC it may
   also be an unknown function, if the host wrote it. */
WASMFunctionInstance *
wasm_link_table_elem(WASMModuleInstance *module_inst, table_elem_type_t elem,
                     const WASMFuncType *expected_type,
                     WASMFunctionInstance *linked);
#endif

#if WASM_ENABLE_GC != 0
void *
wasm_create_func_obj(WASMModuleInstance *module_inst, uint32 func_idx,
                     bool throw_exce, char *error_buf, uint32 error_buf_size);

#if WASM_ENABLE_MULTI_MODULE != 0
/**
 * Get the function that an object made by another instance refers to, in the
 * form module_inst calls it: one of its own functions, or *linked, filled as
 * an import linked to that function.
 *
 * @param expected_type the type of a call_indirect, or NULL not to check it
 * @param linked used only until the call returns
 *
 * @return the function, or NULL if the type doesn't match, with the exception
 *   set in module_inst
 */
WASMFunctionInstance *
wasm_link_func_obj(WASMModuleInstance *module_inst, WASMFuncObjectRef func_obj,
                   const WASMFuncType *expected_type,
                   WASMFunctionInstance *linked);
#endif

/* Evaluate every element segment item once and keep the resulting references
   on the instance, in `e->common.elem_seg_refs`. */
bool
wasm_resolve_elem_segments(WASMModuleInstance *module_inst,
                           WASMGlobalInstance *globals, char *error_buf,
                           uint32 error_buf_size);

/* Forget the references of one element segment. The segment has been dropped
   -- by `elem.drop`, or by instantiation for an active or a declarative one --
   so it is empty from now on and what it held becomes collectable. The
   references themselves live in the single block `elem_seg_refs` heads, which
   only deinstantiation gives back. */
static inline void
wasm_drop_elem_seg_refs(WASMModuleInstanceExtraCommon *common, uint32 seg_idx)
{
    if (common->elem_seg_refs)
        common->elem_seg_refs[seg_idx] = NULL;
}

/* The bytes a data segment still offers. A segment is spent once its contents
   have been laid down -- an active one at instantiation, a passive one at
   `data.drop` -- and reads as empty from then on, even though the module goes
   on holding the original bytes. */
static inline void
wasm_get_data_seg_view(WASMModuleInstance *module_inst, uint32 seg_idx,
                       uint8 **p_data, uint32 *p_len)
{
#if WASM_ENABLE_BULK_MEMORY != 0
    if (bh_bitmap_get_bit(module_inst->e->common.data_dropped, seg_idx)) {
        *p_data = NULL;
        *p_len = 0;
        return;
    }
#endif
    *p_data = module_inst->module->data_segments[seg_idx]->data;
    *p_len = module_inst->module->data_segments[seg_idx]->data_length;
}

/* The references an element segment still offers. A dropped segment has no
   slot left, and reads as empty from then on. */
static inline void
wasm_get_elem_seg_view(WASMModuleInstance *module_inst, uint32 seg_idx,
                       WASMObjectRef **p_refs, uint32 *p_len)
{
    *p_refs = module_inst->e->common.elem_seg_refs
                  ? module_inst->e->common.elem_seg_refs[seg_idx]
                  : NULL;
    *p_len =
        *p_refs ? module_inst->module->table_segments[seg_idx].value_count : 0;
}

bool
wasm_traverse_gc_rootset(WASMModuleInstance *module_inst, void *heap);

bool
wasm_traverse_exec_env_gc_rootset(WASMExecEnv *exec_env, void *heap);

#endif

static inline WASMTableInstance *
wasm_get_table_inst(const WASMModuleInstance *module_inst, uint32 tbl_idx)
{
    /* careful, it might be a table in another module */
    WASMTableInstance *tbl_inst = module_inst->tables[tbl_idx];

    bh_assert(tbl_inst);
    return tbl_inst;
}

#if WASM_ENABLE_DUMP_CALL_STACK != 0

#if WASM_ENABLE_COPY_CALL_STACK != 0
uint32
wasm_interp_copy_callstack(WASMExecEnv *exec_env, WASMCApiFrame *buffer,
                           uint32 length, uint32 skip_n, char *error_buf,
                           uint32_t error_buf_size);
#endif // WASM_ENABLE_COPY_CALL_STACK

bool
wasm_interp_create_call_stack(struct WASMExecEnv *exec_env);

/**
 * @brief Dump wasm call stack or get the size
 *
 * @param exec_env the execution environment
 * @param print whether to print to stdout or not
 * @param buf buffer to store the dumped content
 * @param len length of the buffer
 *
 * @return when print is true, return the bytes printed out to stdout; when
 * print is false and buf is NULL, return the size required to store the
 * callstack content; when print is false and buf is not NULL, return the size
 * dumped to the buffer, 0 means error and data in buf may be invalid
 */
uint32
wasm_interp_dump_call_stack(struct WASMExecEnv *exec_env, bool print, char *buf,
                            uint32 len);

/* Whether wasm_runtime_set_failed_call_callback gave a callback */
bool
wasm_interp_has_failed_call_callback(void);

/* Gives the frames of a call from the host that ends with an exception to the
   callback, or prints them. They are still on the stack. */
void
wasm_interp_report_failed_call(struct WASMExecEnv *exec_env);
#endif

const uint8 *
wasm_loader_get_custom_section(WASMModule *module, const char *name,
                               uint32 *len);

#if WASM_ENABLE_GC != 0
/* array.init_data and array.init_elem, for the interpreters and for the code
   of LLVM: false with an exception if array_obj is null or a range is out of
   bounds, even one of no elements */
bool
wasm_array_init_data(WASMModuleInstance *module_inst, uint32 seg_index,
                     uint32 array_offset, uint32 data_seg_offset,
                     WASMArrayObjectRef array_obj, uint32 elem_size,
                     uint32 len);

bool
wasm_array_init_elem(WASMModuleInstance *module_inst, uint32 seg_index,
                     uint32 array_offset, uint32 elem_seg_offset,
                     WASMArrayObjectRef array_obj, uint32 len);
#endif

#if WASM_ENABLE_LIBC_WASI != 0 && WASM_ENABLE_MULTI_MODULE != 0
void
wasm_propagate_wasi_args(WASMModule *module);
#endif

#if WASM_ENABLE_THREAD_MGR != 0
void
exception_lock(WASMModuleInstance *module_inst);
void
exception_unlock(WASMModuleInstance *module_inst);
#else
#define exception_lock(module_inst) (void)(module_inst)
#define exception_unlock(module_inst) (void)(module_inst)
#endif

bool
wasm_check_utf8_str(const uint8 *str, uint32 len);

char *
wasm_const_str_list_insert(const uint8 *str, uint32 len, WASMModule *module,
                           bool is_load_from_file_buf, char *error_buf,
                           uint32 error_buf_size);

/* A copy of the string, which the module owns, made without looking for an
   equal one: for many strings, of which most are different */
char *
wasm_const_str_list_copy(const uint8 *str, uint32 len, WASMModule *module,
                         char *error_buf, uint32 error_buf_size);

bool
wasm_set_module_name(WASMModule *module, const char *name, char *error_buf,
                     uint32_t error_buf_size);

const char *
wasm_get_module_name(WASMModule *module);

#if WASM_ENABLE_STRINGREF != 0
bool
wasm_string_memory_range(WASMModuleInstance *module_inst, uint32 mem_idx,
                         uint32 addr, uint32 units, uint32 unit_size,
                         uint8 **p_addr);

uint32
wasm_string_view_length(WASMString view, StringViewType type);

WASMString
wasm_string_view_slice(WASMString view, uint32 start, uint32 end,
                       StringViewType type);

WASMString
wasm_string_view_iter_slice(WASMString view, uint32 pos, uint32 count);

uint32
wasm_string_view_iter_next(WASMStringviewIterObjectRef iter);

uint32
wasm_string_view_wtf8_advance(WASMString view, uint32 pos, uint32 bytes);
#endif

#ifdef __cplusplus
}
#endif

#endif /* end of _WASM_RUNTIME_H */
