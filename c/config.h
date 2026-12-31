/*
 * Copyright (C) 2019 Intel Corporation.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 * Changed by the authors of swasm from the file of WAMR
 */

#ifndef _CONFIG_H_
#define _CONFIG_H_

/* Macro defaults. The value of each macro comes from its compilation flag:
 * cmake/runtime.cmake turns SWASM_BUILD_<NAME> into -D<MACRO>=1 or -D<MACRO>=0,
 * after it resolves the default of the flag and what it depends on.
 * The #ifndef blocks below are for what the build does not name. Test macros
 * with `#if <MACRO> != 0`. */

/* clang-format off */
#if !defined(BUILD_TARGET_X86_64) \
    && !defined(BUILD_TARGET_AMD_64) \
    && !defined(BUILD_TARGET_AARCH64) \
    && !defined(BUILD_TARGET_X86_32) \
    && !defined(BUILD_TARGET_ARM) \
    && !defined(BUILD_TARGET_ARM_VFP) \
    && !defined(BUILD_TARGET_THUMB) \
    && !defined(BUILD_TARGET_THUMB_VFP) \
    && !defined(BUILD_TARGET_MIPS) \
    && !defined(BUILD_TARGET_XTENSA) \
    && !defined(BUILD_TARGET_RISCV64_LP64D) \
    && !defined(BUILD_TARGET_RISCV64_LP64) \
    && !defined(BUILD_TARGET_RISCV32_ILP32D) \
    && !defined(BUILD_TARGET_RISCV32_ILP32F) \
    && !defined(BUILD_TARGET_RISCV32_ILP32) \
    && !defined(BUILD_TARGET_ARC)
/* clang-format on */
#if defined(__x86_64__) || defined(__x86_64)
#define BUILD_TARGET_X86_64
#elif defined(__amd64__) || defined(__amd64)
#define BUILD_TARGET_AMD_64
#elif defined(__aarch64__)
#define BUILD_TARGET_AARCH64
#elif defined(__i386__) || defined(__i386) || defined(i386)
#define BUILD_TARGET_X86_32
#elif defined(__thumb__)
#define BUILD_TARGET_THUMB
#elif defined(__arm__)
#define BUILD_TARGET_ARM
#elif defined(__mips__) || defined(__mips) || defined(mips)
#define BUILD_TARGET_MIPS
#elif defined(__XTENSA__)
#define BUILD_TARGET_XTENSA
#elif defined(__riscv) && (__riscv_xlen == 64)
#define BUILD_TARGET_RISCV64_LP64D
#elif defined(__riscv) && (__riscv_xlen == 32) && !defined(__riscv_flen)
#define BUILD_TARGET_RISCV32_ILP32
#elif defined(__riscv) && (__riscv_xlen == 32) && (__riscv_flen == 32)
#define BUILD_TARGET_RISCV32_ILP32F
#elif defined(__riscv) && (__riscv_xlen == 32) && (__riscv_flen == 64)
#define BUILD_TARGET_RISCV32_ILP32D
#elif defined(__arc__)
#define BUILD_TARGET_ARC
#else
#error "Build target isn't set"
#endif
#endif

#ifndef BH_DEBUG
#define BH_DEBUG 0
#endif

#ifndef WASM_ENABLE_WORD_ALIGN_READ
#define WASM_ENABLE_WORD_ALIGN_READ 0
#endif

#define AOT_CURRENT_VERSION 10

#ifndef WASM_ENABLE_LIBC_BUILTIN
#define WASM_ENABLE_LIBC_BUILTIN 0
#endif

#ifndef WASM_ENABLE_LIBC_WASI
#define WASM_ENABLE_LIBC_WASI 0
#endif

#ifndef WASM_ENABLE_LIB_PTHREAD
#define WASM_ENABLE_LIB_PTHREAD 0
#endif

#ifndef WASM_ENABLE_LIB_PTHREAD_SEMAPHORE
#define WASM_ENABLE_LIB_PTHREAD_SEMAPHORE 0
#endif

#ifndef WASM_ENABLE_LIB_WASI_THREADS
#define WASM_ENABLE_LIB_WASI_THREADS 0
#endif

#ifndef WASM_ENABLE_HEAP_AUX_STACK_ALLOCATION
#define WASM_ENABLE_HEAP_AUX_STACK_ALLOCATION WASM_ENABLE_LIB_WASI_THREADS
#elif WASM_ENABLE_HEAP_AUX_STACK_ALLOCATION == 0 \
    && WASM_ENABLE_LIB_WASI_THREADS == 1
#error "Heap aux stack allocation must be enabled for WASI threads"
#endif

#ifndef WASM_ENABLE_COPY_CALL_STACK
#define WASM_ENABLE_COPY_CALL_STACK 0
#endif

/* Bulk memory operation */
#ifndef WASM_ENABLE_BULK_MEMORY
#define WASM_ENABLE_BULK_MEMORY 0
#endif

#ifndef WASM_ENABLE_BULK_MEMORY_OPT
#define WASM_ENABLE_BULK_MEMORY_OPT 0
#endif

/* Shared memory */
#ifndef WASM_ENABLE_SHARED_MEMORY
#define WASM_ENABLE_SHARED_MEMORY 0
#endif

/* Thread manager */
#ifndef WASM_ENABLE_THREAD_MGR
#define WASM_ENABLE_THREAD_MGR 0
#endif

/* Another thread can end the code, which looks for that at each branch and
   call: with wasm_runtime_terminate if there is the thread manager, and with
   wasm_exec_env_stop if not */
#ifndef WASM_ENABLE_STOP
#define WASM_ENABLE_STOP WASM_ENABLE_THREAD_MGR
#endif
#if WASM_ENABLE_STOP == 0 && WASM_ENABLE_THREAD_MGR != 0
#error "The thread manager needs WASM_ENABLE_STOP"
#endif
#if WASM_ENABLE_STOP != 0 && WASM_ENABLE_THREAD_MGR == 0 \
    && WASM_ENABLE_SHARED_MEMORY != 0
#error "Without the thread manager a stop does not end memory.atomic.wait"
#endif

/* Custom sections */
#ifndef WASM_ENABLE_LOAD_CUSTOM_SECTION
#define WASM_ENABLE_LOAD_CUSTOM_SECTION 0
#endif

/* WASM log system */
#ifndef WASM_ENABLE_LOG
#define WASM_ENABLE_LOG 1
#endif

#ifndef WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS
#if defined(BUILD_TARGET_X86_32) || defined(BUILD_TARGET_X86_64) \
    || defined(BUILD_TARGET_AARCH64)
#define WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS 1
#else
#define WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS 0
#endif
#endif

/* WASM Interpreter labels-as-values feature */
#ifndef WASM_ENABLE_LABELS_AS_VALUES
#if defined(__GNUC__) || defined(__clang__)
#define WASM_ENABLE_LABELS_AS_VALUES 1
#else
#define WASM_ENABLE_LABELS_AS_VALUES 0
#endif
#endif

/* Enable fast interpreter or not */
#ifndef WASM_ENABLE_FAST_INTERP
#define WASM_ENABLE_FAST_INTERP 0
#endif

#if WASM_ENABLE_FAST_INTERP != 0
#define WASM_DEBUG_PREPROCESSOR 0
#endif

/* Enable opcode counter or not */
#ifndef WASM_ENABLE_OPCODE_COUNTER
#define WASM_ENABLE_OPCODE_COUNTER 0
#endif

/* Support a module with dependency, other modules */
#ifndef WASM_ENABLE_MULTI_MODULE
#define WASM_ENABLE_MULTI_MODULE 0
#endif

/* Whether fast-interp translates a function on its first call rather than
   when its module is loaded */
#ifndef WASM_ENABLE_LAZY_TRANSLATION
#define WASM_ENABLE_LAZY_TRANSLATION 1
#endif
#if WASM_ENABLE_FAST_INTERP == 0
#undef WASM_ENABLE_LAZY_TRANSLATION
#define WASM_ENABLE_LAZY_TRANSLATION 0
#endif

/* Disable boundary check with hardware trap or not,
 * enable it by default if it is supported */
#ifndef WASM_DISABLE_HW_BOUND_CHECK
#define WASM_DISABLE_HW_BOUND_CHECK 0
#endif

/* Disable native stack access boundary check with hardware
 * trap or not, enable it by default if it is supported */
#ifndef WASM_DISABLE_STACK_HW_BOUND_CHECK
#define WASM_DISABLE_STACK_HW_BOUND_CHECK 0
#endif

/* Disable the wakeup of blocking operations or not, enable it by default */
#ifndef WASM_DISABLE_WAKEUP_BLOCKING_OP
#define WASM_DISABLE_WAKEUP_BLOCKING_OP 0
#endif

/* Let the embedder drive the GC of the memory allocator by itself */
#ifndef WASM_GC_MANUALLY
#define WASM_GC_MANUALLY 0
#endif

/* Disable SIMD unless it is manually enabled somewhere */
#ifndef WASM_ENABLE_SIMD
#define WASM_ENABLE_SIMD 0
#endif

/* Disable SIMDe (used in the fast interpreter for SIMD opcodes)
unless used elsewhere */
#ifndef WASM_ENABLE_SIMDE
#define WASM_ENABLE_SIMDE 0
#endif

/* GC performance profiling */
#ifndef WASM_ENABLE_GC_PERF_PROFILING
#define WASM_ENABLE_GC_PERF_PROFILING 0
#endif
#if WASM_ENABLE_GC_PERF_PROFILING != 0 && WASM_ENABLE_GC == 0
#error "The profiling of the GC needs WASM_ENABLE_GC"
#endif

/* Memory profiling */
#ifndef WASM_ENABLE_MEMORY_PROFILING
#define WASM_ENABLE_MEMORY_PROFILING 0
#endif

/* Memory tracing */
#ifndef WASM_ENABLE_MEMORY_TRACING
#define WASM_ENABLE_MEMORY_TRACING 0
#endif

/* Performance profiling */
#ifndef WASM_ENABLE_PERF_PROFILING
#define WASM_ENABLE_PERF_PROFILING 0
#endif

/* Dump call stack */
#ifndef WASM_ENABLE_DUMP_CALL_STACK
#define WASM_ENABLE_DUMP_CALL_STACK 0
#endif

/* Heap verification */
#ifndef BH_ENABLE_GC_VERIFY
#define BH_ENABLE_GC_VERIFY 0
#endif

/* Heap corruption check, a debugging aid, disabled by default */
#ifndef BH_ENABLE_GC_CORRUPTION_CHECK
#define BH_ENABLE_GC_CORRUPTION_CHECK 0
#endif

/* Enable global heap pool if heap verification is enabled */
#if BH_ENABLE_GC_VERIFY != 0
#define WASM_ENABLE_GLOBAL_HEAP_POOL 1
#endif

/* Global heap pool */
#ifndef WASM_ENABLE_GLOBAL_HEAP_POOL
#define WASM_ENABLE_GLOBAL_HEAP_POOL 0
#endif

#ifndef WASM_ENABLE_SPEC_TEST
#define WASM_ENABLE_SPEC_TEST 0
#endif

#ifndef WASM_ENABLE_WASI_TEST
#define WASM_ENABLE_WASI_TEST 0
#endif

/* Global heap pool size in bytes */
#ifndef WASM_GLOBAL_HEAP_SIZE
#define WASM_GLOBAL_HEAP_SIZE (10 * 1024 * 1024)
#endif

/* Default length of queue */
#ifndef DEFAULT_QUEUE_LENGTH
#define DEFAULT_QUEUE_LENGTH 50
#endif

/* Min/max heap size of each app */
#define APP_HEAP_SIZE_MIN (256)
/* The ems memory allocator supports maximal heap size 1GB,
   see ems_gc_internal.h */
#define APP_HEAP_SIZE_MAX (1024 * 1024 * 1024)

/* Default min/max gc heap size of each app */
#ifndef GC_HEAP_SIZE_DEFAULT
#define GC_HEAP_SIZE_DEFAULT (128 * 1024)
#endif
#define GC_HEAP_SIZE_MIN (4 * 1024)
#define GC_HEAP_SIZE_MAX (1024 * 1024 * 1024)

/* Where the platform can reserve address space (OS_ENABLE_MEM_RESERVE), a
   GC heap reserves the size asked for, or GC_HEAP_SIZE_MAX, and grows in
   place from GC_HEAP_SIZE_INIT; elsewhere, or with a pool, it has the size
   asked for, or GC_HEAP_SIZE_DEFAULT, from the start */
#ifndef WASM_ENABLE_GC_HEAP_RESERVE
#define WASM_ENABLE_GC_HEAP_RESERVE 1
#endif
#ifndef GC_HEAP_SIZE_INIT
#define GC_HEAP_SIZE_INIT (4 * 1024 * 1024)
#endif
/* A growing heap grows after a collection until what lives in it is at most
   1/GC_HEAP_GROW_RATIO of it */
#ifndef GC_HEAP_GROW_RATIO
#define GC_HEAP_GROW_RATIO 3
#endif
/* A growing heap ends at a multiple of this, a multiple of the page size:
   the allocator does not ask the platform for the page size */
#ifndef GC_HEAP_GROW_ALIGN
#define GC_HEAP_GROW_ALIGN (64 * 1024)
#endif

/* Default wasm stack size of each app */
#if defined(BUILD_TARGET_X86_64) || defined(BUILD_TARGET_AMD_64)
#define DEFAULT_WASM_STACK_SIZE (16 * 1024)
#else
#define DEFAULT_WASM_STACK_SIZE (12 * 1024)
#endif
/* Min auxiliary stack size of each wasm thread */
#define WASM_THREAD_AUX_STACK_SIZE_MIN (256)

/* Default/min native stack size of each app thread */
#if !(defined(APP_THREAD_STACK_SIZE_DEFAULT) \
      && defined(APP_THREAD_STACK_SIZE_MIN))
#if defined(PTHREAD_STACK_DEFAULT) && defined(PTHREAD_STACK_MIN)
#define APP_THREAD_STACK_SIZE_DEFAULT PTHREAD_STACK_DEFAULT
#define APP_THREAD_STACK_SIZE_MIN PTHREAD_STACK_MIN
#else
#define APP_THREAD_STACK_SIZE_DEFAULT (128 * 1024)
#define APP_THREAD_STACK_SIZE_MIN (24 * 1024)
#endif
#endif /* end of !(defined(APP_THREAD_STACK_SIZE_DEFAULT) \
                   && defined(APP_THREAD_STACK_SIZE_MIN)) */

/* Max native stack size of each app thread */
#if !defined(APP_THREAD_STACK_SIZE_MAX)
#define APP_THREAD_STACK_SIZE_MAX (8 * 1024 * 1024)
#endif

/* Reserved bytes to the native thread stack boundary, throw native
 * stack overflow exception if the guard boundary is reached
 *
 * WASM_STACK_GUARD_SIZE needs to be large enough for:
 *
 * - native functions
 *
 *   w/o hw bound check, the overhead (aot_call_function etc) + the native
 *   function itself. as of writing this, the former is about 1000 bytes
 *   on macOS amd64.
 *
 *   with hw bound check, theoretically, only needs to cover the logic to
 *   set up the jmp_buf stack.
 *
 * - aot runtime functions
 *   eg. aot_enlarge_memory.
 *
 * - w/o hw bound check, the interpreter loop
 *
 *   the stack consumption heavily depends on compiler settings,
 *   especially for huge functions like the classic interpreter's
 *   wasm_interp_call_func_bytecode:
 *
 *     200 bytes (release build, macOS/amd64)
 *     2600 bytes (debug build, macOS/amd64)
 *
 * - platform-provided functions (eg. libc)
 *
 *   the following are examples of the stack consumptions observed for
 *   host APIs.
 *
 *   snprintf: (used by eg. wasm_runtime_set_exception)
 *   - about 1600 bytes on macOS/amd64
 *   - about 2000 bytes on Ubuntu amd64 20.04
 *
 *   gethostbyname:
 *   - 3KB-6KB on macOS/amd64
 *   - 10KB on Ubuntu amd64 20.04
 *
 *   getaddrinfo:
 *   - 4KB-17KB on macOS/amd64
 *   - 12KB on Ubuntu amd64 20.04
 *
 * - the ABI-defined red zone. eg. 128 bytes for SYSV x86-64 ABI.
 *   cf. https://en.wikipedia.org/wiki/Red_zone_(computing)
 *
 * Note: on platforms with lazy function binding, don't forget to consider
 * the symbol resolution overhead on the first call. For example,
 * on Ubuntu amd64 20.04, it seems to consume about 1500 bytes.
 * For some reasons, macOS amd64 12.7.4 seems to resolve symbols eagerly.
 * (Observed with a binary with traditional non-chained fixups.)
 * The latest macOS seems to apply chained fixups in kernel on page-in time.
 * (thus it wouldn't consume userland stack.)
 */
#ifndef WASM_STACK_GUARD_SIZE
/*
 * Use a larger default for platforms like macOS/Linux.
 *
 * For example, the classic interpreter loop which ended up with a trap
 * (wasm_runtime_set_exception) would consume about 2KB stack on x86-64
 * macOS. On Ubuntu amd64 20.04, it seems to consume a bit more.
 */
#if defined(__unix__)
#if BH_DEBUG != 0 /* assumption: BH_DEBUG matches CMAKE_BUILD_TYPE=Debug */
#define WASM_STACK_GUARD_SIZE (1024 * 5)
#else
#define WASM_STACK_GUARD_SIZE (1024 * 3)
#endif
#else
/*
 * Otherwise, assume very small requirement for now.
 *
 * Embedders for very small devices likely fine-tune WASM_STACK_GUARD_SIZE
 * for their specific applications anyway.
 */
#define WASM_STACK_GUARD_SIZE 1024
#endif
#endif

/* Guard page count for stack overflow check with hardware trap */
#ifndef STACK_OVERFLOW_CHECK_GUARD_PAGE_COUNT
#define STACK_OVERFLOW_CHECK_GUARD_PAGE_COUNT 3
#endif

/* Default wasm block address cache size and conflict list size.
   GC languages compile to large functions whose hot blocks overflow 64 sets
   (a Java loop ran 1.6x slower); 256 sets cost 12 KB per exec env, not 3 KB. */
#ifndef BLOCK_ADDR_CACHE_SIZE
#if defined(WASM_ENABLE_GC) && WASM_ENABLE_GC != 0
#define BLOCK_ADDR_CACHE_SIZE 256
#else
#define BLOCK_ADDR_CACHE_SIZE 64
#endif
#endif
#define BLOCK_ADDR_CONFLICT_SIZE 2

/* The classic interpreter reads a block to find its end when the cache
   above misses: the loader keeps the ends of the blocks of this size or
   more, which take a binary search instead. An entry takes 12 bytes, and
   nested blocks of 3 bytes each may take 4 times the size of the code; a
   larger minimum leaves out more of the common blocks, not those. */
#ifndef BLOCK_END_MIN_SIZE
#define BLOCK_END_MIN_SIZE 16
#endif

/* Default max thread num per cluster. Can be overwrite by
    wasm_runtime_set_max_thread_num */
#define CLUSTER_MAX_THREAD_NUM 4

#ifndef WASM_ENABLE_TAIL_CALL
#define WASM_ENABLE_TAIL_CALL 0
#endif

#ifndef WASM_ENABLE_CUSTOM_NAME_SECTION
#define WASM_ENABLE_CUSTOM_NAME_SECTION 0
#endif

#ifndef WASM_ENABLE_REF_TYPES
#define WASM_ENABLE_REF_TYPES 0
#endif

#ifndef WASM_ENABLE_CALL_INDIRECT_OVERLONG
#define WASM_ENABLE_CALL_INDIRECT_OVERLONG 0
#endif

#ifndef WASM_ENABLE_BRANCH_HINTS
#define WASM_ENABLE_BRANCH_HINTS 0
#endif

#ifndef WASM_ENABLE_GC
#define WASM_ENABLE_GC 0
#endif

#ifndef WASM_CONST_EXPR_STACK_SIZE
#if WASM_ENABLE_GC != 0
#define WASM_CONST_EXPR_STACK_SIZE 8
#else
#define WASM_CONST_EXPR_STACK_SIZE 4
#endif
#endif

#ifndef WASM_ENABLE_STRINGREF
#define WASM_ENABLE_STRINGREF 0
#endif

#ifndef WASM_ENABLE_EXCE_HANDLING
#define WASM_ENABLE_EXCE_HANDLING 0
#endif

#ifndef WASM_ENABLE_TAGS
#define WASM_ENABLE_TAGS 0
#endif

#ifndef WASM_MEM_ALLOC_WITH_USER_DATA
#define WASM_MEM_ALLOC_WITH_USER_DATA 0
#endif

#ifndef WASM_ENABLE_MODULE_INST_CONTEXT
#define WASM_ENABLE_MODULE_INST_CONTEXT 0
#endif

/* Disable writing linear memory base address to GS segment register,
   by default only in linux x86-64, linear memory base addr is written
   to GS segment register before calling wasm/aot function. */
#ifndef WASM_DISABLE_WRITE_GS_BASE
#define WASM_DISABLE_WRITE_GS_BASE 0
#endif

/* Configurable bounds checks */
#ifndef WASM_CONFIGURABLE_BOUNDS_CHECKS
#define WASM_CONFIGURABLE_BOUNDS_CHECKS 0
#endif

/* The max number of module instance contexts. */
#ifndef WASM_MAX_INSTANCE_CONTEXTS
#define WASM_MAX_INSTANCE_CONTEXTS 8
#endif

/* Disable memory64 by default */
#ifndef WASM_ENABLE_MEMORY64
#define WASM_ENABLE_MEMORY64 0
#endif

/* Disable multi-memory by default */
#ifndef WASM_ENABLE_MULTI_MEMORY
#define WASM_ENABLE_MULTI_MEMORY 0
#endif

#ifndef WASM_TABLE_MAX_SIZE
#define WASM_TABLE_MAX_SIZE 1024
#endif

#ifndef WASM_MEM_ALLOC_WITH_USAGE
#define WASM_MEM_ALLOC_WITH_USAGE 0
#endif

#ifndef WASM_ENABLE_FUZZ_TEST
#define WASM_ENABLE_FUZZ_TEST 0
#endif

#if WASM_ENABLE_FUZZ_TEST != 0
#ifndef WASM_MEM_ALLOC_MAX_SIZE
/* In oss-fuzz, the maximum RAM is ~2.5G */
#define WASM_MEM_ALLOC_MAX_SIZE (2U * 1024 * 1024 * 1024)
#endif
#endif /* WASM_ENABLE_FUZZ_TEST != 0 */

#ifndef WASM_ENABLE_SHRUNK_MEMORY
#define WASM_ENABLE_SHRUNK_MEMORY 1
#endif

#ifndef WASM_ENABLE_INSTRUCTION_METERING
#define WASM_ENABLE_INSTRUCTION_METERING 0
#endif

#ifndef WASM_ENABLE_EXTENDED_CONST_EXPR
#define WASM_ENABLE_EXTENDED_CONST_EXPR 0
#endif

#endif /* end of _CONFIG_H_ */
