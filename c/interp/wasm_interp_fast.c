/*
 * Copyright (C) 2019 Intel Corporation.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 * Changed by the authors of swasm from the file of WAMR
 */

#include "interp/wasm_interp.h"
#include "util/bh_log.h"
#include "interp/wasm_runtime.h"
#include "interp/wasm_opcode.h"
#include "interp/wasm_loader.h"
#include "runtime/wasm_memory.h"
#include "runtime/wasm_exec_env.h"
#if WASM_ENABLE_GC != 0
#include "gc/gc_object.h"
#include "util/mem_alloc.h"
#if WASM_ENABLE_STRINGREF != 0
#include "gc/string_object.h"
#endif
#endif
#if WASM_ENABLE_SHARED_MEMORY != 0
#include "runtime/wasm_shared_memory.h"
#endif

#if WASM_ENABLE_SIMDE != 0
#include "simde/wasm/simd128.h"
#endif

typedef int32 CellType_I32;
typedef int64 CellType_I64;
typedef float32 CellType_F32;
typedef float64 CellType_F64;

#if WASM_ENABLE_SIMDE != 0
/* Lanes that wrap around. Without a vector instruction for them, simde uses
   signed arithmetic, whose overflow is undefined in C: for the absolute value
   of the least integer, and for a product that does not fit. */
#define DEFINE_SIMD_ABS(name, type)                                   \
    static inline simde_v128_t name(simde_v128_t v)                   \
    {                                                                 \
        type a[sizeof(simde_v128_t) / sizeof(type)];                  \
        uint32 i;                                                     \
                                                                      \
        memcpy(a, &v, sizeof(a));                                     \
        for (i = 0; i < sizeof(a) / sizeof(type); i++) {              \
            type sign = (type)(0 - (a[i] >> (sizeof(type) * 8 - 1))); \
            a[i] = (type)((a[i] ^ sign) - sign);                      \
        }                                                             \
        memcpy(&v, a, sizeof(a));                                     \
        return v;                                                     \
    }

#define DEFINE_SIMD_MUL(name, type)                                   \
    static inline simde_v128_t name(simde_v128_t v1, simde_v128_t v2) \
    {                                                                 \
        type a[sizeof(simde_v128_t) / sizeof(type)];                  \
        type b[sizeof(simde_v128_t) / sizeof(type)];                  \
        uint32 i;                                                     \
                                                                      \
        memcpy(a, &v1, sizeof(a));                                    \
        memcpy(b, &v2, sizeof(b));                                    \
        for (i = 0; i < sizeof(a) / sizeof(type); i++)                \
            a[i] *= b[i];                                             \
        memcpy(&v1, a, sizeof(a));                                    \
        return v1;                                                    \
    }

DEFINE_SIMD_ABS(simd_i8x16_abs, uint8)
DEFINE_SIMD_ABS(simd_i32x4_abs, uint32)
DEFINE_SIMD_ABS(simd_i64x2_abs, uint64)
DEFINE_SIMD_MUL(simd_i32x4_mul, uint32)
DEFINE_SIMD_MUL(simd_i64x2_mul, uint64)
#endif

#if WASM_ENABLE_THREAD_MGR == 0
#define get_linear_mem_size() linear_mem_size
#else
/**
 * Load memory data size in each time boundary check in
 * multi-threading mode since it may be changed by other
 * threads in memory.grow
 */
#define get_linear_mem_size() GET_LINEAR_MEMORY_SIZE(memory)
#endif

#if WASM_ENABLE_STRINGREF != 0
/* Pop a string or a view that a stringref instruction uses: a null one is a
   trap */
#define POP_STRING_REF(obj)                                    \
    do {                                                       \
        if (!(obj = POP_REF())) {                              \
            wasm_set_exception(module, WASM_EXCE_NULL_STRING); \
            goto got_exception;                                \
        }                                                      \
    } while (0)
#endif

#if !defined(OS_ENABLE_HW_BOUND_CHECK) \
    || WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS == 0
#define CHECK_MEMORY_OVERFLOW(bytes)                                           \
    do {                                                                       \
        uint64 offset1 = (uint64)offset + (uint64)addr;                        \
        if (disable_bounds_checks || offset1 + bytes <= get_linear_mem_size()) \
            /* If offset1 is in valid range, maddr must also                   \
                be in valid range, no need to check it again. */               \
            maddr = memory->memory_data + offset1;                             \
        else                                                                   \
            goto out_of_bounds;                                                \
    } while (0)

#define CHECK_BULK_MEMORY_OVERFLOW(start, bytes, maddr)                        \
    do {                                                                       \
        uint64 offset1 = (uint32)(start);                                      \
        if (disable_bounds_checks || offset1 + bytes <= get_linear_mem_size()) \
            /* App heap space is not valid space for                           \
               bulk memory operation */                                        \
            maddr = memory->memory_data + offset1;                             \
        else                                                                   \
            goto out_of_bounds;                                                \
    } while (0)
#else
#if WASM_ENABLE_DUMP_CALL_STACK != 0
/* An access the hardware catches leaves the interpreter by a signal: save the
   ip first, so that the call stack of the trap shows the access */
#define SAVE_IP_BEFORE_HW_TRAP() frame->ip = frame_ip
#else
#define SAVE_IP_BEFORE_HW_TRAP() (void)0
#endif

#define CHECK_MEMORY_OVERFLOW(bytes)                    \
    do {                                                \
        uint64 offset1 = (uint64)offset + (uint64)addr; \
        SAVE_IP_BEFORE_HW_TRAP();                       \
        maddr = memory->memory_data + offset1;          \
    } while (0)

#define CHECK_BULK_MEMORY_OVERFLOW(start, bytes, maddr) \
    do {                                                \
        uint64 offset1 = (uint32)(start);               \
        SAVE_IP_BEFORE_HW_TRAP();                       \
        maddr = memory->memory_data + offset1;          \
    } while (0)
#endif /* !defined(OS_ENABLE_HW_BOUND_CHECK) \
          || WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS == 0 */

#if !defined(OS_ENABLE_HW_BOUND_CHECK)              \
    || WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS == 0 \
    || WASM_ENABLE_BULK_MEMORY_OPT != 0
/* linear_mem_size caches the size of the current memory */
#define UPDATE_LINEAR_MEM_SIZE() \
    linear_mem_size = GET_LINEAR_MEMORY_SIZE(memory)
#else
#define UPDATE_LINEAR_MEM_SIZE() (void)0
#endif

#if WASM_ENABLE_MULTI_MEMORY != 0
/* The current memory of a function is its hot one (see
   WASMFunction.hot_memidx); with a single memory it never changes */
#define RELOAD_HOT_MEMORY(func)             \
    do {                                    \
        if (memory != (func)->hot_memory) { \
            memory = (func)->hot_memory;    \
            UPDATE_LINEAR_MEM_SIZE();       \
        }                                   \
    } while (0)
#else
#define RELOAD_HOT_MEMORY(func) (void)0
#endif

#define CHECK_ATOMIC_MEMORY_ACCESS(align)          \
    do {                                           \
        if (((uintptr_t)maddr & (align - 1)) != 0) \
            goto unaligned_atomic;                 \
        PROBE_ATOMIC_MEMORY_ACCESS();              \
    } while (0)

#if WASM_ENABLE_INSTRUCTION_METERING != 0
#define CHECK_INSTRUCTION_LIMIT()                                \
    if (instructions_left == 0) {                                \
        wasm_set_exception(module, WASM_EXCE_INSTRUCTION_LIMIT); \
        goto got_exception;                                      \
    }                                                            \
    else if (instructions_left > 0)                              \
        instructions_left--;

#else
#define CHECK_INSTRUCTION_LIMIT() (void)0
#endif

static inline uint32
rotl32(uint32 n, uint32 c)
{
    const uint32 mask = (31);
    c = c % 32;
    c &= mask;
    return (n << c) | (n >> ((0 - c) & mask));
}

static inline uint32
rotr32(uint32 n, uint32 c)
{
    const uint32 mask = (31);
    c = c % 32;
    c &= mask;
    return (n >> c) | (n << ((0 - c) & mask));
}

static inline uint64
rotl64(uint64 n, uint64 c)
{
    const uint64 mask = (63);
    c = c % 64;
    c &= mask;
    return (n << c) | (n >> ((0 - c) & mask));
}

static inline uint64
rotr64(uint64 n, uint64 c)
{
    const uint64 mask = (63);
    c = c % 64;
    c &= mask;
    return (n >> c) | (n << ((0 - c) & mask));
}

static inline float32
f32_min(float32 a, float32 b)
{
    if (isnan(a) || isnan(b))
        return NAN;
    else if (a == 0 && a == b)
        return signbit(a) ? a : b;
    else
        return a > b ? b : a;
}

static inline float32
f32_max(float32 a, float32 b)
{
    if (isnan(a) || isnan(b))
        return NAN;
    else if (a == 0 && a == b)
        return signbit(a) ? b : a;
    else
        return a > b ? a : b;
}

static inline float64
f64_min(float64 a, float64 b)
{
    if (isnan(a) || isnan(b))
        return (float64)NAN;
    else if (a == 0 && a == b)
        return signbit(a) ? a : b;
    else
        return a > b ? b : a;
}

static inline float64
f64_max(float64 a, float64 b)
{
    if (isnan(a) || isnan(b))
        return (float64)NAN;
    else if (a == 0 && a == b)
        return signbit(a) ? b : a;
    else
        return a > b ? a : b;
}

static inline uint32
clz32(uint32 type)
{
    uint32 num = 0;
    if (type == 0)
        return 32;
    while (!(type & 0x80000000)) {
        num++;
        type <<= 1;
    }
    return num;
}

static inline uint32
clz64(uint64 type)
{
    uint32 num = 0;
    if (type == 0)
        return 64;
    while (!(type & 0x8000000000000000LL)) {
        num++;
        type <<= 1;
    }
    return num;
}

static inline uint32
ctz32(uint32 type)
{
    uint32 num = 0;
    if (type == 0)
        return 32;
    while (!(type & 1)) {
        num++;
        type >>= 1;
    }
    return num;
}

static inline uint32
ctz64(uint64 type)
{
    uint32 num = 0;
    if (type == 0)
        return 64;
    while (!(type & 1)) {
        num++;
        type >>= 1;
    }
    return num;
}

static inline uint32
popcount32(uint32 u)
{
    uint32 ret = 0;
    while (u) {
        u = (u & (u - 1));
        ret++;
    }
    return ret;
}

static inline uint32
popcount64(uint64 u)
{
    uint32 ret = 0;
    while (u) {
        u = (u & (u - 1));
        ret++;
    }
    return ret;
}

static float
local_copysignf(float x, float y)
{
    union {
        float f;
        uint32 i;
    } ux = { x }, uy = { y };
    ux.i &= 0x7fffffff;
    ux.i |= uy.i & 0x80000000;
    return ux.f;
}

static double
local_copysign(double x, double y)
{
    union {
        double f;
        uint64 i;
    } ux = { x }, uy = { y };
    ux.i &= UINT64_MAX / 2;
    ux.i |= uy.i & 1ULL << 63;
    return ux.f;
}

#if WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS != 0
#define LOAD_U32_WITH_2U16S(addr) (*(uint32 *)(addr))
#define LOAD_PTR(addr) (*(void **)(addr))
#else /* else of WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS */
static inline uint32
LOAD_U32_WITH_2U16S(void *addr)
{
    union {
        uint32 val;
        uint16 u16[2];
    } u;

    bh_assert(((uintptr_t)addr & 1) == 0);
    u.u16[0] = ((uint16 *)addr)[0];
    u.u16[1] = ((uint16 *)addr)[1];
    return u.val;
}
#if UINTPTR_MAX == UINT32_MAX
#define LOAD_PTR(addr) ((void *)LOAD_U32_WITH_2U16S(addr))
#elif UINTPTR_MAX == UINT64_MAX
static inline void *
LOAD_PTR(void *addr)
{
    uintptr_t addr1 = (uintptr_t)addr;
    union {
        void *val;
        uint32 u32[2];
        uint16 u16[4];
    } u;

    bh_assert(((uintptr_t)addr & 1) == 0);
    if ((addr1 & (uintptr_t)7) == 0)
        return *(void **)addr;

    if ((addr1 & (uintptr_t)3) == 0) {
        u.u32[0] = ((uint32 *)addr)[0];
        u.u32[1] = ((uint32 *)addr)[1];
    }
    else {
        u.u16[0] = ((uint16 *)addr)[0];
        u.u16[1] = ((uint16 *)addr)[1];
        u.u16[2] = ((uint16 *)addr)[2];
        u.u16[3] = ((uint16 *)addr)[3];
    }
    return u.val;
}
#endif /* end of UINTPTR_MAX */
#endif /* end of WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS */

#if WASM_ENABLE_GC != 0
/* The frame_ref marks of a native function's params; a wasm function's
   frame points at the marks its translation made */
static void
init_frame_refs(uint8 *frame_ref, uint32 cell_num, WASMFunctionInstance *func)
{
    uint32 i, j;

    memset(frame_ref, 0, cell_num);

    for (i = 0, j = 0; i < func->param_count; i++) {
        if (wasm_is_type_reftype(func->param_types[i])
            && !wasm_is_reftype_i31ref(func->param_types[i])) {
            frame_ref[j++] = 1;
#if UINTPTR_MAX == UINT64_MAX
            frame_ref[j++] = 1;
#endif
        }
        else {
            j += wasm_value_type_cell_num(func->param_types[i]);
        }
    }
}

uint8 *
wasm_interp_get_frame_ref(WASMInterpFrame *frame)
{
    /* a glue frame of wasm_interp_call_wasm has no marks: callers skip it */
    bh_assert(frame->function);
    return frame->frame_ref;
}

#endif /* end of WASM_ENABLE_GC != 0 */

#if WASM_ENABLE_GC != 0
#if WASM_ENABLE_SIMD != 0
#define POP_V128_VALUE(value) (value).v128 = POP_V128()
#else
#define POP_V128_VALUE(value) bh_assert(0)
#endif

/* Pops the value of a field or an element of the type */
#define POP_GC_VALUE(type, value)                                  \
    do {                                                           \
        if (wasm_is_type_reftype(type))                            \
            (value).gc_obj = POP_REF();                            \
        else if (type == VALUE_TYPE_I64 || type == VALUE_TYPE_F64) \
            (value).i64 = POP_I64();                               \
        else if (type == VALUE_TYPE_V128)                          \
            POP_V128_VALUE(value);                                 \
        else                                                       \
            (value).i32 = POP_I32();                               \
    } while (0)

/* Traps if array_obj is null */
#define CHECK_ARRAY_NOT_NULL()                                \
    do {                                                      \
        if (!array_obj) {                                     \
            wasm_set_exception(module, WASM_EXCE_NULL_ARRAY); \
            goto got_exception;                               \
        }                                                     \
    } while (0)

/* Sets array_obj, or traps if it is null */
#define GET_ARRAY_OPERAND(obj)                 \
    do {                                       \
        array_obj = (WASMArrayObjectRef)(obj); \
        CHECK_ARRAY_NOT_NULL();                \
    } while (0)

/* Traps if array_obj is null or elem_idx is out of its bounds */
#define CHECK_ARRAY_ELEM(elem_idx)                                        \
    do {                                                                  \
        CHECK_ARRAY_NOT_NULL();                                           \
        if ((elem_idx) >= array_obj->length >> WASM_ARRAY_LENGTH_SHIFT) { \
            wasm_set_exception(module, WASM_EXCE_ARRAY_OUT_OF_BOUNDS);    \
            goto got_exception;                                           \
        }                                                                 \
    } while (0)

/* Pops the array of an array.get or array.set and points elem_addr at its
   element elem_idx */
#define POP_ARRAY_ELEM_ADDR(elem_idx)                                          \
    do {                                                                       \
        array_obj = POP_REF();                                                 \
        CHECK_ARRAY_ELEM(elem_idx);                                            \
        elem_addr = array_obj->elem_data                                       \
                    + ((elem_idx) << wasm_array_obj_elem_size_log(array_obj)); \
    } while (0)
#endif

#define read_uint32(p) \
    (p += sizeof(uint32), LOAD_U32_WITH_2U16S(p - sizeof(uint32)))

#define GET_OFFSET() (frame_ip += 2, *(int16 *)(frame_ip - 2))

#define SET_OPERAND_I32(off, value)                                 \
    do {                                                            \
        *(uint32 *)(frame_lp + *(int16 *)(frame_ip + off)) = value; \
    } while (0)
#define SET_OPERAND_F32(off, value)                                  \
    do {                                                             \
        *(float32 *)(frame_lp + *(int16 *)(frame_ip + off)) = value; \
    } while (0)
#define SET_OPERAND_I64(off, value)                               \
    do {                                                          \
        uint32 *addr_tmp = frame_lp + *(int16 *)(frame_ip + off); \
        PUT_I64_TO_ADDR(addr_tmp, value);                         \
    } while (0)
#define SET_OPERAND_F64(off, value)                               \
    do {                                                          \
        uint32 *addr_tmp = frame_lp + *(int16 *)(frame_ip + off); \
        PUT_F64_TO_ADDR(addr_tmp, value);                         \
    } while (0)
#define SET_OPERAND_REF(off, value)                               \
    do {                                                          \
        uint32 *addr_tmp = frame_lp + *(int16 *)(frame_ip + off); \
        PUT_REF_TO_ADDR(addr_tmp, value);                         \
    } while (0)

#define SET_OPERAND(op_type, off, value) SET_OPERAND_##op_type(off, value)

#define GET_OPERAND_I32(type, off) \
    *(type *)(frame_lp + *(int16 *)(frame_ip + off))
#define GET_OPERAND_F32(type, off) \
    *(type *)(frame_lp + *(int16 *)(frame_ip + off))
#define GET_OPERAND_I64(type, off) \
    (type) GET_I64_FROM_ADDR(frame_lp + *(int16 *)(frame_ip + off))
#define GET_OPERAND_F64(type, off) \
    (type) GET_F64_FROM_ADDR(frame_lp + *(int16 *)(frame_ip + off))
#define GET_OPERAND_V128(off) \
    GET_V128_FROM_ADDR(frame_lp + *(int16 *)(frame_ip + off))
#define GET_OPERAND_REF(type, off) \
    (type) GET_REF_FROM_ADDR(frame_lp + *(int16 *)(frame_ip + off))

#define GET_OPERAND(type, op_type, off) GET_OPERAND_##op_type(type, off)

/* Writes the result of an instruction to the frame, and to acc too, or to
   acc_f32 or acc_f64. The instruction ends with HANDLE_OP_END_ACC. */
#if WASM_HAS_ACC != 0
/* the constraint of a float register in an asm */
#if defined(BUILD_TARGET_X86_64) || defined(BUILD_TARGET_AMD_64)
#define FLOAT_REG "x"
#elif defined(BUILD_TARGET_AARCH64)
#define FLOAT_REG "w"
#else
#define FLOAT_REG "f"
#endif
/* Any instruction may come next, as far as the compiler knows, so a register
   that is not marked as dead at the end of each one would be live in all of
   them, and in memory */
#define FORGET_ACC_INT() __asm__("" : "=r"(acc))
#define FORGET_ACC_F32() __asm__("" : "=" FLOAT_REG(acc_f32))
#define FORGET_ACC_F64() __asm__("" : "=" FLOAT_REG(acc_f64))
#define FORGET_ACC_FLOATS() \
    do {                    \
        FORGET_ACC_F32();   \
        FORGET_ACC_F64();   \
    } while (0)
/* Without the asm GCC extends the value twice, to 32 and to 64 bits */
#define SET_RESULT_I32(off, value)         \
    do {                                   \
        acc = (uint32)(value);             \
        __asm__("" : "+r"(acc));           \
        SET_OPERAND_I32(off, (uint32)acc); \
        FORGET_ACC_FLOATS();               \
    } while (0)
#define SET_RESULT_I64(off, value)                   \
    do {                                             \
        SET_OPERAND_I64(off, acc = (uint64)(value)); \
        FORGET_ACC_FLOATS();                         \
    } while (0)
#define SET_RESULT_REF(off, value)                                \
    do {                                                          \
        SET_OPERAND_REF(off, (void *)(acc = (uintptr_t)(value))); \
        FORGET_ACC_FLOATS();                                      \
    } while (0)
#define SET_RESULT_F32(off, value)               \
    do {                                         \
        SET_OPERAND_F32(off, acc_f32 = (value)); \
        FORGET_ACC_INT();                        \
        FORGET_ACC_F64();                        \
    } while (0)
#define SET_RESULT_F64(off, value)               \
    do {                                         \
        SET_OPERAND_F64(off, acc_f64 = (value)); \
        FORGET_ACC_INT();                        \
        FORGET_ACC_F32();                        \
    } while (0)
/* An f32 or f64 that is only moved */
#define LOAD_MOVED_F32(addr) (*(float32 *)(addr))
#define LOAD_MOVED_F64 LOAD_F64
#define SET_RESULT_MOVED_F32 SET_RESULT_F32
#define SET_RESULT_MOVED_F64 SET_RESULT_F64
/* The register of a type */
#define ACC_I32 acc
#define ACC_I64 acc
#define ACC_F32 acc_f32
#define ACC_F64 acc_f64
/* code that only a build with acc has */
#define WITH_ACC(...) __VA_ARGS__
#else
#define SET_RESULT_I32 SET_OPERAND_I32
#define SET_RESULT_I64 SET_OPERAND_I64
#define SET_RESULT_F32 SET_OPERAND_F32
#define SET_RESULT_F64 SET_OPERAND_F64
#define SET_RESULT_REF SET_OPERAND_REF
/* As an integer: the x87 changes a signaling NaN */
#define LOAD_MOVED_F32 LOAD_I32
#define LOAD_MOVED_F64 LOAD_I64
#define SET_RESULT_MOVED_F32 SET_OPERAND_I32
#define SET_RESULT_MOVED_F64 SET_OPERAND_I64
#define WITH_ACC(...)
#endif
#define SET_RESULT(op_type, off, value) SET_RESULT_##op_type(off, value)

#define PUSH_I32(value)                              \
    do {                                             \
        *(int32 *)(frame_lp + GET_OFFSET()) = value; \
    } while (0)

#define PUSH_F32(value)                                \
    do {                                               \
        *(float32 *)(frame_lp + GET_OFFSET()) = value; \
    } while (0)

#define PUSH_I64(value)                             \
    do {                                            \
        uint32 *addr_tmp = frame_lp + GET_OFFSET(); \
        PUT_I64_TO_ADDR(addr_tmp, value);           \
    } while (0)

#define PUSH_F64(value)                             \
    do {                                            \
        uint32 *addr_tmp = frame_lp + GET_OFFSET(); \
        PUT_F64_TO_ADDR(addr_tmp, value);           \
    } while (0)

#define PUSH_REF(value)                             \
    do {                                            \
        uint32 *addr_tmp = frame_lp + GET_OFFSET(); \
        PUT_REF_TO_ADDR(addr_tmp, value);           \
    } while (0)

#define POP_I32() (*(int32 *)(frame_lp + GET_OFFSET()))

#define POP_F32() (*(float32 *)(frame_lp + GET_OFFSET()))

#define POP_I64() (GET_I64_FROM_ADDR(frame_lp + GET_OFFSET()))

#define POP_V128() (GET_V128_FROM_ADDR(frame_lp + GET_OFFSET()))

#define POP_F64() (GET_F64_FROM_ADDR(frame_lp + GET_OFFSET()))

#define POP_REF() (GET_REF_FROM_ADDR(frame_lp + GET_OFFSET()))

#define SYNC_ALL_TO_FRAME() frame->ip = frame_ip

#if WASM_ENABLE_LABELS_AS_VALUES != 0
#define UPDATE_FRAME_IP_END() (void)0
#else
#define UPDATE_FRAME_IP_END() \
    frame_ip_end = wasm_get_func_code_end(frame->function)
#endif

#define RECOVER_CONTEXT(new_frame, ip)      \
    do {                                    \
        frame = (new_frame);                \
        frame_ip = (ip);                    \
        UPDATE_FRAME_IP_END();              \
        frame_lp = frame->lp;               \
        RELOAD_HOT_MEMORY(frame->function); \
    } while (0)

/* A byte the loader emitted, which takes two where the code must stay
   aligned */
#if WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS != 0
#define READ_BYTE(value) value = *frame_ip++
#else
#define READ_BYTE(value)   \
    do {                   \
        value = *frame_ip; \
        frame_ip += 2;     \
    } while (0)
#endif
#define GET_OPCODE() READ_BYTE(opcode)

#define DEF_OP_EQZ(ctype, src_op_type)                                 \
    do {                                                               \
        SET_RESULT(I32, 2, (GET_OPERAND(ctype, src_op_type, 0) == 0)); \
        frame_ip += 4;                                                 \
    } while (0)

#define DEF_OP_CMP(src_type, src_op_type, cond)                     \
    do {                                                            \
        SET_RESULT(I32, 4,                                          \
                   GET_OPERAND(src_type, src_op_type, 2)            \
                       cond GET_OPERAND(src_type, src_op_type, 0)); \
        frame_ip += 6;                                              \
    } while (0)

#define DEF_OP_BIT_COUNT(src_type, src_op_type, operation)               \
    do {                                                                 \
        SET_OPERAND(                                                     \
            src_op_type, 2,                                              \
            (src_type)operation(GET_OPERAND(src_type, src_op_type, 0))); \
        frame_ip += 4;                                                   \
    } while (0)

/* The instructions op_type##_##name, of a, at 2, and b, at 0 */
#define DEF_BINARY_OF(opcode, first, op_type, type, value) \
    HANDLE_OP(opcode)                                      \
    {                                                      \
        type a = (type)(first);                            \
        type b = GET_OPERAND(type, op_type, 0);            \
        SET_RESULT(op_type, 4, value);                     \
        frame_ip += 6;                                     \
        HANDLE_OP_END_ACC();                               \
    }
#define DEF_BINARY(op_type, name, type, value)                               \
    DEF_BINARY_OF(WASM_OP_##op_type##_##name, GET_OPERAND(type, op_type, 2), \
                  op_type, type, value)                                      \
    WITH_ACC(DEF_BINARY_OF(EXT_OP_ACC_##op_type##_##name, ACC_##op_type,     \
                           op_type, type, value))
/* The four of f32 or f64. In SUB_FROM and DIV_FROM what acc has, a, is the
   second operand. */
#define DEF_FLOAT_BINARIES(op_type, type)                                  \
    DEF_BINARY(op_type, ADD, type, a + b)                                  \
    DEF_BINARY(op_type, SUB, type, a - b)                                  \
    WITH_ACC(DEF_BINARY_OF(EXT_OP_ACC_##op_type##_SUB_FROM, ACC_##op_type, \
                           op_type, type, b - a))                          \
    DEF_BINARY(op_type, MUL, type, a *b)                                   \
    DEF_BINARY(op_type, DIV, type, a / b)                                  \
    WITH_ACC(DEF_BINARY_OF(EXT_OP_ACC_##op_type##_DIV_FROM, ACC_##op_type, \
                           op_type, type, b / a))

#define DEF_OP_REINTERPRET(src_type, src_op_type)                           \
    do {                                                                    \
        SET_OPERAND(src_op_type, 2, GET_OPERAND(src_type, src_op_type, 0)); \
        frame_ip += 4;                                                      \
    } while (0)

#define DEF_ATOMIC_RMW_OPCODE(OP_NAME, op)                           \
    case WASM_OP_ATOMIC_RMW_I32_##OP_NAME:                           \
    case WASM_OP_ATOMIC_RMW_I32_##OP_NAME##8_U:                      \
    case WASM_OP_ATOMIC_RMW_I32_##OP_NAME##16_U:                     \
    {                                                                \
        uint32 readv, sval;                                          \
                                                                     \
        sval = POP_I32();                                            \
        addr = POP_I32();                                            \
                                                                     \
        if (opcode == WASM_OP_ATOMIC_RMW_I32_##OP_NAME##8_U) {       \
            CHECK_MEMORY_OVERFLOW(1);                                \
            CHECK_ATOMIC_MEMORY_ACCESS(1);                           \
                                                                     \
            shared_memory_lock(memory);                              \
            readv = (uint32)(*(uint8 *)maddr);                       \
            *(uint8 *)maddr = (uint8)(readv op sval);                \
            shared_memory_unlock(memory);                            \
        }                                                            \
        else if (opcode == WASM_OP_ATOMIC_RMW_I32_##OP_NAME##16_U) { \
            CHECK_MEMORY_OVERFLOW(2);                                \
            CHECK_ATOMIC_MEMORY_ACCESS(2);                           \
                                                                     \
            shared_memory_lock(memory);                              \
            readv = (uint32)LOAD_U16(maddr);                         \
            STORE_U16(maddr, (uint16)(readv op sval));               \
            shared_memory_unlock(memory);                            \
        }                                                            \
        else {                                                       \
            CHECK_MEMORY_OVERFLOW(4);                                \
            CHECK_ATOMIC_MEMORY_ACCESS(4);                           \
                                                                     \
            shared_memory_lock(memory);                              \
            readv = LOAD_I32(maddr);                                 \
            STORE_U32(maddr, readv op sval);                         \
            shared_memory_unlock(memory);                            \
        }                                                            \
        PUSH_I32(readv);                                             \
        break;                                                       \
    }                                                                \
    case WASM_OP_ATOMIC_RMW_I64_##OP_NAME:                           \
    case WASM_OP_ATOMIC_RMW_I64_##OP_NAME##8_U:                      \
    case WASM_OP_ATOMIC_RMW_I64_##OP_NAME##16_U:                     \
    case WASM_OP_ATOMIC_RMW_I64_##OP_NAME##32_U:                     \
    {                                                                \
        uint64 readv, sval;                                          \
                                                                     \
        sval = (uint64)POP_I64();                                    \
        addr = POP_I32();                                            \
                                                                     \
        if (opcode == WASM_OP_ATOMIC_RMW_I64_##OP_NAME##8_U) {       \
            CHECK_MEMORY_OVERFLOW(1);                                \
            CHECK_ATOMIC_MEMORY_ACCESS(1);                           \
                                                                     \
            shared_memory_lock(memory);                              \
            readv = (uint64)(*(uint8 *)maddr);                       \
            *(uint8 *)maddr = (uint8)(readv op sval);                \
            shared_memory_unlock(memory);                            \
        }                                                            \
        else if (opcode == WASM_OP_ATOMIC_RMW_I64_##OP_NAME##16_U) { \
            CHECK_MEMORY_OVERFLOW(2);                                \
            CHECK_ATOMIC_MEMORY_ACCESS(2);                           \
                                                                     \
            shared_memory_lock(memory);                              \
            readv = (uint64)LOAD_U16(maddr);                         \
            STORE_U16(maddr, (uint16)(readv op sval));               \
            shared_memory_unlock(memory);                            \
        }                                                            \
        else if (opcode == WASM_OP_ATOMIC_RMW_I64_##OP_NAME##32_U) { \
            CHECK_MEMORY_OVERFLOW(4);                                \
            CHECK_ATOMIC_MEMORY_ACCESS(4);                           \
                                                                     \
            shared_memory_lock(memory);                              \
            readv = (uint64)LOAD_U32(maddr);                         \
            STORE_U32(maddr, (uint32)(readv op sval));               \
            shared_memory_unlock(memory);                            \
        }                                                            \
        else {                                                       \
            uint64 op_result;                                        \
            CHECK_MEMORY_OVERFLOW(8);                                \
            CHECK_ATOMIC_MEMORY_ACCESS(8);                           \
                                                                     \
            shared_memory_lock(memory);                              \
            readv = (uint64)LOAD_I64(maddr);                         \
            op_result = readv op sval;                               \
            STORE_I64(maddr, op_result);                             \
            shared_memory_unlock(memory);                            \
        }                                                            \
        PUSH_I64(readv);                                             \
        break;                                                       \
    }

#define DEF_OP_MATH(src_type, src_op_type, method)                           \
    do {                                                                     \
        SET_RESULT(src_op_type, 2,                                           \
                   (src_type)method(GET_OPERAND(src_type, src_op_type, 0))); \
        frame_ip += 4;                                                       \
    } while (0)

/* rounding answers a NaN with an arithmetic one, which libm does not do on its
   own -- see wasm_quiet_nan_f32() */
#define DEF_OP_ROUND(src_type, src_op_type, quiet, method)                   \
    do {                                                                     \
        SET_OPERAND(                                                         \
            src_op_type, 2,                                                  \
            (src_type)method(quiet(GET_OPERAND(src_type, src_op_type, 0)))); \
        frame_ip += 4;                                                       \
    } while (0)

#define TRUNC_FUNCTION(func_name, src_type, dst_type, signed_type)  \
    static dst_type func_name(src_type src_value, src_type src_min, \
                              src_type src_max, dst_type dst_min,   \
                              dst_type dst_max, bool is_sign)       \
    {                                                               \
        dst_type dst_value = 0;                                     \
        if (!isnan(src_value)) {                                    \
            if (src_value <= src_min)                               \
                dst_value = dst_min;                                \
            else if (src_value >= src_max)                          \
                dst_value = dst_max;                                \
            else {                                                  \
                if (is_sign)                                        \
                    dst_value = (dst_type)(signed_type)src_value;   \
                else                                                \
                    dst_value = (dst_type)src_value;                \
            }                                                       \
        }                                                           \
        return dst_value;                                           \
    }

TRUNC_FUNCTION(trunc_f32_to_i32, float32, uint32, int32)
TRUNC_FUNCTION(trunc_f32_to_i64, float32, uint64, int64)
TRUNC_FUNCTION(trunc_f64_to_i32, float64, uint32, int32)
TRUNC_FUNCTION(trunc_f64_to_i64, float64, uint64, int64)

static bool
trunc_f32_to_int(WASMModuleInstance *module, uint8 *frame_ip, uint32 *frame_lp,
                 float32 src_min, float32 src_max, bool saturating, bool is_i32,
                 bool is_sign)
{
    float32 src_value = GET_OPERAND(float32, F32, 0);
    uint64 dst_value_i64;
    uint32 dst_value_i32;

    if (!saturating) {
        if (isnan(src_value)) {
            wasm_set_exception(module, WASM_EXCE_INVALID_CONVERSION);
            return false;
        }
        else if (src_value <= src_min || src_value >= src_max) {
            wasm_set_exception(module, WASM_EXCE_INTEGER_OVERFLOW);
            return false;
        }
    }

    if (is_i32) {
        uint32 dst_min = is_sign ? INT32_MIN : 0;
        uint32 dst_max = is_sign ? INT32_MAX : UINT32_MAX;
        dst_value_i32 = trunc_f32_to_i32(src_value, src_min, src_max, dst_min,
                                         dst_max, is_sign);
        SET_OPERAND(I32, 2, dst_value_i32);
    }
    else {
        uint64 dst_min = is_sign ? INT64_MIN : 0;
        uint64 dst_max = is_sign ? INT64_MAX : UINT64_MAX;
        dst_value_i64 = trunc_f32_to_i64(src_value, src_min, src_max, dst_min,
                                         dst_max, is_sign);
        SET_OPERAND(I64, 2, dst_value_i64);
    }
    return true;
}

static bool
trunc_f64_to_int(WASMModuleInstance *module, uint8 *frame_ip, uint32 *frame_lp,
                 float64 src_min, float64 src_max, bool saturating, bool is_i32,
                 bool is_sign)
{
    float64 src_value = GET_OPERAND(float64, F64, 0);
    uint64 dst_value_i64;
    uint32 dst_value_i32;

    if (!saturating) {
        if (isnan(src_value)) {
            wasm_set_exception(module, WASM_EXCE_INVALID_CONVERSION);
            return false;
        }
        else if (src_value <= src_min || src_value >= src_max) {
            wasm_set_exception(module, WASM_EXCE_INTEGER_OVERFLOW);
            return false;
        }
    }

    if (is_i32) {
        uint32 dst_min = is_sign ? INT32_MIN : 0;
        uint32 dst_max = is_sign ? INT32_MAX : UINT32_MAX;
        dst_value_i32 = trunc_f64_to_i32(src_value, src_min, src_max, dst_min,
                                         dst_max, is_sign);
        SET_OPERAND(I32, 2, dst_value_i32);
    }
    else {
        uint64 dst_min = is_sign ? INT64_MIN : 0;
        uint64 dst_max = is_sign ? INT64_MAX : UINT64_MAX;
        dst_value_i64 = trunc_f64_to_i64(src_value, src_min, src_max, dst_min,
                                         dst_max, is_sign);
        SET_OPERAND(I64, 2, dst_value_i64);
    }
    return true;
}

#define DEF_OP_TRUNC_F32(min, max, is_i32, is_sign)                        \
    do {                                                                   \
        if (!trunc_f32_to_int(module, frame_ip, frame_lp, min, max, false, \
                              is_i32, is_sign))                            \
            goto got_exception;                                            \
        frame_ip += 4;                                                     \
    } while (0)

#define DEF_OP_TRUNC_F64(min, max, is_i32, is_sign)                        \
    do {                                                                   \
        if (!trunc_f64_to_int(module, frame_ip, frame_lp, min, max, false, \
                              is_i32, is_sign))                            \
            goto got_exception;                                            \
        frame_ip += 4;                                                     \
    } while (0)

#define DEF_OP_TRUNC_SAT_F32(min, max, is_i32, is_sign)                    \
    do {                                                                   \
        (void)trunc_f32_to_int(module, frame_ip, frame_lp, min, max, true, \
                               is_i32, is_sign);                           \
        frame_ip += 4;                                                     \
    } while (0)

#define DEF_OP_TRUNC_SAT_F64(min, max, is_i32, is_sign)                    \
    do {                                                                   \
        (void)trunc_f64_to_int(module, frame_ip, frame_lp, min, max, true, \
                               is_i32, is_sign);                           \
        frame_ip += 4;                                                     \
    } while (0)

#define DEF_OP_CONVERT(dst_type, dst_op_type, src_type, src_op_type)       \
    do {                                                                   \
        SET_RESULT(dst_op_type, 2,                                         \
                   (dst_type)(src_type)GET_OPERAND(CellType_##src_op_type, \
                                                   src_op_type, 0));       \
        frame_ip += 4;                                                     \
    } while (0)

#if WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS != 0
#define CELL_SIZE sizeof(uint8)
#else
#define CELL_SIZE (sizeof(uint8) * 2)
#endif

static bool
copy_stack_values(WASMModuleInstance *module, uint32 *frame_lp, uint32 arity,
                  uint32 total_cell_num, const uint8 *cells,
                  const int16 *src_offsets, const uint16 *dst_offsets)
{
    /* To avoid the overlap issue between src offsets and dst offset,
     * we use 2 steps to do the copy. First step, copy the src values
     * to a tmp buf. Second step, copy the values from tmp buf to dst.
     */
    bool ret = false;
    uint32 buf[16] = { 0 }, i;
    uint32 *tmp_buf = buf;
    uint8 cell, j;
    int16 src, buf_index = 0;
    uint16 dst;

    /* Allocate memory if the buf is not large enough */
    if (total_cell_num > sizeof(buf) / sizeof(uint32)) {
        uint64 total_size = sizeof(uint32) * (uint64)total_cell_num;
        if (total_size >= UINT32_MAX
            || !(tmp_buf = wasm_runtime_malloc((uint32)total_size))) {
            wasm_set_exception(module, WASM_EXCE_ALLOCATE_MEMORY);
            goto fail;
        }
    }

    /* 1) Copy values from src to tmp buf */
    for (i = 0; i < arity; i++) {
        cell = cells[i * CELL_SIZE];
        src = src_offsets[i];
        for (j = 0; j < cell; j++)
            tmp_buf[buf_index + j] = frame_lp[src + j];
        buf_index += cell;
    }

    /* 2) Copy values from tmp buf to dest */
    buf_index = 0;
    for (i = 0; i < arity; i++) {
        cell = cells[i * CELL_SIZE];
        dst = dst_offsets[i];
        for (j = 0; j < cell; j++)
            frame_lp[dst + j] = tmp_buf[buf_index + j];
        buf_index += cell;
    }

    ret = true;

fail:
    if (tmp_buf != buf) {
        wasm_runtime_free(tmp_buf);
    }

    return ret;
}

#define RECOVER_BR_INFO()                                                   \
    do {                                                                    \
        uint32 arity;                                                       \
        /* read arity */                                                    \
        arity = read_uint32(frame_ip);                                      \
        if (arity) {                                                        \
            uint32 total_cell;                                              \
            uint16 *dst_offsets = NULL;                                     \
            uint8 *cells;                                                   \
            int16 *src_offsets = NULL;                                      \
            /* read total cell num */                                       \
            total_cell = read_uint32(frame_ip);                             \
            /* cells */                                                     \
            cells = (uint8 *)frame_ip;                                      \
            frame_ip += arity * CELL_SIZE;                                  \
            /* src offsets */                                               \
            src_offsets = (int16 *)frame_ip;                                \
            frame_ip += arity * sizeof(int16);                              \
            /* dst offsets */                                               \
            dst_offsets = (uint16 *)frame_ip;                               \
            frame_ip += arity * sizeof(uint16);                             \
            if (arity == 1) {                                               \
                if (cells[0] == 1)                                          \
                    frame_lp[dst_offsets[0]] = frame_lp[src_offsets[0]];    \
                else if (cells[0] == 2) {                                   \
                    int64 tmp_i64 =                                         \
                        GET_I64_FROM_ADDR(frame_lp + src_offsets[0]);       \
                    PUT_I64_TO_ADDR(frame_lp + dst_offsets[0], tmp_i64);    \
                }                                                           \
                else if (cells[0] == 4) {                                   \
                    V128 tmp_v128 =                                         \
                        GET_V128_FROM_ADDR(frame_lp + src_offsets[0]);      \
                    PUT_V128_TO_ADDR(frame_lp + dst_offsets[0], tmp_v128);  \
                }                                                           \
            }                                                               \
            else {                                                          \
                if (!copy_stack_values(module, frame_lp, arity, total_cell, \
                                       cells, src_offsets, dst_offsets))    \
                    goto got_exception;                                     \
            }                                                               \
        }                                                                   \
        frame_ip = (uint8 *)LOAD_PTR(frame_ip);                             \
    } while (0)

#define SKIP_BR_INFO()                                                        \
    do {                                                                      \
        uint32 arity;                                                         \
        /* read and skip arity */                                             \
        arity = read_uint32(frame_ip);                                        \
        if (arity) {                                                          \
            /* skip total cell num */                                         \
            frame_ip += sizeof(uint32);                                       \
            /* skip cells, src offsets and dst offsets */                     \
            frame_ip += (CELL_SIZE + sizeof(int16) + sizeof(uint16)) * arity; \
        }                                                                     \
        /* skip target address */                                             \
        frame_ip += sizeof(uint8 *);                                          \
    } while (0)

static inline int32
sign_ext_8_32(int8 val)
{
    if (val & 0x80)
        return (int32)val | (int32)0xffffff00;
    return val;
}

static inline int32
sign_ext_16_32(int16 val)
{
    if (val & 0x8000)
        return (int32)val | (int32)0xffff0000;
    return val;
}

static inline int64
sign_ext_8_64(int8 val)
{
    if (val & 0x80)
        return (int64)val | (int64)0xffffffffffffff00LL;
    return val;
}

static inline int64
sign_ext_16_64(int16 val)
{
    if (val & 0x8000)
        return (int64)val | (int64)0xffffffffffff0000LL;
    return val;
}

static inline int64
sign_ext_32_64(int32 val)
{
    if (val & (int32)0x80000000)
        return (int64)val | (int64)0xffffffff00000000LL;
    return val;
}

static inline void
word_copy(uint32 *dest, uint32 *src, unsigned num)
{
    bh_assert(dest != NULL);
    bh_assert(src != NULL);
    bh_assert(num > 0);
    if (dest != src) {
        /* No overlap buffer */
        bh_assert(!((src < dest) && (dest < src + num)));
        for (; num > 0; num--)
            *dest++ = *src++;
    }
}

/* Copy the constants of a function to its frame, two cells at a time, as the
   loader keeps each 64-bit one in such a pair. The mini loader puts those
   first, and may have an odd number of cells. */
static inline void
copy_consts(uint32 *dest, uint32 *src, uint32 num)
{
    for (; num >= 4; num -= 4, dest += 4, src += 4)
        memcpy(dest, src, 4 * sizeof(uint32));
    if (num >= 2) {
        PUT_I64_TO_ADDR(dest, GET_I64_FROM_ADDR(src));
        num -= 2;
        dest += 2;
        src += 2;
    }
    if (num > 0)
        *dest = *src;
}

/* Clear the locals of a new frame. Most functions have few, so that a call of
   memset costs more than the stores. This may clear up to three cells more:
   they are operands, not set yet, or past the frame, where ALLOC_FRAME left
   room for another one. */
static inline void
clear_locals(uint32 *dest, uint32 num)
{
    if (num == 0)
        return;
    memset(dest, 0, 4 * sizeof(uint32));
    if (num <= 4)
        return;
    memset(dest + 4, 0, 4 * sizeof(uint32));
    if (num <= 8)
        return;
    memset(dest + 8, 0, (num - 8) * sizeof(uint32));
}

#if WASM_ENABLE_REF_TYPES != 0 && WASM_ENABLE_GC == 0
/* After clear_locals, as an externref or a funcref should be NULL_REF rather
   than 0 */
static inline void
set_null_locals(uint32 *lp, const WASMFunction *func)
{
    const uint16 *offsets = func->local_offsets + func->func_type->param_count;
    uint32 i;

    for (i = 0; i < func->local_count; i++) {
        if (func->local_types[i] == VALUE_TYPE_EXTERNREF
            || func->local_types[i] == VALUE_TYPE_FUNCREF)
            lp[offsets[i]] = NULL_REF;
    }
}
#define SET_NULL_LOCALS(lp, func) set_null_locals(lp, func)
#else
#define SET_NULL_LOCALS(lp, func) (void)0
#endif

#if WASM_ENABLE_LAZY_TRANSLATION != 0
/* Whether a function is translated already, read without the lock. Where a
   pointer cannot be read so, the load translates every function. */
#if BH_ATOMIC_PTR_IS_ATOMIC != 0
#define IS_TRANSLATED(function) \
    (BH_ATOMIC_PTR_LOAD_ACQUIRE((function)->code_compiled) != NULL)
#else
#define IS_TRANSLATED(function) true
#endif

/* Translates a function of func_inst's module on its first call; on a
   failure, the exception of module_inst says why */
static bool
translate_function(WASMModuleInstance *module_inst,
                   WASMModuleInstance *func_inst, WASMFunctionInstance *func)
{
    WASMModule *module = func_inst->module;
    WASMError error;

    if (!wasm_loader_translate_function(module,
                                        (uint32)(func - func_inst->e->functions)
                                            - module->import_function_count,
                                        &error)) {
        wasm_set_exception_text(module_inst,
                                error.kind == WASM_ERROR_NO_MEMORY
                                    ? WASM_EXCE_OUT_OF_MEMORY
                                    : WASM_EXCE_INVALID_FUNCTION,
                                error.text);
        return false;
    }
    return true;
}
#endif

/* Translate func, which runs callee, if it isn't yet */
static inline bool
ensure_translated(WASMModuleInstance *module_inst,
                  WASMModuleInstance *func_inst, WASMFunctionInstance *func,
                  const WASMFunction *callee)
{
#if WASM_ENABLE_LAZY_TRANSLATION != 0
    return IS_TRANSLATED(callee)
           || translate_function(module_inst, func_inst, func);
#else
    (void)module_inst;
    (void)func_inst;
    (void)func;
    (void)callee;
    return true;
#endif
}

/* The cells a callee keeps for its constants below its locals, where its
   arguments go. Its translation counts them, so it translates the callee
   first; an import linked to a function of another module keeps that
   function's. On a failure, the exception of module_inst says why. */
static inline bool
prepare_callee(WASMModuleInstance *module_inst, WASMFunctionInstance *func,
               uint32 *p_const_cell_num)
{
    WASMModuleInstance *func_inst = module_inst;

#if WASM_ENABLE_MULTI_MODULE != 0
    if (func->is_import_func && func->import_func_inst) {
        func_inst = func->import_module_inst;
        func = func->import_func_inst;
    }
#endif
    if (func->is_import_func) {
        *p_const_cell_num = 0;
        return true;
    }
    if (!ensure_translated(module_inst, func_inst, func, func->u.func))
        return false;
    *p_const_cell_num = func->u.func->const_cell_num;
    return true;
}

static inline WASMInterpFrame *
ALLOC_FRAME(WASMExecEnv *exec_env, uint32 size, WASMInterpFrame *prev_frame)
{
    WASMInterpFrame *frame = wasm_exec_env_alloc_wasm_frame(exec_env, size);

    if (frame) {
        frame->prev_frame = prev_frame;
#if WASM_ENABLE_PERF_PROFILING != 0
        frame->time_started = os_time_thread_cputime_us();
#endif
    }
    else {
        wasm_set_exception((WASMModuleInstance *)exec_env->module_inst,
                           WASM_EXCE_OPERAND_STACK_OVERFLOW);
    }

    return frame;
}

static inline void
FREE_FRAME(WASMExecEnv *exec_env, WASMInterpFrame *frame)
{
#if WASM_ENABLE_PERF_PROFILING != 0
    if (frame->function) {
        WASMInterpFrame *prev_frame = frame->prev_frame;
        uint64 time_elapsed = os_time_thread_cputime_us() - frame->time_started;

        frame->function->total_exec_time += time_elapsed;
        frame->function->total_exec_cnt++;

        /* parent function */
        if (prev_frame && prev_frame->function)
            prev_frame->function->children_exec_time += time_elapsed;
    }
#endif
    wasm_exec_env_free_wasm_frame(exec_env, frame);
}

static void
wasm_interp_call_func_native(WASMModuleInstance *module_inst,
                             WASMExecEnv *exec_env,
                             WASMFunctionInstance *cur_func,
                             WASMInterpFrame *prev_frame)
{
    WASMFunctionImport *func_import = cur_func->u.func_import;
    CApiFuncImport *c_api_func_import = NULL;
    unsigned local_cell_num = wasm_native_frame_cell_num(cur_func);
    unsigned all_cell_num;
    WASMInterpFrame *frame;
    uint32 argv_ret[4], cur_func_index, i;
    void *native_func_pointer = NULL;
    bool ret;
#if WASM_ENABLE_EXCE_HANDLING != 0
    const WASMTagInstance *held_tag = exec_env->exception_tag;
#endif

    all_cell_num = local_cell_num;
#if WASM_ENABLE_GC != 0
    all_cell_num += (local_cell_num + 3) / 4;
#endif

    if (!wasm_runtime_detect_native_stack_overflow(exec_env)) {
        return;
    }

    if (!(frame =
              ALLOC_FRAME(exec_env, wasm_interp_interp_frame_size(all_cell_num),
                          prev_frame)))
        return;

    frame->function = cur_func;
    frame->ip = NULL;
    frame->lp = frame->operand;
#if WASM_ENABLE_GC != 0
    frame->frame_ref = (uint8 *)(frame->lp + local_cell_num);
    init_frame_refs(frame->frame_ref, local_cell_num, cur_func);
#endif

    wasm_exec_env_set_cur_frame(exec_env, frame);

    cur_func_index = (uint32)(cur_func - module_inst->e->functions);
    bh_assert(cur_func_index < module_inst->module->import_function_count);
    if (!func_import->call_conv_wasm_c_api) {
        native_func_pointer = module_inst->import_func_ptrs[cur_func_index];
    }
    else if (module_inst->c_api_func_imports) {
        c_api_func_import = module_inst->c_api_func_imports + cur_func_index;
        native_func_pointer = c_api_func_import->func_ptr_linked;
    }

    if (!native_func_pointer) {
        char buf[128];
        snprintf(buf, sizeof(buf),
                 "failed to call unlinked import function (%.*s, %.*s)",
                 WASM_NAME_ARGS(func_import->module_name),
                 WASM_NAME_ARGS(func_import->field_name));
        wasm_set_exception_text((WASMModuleInstance *)module_inst,
                                WASM_EXCE_UNLINKED_FUNCTION, buf);
        return;
    }

    if (!func_import->call_conv_wasm_c_api
        && func_import->func_type->result_count > 1) {
        /* the signature of a native function has one result */
        wasm_set_exception(module_inst, WASM_EXCE_NATIVE_RESULTS);
        return;
    }

    if (func_import->call_conv_wasm_c_api) {
        ret = wasm_runtime_invoke_c_api_native(
            (WASMModuleInstanceCommon *)module_inst, native_func_pointer,
            func_import->func_type, cur_func->param_cell_num, frame->lp,
            c_api_func_import->with_env_arg, c_api_func_import->env_arg);
    }
    else if (!func_import->call_conv_raw) {
        ret = wasm_runtime_invoke_native(
            exec_env, native_func_pointer, func_import->func_type,
            func_import->signature, func_import->attachment, frame->lp,
            cur_func->param_cell_num, argv_ret);
    }
    else {
        ret = wasm_runtime_invoke_native_raw(
            exec_env, native_func_pointer, func_import->func_type,
            func_import->signature, func_import->attachment, frame->lp,
            cur_func->param_cell_num, argv_ret);
    }

    if (!ret)
        return;

#if WASM_ENABLE_EXCE_HANDLING != 0
    /* the native function handled an exception that a call it made raised */
    if (exec_env->exception_tag != held_tag)
        exec_env->exception_tag = NULL;
#endif

    if (func_import->call_conv_wasm_c_api) {
        for (i = 0; i < cur_func->ret_cell_num; i++)
            prev_frame->lp[prev_frame->ret_offset + i] = frame->lp[i];
    }
    else if (cur_func->ret_cell_num == 1) {
        prev_frame->lp[prev_frame->ret_offset] = argv_ret[0];
    }
    else if (cur_func->ret_cell_num == 2) {
        prev_frame->lp[prev_frame->ret_offset] = argv_ret[0];
        prev_frame->lp[prev_frame->ret_offset + 1] = argv_ret[1];
    }
    else if (cur_func->ret_cell_num == 4) {
        /* a v128 */
        for (i = 0; i < 4; i++)
            prev_frame->lp[prev_frame->ret_offset + i] = argv_ret[i];
    }

    FREE_FRAME(exec_env, frame);
    wasm_exec_env_set_cur_frame(exec_env, prev_frame);
}

#if WASM_ENABLE_MULTI_MODULE != 0
static void
wasm_interp_call_func_bytecode(WASMModuleInstance *module,
                               WASMExecEnv *exec_env,
                               WASMFunctionInstance *cur_func,
                               WASMInterpFrame *prev_frame);

/* Calls a function of another instance, whose arguments are above the top of
   the wasm stack, and then the ones that it tail calls in other instances, one
   after the other, so that they take no native stack */
static void
call_func_of_other_inst(WASMModuleInstance *module_inst, WASMExecEnv *exec_env,
                        WASMModuleInstance *callee_inst,
                        WASMFunctionInstance *callee,
                        WASMInterpFrame *prev_frame)
{
    uint8 *ip = prev_frame->ip;
    uintptr_t aux_stack_origin_boundary = exec_env->aux_stack_boundary;
    uintptr_t aux_stack_origin_bottom = exec_env->aux_stack_bottom;

    /*
     * perform stack overflow check before calling
     * wasm_interp_call_func_bytecode recursively.
     */
    if (!wasm_runtime_detect_native_stack_overflow(exec_env)) {
        return;
    }

    /* set ip NULL to make call_func_bytecode return after executing
       this function */
    prev_frame->ip = NULL;
#if WASM_HAS_IMPORT_CALL_IP != 0
    /* the frame of wasm_interp_call_wasm has no ip */
    if (ip)
        prev_frame->import_call_ip = ip;
#endif

    while (true) {
        /* Switch exec_env but keep using the same one by replacing necessary
         * variables */
        WASMExecEnv *callee_exec_env = wasm_runtime_get_exec_env_singleton(
            (WASMModuleInstanceCommon *)callee_inst);

        if (!callee_exec_env) {
            wasm_set_exception(module_inst, WASM_EXCE_CREATE_EXEC_ENV);
            break;
        }
        wasm_exec_env_set_module_inst(exec_env,
                                      (WASMModuleInstanceCommon *)callee_inst);
        exec_env->aux_stack_boundary = callee_exec_env->aux_stack_boundary;
        exec_env->aux_stack_bottom = callee_exec_env->aux_stack_bottom;

        if (callee->is_import_func) {
            /* a native function, called by a reference the callee's module
               made */
            wasm_interp_call_func_native(callee_inst, exec_env, callee,
                                         prev_frame);
            break;
        }
        wasm_interp_call_func_bytecode(callee_inst, exec_env, callee,
                                       prev_frame);
        if (!exec_env->tail_callee)
            break;
        callee = exec_env->tail_callee;
        callee_inst = exec_env->tail_callee_inst;
        exec_env->tail_callee = NULL;
    }

    /* restore ip and other replaced */
    prev_frame->ip = ip;
    exec_env->aux_stack_boundary = aux_stack_origin_boundary;
    exec_env->aux_stack_bottom = aux_stack_origin_bottom;
    callee_inst = (WASMModuleInstance *)exec_env->module_inst;
    wasm_exec_env_restore_module_inst(exec_env,
                                      (WASMModuleInstanceCommon *)module_inst);
    /* that passed the callee's exception, if any, to this module; left in the
       callee's module too, it would come back with the next call into it, even
       one that returns normally */
    if (callee_inst != module_inst && wasm_get_exception(callee_inst))
        wasm_clear_exception_local(callee_inst);
}

static void
wasm_interp_call_func_import(WASMModuleInstance *module_inst,
                             WASMExecEnv *exec_env,
                             WASMFunctionInstance *cur_func,
                             WASMInterpFrame *prev_frame)
{
    if (!cur_func->import_func_inst) {
        const WASMFunctionImport *func_import = cur_func->u.func_import;
        char buf[128];

        snprintf(buf, sizeof(buf),
                 "failed to call unlinked import function (%.*s, %.*s)",
                 WASM_NAME_ARGS(func_import->module_name),
                 WASM_NAME_ARGS(func_import->field_name));
        wasm_set_exception_text(module_inst, WASM_EXCE_UNLINKED_FUNCTION, buf);
        return;
    }
    call_func_of_other_inst(module_inst, exec_env, cur_func->import_module_inst,
                            cur_func->import_func_inst, prev_frame);
}

/* What the caller of wasm_interp_call_func_bytecode does after it, for a tail
   call that left the interpreter */
static void
call_tail_callee(WASMModuleInstance *module_inst, WASMExecEnv *exec_env,
                 WASMInterpFrame *prev_frame)
{
    WASMFunctionInstance *callee = exec_env->tail_callee;

    if (callee) {
        exec_env->tail_callee = NULL;
        call_func_of_other_inst(module_inst, exec_env,
                                exec_env->tail_callee_inst, callee, prev_frame);
    }
}

/* Leaves the tail call of cur_func, of another instance, to who called the
   interpreter */
#define LEAVE_TAIL_CALL()                                          \
    do {                                                           \
        exec_env->tail_callee = cur_func->import_func_inst;        \
        exec_env->tail_callee_inst = cur_func->import_module_inst; \
        return;                                                    \
    } while (0)
#endif

#if WASM_ENABLE_STOP != 0
#define CHECK_SUSPEND_FLAGS()                               \
    do {                                                    \
        WASM_SUSPEND_FLAGS_LOCK(exec_env->wait_lock);       \
        if (WASM_SUSPEND_FLAGS_GET(exec_env->suspend_flags) \
            & WASM_SUSPEND_FLAG_END_MASK) {                 \
            /* terminate current thread */                  \
            WASM_SUSPEND_FLAGS_UNLOCK(exec_env->wait_lock); \
            return;                                         \
        }                                                   \
        /* TODO: support suspend and breakpoint */          \
        WASM_SUSPEND_FLAGS_UNLOCK(exec_env->wait_lock);     \
    } while (0)
#else
#define CHECK_SUSPEND_FLAGS() (void)0
#endif

#if WASM_ENABLE_OPCODE_COUNTER != 0
typedef struct OpcodeInfo {
    char *name;
    uint64 count;
} OpcodeInfo;

/* clang-format off */
#define HANDLE_OPCODE(op) \
    {                     \
        #op, 0            \
    }
DEFINE_GOTO_TABLE(OpcodeInfo, opcode_table);
#undef HANDLE_OPCODE
/* clang-format on */

static void
wasm_interp_dump_op_count()
{
    uint32 i;
    uint64 total_count = 0;
    for (i = 0; i < WASM_INSTRUCTION_NUM; i++)
        total_count += opcode_table[i].count;

    os_printf("total opcode count: %ld\n", total_count);
    for (i = 0; i < WASM_INSTRUCTION_NUM; i++)
        if (opcode_table[i].count > 0)
            os_printf("\t\t%s count:\t\t%ld,\t\t%.2f%%\n", opcode_table[i].name,
                      opcode_table[i].count,
                      opcode_table[i].count * 100.0f / total_count);
}
#endif

#if WASM_ENABLE_LABELS_AS_VALUES != 0

/* #define HANDLE_OP(opcode) HANDLE_##opcode:printf(#opcode"\n"); */
#if WASM_ENABLE_OPCODE_COUNTER != 0
#define HANDLE_OP(opcode) HANDLE_##opcode : opcode_table[opcode].count++;
#else
#define HANDLE_OP(opcode) HANDLE_##opcode:
#endif
#if WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS != 0
#define FETCH_OPCODE_AND_DISPATCH()                    \
    do {                                               \
        const void *p_label_addr = *(void **)frame_ip; \
        frame_ip += sizeof(void *);                    \
        CHECK_INSTRUCTION_LIMIT();                     \
        goto *p_label_addr;                            \
    } while (0)
#else
#if UINTPTR_MAX == UINT64_MAX
#define FETCH_OPCODE_AND_DISPATCH()                                       \
    do {                                                                  \
        const void *p_label_addr;                                         \
        bh_assert(((uintptr_t)frame_ip & 1) == 0);                        \
        /* int32 relative offset was emitted in 64-bit target */          \
        p_label_addr = label_base + (int32)LOAD_U32_WITH_2U16S(frame_ip); \
        frame_ip += sizeof(int32);                                        \
        CHECK_INSTRUCTION_LIMIT();                                        \
        goto *p_label_addr;                                               \
    } while (0)
#else
#define FETCH_OPCODE_AND_DISPATCH()                                      \
    do {                                                                 \
        const void *p_label_addr;                                        \
        bh_assert(((uintptr_t)frame_ip & 1) == 0);                       \
        /* uint32 label address was emitted in 32-bit target */          \
        p_label_addr = (void *)(uintptr_t)LOAD_U32_WITH_2U16S(frame_ip); \
        frame_ip += sizeof(int32);                                       \
        CHECK_INSTRUCTION_LIMIT();                                       \
        goto *p_label_addr;                                              \
    } while (0)
#endif
#endif /* end of WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS */
#if WASM_HAS_ACC != 0
/* Leaves nothing in acc */
#define HANDLE_OP_END()              \
    do {                             \
        FORGET_ACC_INT();            \
        FORGET_ACC_FLOATS();         \
        FETCH_OPCODE_AND_DISPATCH(); \
    } while (0)
#else
#define HANDLE_OP_END() FETCH_OPCODE_AND_DISPATCH()
#endif
/* Ends an instruction that leaves its result in acc */
#define HANDLE_OP_END_ACC() FETCH_OPCODE_AND_DISPATCH()

#else /* else of WASM_ENABLE_LABELS_AS_VALUES */

#define HANDLE_OP(opcode) case opcode:
#define HANDLE_OP_END()        \
    CHECK_INSTRUCTION_LIMIT(); \
    continue
#define HANDLE_OP_END_ACC() HANDLE_OP_END()

#endif /* end of WASM_ENABLE_LABELS_AS_VALUES */

#if WASM_ENABLE_LABELS_AS_VALUES != 0
static void **global_handle_table;
#endif

/* Copy to lp, and move lp past it, the argument at operand offset off_,
   wide if it has two cells. Each is read with the size it was written with:
   a load of two cells right after a store of one stalls. */
#define COPY_CALL_PARAM(lp, off_, wide)                          \
    do {                                                         \
        if (wide) {                                              \
            PUT_I64_TO_ADDR(lp, GET_OPERAND(uint64, I64, off_)); \
            lp += 2;                                             \
        }                                                        \
        else                                                     \
            *lp++ = GET_OPERAND(uint32, I32, off_);              \
    } while (0)

/* Copy the arguments of a call to cur_func, whose operand offsets follow
   frame_ip, to lp and on. Both the call and the tail call paths use it. */
#define COPY_CALL_PARAMS(lp)                                     \
    do {                                                         \
        if (cur_func->wide_params_valid) {                       \
            uint32 wide_ = cur_func->wide_params;                \
            int32 off_ = 2 * ((int32)cur_func->param_count - 1); \
            for (; off_ >= 0; off_ -= 2) {                       \
                COPY_CALL_PARAM(lp, off_, wide_ & 1);            \
                wide_ >>= 1;                                     \
            }                                                    \
        }                                                        \
        else                                                     \
            COPY_CALL_PARAMS_BY_TYPE(lp);                        \
    } while (0)

#if WASM_ENABLE_GC != 0
/* Go to label with the callee that func_obj has, if it is what cur_func runs:
   not if cur_func is an import, whose u is never a WASMFunction, or if the
   object is of another instance. The CPU predicts the test, so the callee's
   code doesn't wait for the loads of cur_func; without volatile the compiler
   takes the callee from there, as it is the same. */
#define GOTO_IF_CALLEE_IN_OBJ(label)                             \
    do {                                                         \
        if (func_obj->func == cur_func->u.func) {                \
            callee = *(WASMFunction *volatile *)&func_obj->func; \
            goto label;                                          \
        }                                                        \
    } while (0)
#endif

#if WASM_HAS_CALL_SITES != 0
/* The loader kept the call that the ip of the frame is at the end of */
#define ASSERT_CALL_SITE(frame)    \
    bh_assert(wasm_find_call_site( \
        (frame)->function->u.func, \
        (uint32)((frame)->ip - (frame)->function->u.func->code_compiled)))
#else
#define ASSERT_CALL_SITE(frame) (void)0
#endif

/* Skip the call_size bytes of the operands and results, and keep in the frame
   where the callee returns to: the offset of the first result, which the others
   follow, and the next instruction. Without results it reads some other bytes
   of the code, which nothing uses. */
#define STORE_RETURN_POINT()                                              \
    do {                                                                  \
        frame->ret_offset = *((int16 *)frame_ip + cur_func->param_count); \
        frame_ip += call_size;                                            \
        SYNC_ALL_TO_FRAME();                                              \
        ASSERT_CALL_SITE(frame);                                          \
    } while (0)

/* The sum of the cells is below 1 MB: the loader checks that each kind is no
   more than UINT16_MAX */
#define WASM_FUNC_FRAME_SIZE(func) \
    wasm_interp_interp_frame_size((func)->frame_cell_num)

#define COPY_CALL_PARAMS_BY_TYPE(lp)                                          \
    do {                                                                      \
        int i;                                                                \
        for (i = 0; i < cur_func->param_count; i++) {                         \
            uint32 off_ = 2 * (cur_func->param_count - i - 1);                \
            if (cur_func->param_types[i] == VALUE_TYPE_V128) {                \
                PUT_V128_TO_ADDR(lp, GET_OPERAND_V128(off_));                 \
                lp += 4;                                                      \
            }                                                                 \
            else                                                              \
                COPY_CALL_PARAM(                                              \
                    lp, off_,                                                 \
                    wasm_value_type_cell_num(cur_func->param_types[i]) == 2); \
        }                                                                     \
    } while (0)

/* Copy parameter i, if there are more than i */
#define COPY_SHAPE_PARAM(lp, count, wide, i) \
    if ((i) < (count))                       \
        COPY_CALL_PARAM(lp, 2 * ((count) - 1 - (i)), ((wide) >> (i)) & 1);

#define COPY_SHAPE(lp, count, wide)          \
    case WASM_PARAM_SHAPE(count, wide):      \
        COPY_SHAPE_PARAM(lp, count, wide, 0) \
        COPY_SHAPE_PARAM(lp, count, wide, 1) \
        COPY_SHAPE_PARAM(lp, count, wide, 2) \
        COPY_SHAPE_PARAM(lp, count, wide, 3) \
        break;

/* The cases of count parameters, for the wide bits from wide on: 2, 4, 8
   and 16 of them */
#define COPY_SHAPES_2(lp, count, wide) \
    COPY_SHAPE(lp, count, wide) COPY_SHAPE(lp, count, (wide) + 1)
#define COPY_SHAPES_4(lp, count, wide) \
    COPY_SHAPES_2(lp, count, wide) COPY_SHAPES_2(lp, count, (wide) + 2)
#define COPY_SHAPES_8(lp, count, wide) \
    COPY_SHAPES_4(lp, count, wide) COPY_SHAPES_4(lp, count, (wide) + 4)
#define COPY_SHAPES_16(lp, count, wide) \
    COPY_SHAPES_8(lp, count, wide) COPY_SHAPES_8(lp, count, (wide) + 8)

/* COPY_CALL_PARAMS to a callee whose parameters have the given shape. With a
   case for each one, the copy has no loop and no test of a type. */
#define COPY_CALL_PARAMS_BY_SHAPE(lp, shape)               \
    do {                                                   \
        bh_static_assert(WASM_PARAM_SHAPE_MAX_COUNT == 4); \
        switch (shape) {                                   \
            COPY_SHAPE(lp, 0, 0)                           \
            COPY_SHAPES_2(lp, 1, 0)                        \
            COPY_SHAPES_4(lp, 2, 0)                        \
            COPY_SHAPES_8(lp, 3, 0)                        \
            COPY_SHAPES_16(lp, 4, 0)                       \
            default:                                       \
                COPY_CALL_PARAMS(lp);                      \
                break;                                     \
        }                                                  \
    } while (0)

#if WASM_ENABLE_EXCE_HANDLING != 0
/* The clause that catches the pending exception at ip, the address of an
   instruction of func, or NULL. The handlers are in the order their
   try_tables end, so the innermost one that holds ip comes first. */
static WASMFastEHClause *
fast_eh_find_clause(WASMModuleInstance *module, WASMExecEnv *exec_env,
                    WASMFunction *func, const uint8 *ip)
{
    WASMFastEHHandler *handler = func->eh_handlers;
    WASMFastEHHandler *handler_end = handler + func->eh_handler_count;
    WASMFastEHClause *clause, *clause_end;

    for (; handler < handler_end; handler++) {
        if (ip < handler->start || ip >= handler->end)
            continue;
        clause = func->eh_clauses + handler->first_clause;
        clause_end = clause + handler->clause_count;
        for (; clause < clause_end; clause++) {
            if (clause->tag_index == FAST_EH_CATCH_ALL
                || wasm_is_same_tag(module->e->tags + clause->tag_index,
                                    exec_env->exception_tag))
                return clause;
        }
    }
    return NULL;
}

/* Leave the frames that a call which failed, natively or in another module,
   left above frame for the call stack of a trap. Not inlined, as a loop in
   the interpreter costs registers in the dispatch. */
static WASM_NOINLINE void
leave_frames_above(WASMExecEnv *exec_env, WASMInterpFrame *frame)
{
    WASMInterpFrame *left;

    while ((left = (WASMInterpFrame *)wasm_exec_env_get_cur_frame(exec_env))
           != frame) {
        wasm_exec_env_set_cur_frame(exec_env,
                                    (WASMRuntimeFrame *)left->prev_frame);
        FREE_FRAME(exec_env, left);
    }
}
#endif

static void
wasm_interp_call_func_bytecode(WASMModuleInstance *module,
                               WASMExecEnv *exec_env,
                               WASMFunctionInstance *cur_func,
                               WASMInterpFrame *prev_frame)
{
    WASMMemoryInstance *memory = wasm_get_memory_with_idx(module, 0);
#if !defined(OS_ENABLE_HW_BOUND_CHECK)              \
    || WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS == 0 \
    || WASM_ENABLE_BULK_MEMORY_OPT != 0
    uint64 linear_mem_size = 0;
    if (memory)
#if WASM_ENABLE_THREAD_MGR == 0
        linear_mem_size = memory->memory_data_size;
#else
        linear_mem_size = GET_LINEAR_MEMORY_SIZE(memory);
#endif
#endif
    WASMGlobalInstance *globals = module->e ? module->e->globals : NULL;
    WASMGlobalInstance *global;
    uint8 opcode_IMPDEP = WASM_OP_IMPDEP;
    WASMInterpFrame *frame = NULL;
    /* Points to this special opcode so as to jump to the
     * call_method_from_entry.  */
    register uint8 *frame_ip = &opcode_IMPDEP; /* cache of frame->ip */
    register uint32 *frame_lp = NULL;          /* cache of frame->lp */
#if WASM_ENABLE_LABELS_AS_VALUES != 0
#if WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS == 0 && UINTPTR_MAX == UINT64_MAX
    /* cache of label base addr */
    register uint8 *label_base = &&HANDLE_WASM_OP_UNREACHABLE;
#endif
#endif
#if WASM_HAS_ACC != 0
    /* the result of the last instruction, if it is one of acc_forms */
    register uint64 acc = 0;
    /* the same for an f32 and an f64 */
    register float32 acc_f32 = 0;
    register float64 acc_f64 = 0;
#endif
    uint8 *frame_ip_end = frame_ip + 1;
    uint32 cond, count, fidx;
    /* what cur_func, a function of this module, runs */
    WASMFunction *callee;
    /* the bytes that the operands and the results of a call take in the code */
    uint32 call_size;
    int16 addr1, addr2, addr_ret = 0;
    int32 didx, val;
    uint8 *maddr = NULL;
    uint32 global_idx;
    uint8 opcode = 0, *global_addr;
#if WASM_ENABLE_EXCE_HANDLING != 0
    /* an address in the instruction that raised or let through the
       exception being thrown */
    uint8 *eh_ip;
#endif

#if WASM_ENABLE_INSTRUCTION_METERING != 0
    int instructions_left = -1;
    if (exec_env) {
        instructions_left = exec_env->instructions_to_execute;
    }
#endif
#if !defined(OS_ENABLE_HW_BOUND_CHECK) \
    || WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS == 0
#if WASM_CONFIGURABLE_BOUNDS_CHECKS != 0
    bool disable_bounds_checks = !wasm_runtime_is_bounds_checks_enabled(
        (WASMModuleInstanceCommon *)module);
#else
    bool disable_bounds_checks = false;
#endif
#endif
#if WASM_ENABLE_MULTI_MODULE != 0
    /* the function of another module that is being called by reference */
    WASMFunctionInstance linked_func;
#endif
#if WASM_ENABLE_GC != 0
    WASMObjectRef gc_obj;
    WASMStructObjectRef struct_obj;
    uint8 *field_addr;
    WASMArrayObjectRef array_obj;
    WASMFuncObjectRef func_obj;
    WASMI31ObjectRef i31_obj;
    WASMExternrefObjectRef externref_obj;
    uint32 type_idx;
#if WASM_ENABLE_STRINGREF != 0
    WASMString str_obj;
    WASMStringrefObjectRef stringref_obj;
    WASMStringviewWTF8ObjectRef stringview_wtf8_obj;
    WASMStringviewWTF16ObjectRef stringview_wtf16_obj;
    WASMStringviewIterObjectRef stringview_iter_obj;
#endif
#endif

#if WASM_ENABLE_LABELS_AS_VALUES != 0
#define HANDLE_OPCODE(op) &&HANDLE_##op
    DEFINE_GOTO_TABLE(const void *, handle_table);
#undef HANDLE_OPCODE
    if (exec_env == NULL) {
        global_handle_table = (void **)handle_table;
        return;
    }
#endif

#if WASM_ENABLE_LABELS_AS_VALUES == 0
    while (frame_ip < frame_ip_end) {
        opcode = *frame_ip++;
#if WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS == 0
        frame_ip++;
#endif
        switch (opcode) {
#else
    goto *handle_table[WASM_OP_IMPDEP];
#endif
            /* control instructions */
            HANDLE_OP(WASM_OP_UNREACHABLE)
            {
                wasm_set_exception(module, WASM_EXCE_UNREACHABLE);
                goto got_exception;
            }

            HANDLE_OP(WASM_OP_IF)
            {
                /* the address of the else follows; the loader adds an empty
                   one to an if without it */
                if (GET_OPERAND(uint32, I32, 0))
                    frame_ip += sizeof(int16) + sizeof(uint8 *);
                else
                    frame_ip = (uint8 *)LOAD_PTR(frame_ip + sizeof(int16));
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_ELSE)
            {
                frame_ip = (uint8 *)LOAD_PTR(frame_ip);
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_BR)
            {
                CHECK_SUSPEND_FLAGS();
            recover_br_info:
                RECOVER_BR_INFO();
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_BR_IF)
            {
                CHECK_SUSPEND_FLAGS();
                cond = frame_lp[GET_OFFSET()];

                if (cond)
                    goto recover_br_info;
                else
                    SKIP_BR_INFO();

                HANDLE_OP_END();
            }

#if WASM_HAS_WIDE_OPCODES != 0
/* The second copy may read what the first one wrote */
#define COPY_TWO(type1, op_type1, type2, op_type2)                 \
    do {                                                           \
        SET_OPERAND(op_type1, 2, GET_OPERAND(type1, op_type1, 0)); \
        SET_OPERAND(op_type2, 6, GET_OPERAND(type2, op_type2, 4)); \
        frame_ip += 8;                                             \
    } while (0)

            HANDLE_OP(EXT_OP_COPY_I32_I32)
            {
                COPY_TWO(uint32, I32, uint32, I32);
                HANDLE_OP_END();
            }

            HANDLE_OP(EXT_OP_COPY_I32_I64)
            {
                COPY_TWO(uint32, I32, uint64, I64);
                HANDLE_OP_END();
            }

            HANDLE_OP(EXT_OP_COPY_I64_I32)
            {
                COPY_TWO(uint64, I64, uint32, I32);
                HANDLE_OP_END();
            }

            HANDLE_OP(EXT_OP_COPY_I64_I64)
            {
                COPY_TWO(uint64, I64, uint64, I64);
                HANDLE_OP_END();
            }
#undef COPY_TWO

            HANDLE_OP(EXT_OP_COPY_AND_BR)
            {
                SET_OPERAND(I32, 2, GET_OPERAND(uint32, I32, 0));
                frame_ip = (uint8 *)LOAD_PTR(frame_ip + 4);
                HANDLE_OP_END();
            }

            HANDLE_OP(EXT_OP_COPY_AND_BR_I64)
            {
                SET_OPERAND(I64, 2, GET_OPERAND(uint64, I64, 0));
                frame_ip = (uint8 *)LOAD_PTR(frame_ip + 4);
                HANDLE_OP_END();
            }

/* A br_if without values, whose condition is test, over operands that take
   size bytes of the code; the target comes after them. The statement prepare
   runs before the test, and may trap. */
#define DEF_BR_IF(name, size, prepare, test)               \
    HANDLE_OP(EXT_OP_BR_IF_##name)                         \
    {                                                      \
        CHECK_SUSPEND_FLAGS();                             \
        prepare;                                           \
        if (test) {                                        \
            frame_ip = (uint8 *)LOAD_PTR(frame_ip + size); \
            HANDLE_OP_END();                               \
        }                                                  \
        frame_ip += size + sizeof(uint8 *);                \
        HANDLE_OP_END();                                   \
    }

#define DEF_IF(name, size, prepare, test)              \
    HANDLE_OP(EXT_OP_IF_##name)                        \
    {                                                  \
        prepare;                                       \
        if (test) {                                    \
            frame_ip += size + sizeof(uint8 *);        \
            HANDLE_OP_END();                           \
        }                                              \
        frame_ip = (uint8 *)LOAD_PTR(frame_ip + size); \
        HANDLE_OP_END();                               \
    }

/* An if and the two kinds of br_if of the same test */
#define DEF_TEST_BRANCH_AFTER(name, size, prepare, test) \
    DEF_IF(name, size, prepare, test)                    \
    DEF_BR_IF(name, size, prepare, test)                 \
    HANDLE_OP(EXT_OP_BR_IF_WITH_VALUES_##name)           \
    {                                                    \
        CHECK_SUSPEND_FLAGS();                           \
        prepare;                                         \
        cond = (test);                                   \
        frame_ip += size;                                \
        if (cond)                                        \
            goto recover_br_info;                        \
        SKIP_BR_INFO();                                  \
        HANDLE_OP_END();                                 \
    }

#define DEF_TEST_BRANCH(name, size, test) \
    DEF_TEST_BRANCH_AFTER(name, size, (void)0, test)

/* An if and a br_if without values, whose test reads acc */
#define DEF_ACC_BRANCH_AFTER(name, size, prepare, test) \
    WITH_ACC(DEF_IF(ACC_##name, size, prepare, test)    \
                 DEF_BR_IF(ACC_##name, size, prepare, test))

#define DEF_ACC_BRANCH(name, size, test) \
    DEF_ACC_BRANCH_AFTER(name, size, (void)0, test)

#define DEF_CMP_BRANCH(op_type, name, type, op)           \
    DEF_TEST_BRANCH(op_type##_##name, 4,                  \
                    GET_OPERAND(type, op_type, 2)         \
                        op GET_OPERAND(type, op_type, 0)) \
    DEF_ACC_BRANCH(op_type##_##name, 4,                   \
                   (type)acc op GET_OPERAND(type, op_type, 0))

#if WASM_ENABLE_GC != 0
/* The type, then the operand */
#define DEF_REF_TEST_BRANCH(name, null_passes)                                 \
    DEF_TEST_BRANCH(name, sizeof(void *) + 2,                                  \
                    (gc_obj = GET_OPERAND(WASMObjectRef, REF, sizeof(void *))) \
                        ? wasm_obj_is_instance_of_type(                        \
                              gc_obj, (WASMType *)LOAD_PTR(frame_ip))          \
                        : (null_passes))
#endif

            DEF_BR_IF(I32_NEZ, 2, (void)0, GET_OPERAND(int32, I32, 0) != 0)
            DEF_ACC_BRANCH(I32_NEZ, 2, (uint32)acc != 0)
            DEF_TEST_BRANCH(I32_EQZ, 2, GET_OPERAND(int32, I32, 0) == 0)
            DEF_ACC_BRANCH(I32_EQZ, 2, (uint32)acc == 0)
            DEF_CMP_BRANCH(I32, EQ, uint32, ==)
            DEF_CMP_BRANCH(I32, NE, uint32, !=)
            DEF_CMP_BRANCH(I32, LT_S, int32, <)
            DEF_CMP_BRANCH(I32, LT_U, uint32, <)
            DEF_CMP_BRANCH(I32, GT_S, int32, >)
            DEF_CMP_BRANCH(I32, GT_U, uint32, >)
            DEF_CMP_BRANCH(I32, LE_S, int32, <=)
            DEF_CMP_BRANCH(I32, LE_U, uint32, <=)
            DEF_CMP_BRANCH(I32, GE_S, int32, >=)
            DEF_CMP_BRANCH(I32, GE_U, uint32, >=)
            DEF_TEST_BRANCH(I64_EQZ, 2, GET_OPERAND(int64, I64, 0) == 0)
            DEF_ACC_BRANCH(I64_EQZ, 2, acc == 0)
            DEF_CMP_BRANCH(I64, EQ, uint64, ==)
            DEF_CMP_BRANCH(I64, NE, uint64, !=)
            DEF_CMP_BRANCH(I64, LT_S, int64, <)
            DEF_CMP_BRANCH(I64, LT_U, uint64, <)
            DEF_CMP_BRANCH(I64, GT_S, int64, >)
            DEF_CMP_BRANCH(I64, GT_U, uint64, >)
            DEF_CMP_BRANCH(I64, LE_S, int64, <=)
            DEF_CMP_BRANCH(I64, LE_U, uint64, <=)
            DEF_CMP_BRANCH(I64, GE_S, int64, >=)
            DEF_CMP_BRANCH(I64, GE_U, uint64, >=)
            DEF_TEST_BRANCH(
                I32_AND, 4,
                (GET_OPERAND(uint32, I32, 2) & GET_OPERAND(uint32, I32, 0))
                    != 0)
            DEF_TEST_BRANCH(
                I32_AND_EQZ, 4,
                (GET_OPERAND(uint32, I32, 2) & GET_OPERAND(uint32, I32, 0))
                    == 0)

            HANDLE_OP(EXT_OP_I32_AND_EQZ)
            {
                SET_OPERAND_I32(4, (GET_OPERAND(uint32, I32, 2)
                                    & GET_OPERAND(uint32, I32, 0))
                                       == 0);
                frame_ip += 6;
                HANDLE_OP_END();
            }

/* The count, the value, then the other operand of the i32.and */
#define DEF_SHR_U_AND(opcode, value)                                      \
    HANDLE_OP(opcode)                                                     \
    {                                                                     \
        SET_RESULT_I32(6, ((value) >> (GET_OPERAND(uint32, I32, 0) & 31)) \
                              & GET_OPERAND(uint32, I32, 4));             \
        frame_ip += 8;                                                    \
        HANDLE_OP_END_ACC();                                              \
    }

            DEF_SHR_U_AND(EXT_OP_I32_SHR_U_AND, GET_OPERAND(uint32, I32, 2))
            WITH_ACC(DEF_SHR_U_AND(EXT_OP_ACC_I32_SHR_U_AND, (uint32)acc))
#if WASM_ENABLE_GC != 0
/* The array, then the index */
#define IS_INDEX_IN_ARRAY() \
    (GET_OPERAND(uint32, I32, 2) < array_obj->length >> WASM_ARRAY_LENGTH_SHIFT)

            DEF_TEST_BRANCH_AFTER(
                LT_U_ARRAY_LEN, 4,
                GET_ARRAY_OPERAND(GET_OPERAND(void *, REF, 0)),
                IS_INDEX_IN_ARRAY())
            DEF_ACC_BRANCH_AFTER(LT_U_ARRAY_LEN, 4, GET_ARRAY_OPERAND(acc),
                                 IS_INDEX_IN_ARRAY())
            HANDLE_OP(EXT_OP_LT_U_ARRAY_LEN)
            {
                GET_ARRAY_OPERAND(GET_OPERAND(void *, REF, 0));
                SET_OPERAND_I32(4, IS_INDEX_IN_ARRAY());
                frame_ip += 6;
                HANDLE_OP_END();
            }
            DEF_TEST_BRANCH(REF_IS_NULL, 2,
                            GET_OPERAND(void *, REF, 0) == NULL_REF)
            DEF_REF_TEST_BRANCH(REF_TEST, false)
            DEF_REF_TEST_BRANCH(REF_TEST_NULL, true)
            DEF_TEST_BRANCH(REF_TEST_I31, 2, GET_OPERAND(uintptr_t, REF, 0) & 1)
            DEF_ACC_BRANCH(REF_IS_NULL, 2, acc == 0)
            DEF_ACC_BRANCH(
                REF_TEST, sizeof(void *) + 2,
                acc
                    && wasm_obj_is_instance_of_type(
                        (WASMObjectRef)acc, (WASMType *)LOAD_PTR(frame_ip)))
            DEF_ACC_BRANCH(REF_TEST_I31, 2, acc & 1)
#endif
#endif /* end of WASM_HAS_WIDE_OPCODES != 0 */

            HANDLE_OP(WASM_OP_BR_TABLE)
            {
                uint32 arity, br_item_size;

                CHECK_SUSPEND_FLAGS();
                count = read_uint32(frame_ip);
                didx = GET_OPERAND(uint32, I32, 0);
                frame_ip += 2;

                if (!(didx >= 0 && (uint32)didx < count))
                    didx = count;

                /* all br items must have the same arity and item size,
                   so we only calculate the first item size */
                arity = LOAD_U32_WITH_2U16S(frame_ip);
                br_item_size = sizeof(uint32); /* arity */
                if (arity) {
                    /* total cell num */
                    br_item_size += sizeof(uint32);
                    /* cells, src offsets and dst offsets */
                    br_item_size +=
                        (CELL_SIZE + sizeof(int16) + sizeof(uint16)) * arity;
                }
                /* target address */
                br_item_size += sizeof(uint8 *);

                frame_ip += br_item_size * didx;
                goto recover_br_info;
            }

            HANDLE_OP(WASM_OP_RETURN)
            {
                uint32 ret_idx;
                WASMInterpFrame *prev = frame->prev_frame;
                WASMFuncType *func_type = frame->function->u.func->func_type;
                int32 off;
                uint32 ret_offset;
                uint8 *ret_types;

                /* types of each return value */
                ret_types = func_type->types + func_type->param_count;
                ret_offset = prev->ret_offset;

                for (ret_idx = 0,
                    off = (int32)sizeof(int16) * (func_type->result_count - 1);
                     ret_idx < func_type->result_count;
                     ret_idx++, off -= (int32)sizeof(int16)) {
                    if (ret_types[ret_idx] == VALUE_TYPE_I64
                        || ret_types[ret_idx] == VALUE_TYPE_F64) {
                        PUT_I64_TO_ADDR(prev->lp + ret_offset,
                                        GET_OPERAND(uint64, I64, off));
                        ret_offset += 2;
                    }
                    else if (ret_types[ret_idx] == VALUE_TYPE_V128) {
                        PUT_V128_TO_ADDR(prev->lp + ret_offset,
                                         GET_OPERAND_V128(off));
                        ret_offset += 4;
                    }
#if WASM_ENABLE_GC != 0
                    else if (wasm_is_type_reftype(ret_types[ret_idx])) {
                        PUT_REF_TO_ADDR(prev->lp + ret_offset,
                                        GET_OPERAND(void *, REF, off));
                        ret_offset += REF_CELL_NUM;
                    }
#endif
                    else {
                        prev->lp[ret_offset] = GET_OPERAND(uint32, I32, off);
                        ret_offset++;
                    }
                }
                goto return_func;
            }

            HANDLE_OP(EXT_OP_RETURN_VOID)
            {
                goto return_func;
            }

            HANDLE_OP(EXT_OP_RETURN_I32)
            {
                WASMInterpFrame *prev = frame->prev_frame;
                prev->lp[prev->ret_offset] = GET_OPERAND(uint32, I32, 0);
                goto return_func;
            }

            HANDLE_OP(EXT_OP_RETURN_I64)
            {
                WASMInterpFrame *prev = frame->prev_frame;
                PUT_I64_TO_ADDR(prev->lp + prev->ret_offset,
                                GET_OPERAND(uint64, I64, 0));
                goto return_func;
            }

            HANDLE_OP(WASM_OP_CALL_INDIRECT)
#if WASM_ENABLE_TAIL_CALL != 0
            HANDLE_OP(WASM_OP_RETURN_CALL_INDIRECT)
#endif
            {
                WASMFuncType *cur_type, *cur_func_type;
                WASMTableInstance *tbl_inst;
                uint32 tbl_idx;

#if WASM_ENABLE_TAIL_CALL != 0
                GET_OPCODE();
#endif
                CHECK_SUSPEND_FLAGS();

                cur_type = (WASMFuncType *)LOAD_PTR(frame_ip);
                frame_ip += sizeof(void *);

                tbl_idx = read_uint32(frame_ip);
                bh_assert(tbl_idx < module->table_count);

                call_size = sizeof(int16) * read_uint32(frame_ip);

                tbl_inst = wasm_get_table_inst(module, tbl_idx);

                val = GET_OPERAND(uint32, I32, 0);
                frame_ip += 2;

                if ((uint32)val >= tbl_inst->cur_size) {
                    wasm_set_exception(module, WASM_EXCE_UNDEFINED_ELEMENT);
                    goto got_exception;
                }

                /* clang-format off */
#if WASM_ENABLE_GC == 0
                fidx = (uint32)tbl_inst->elems[val];
                if (fidx == (uint32)-1) {
                    wasm_set_exception(module, WASM_EXCE_UNINITIALIZED_ELEMENT);
                    goto got_exception;
                }
#else
                func_obj = (WASMFuncObjectRef)tbl_inst->elems[val];
                if (!func_obj) {
                    wasm_set_exception(module, WASM_EXCE_UNINITIALIZED_ELEMENT);
                    goto got_exception;
                }
#endif
#if WASM_ENABLE_MULTI_MODULE != 0
                if (wasm_table_elem_is_of_other_inst(module,
                                                     tbl_inst->elems[val])) {
                    if (!(cur_func =
                              wasm_link_table_elem(module, tbl_inst->elems[val],
                                                   cur_type, &linked_func)))
                        goto got_exception;
#if WASM_ENABLE_TAIL_CALL != 0
                    if (opcode == WASM_OP_RETURN_CALL_INDIRECT)
                        goto call_func_from_return_call;
#endif
                    goto call_func_from_interp;
                }
#endif
#if WASM_ENABLE_GC == 0
                fidx = wasm_func_ref_to_idx(module, fidx);
#else
                fidx = func_obj->func_idx_bound;
#endif
                /* clang-format on */

                /*
                 * we might be using a table injected by host or
                 * another module. in that case, we don't validate
                 * the elem value while loading
                 */
                if (fidx >= module->e->function_count) {
                    wasm_set_exception(module, WASM_EXCE_UNKNOWN_FUNCTION);
                    goto got_exception;
                }

                /* always call module own functions */
                cur_func = module->e->functions + fidx;

                if (cur_func->is_import_func)
#if WASM_ENABLE_GC != 0
                    /* the type of the function linked to, not the one
                       imported */
                    cur_func_type = cur_func->u.func_import->linked_func_type;
#else
            cur_func_type = cur_func->u.func_import->func_type;
#endif
                else
                    cur_func_type = cur_func->u.func->func_type;

                /* clang-format off */
#if WASM_ENABLE_GC == 0
                if (cur_type != cur_func_type) {
                    wasm_set_exception(module, WASM_EXCE_CALL_TYPE_MISMATCH);
                    goto got_exception;
                }
#else
                if (cur_type != cur_func_type
                    && !wasm_func_type_is_super_of(cur_type, cur_func_type)) {
                    wasm_set_exception(module, WASM_EXCE_CALL_TYPE_MISMATCH);
                    goto got_exception;
                }
#endif
                /* clang-format on */

#if WASM_ENABLE_TAIL_CALL != 0
                if (opcode == WASM_OP_RETURN_CALL_INDIRECT) {
#if WASM_ENABLE_GC != 0
                    GOTO_IF_CALLEE_IN_OBJ(return_call_wasm_func);
#endif
                    goto call_func_from_return_call;
                }
#endif
#if WASM_ENABLE_GC != 0
                GOTO_IF_CALLEE_IN_OBJ(call_wasm_func);
#endif
                goto call_func_from_interp;
            }

#if WASM_ENABLE_EXCE_HANDLING != 0
            HANDLE_OP(WASM_OP_THROW)
            {
                WASMTagInstance *tag;
                WASMFuncType *tag_type;
                uint32 cell_idx, value_cell_num;
                int32 n;

                /* a catch clause may go back to a loop */
                CHECK_SUSPEND_FLAGS();
                /* not frame_ip after the operands: a throw that ends a
                   try_table's body would be at the try_table's end */
                eh_ip = frame_ip - 1;
#if WASM_ENABLE_GC != 0
                /* a catch_ref allocates */
                SYNC_ALL_TO_FRAME();
#endif
                tag = module->e->tags + read_uint32(frame_ip);
                tag_type = wasm_tag_type(tag);
                if (!wasm_hold_exception(module, exec_env, tag))
                    goto got_exception;
                /* the loader emits the values' offsets last one first */
                cell_idx = tag_type->param_cell_num;
                for (n = (int32)tag_type->param_count - 1; n >= 0; n--) {
                    value_cell_num =
                        wasm_value_type_cell_num(tag_type->types[n]);
                    cell_idx -= value_cell_num;
                    word_copy(exec_env->exception_cells + cell_idx,
                              frame_lp + GET_OFFSET(), value_cell_num);
                }
                goto find_a_catch_handler;
            }

#if WASM_ENABLE_GC != 0
            HANDLE_OP(WASM_OP_THROW_REF)
            {
                CHECK_SUSPEND_FLAGS();
                eh_ip = frame_ip - 1;
                SYNC_ALL_TO_FRAME();
                gc_obj = POP_REF();
                if (!wasm_hold_exn_obj(module, exec_env, gc_obj))
                    goto got_exception;
                goto find_a_catch_handler;
            }
#endif
#endif

            /* parametric instructions */
/* Set src and dst to the cells a select copies from and to. The source is
   chosen without a branch, which would often be mispredicted: compilers use
   select where the condition is hard to predict. With the offsets in wider
   variables GCC 14 makes a branch of it. */
#define GET_SELECT_OPERANDS(condition, src, dst) \
    uint32 *src, *dst;                           \
    do {                                         \
        cond = condition;                        \
        frame_ip += 2;                           \
        addr1 = GET_OFFSET();                    \
        addr2 = GET_OFFSET();                    \
        addr_ret = GET_OFFSET();                 \
        addr1 = cond ? addr2 : addr1;            \
        src = frame_lp + addr1;                  \
        dst = frame_lp + addr_ret;               \
    } while (0)

            HANDLE_OP(WASM_OP_SELECT)
            {
                GET_SELECT_OPERANDS(GET_OPERAND(uint32, I32, 0), src, dst);
                WITH_ACC(acc =) *dst = *src;
                WITH_ACC(FORGET_ACC_FLOATS();)
                HANDLE_OP_END_ACC();
            }
#if WASM_HAS_ACC != 0
            HANDLE_OP(EXT_OP_ACC_SELECT)
            {
                GET_SELECT_OPERANDS((uint32)acc, src, dst);
                acc = *dst = *src;
                FORGET_ACC_FLOATS();
                HANDLE_OP_END_ACC();
            }
#endif

            HANDLE_OP(WASM_OP_SELECT_64)
            {
                GET_SELECT_OPERANDS(GET_OPERAND(uint32, I32, 0), src, dst);
                PUT_I64_TO_ADDR(dst, GET_I64_FROM_ADDR(src));
                HANDLE_OP_END();
            }
#if WASM_ENABLE_SIMDE != 0
            HANDLE_OP(WASM_OP_SELECT_128)
            {
                GET_SELECT_OPERANDS(GET_OPERAND(uint32, I32, 0), src, dst);
                PUT_V128_TO_ADDR(dst, GET_V128_FROM_ADDR(src));
                HANDLE_OP_END();
            }
#endif

#if WASM_ENABLE_GC != 0
            HANDLE_OP(WASM_OP_SELECT_T)
            {
                GET_SELECT_OPERANDS(GET_OPERAND(uint32, I32, 0), src, dst);
                PUT_REF_TO_ADDR(dst, GET_REF_FROM_ADDR(src));
                HANDLE_OP_END();
            }
#endif
#undef GET_SELECT_OPERANDS

#if WASM_ENABLE_REF_TYPES != 0 || WASM_ENABLE_GC != 0
            HANDLE_OP(WASM_OP_TABLE_GET)
            {
                uint32 tbl_idx, elem_idx;
                WASMTableInstance *tbl_inst;

                tbl_idx = read_uint32(frame_ip);
                bh_assert(tbl_idx < module->table_count);

                tbl_inst = wasm_get_table_inst(module, tbl_idx);

                elem_idx = POP_I32();
                if (elem_idx >= tbl_inst->cur_size) {
                    wasm_set_exception(module, WASM_EXCE_TABLE_OUT_OF_BOUNDS);
                    goto got_exception;
                }

#if WASM_ENABLE_GC == 0
                PUSH_I32(tbl_inst->elems[elem_idx]);
#else
                PUSH_REF(tbl_inst->elems[elem_idx]);
#endif
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_TABLE_SET)
            {
                uint32 tbl_idx, elem_idx;
                WASMTableInstance *tbl_inst;
                table_elem_type_t elem_val;

                tbl_idx = read_uint32(frame_ip);
                bh_assert(tbl_idx < module->table_count);

                tbl_inst = wasm_get_table_inst(module, tbl_idx);

#if WASM_ENABLE_GC == 0
                elem_val = POP_I32();
#else
                elem_val = POP_REF();
#endif
                elem_idx = POP_I32();
                if (elem_idx >= tbl_inst->cur_size) {
                    wasm_set_exception(module, WASM_EXCE_TABLE_OUT_OF_BOUNDS);
                    goto got_exception;
                }

                tbl_inst->elems[elem_idx] = elem_val;
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_REF_NULL)
            {
#if WASM_ENABLE_GC == 0
                PUSH_I32(NULL_REF);
#else
                PUSH_REF(NULL_REF);
#endif
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_REF_IS_NULL)
            {
#if WASM_ENABLE_GC == 0
                uint32 ref_val;
                ref_val = POP_I32();
#else
                void *ref_val;
                ref_val = POP_REF();
#endif
                PUSH_I32(ref_val == NULL_REF ? 1 : 0);
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_REF_FUNC)
            {
                uint32 func_idx = read_uint32(frame_ip);

#if WASM_ENABLE_GC == 0
                PUSH_I32(wasm_get_func_ref(module, func_idx));
#else
                SYNC_ALL_TO_FRAME();
                if (!(gc_obj =
                          wasm_create_func_obj(module, func_idx, true, NULL))) {
                    goto got_exception;
                }
                PUSH_REF(gc_obj);
#endif
                HANDLE_OP_END();
            }
#endif /* end of WASM_ENABLE_REF_TYPES != 0 || WASM_ENABLE_GC != 0 */

#if WASM_ENABLE_GC != 0
#if WASM_ENABLE_MULTI_MODULE != 0
/* linked_func still has the WASMFunction, but is run as an import */
#define LINK_REF_CALLEE(label)                                               \
    if (wasm_func_obj_is_of_other_inst(func_obj, module)) {                  \
        cur_func = wasm_link_func_obj(module, func_obj, NULL, &linked_func); \
        goto label;                                                          \
    }
#else
#define LINK_REF_CALLEE(label) (void)0
#endif

/* Set cur_func to the function of a call_ref, and go to label if the object is
   of another instance */
#define READ_REF_CALLEE(label)                                      \
    do {                                                            \
        CHECK_SUSPEND_FLAGS();                                      \
        func_obj = POP_REF();                                       \
        if (!func_obj) {                                            \
            wasm_set_exception(module, WASM_EXCE_NULL_FUNCTION);    \
            goto got_exception;                                     \
        }                                                           \
        call_size = sizeof(int16) * read_uint32(frame_ip);          \
        cur_func = module->e->functions + func_obj->func_idx_bound; \
        LINK_REF_CALLEE(label);                                     \
    } while (0)

            HANDLE_OP(WASM_OP_CALL_REF)
            {
                READ_REF_CALLEE(call_func_from_interp);
                GOTO_IF_CALLEE_IN_OBJ(call_wasm_func);
                goto call_func_from_interp;
            }
            HANDLE_OP(WASM_OP_RETURN_CALL_REF)
            {
                READ_REF_CALLEE(call_func_from_return_call);
                GOTO_IF_CALLEE_IN_OBJ(return_call_wasm_func);
                goto call_func_from_return_call;
            }
            HANDLE_OP(WASM_OP_REF_AS_NON_NULL)
            {
                gc_obj = POP_REF();
                if (gc_obj == NULL_REF) {
                    wasm_set_exception(module, WASM_EXCE_NULL_REFERENCE);
                    goto got_exception;
                }
                PUSH_REF(gc_obj);
                HANDLE_OP_END();
            }
            HANDLE_OP(WASM_OP_REF_EQ)
            {
                WASMObjectRef gc_obj1, gc_obj2;
                gc_obj2 = POP_REF();
                gc_obj1 = POP_REF();
                val = wasm_obj_equal(gc_obj1, gc_obj2);
                PUSH_I32(val);
                HANDLE_OP_END();
            }
            HANDLE_OP(WASM_OP_BR_ON_NULL)
            {
                CHECK_SUSPEND_FLAGS();
                /* operand, branch info, then the slot of the ref left on
                   the stack */
                gc_obj = POP_REF();
                if (gc_obj == NULL_REF) {
                    goto recover_br_info;
                }
                SKIP_BR_INFO();
                PUSH_REF(gc_obj);
                HANDLE_OP_END();
            }
            HANDLE_OP(WASM_OP_BR_ON_NON_NULL)
            {
                CHECK_SUSPEND_FLAGS();
                /* operand, the slot the branch takes the ref from, then
                   the branch info */
                gc_obj = POP_REF();
                if (gc_obj != NULL_REF) {
                    PUSH_REF(gc_obj);
                    goto recover_br_info;
                }
                frame_ip += sizeof(int16);
                SKIP_BR_INFO();
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_GC_PREFIX)
            {
                GET_OPCODE();

                switch (opcode) {
                    case WASM_OP_STRUCT_NEW:
                    case WASM_OP_STRUCT_NEW_DEFAULT:
                    {
                        WASMModule *wasm_module = module->module;
                        WASMStructType *struct_type;
                        WASMRttType *rtt_type;
                        WASMValue field_value = { 0 };

                        type_idx = read_uint32(frame_ip);
                        struct_type =
                            (WASMStructType *)module->module->types[type_idx];

                        if (!(rtt_type = wasm_rtt_type_new(
                                  (WASMType *)struct_type, type_idx,
                                  wasm_module->rtt_types,
                                  wasm_module->type_count,
                                  &wasm_module->rtt_type_lock))) {
                            wasm_set_exception(module,
                                               WASM_EXCE_CREATE_RTT_TYPE);
                            goto got_exception;
                        }

                        SYNC_ALL_TO_FRAME();
                        struct_obj = wasm_struct_obj_new(exec_env, rtt_type);
                        if (!struct_obj) {
                            wasm_set_exception(module, WASM_EXCE_CREATE_STRUCT);
                            goto got_exception;
                        }

                        if (opcode == WASM_OP_STRUCT_NEW) {
                            WASMStructFieldType *fields = struct_type->fields;
                            int32 field_count = (int32)struct_type->field_count;
                            int32 field_idx;
                            uint8 field_type;

                            for (field_idx = field_count - 1; field_idx >= 0;
                                 field_idx--) {
                                field_type = fields[field_idx].field_type;
                                POP_GC_VALUE(field_type, field_value);
                                wasm_struct_obj_set_field(struct_obj, field_idx,
                                                          &field_value);
                            }
                        }
                        PUSH_REF(struct_obj);
                        HANDLE_OP_END();
                    }
                    case WASM_OP_ARRAY_NEW:
                    case WASM_OP_ARRAY_NEW_DEFAULT:
                    case WASM_OP_ARRAY_NEW_FIXED:
                    {
                        WASMModule *wasm_module = module->module;
                        WASMArrayType *array_type;
                        WASMRttType *rtt_type;
                        WASMValue array_elem = { 0 };
                        uint32 array_len, i;

                        type_idx = read_uint32(frame_ip);
                        array_type =
                            (WASMArrayType *)wasm_module->types[type_idx];

                        if (!(rtt_type = wasm_rtt_type_new(
                                  (WASMType *)array_type, type_idx,
                                  wasm_module->rtt_types,
                                  wasm_module->type_count,
                                  &wasm_module->rtt_type_lock))) {
                            wasm_set_exception(module,
                                               WASM_EXCE_CREATE_RTT_TYPE);
                            goto got_exception;
                        }

                        if (opcode != WASM_OP_ARRAY_NEW_FIXED)
                            array_len = POP_I32();
                        else
                            array_len = read_uint32(frame_ip);

                        if (opcode == WASM_OP_ARRAY_NEW) {
                            POP_GC_VALUE(array_type->elem_type, array_elem);
                        }

                        SYNC_ALL_TO_FRAME();
                        array_obj = wasm_array_obj_new(
                            exec_env, rtt_type, array_len,
                            opcode == WASM_OP_ARRAY_NEW ? &array_elem : NULL);
                        if (!array_obj) {
                            wasm_set_exception(module, WASM_EXCE_CREATE_ARRAY);
                            goto got_exception;
                        }

                        if (opcode == WASM_OP_ARRAY_NEW_FIXED) {
                            uint32 elem_size =
                                wasm_array_obj_elem_size(array_obj);
                            uint8 *elem_addr =
                                array_obj->elem_data
                                + (array_len
                                   << wasm_array_obj_elem_size_log(array_obj));

                            /* the operands are read from the last one */
                            for (i = 0; i < array_len; i++) {
                                elem_addr -= elem_size;
                                wasm_gc_field_store(elem_addr, elem_size,
                                                    frame_lp + GET_OFFSET());
                            }
                        }

                        PUSH_REF(array_obj);
                        HANDLE_OP_END();
                    }
                    case WASM_OP_ARRAY_NEW_DATA:
                    {
                        WASMModule *wasm_module = module->module;
                        WASMArrayType *array_type;
                        WASMRttType *rtt_type;
                        uint8 *array_elem_base, *data_seg_data;
                        uint32 array_len, data_seg_idx, data_seg_offset;
                        uint32 data_seg_len, elem_size;
                        uint64 total_size;

                        type_idx = read_uint32(frame_ip);
                        data_seg_idx = read_uint32(frame_ip);
                        wasm_get_data_seg_view(module, data_seg_idx,
                                               &data_seg_data, &data_seg_len);

                        array_type =
                            (WASMArrayType *)wasm_module->types[type_idx];

                        if (!(rtt_type = wasm_rtt_type_new(
                                  (WASMType *)array_type, type_idx,
                                  wasm_module->rtt_types,
                                  wasm_module->type_count,
                                  &wasm_module->rtt_type_lock))) {
                            wasm_set_exception(module,
                                               WASM_EXCE_CREATE_RTT_TYPE);
                            goto got_exception;
                        }

                        array_len = POP_I32();
                        data_seg_offset = POP_I32();

                        elem_size = wasm_value_type_size(array_type->elem_type);

                        total_size = (uint64)elem_size * array_len;
                        /* The bound is offset + size <= length: an offset
                           equal to the length is in range as long as nothing
                           is read there, which is what array.new_data of
                           length 0 -- and of an empty segment -- does */
                        if ((uint64)data_seg_offset + total_size
                            > (uint64)data_seg_len) {
                            wasm_set_exception(module,
                                               WASM_EXCE_MEMORY_OUT_OF_BOUNDS);
                            goto got_exception;
                        }

                        SYNC_ALL_TO_FRAME();
                        array_obj = wasm_array_obj_new(exec_env, rtt_type,
                                                       array_len, NULL);
                        if (!array_obj) {
                            wasm_set_exception(module, WASM_EXCE_CREATE_ARRAY);
                            goto got_exception;
                        }

                        array_elem_base =
                            (uint8 *)wasm_array_obj_first_elem_addr(array_obj);
                        bh_memcpy_s(array_elem_base, (uint32)total_size,
                                    data_seg_data + data_seg_offset,
                                    (uint32)total_size);

                        PUSH_REF(array_obj);
                        HANDLE_OP_END();
                    }
                    case WASM_OP_ARRAY_NEW_ELEM:
                    {
                        WASMModule *wasm_module = module->module;
                        WASMArrayType *array_type;
                        WASMRttType *rtt_type;
                        WASMObjectRef *elem_seg_refs;
                        uint32 array_len, elem_seg_idx, elem_seg_offset;
                        uint32 elem_seg_len;

                        type_idx = read_uint32(frame_ip);
                        elem_seg_idx = read_uint32(frame_ip);
                        wasm_get_elem_seg_view(module, elem_seg_idx,
                                               &elem_seg_refs, &elem_seg_len);

                        array_type =
                            (WASMArrayType *)wasm_module->types[type_idx];

                        if (!(rtt_type = wasm_rtt_type_new(
                                  (WASMType *)array_type, type_idx,
                                  wasm_module->rtt_types,
                                  wasm_module->type_count,
                                  &wasm_module->rtt_type_lock))) {
                            wasm_set_exception(module,
                                               WASM_EXCE_CREATE_RTT_TYPE);
                            goto got_exception;
                        }

                        array_len = POP_I32();
                        elem_seg_offset = POP_I32();

                        if (offset_len_out_of_bounds(elem_seg_offset, array_len,
                                                     elem_seg_len)) {
                            wasm_set_exception(module,
                                               WASM_EXCE_TABLE_OUT_OF_BOUNDS);
                            goto got_exception;
                        }

                        SYNC_ALL_TO_FRAME();
                        array_obj = wasm_array_obj_new(exec_env, rtt_type,
                                                       array_len, NULL);
                        if (!array_obj) {
                            wasm_set_exception(module, WASM_EXCE_CREATE_ARRAY);
                            goto got_exception;
                        }

                        wasm_array_obj_set_refs(array_obj, 0,
                                                elem_seg_refs + elem_seg_offset,
                                                array_len);

                        PUSH_REF(array_obj);
                        HANDLE_OP_END();
                    }
                    case WASM_OP_ARRAY_GET:
                    case WASM_OP_ARRAY_GET_S:
                    case WASM_OP_ARRAY_GET_U:
                    {
                        uint32 elem_idx;
                        uint8 *elem_addr;

                        elem_idx = POP_I32();
                        POP_ARRAY_ELEM_ADDR(elem_idx);
                        /* a reference is as large as an i32 or an i64 */
                        wasm_gc_field_load(elem_addr,
                                           wasm_array_obj_elem_size(array_obj),
                                           opcode == WASM_OP_ARRAY_GET_S,
                                           frame_lp + GET_OFFSET());
                        HANDLE_OP_END();
                    }
                    case WASM_OP_ARRAY_SET:
                    {
                        uint32 *value, elem_idx;
                        uint8 *elem_addr;

                        value = frame_lp + GET_OFFSET();
                        elem_idx = POP_I32();
                        POP_ARRAY_ELEM_ADDR(elem_idx);
                        wasm_gc_field_store(elem_addr,
                                            wasm_array_obj_elem_size(array_obj),
                                            value);
                        HANDLE_OP_END();
                    }
                    case WASM_OP_ARRAY_FILL:
                    {
                        WASMArrayType *array_type;
                        WASMValue fill_value = { 0 };
                        uint32 start_offset, len;

                        type_idx = read_uint32(frame_ip);

                        array_type =
                            (WASMArrayType *)module->module->types[type_idx];

                        len = POP_I32();
                        POP_GC_VALUE(array_type->elem_type, fill_value);
                        start_offset = POP_I32();
                        array_obj = POP_REF();

                        if (!array_obj) {
                            wasm_set_exception(module, WASM_EXCE_NULL_ARRAY);
                            goto got_exception;
                        }

                        /* the bounds are checked even when nothing is
                           filled: an offset past the end of the array is out
                           of bounds whatever the length is */
                        if (offset_len_out_of_bounds(
                                start_offset, len,
                                wasm_array_obj_length(array_obj))) {
                            wasm_set_exception(module,
                                               WASM_EXCE_ARRAY_OUT_OF_BOUNDS);
                            goto got_exception;
                        }

                        if (len > 0)
                            wasm_array_obj_fill(array_obj, start_offset, len,
                                                &fill_value);

                        HANDLE_OP_END();
                    }
                    case WASM_OP_ARRAY_COPY:
                    {
                        uint32 dst_offset, src_offset, len, src_type_index;
                        WASMArrayObjectRef src_obj, dst_obj;

                        type_idx = read_uint32(frame_ip);
                        src_type_index = read_uint32(frame_ip);

                        len = POP_I32();
                        src_offset = POP_I32();
                        src_obj = POP_REF();
                        dst_offset = POP_I32();
                        dst_obj = POP_REF();

                        if (!src_obj || !dst_obj) {
                            wasm_set_exception(module, WASM_EXCE_NULL_ARRAY);
                            goto got_exception;
                        }

                        /* the bounds are checked even when nothing is
                           copied: an offset past the end of either array is
                           out of bounds whatever the length is */
                        if (offset_len_out_of_bounds(
                                dst_offset, len, wasm_array_obj_length(dst_obj))
                            || offset_len_out_of_bounds(
                                src_offset, len,
                                wasm_array_obj_length(src_obj))) {
                            wasm_set_exception(module,
                                               WASM_EXCE_ARRAY_OUT_OF_BOUNDS);
                            goto got_exception;
                        }

                        if (len > 0)
                            wasm_array_obj_copy(dst_obj, dst_offset, src_obj,
                                                src_offset, len);

                        (void)src_type_index;
                        HANDLE_OP_END();
                    }

                    case WASM_OP_ARRAY_INIT_DATA:
                    {
                        WASMArrayType *array_type;
                        uint32 data_seg_idx, data_seg_offset, array_offset, len;

                        type_idx = read_uint32(frame_ip);
                        data_seg_idx = read_uint32(frame_ip);
                        array_type =
                            (WASMArrayType *)module->module->types[type_idx];

                        len = POP_I32();
                        data_seg_offset = POP_I32();
                        array_offset = POP_I32();
                        array_obj = POP_REF();

                        if (!wasm_array_init_data(
                                module, data_seg_idx, array_offset,
                                data_seg_offset, array_obj,
                                wasm_value_type_size(array_type->elem_type),
                                len))
                            goto got_exception;

                        HANDLE_OP_END();
                    }
                    case WASM_OP_ARRAY_INIT_ELEM:
                    {
                        uint32 elem_seg_idx, elem_seg_offset, array_offset, len;

                        type_idx = read_uint32(frame_ip);
                        elem_seg_idx = read_uint32(frame_ip);

                        len = POP_I32();
                        elem_seg_offset = POP_I32();
                        array_offset = POP_I32();
                        array_obj = POP_REF();

                        if (!wasm_array_init_elem(module, elem_seg_idx,
                                                  array_offset, elem_seg_offset,
                                                  array_obj, len))
                            goto got_exception;

                        HANDLE_OP_END();
                    }
                    case WASM_OP_REF_I31:
                    {
                        uint32 i31_val;

                        i31_val = POP_I32();
                        i31_obj = wasm_i31_obj_new(i31_val);
                        PUSH_REF(i31_obj);
                        HANDLE_OP_END();
                    }
                    case WASM_OP_I31_GET_S:
                    case WASM_OP_I31_GET_U:
                    {
                        uint32 i31_val;

                        i31_obj = (WASMI31ObjectRef)POP_REF();
                        if (!i31_obj) {
                            wasm_set_exception(module, WASM_EXCE_NULL_I31);
                            goto got_exception;
                        }
                        i31_val = (uint32)(((uintptr_t)i31_obj) >> 1);
                        if (opcode == WASM_OP_I31_GET_S
                            && (i31_val & 0x40000000) /* bit 30 is 1 */)
                            /* set bit 31 to 1 */
                            i31_val |= 0x80000000;
                        PUSH_I32(i31_val);
                        HANDLE_OP_END();
                    }

                    case WASM_OP_REF_TEST:
                    case WASM_OP_REF_CAST:
                    case WASM_OP_REF_TEST_NULLABLE:
                    case WASM_OP_REF_CAST_NULLABLE:
                    {
                        int32 heap_type;

                        heap_type = (int32)read_uint32(frame_ip);

                        gc_obj = POP_REF();
                        if (!gc_obj) {
                            if (opcode == WASM_OP_REF_TEST
                                || opcode == WASM_OP_REF_TEST_NULLABLE) {
                                if (opcode == WASM_OP_REF_TEST)
                                    PUSH_I32(0);
                                else
                                    PUSH_I32(1);
                            }
                            else if (opcode == WASM_OP_REF_CAST) {
                                wasm_set_exception(module,
                                                   WASM_EXCE_CAST_FAILURE);
                                goto got_exception;
                            }
                            else {
                                PUSH_REF(gc_obj);
                            }
                        }
                        else {
                            bool castable = false;

                            if (heap_type >= 0) {
                                WASMModule *wasm_module = module->module;
                                castable = wasm_obj_is_instance_of(
                                    gc_obj, (uint32)heap_type,
                                    wasm_module->types,
                                    wasm_module->type_count);
                            }
                            else {
                                castable =
                                    wasm_obj_is_type_of(gc_obj, heap_type);
                            }

                            if (opcode == WASM_OP_REF_TEST
                                || opcode == WASM_OP_REF_TEST_NULLABLE) {
                                if (castable)
                                    PUSH_I32(1);
                                else
                                    PUSH_I32(0);
                            }
                            else if (!castable) {
                                wasm_set_exception(module,
                                                   WASM_EXCE_CAST_FAILURE);
                                goto got_exception;
                            }
                            else {
                                PUSH_REF(gc_obj);
                            }
                        }
                        HANDLE_OP_END();
                    }

                    case WASM_OP_BR_ON_CAST:
                    case WASM_OP_BR_ON_CAST_FAIL:
                    {
                        int32 heap_type_dst;
                        uint8 null_passes;
                        int16 opnd_off;
                        uint16 opnd_off_br;

                        CHECK_SUSPEND_FLAGS();
                        heap_type_dst = (int32)read_uint32(frame_ip);
                        READ_BYTE(null_passes);

                        opnd_off = GET_OFFSET();
                        opnd_off_br = GET_OFFSET();
                        gc_obj = GET_REF_FROM_ADDR(frame_lp + opnd_off);
                        PUT_REF_TO_ADDR(frame_lp + opnd_off_br, gc_obj);

                        if (!gc_obj) {
                            if ((null_passes != 0)
                                == (opcode == WASM_OP_BR_ON_CAST)) {
                                goto recover_br_info;
                            }
                        }
                        else {
                            bool castable = false;

                            if (heap_type_dst >= 0) {
                                WASMModule *wasm_module = module->module;
                                castable = wasm_obj_is_instance_of(
                                    gc_obj, (uint32)heap_type_dst,
                                    wasm_module->types,
                                    wasm_module->type_count);
                            }
                            else {
                                castable =
                                    wasm_obj_is_type_of(gc_obj, heap_type_dst);
                            }

                            if ((castable && (opcode == WASM_OP_BR_ON_CAST))
                                || (!castable
                                    && (opcode == WASM_OP_BR_ON_CAST_FAIL))) {
                                goto recover_br_info;
                            }
                        }
                        SKIP_BR_INFO();

                        (void)heap_type_dst;
                        HANDLE_OP_END();
                    }

                    case WASM_OP_ANY_CONVERT_EXTERN:
                    {
                        externref_obj = POP_REF();
                        if (externref_obj == NULL_REF)
                            PUSH_REF(NULL_REF);
                        else {
                            gc_obj = wasm_externref_obj_to_internal_obj(
                                externref_obj);
                            PUSH_REF(gc_obj);
                        }
                        HANDLE_OP_END();
                    }
                    case WASM_OP_EXTERN_CONVERT_ANY:
                    {
                        gc_obj = POP_REF();
                        if (gc_obj == NULL_REF)
                            PUSH_REF(NULL_REF);
                        else {
                            SYNC_ALL_TO_FRAME();
                            if (!(externref_obj =
                                      wasm_internal_obj_to_externref_obj(
                                          exec_env, gc_obj))) {
                                wasm_set_exception(module,
                                                   WASM_EXCE_CREATE_EXTERNREF);
                                goto got_exception;
                            }
                            PUSH_REF(externref_obj);
                        }
                        HANDLE_OP_END();
                    }

#if WASM_ENABLE_STRINGREF != 0
                    case WASM_OP_STRING_NEW_UTF8:
                    case WASM_OP_STRING_NEW_WTF16:
                    case WASM_OP_STRING_NEW_LOSSY_UTF8:
                    case WASM_OP_STRING_NEW_WTF8:
                    {
                        uint32 mem_idx, addr, bytes_length;
                        uint8 *str_addr;
                        EncodingFlag flag = WTF8;

                        mem_idx = (uint32)read_uint32(frame_ip);
                        bytes_length = POP_I32();
                        addr = POP_I32();

                        if (opcode == WASM_OP_STRING_NEW_WTF16) {
                            flag = WTF16;
                        }
                        else if (opcode == WASM_OP_STRING_NEW_UTF8) {
                            flag = UTF8;
                        }
                        else if (opcode == WASM_OP_STRING_NEW_LOSSY_UTF8) {
                            flag = LOSSY_UTF8;
                        }
                        else if (opcode == WASM_OP_STRING_NEW_WTF8) {
                            flag = WTF8;
                        }

                        if (!wasm_string_memory_range(
                                module, mem_idx, addr, bytes_length,
                                flag == WTF16 ? 2 : 1, &str_addr))
                            goto got_exception;

                        str_obj = wasm_string_new_with_encoding(
                            str_addr, bytes_length, flag);
                        if (!str_obj) {
                            wasm_set_exception(module, WASM_EXCE_CREATE_STRING);
                            goto got_exception;
                        }

                        SYNC_ALL_TO_FRAME();
                        stringref_obj =
                            wasm_stringref_obj_new(exec_env, str_obj);
                        if (!stringref_obj) {
                            wasm_set_exception(module,
                                               WASM_EXCE_CREATE_STRINGREF);
                            goto got_exception;
                        }

                        PUSH_REF(stringref_obj);

                        HANDLE_OP_END();
                    }
                    case WASM_OP_STRING_CONST:
                    {
                        WASMModule *wasm_module = module->module;
                        uint32 contents;

                        contents = (uint32)read_uint32(frame_ip);

                        str_obj = wasm_string_new_const(
                            (const char *)
                                wasm_module->string_literal_ptrs[contents],
                            wasm_module->string_literal_lengths[contents]);
                        if (!str_obj) {
                            wasm_set_exception(module, WASM_EXCE_CREATE_STRING);
                            goto got_exception;
                        }

                        SYNC_ALL_TO_FRAME();
                        stringref_obj =
                            wasm_stringref_obj_new(exec_env, str_obj);
                        if (!stringref_obj) {
                            wasm_set_exception(module,
                                               WASM_EXCE_CREATE_STRINGREF);
                            goto got_exception;
                        }

                        PUSH_REF(stringref_obj);
                        HANDLE_OP_END();
                    }
                    case WASM_OP_STRING_MEASURE_UTF8:
                    case WASM_OP_STRING_MEASURE_WTF8:
                    case WASM_OP_STRING_MEASURE_WTF16:
                    {
                        int32 target_bytes_length;
                        EncodingFlag flag = WTF8;

                        POP_STRING_REF(stringref_obj);

                        if (opcode == WASM_OP_STRING_MEASURE_WTF16) {
                            flag = WTF16;
                        }
                        else if (opcode == WASM_OP_STRING_MEASURE_UTF8) {
                            flag = UTF8;
                        }
                        else if (opcode == WASM_OP_STRING_MEASURE_WTF8) {
                            flag = LOSSY_UTF8;
                        }
                        target_bytes_length = wasm_string_measure(
                            (WASMString)wasm_stringref_obj_get_value(
                                stringref_obj),
                            flag);

                        PUSH_I32(target_bytes_length);
                        HANDLE_OP_END();
                    }
                    case WASM_OP_STRING_ENCODE_UTF8:
                    case WASM_OP_STRING_ENCODE_WTF16:
                    case WASM_OP_STRING_ENCODE_LOSSY_UTF8:
                    case WASM_OP_STRING_ENCODE_WTF8:
                    {
                        uint32 mem_idx, addr;
                        int32 measured, target_bytes_length;
                        uint8 *str_addr;
                        EncodingFlag flag = WTF8;

                        mem_idx = (uint32)read_uint32(frame_ip);
                        addr = POP_I32();
                        POP_STRING_REF(stringref_obj);

                        str_obj = (WASMString)wasm_stringref_obj_get_value(
                            stringref_obj);

                        if (opcode == WASM_OP_STRING_ENCODE_WTF16) {
                            flag = WTF16;
                        }
                        else if (opcode == WASM_OP_STRING_ENCODE_UTF8) {
                            flag = UTF8;
                        }
                        else if (opcode == WASM_OP_STRING_ENCODE_LOSSY_UTF8) {
                            flag = LOSSY_UTF8;
                        }

                        /* the code units it writes, 2 bytes each in WTF16 */
                        measured = wasm_string_measure(str_obj, flag);
                        if (measured < 0) {
                            wasm_set_exception(module,
                                               WASM_EXCE_ISOLATED_SURROGATE);
                            goto got_exception;
                        }
                        if (!wasm_string_memory_range(
                                module, mem_idx, addr, (uint32)measured,
                                flag == WTF16 ? 2 : 1, &str_addr))
                            goto got_exception;

                        target_bytes_length = wasm_string_encode(
                            str_obj, 0, (uint32)measured, str_addr, NULL, flag);
                        if (target_bytes_length < 0) {
                            wasm_set_exception(
                                module, WASM_EXCE_STRINGREF_ENCODE_FAILED);
                            goto got_exception;
                        }

                        PUSH_I32(target_bytes_length);
                        HANDLE_OP_END();
                    }
                    case WASM_OP_STRING_CONCAT:
                    {
                        WASMStringrefObjectRef stringref_obj1, stringref_obj2;

                        POP_STRING_REF(stringref_obj2);
                        POP_STRING_REF(stringref_obj1);

                        str_obj = wasm_string_concat(
                            (WASMString)wasm_stringref_obj_get_value(
                                stringref_obj1),
                            (WASMString)wasm_stringref_obj_get_value(
                                stringref_obj2));
                        if (!str_obj) {
                            wasm_set_exception(module, WASM_EXCE_CREATE_STRING);
                            goto got_exception;
                        }

                        SYNC_ALL_TO_FRAME();
                        stringref_obj =
                            wasm_stringref_obj_new(exec_env, str_obj);
                        if (!stringref_obj) {
                            wasm_set_exception(module,
                                               WASM_EXCE_CREATE_STRINGREF);
                            goto got_exception;
                        }

                        PUSH_REF(stringref_obj);
                        HANDLE_OP_END();
                    }
                    case WASM_OP_STRING_EQ:
                    {
                        WASMStringrefObjectRef stringref_obj1, stringref_obj2;
                        int32 is_eq;

                        stringref_obj2 = POP_REF();
                        stringref_obj1 = POP_REF();

                        /* two null strings are equal, and a null one is
                           equal to no string */
                        if (!stringref_obj1 || !stringref_obj2)
                            is_eq = stringref_obj1 == stringref_obj2;
                        else
                            is_eq = wasm_string_eq(
                                (WASMString)wasm_stringref_obj_get_value(
                                    stringref_obj1),
                                (WASMString)wasm_stringref_obj_get_value(
                                    stringref_obj2));

                        PUSH_I32(is_eq);
                        HANDLE_OP_END();
                    }
                    case WASM_OP_STRING_IS_USV_SEQUENCE:
                    {
                        int32 is_usv_sequence;

                        POP_STRING_REF(stringref_obj);

                        is_usv_sequence = wasm_string_is_usv_sequence(
                            (WASMString)wasm_stringref_obj_get_value(
                                stringref_obj));

                        PUSH_I32(is_usv_sequence);
                        HANDLE_OP_END();
                    }
                    case WASM_OP_STRING_AS_WTF8:
                    {
                        POP_STRING_REF(stringref_obj);

                        str_obj = wasm_string_create_view(
                            (WASMString)wasm_stringref_obj_get_value(
                                stringref_obj),
                            STRING_VIEW_WTF8);
                        if (!str_obj) {
                            wasm_set_exception(module, WASM_EXCE_CREATE_STRING);
                            goto got_exception;
                        }

                        SYNC_ALL_TO_FRAME();
                        stringview_wtf8_obj =
                            wasm_stringview_wtf8_obj_new(exec_env, str_obj);
                        if (!stringview_wtf8_obj) {
                            wasm_set_exception(
                                module, WASM_EXCE_CREATE_STRINGVIEW_WTF8);
                            goto got_exception;
                        }

                        PUSH_REF(stringview_wtf8_obj);
                        HANDLE_OP_END();
                    }
                    case WASM_OP_STRINGVIEW_WTF8_ADVANCE:
                    {
                        uint32 next_pos, bytes, pos;

                        bytes = POP_I32();
                        pos = POP_I32();
                        POP_STRING_REF(stringview_wtf8_obj);

                        next_pos = wasm_string_view_wtf8_advance(
                            (WASMString)wasm_stringview_wtf8_obj_get_value(
                                stringview_wtf8_obj),
                            pos, bytes);

                        PUSH_I32(next_pos);
                        HANDLE_OP_END();
                    }
                    case WASM_OP_STRINGVIEW_WTF8_ENCODE_UTF8:
                    case WASM_OP_STRINGVIEW_WTF8_ENCODE_LOSSY_UTF8:
                    case WASM_OP_STRINGVIEW_WTF8_ENCODE_WTF8:
                    {
                        uint32 mem_idx, addr, pos, bytes, next_pos, view_length;
                        uint8 *str_addr;
                        int32 bytes_written;
                        EncodingFlag flag = WTF8;

                        if (opcode == WASM_OP_STRINGVIEW_WTF8_ENCODE_UTF8) {
                            flag = UTF8;
                        }
                        else if (opcode
                                 == WASM_OP_STRINGVIEW_WTF8_ENCODE_LOSSY_UTF8) {
                            flag = LOSSY_UTF8;
                        }
                        else if (opcode
                                 == WASM_OP_STRINGVIEW_WTF8_ENCODE_WTF8) {
                            flag = WTF8;
                        }

                        mem_idx = (uint32)read_uint32(frame_ip);
                        bytes = POP_I32();
                        pos = POP_I32();
                        addr = POP_I32();
                        POP_STRING_REF(stringview_wtf8_obj);
                        str_obj =
                            (WASMString)wasm_stringview_wtf8_obj_get_value(
                                stringview_wtf8_obj);

                        /* it writes no more than the bytes of the view from
                           pos, which is clamped to its end */
                        view_length =
                            wasm_string_view_length(str_obj, STRING_VIEW_WTF8);
                        if (pos > view_length)
                            pos = view_length;
                        if (bytes > view_length - pos)
                            bytes = view_length - pos;
                        if (!wasm_string_memory_range(module, mem_idx, addr,
                                                      bytes, 1, &str_addr))
                            goto got_exception;

                        bytes_written = wasm_string_encode(
                            str_obj, pos, bytes, str_addr, &next_pos, flag);

                        if (bytes_written < 0) {
                            if (bytes_written == Isolated_Surrogate) {
                                wasm_set_exception(
                                    module, WASM_EXCE_ISOLATED_SURROGATE);
                            }
                            else {
                                wasm_set_exception(module,
                                                   WASM_EXCE_ENCODE_FAILED);
                            }

                            goto got_exception;
                        }

                        PUSH_I32(next_pos);
                        PUSH_I32(bytes_written);
                        HANDLE_OP_END();
                    }
                    case WASM_OP_STRINGVIEW_WTF8_SLICE:
                    {
                        uint32 start, end;

                        end = POP_I32();
                        start = POP_I32();
                        POP_STRING_REF(stringview_wtf8_obj);

                        str_obj = wasm_string_view_slice(
                            (WASMString)wasm_stringview_wtf8_obj_get_value(
                                stringview_wtf8_obj),
                            start, end, STRING_VIEW_WTF8);
                        if (!str_obj) {
                            wasm_set_exception(module, WASM_EXCE_CREATE_STRING);
                            goto got_exception;
                        }

                        SYNC_ALL_TO_FRAME();
                        stringref_obj =
                            wasm_stringref_obj_new(exec_env, str_obj);
                        if (!stringref_obj) {
                            wasm_set_exception(module,
                                               WASM_EXCE_CREATE_STRINGREF);
                            goto got_exception;
                        }

                        PUSH_REF(stringref_obj);
                        HANDLE_OP_END();
                    }
                    case WASM_OP_STRING_AS_WTF16:
                    {
                        POP_STRING_REF(stringref_obj);

                        str_obj = wasm_string_create_view(
                            (WASMString)wasm_stringref_obj_get_value(
                                stringref_obj),
                            STRING_VIEW_WTF16);
                        if (!str_obj) {
                            wasm_set_exception(module, WASM_EXCE_CREATE_STRING);
                            goto got_exception;
                        }

                        SYNC_ALL_TO_FRAME();
                        stringview_wtf16_obj =
                            wasm_stringview_wtf16_obj_new(exec_env, str_obj);
                        if (!stringview_wtf16_obj) {
                            wasm_set_exception(
                                module, WASM_EXCE_CREATE_STRINGVIEW_WTF16);
                            goto got_exception;
                        }

                        PUSH_REF(stringview_wtf16_obj);
                        HANDLE_OP_END();
                    }
                    case WASM_OP_STRINGVIEW_WTF16_LENGTH:
                    {
                        int32 code_units_length;

                        POP_STRING_REF(stringview_wtf16_obj);

                        code_units_length = wasm_string_wtf16_get_length(
                            (WASMString)wasm_stringview_wtf16_obj_get_value(
                                stringview_wtf16_obj));

                        PUSH_I32(code_units_length);
                        HANDLE_OP_END();
                    }
                    case WASM_OP_STRINGVIEW_WTF16_GET_CODEUNIT:
                    {
                        int32 pos;
                        uint32 code_unit;

                        pos = POP_I32();
                        POP_STRING_REF(stringview_wtf16_obj);

                        str_obj =
                            (WASMString)wasm_stringview_wtf16_obj_get_value(
                                stringview_wtf16_obj);
                        if ((uint32)pos
                            >= (uint32)wasm_string_wtf16_get_length(str_obj)) {
                            wasm_set_exception(module,
                                               WASM_EXCE_STRING_OUT_OF_BOUNDS);
                            goto got_exception;
                        }
                        /* a code unit of 16 bits, not an int16 */
                        code_unit = (uint16)wasm_string_get_wtf16_codeunit(
                            str_obj, pos);

                        PUSH_I32(code_unit);
                        HANDLE_OP_END();
                    }
                    case WASM_OP_STRINGVIEW_WTF16_ENCODE:
                    {
                        uint32 mem_idx, addr, pos, len, view_length;
                        uint8 *str_addr;
                        int32 written_code_units = 0;

                        mem_idx = (uint32)read_uint32(frame_ip);
                        len = POP_I32();
                        pos = POP_I32();
                        addr = POP_I32();
                        POP_STRING_REF(stringview_wtf16_obj);
                        str_obj =
                            (WASMString)wasm_stringview_wtf16_obj_get_value(
                                stringview_wtf16_obj);

                        /* it writes no more than the code units of the view
                           from pos, which is clamped to its end */
                        view_length =
                            wasm_string_view_length(str_obj, STRING_VIEW_WTF16);
                        if (pos > view_length)
                            pos = view_length;
                        if (len > view_length - pos)
                            len = view_length - pos;
                        if (!wasm_string_memory_range(module, mem_idx, addr,
                                                      len, 2, &str_addr))
                            goto got_exception;

                        written_code_units = wasm_string_encode(
                            str_obj, pos, len, str_addr, NULL, WTF16);
                        if (written_code_units < 0) {
                            wasm_set_exception(module, WASM_EXCE_ENCODE_FAILED);
                            goto got_exception;
                        }

                        PUSH_I32(written_code_units);
                        HANDLE_OP_END();
                    }
                    case WASM_OP_STRINGVIEW_WTF16_SLICE:
                    {
                        uint32 start, end;

                        end = POP_I32();
                        start = POP_I32();
                        POP_STRING_REF(stringview_wtf16_obj);

                        str_obj = wasm_string_view_slice(
                            (WASMString)wasm_stringview_wtf16_obj_get_value(
                                stringview_wtf16_obj),
                            start, end, STRING_VIEW_WTF16);
                        if (!str_obj) {
                            wasm_set_exception(module, WASM_EXCE_CREATE_STRING);
                            goto got_exception;
                        }

                        SYNC_ALL_TO_FRAME();
                        stringref_obj =
                            wasm_stringref_obj_new(exec_env, str_obj);
                        if (!stringref_obj) {
                            wasm_set_exception(module,
                                               WASM_EXCE_CREATE_STRINGREF);
                            goto got_exception;
                        }

                        PUSH_REF(stringref_obj);
                        HANDLE_OP_END();
                    }
                    case WASM_OP_STRING_AS_ITER:
                    {
                        POP_STRING_REF(stringref_obj);

                        str_obj = wasm_string_create_view(
                            (WASMString)wasm_stringref_obj_get_value(
                                stringref_obj),
                            STRING_VIEW_ITER);

                        if (!str_obj) {
                            wasm_set_exception(module, WASM_EXCE_CREATE_STRING);
                            goto got_exception;
                        }

                        SYNC_ALL_TO_FRAME();
                        stringview_iter_obj =
                            wasm_stringview_iter_obj_new(exec_env, str_obj, 0);
                        if (!stringview_iter_obj) {
                            wasm_set_exception(
                                module, WASM_EXCE_CREATE_STRINGVIEW_ITER);
                            goto got_exception;
                        }

                        PUSH_REF(stringview_iter_obj);
                        HANDLE_OP_END();
                    }
                    case WASM_OP_STRINGVIEW_ITER_NEXT:
                    {
                        uint32 code_point;

                        POP_STRING_REF(stringview_iter_obj);

                        code_point =
                            wasm_string_view_iter_next(stringview_iter_obj);
                        PUSH_I32(code_point);
                        HANDLE_OP_END();
                    }
                    case WASM_OP_STRINGVIEW_ITER_ADVANCE:
                    case WASM_OP_STRINGVIEW_ITER_REWIND:
                    {
                        uint32 code_points_count, code_points_consumed = 0,
                                                  cur_pos, next_pos = 0;

                        code_points_count = POP_I32();
                        POP_STRING_REF(stringview_iter_obj);

                        str_obj =
                            (WASMString)wasm_stringview_iter_obj_get_value(
                                stringview_iter_obj);
                        cur_pos = wasm_stringview_iter_obj_get_pos(
                            stringview_iter_obj);

                        if (opcode == WASM_OP_STRINGVIEW_ITER_ADVANCE) {
                            next_pos = wasm_string_advance(
                                str_obj, cur_pos, code_points_count,
                                &code_points_consumed);
                        }
                        else if (opcode == WASM_OP_STRINGVIEW_ITER_REWIND) {
                            next_pos = wasm_string_rewind(
                                str_obj, cur_pos, code_points_count,
                                &code_points_consumed);
                        }

                        wasm_stringview_iter_obj_update_pos(stringview_iter_obj,
                                                            next_pos);

                        PUSH_I32(code_points_consumed);
                        HANDLE_OP_END();
                    }
                    case WASM_OP_STRINGVIEW_ITER_SLICE:
                    {
                        uint32 code_points_count, cur_pos;

                        code_points_count = POP_I32();
                        POP_STRING_REF(stringview_iter_obj);

                        cur_pos = wasm_stringview_iter_obj_get_pos(
                            stringview_iter_obj);

                        str_obj = wasm_string_view_iter_slice(
                            (WASMString)wasm_stringview_iter_obj_get_value(
                                stringview_iter_obj),
                            cur_pos, code_points_count);
                        if (!str_obj) {
                            wasm_set_exception(module, WASM_EXCE_CREATE_STRING);
                            goto got_exception;
                        }

                        SYNC_ALL_TO_FRAME();
                        stringref_obj =
                            wasm_stringref_obj_new(exec_env, str_obj);
                        if (!stringref_obj) {
                            wasm_set_exception(module,
                                               WASM_EXCE_CREATE_STRINGREF);
                            goto got_exception;
                        }

                        PUSH_REF(stringref_obj);
                        HANDLE_OP_END();
                    }
                    case WASM_OP_STRING_NEW_UTF8_ARRAY:
                    case WASM_OP_STRING_NEW_WTF16_ARRAY:
                    case WASM_OP_STRING_NEW_LOSSY_UTF8_ARRAY:
                    case WASM_OP_STRING_NEW_WTF8_ARRAY:
                    {
                        uint32 start, end, array_len;
                        EncodingFlag flag = WTF8;
                        WASMArrayType *array_type;
                        void *arr_start_addr;

                        end = POP_I32();
                        start = POP_I32();
                        GET_ARRAY_OPERAND(POP_REF());

                        array_type = (WASMArrayType *)wasm_obj_get_defined_type(
                            (WASMObjectRef)array_obj);
                        arr_start_addr =
                            wasm_array_obj_elem_addr(array_obj, start);
                        array_len = wasm_array_obj_length(array_obj);

                        if (start > end || end > array_len) {
                            wasm_set_exception(module,
                                               WASM_EXCE_ARRAY_OUT_OF_BOUNDS);
                            goto got_exception;
                        }

                        if (opcode == WASM_OP_STRING_NEW_WTF16_ARRAY) {
                            if (array_type->elem_type != VALUE_TYPE_I16) {
                                wasm_set_exception(
                                    module, WASM_EXCE_ARRAY_TYPE_MISMATCH);
                                goto got_exception;
                            }
                            flag = WTF16;
                        }
                        else {
                            if (array_type->elem_type != VALUE_TYPE_I8) {
                                wasm_set_exception(
                                    module, WASM_EXCE_ARRAY_TYPE_MISMATCH);
                                goto got_exception;
                            }
                            if (opcode == WASM_OP_STRING_NEW_UTF8_ARRAY) {
                                flag = UTF8;
                            }
                            else if (opcode == WASM_OP_STRING_NEW_WTF8_ARRAY) {
                                flag = WTF8;
                            }
                            else if (opcode
                                     == WASM_OP_STRING_NEW_LOSSY_UTF8_ARRAY) {
                                flag = LOSSY_UTF8;
                            }
                        }

                        str_obj = wasm_string_new_with_encoding(
                            arr_start_addr, (end - start), flag);
                        if (!str_obj) {
                            wasm_set_exception(module, WASM_EXCE_CREATE_STRING);
                            goto got_exception;
                        }

                        SYNC_ALL_TO_FRAME();
                        stringref_obj =
                            wasm_stringref_obj_new(exec_env, str_obj);
                        if (!stringref_obj) {
                            wasm_set_exception(module,
                                               WASM_EXCE_CREATE_STRINGREF);
                            goto got_exception;
                        }

                        PUSH_REF(stringref_obj);
                        HANDLE_OP_END();
                    }
                    case WASM_OP_STRING_ENCODE_UTF8_ARRAY:
                    case WASM_OP_STRING_ENCODE_WTF16_ARRAY:
                    case WASM_OP_STRING_ENCODE_LOSSY_UTF8_ARRAY:
                    case WASM_OP_STRING_ENCODE_WTF8_ARRAY:
                    {
                        uint32 start, array_len;
                        int32 measured, bytes_written;
                        EncodingFlag flag = WTF8;
                        WASMArrayType *array_type;
                        void *arr_start_addr;

                        start = POP_I32();
                        GET_ARRAY_OPERAND(POP_REF());
                        POP_STRING_REF(stringref_obj);

                        str_obj = (WASMString)wasm_stringref_obj_get_value(
                            stringref_obj);

                        array_type = (WASMArrayType *)wasm_obj_get_defined_type(
                            (WASMObjectRef)array_obj);
                        arr_start_addr =
                            wasm_array_obj_elem_addr(array_obj, start);
                        array_len = wasm_array_obj_length(array_obj);

                        if (start > array_len) {
                            wasm_set_exception(module,
                                               WASM_EXCE_ARRAY_OUT_OF_BOUNDS);
                            goto got_exception;
                        }

                        if (opcode == WASM_OP_STRING_ENCODE_WTF16_ARRAY) {
                            if (array_type->elem_type != VALUE_TYPE_I16) {
                                wasm_set_exception(
                                    module, WASM_EXCE_ARRAY_TYPE_MISMATCH);
                                goto got_exception;
                            }
                            flag = WTF16;
                        }
                        else {
                            if (array_type->elem_type != VALUE_TYPE_I8) {
                                wasm_set_exception(
                                    module, WASM_EXCE_ARRAY_TYPE_MISMATCH);
                                goto got_exception;
                            }
                            if (opcode == WASM_OP_STRING_ENCODE_UTF8_ARRAY) {
                                flag = UTF8;
                            }
                            else if (opcode
                                     == WASM_OP_STRING_ENCODE_WTF8_ARRAY) {
                                flag = WTF8;
                            }
                            else if (
                                opcode
                                == WASM_OP_STRING_ENCODE_LOSSY_UTF8_ARRAY) {
                                flag = LOSSY_UTF8;
                            }
                        }

                        /* the code units it writes, one element each */
                        measured = wasm_string_measure(str_obj, flag);
                        if (measured < 0) {
                            wasm_set_exception(module,
                                               WASM_EXCE_ISOLATED_SURROGATE);
                            goto got_exception;
                        }
                        count = (uint32)measured;
                        if (count > array_len - start) {
                            wasm_set_exception(module,
                                               WASM_EXCE_ARRAY_OUT_OF_BOUNDS);
                            goto got_exception;
                        }

                        bytes_written = wasm_string_encode(
                            str_obj, 0, count, arr_start_addr, NULL, flag);

                        if (bytes_written < 0) {
                            if (bytes_written == Isolated_Surrogate) {
                                wasm_set_exception(
                                    module, WASM_EXCE_ISOLATED_SURROGATE);
                            }
                            else if (bytes_written == Insufficient_Space) {
                                wasm_set_exception(module,
                                                   WASM_EXCE_ARRAY_TOO_SMALL);
                            }
                            else {
                                wasm_set_exception(module,
                                                   WASM_EXCE_ENCODE_FAILED);
                            }

                            goto got_exception;
                        }

                        PUSH_I32(bytes_written);
                        HANDLE_OP_END();
                    }
#endif /* end of WASM_ENABLE_STRINGREF != 0 */

                    default:
                    {
                        wasm_set_exception(module,
                                           WASM_EXCE_UNSUPPORTED_OPCODE);
                        goto got_exception;
                    }
                }
            }
#endif /* end of WASM_ENABLE_GC != 0 */

            /* variable instructions */
            HANDLE_OP(WASM_OP_GET_GLOBAL)
            {
                global_idx = read_uint32(frame_ip);
                bh_assert(global_idx < module->e->global_count);
                global = globals + global_idx;
                global_addr = global->data;
                addr_ret = GET_OFFSET();
                /* clang-format off */
#if WASM_ENABLE_GC == 0
                frame_lp[addr_ret] = *(uint32 *)global_addr;
#else
                if (!wasm_is_type_reftype(global->type))
                    frame_lp[addr_ret] = *(uint32 *)global_addr;
                else {
                    PUT_REF_TO_ADDR(frame_lp + addr_ret,
                                    GET_REF_FROM_ADDR((uint32 *)global_addr));
                }
#endif
                /* clang-format on */
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_GET_GLOBAL_64)
            {
                global_idx = read_uint32(frame_ip);
                bh_assert(global_idx < module->e->global_count);
                global = globals + global_idx;
                global_addr = global->data;
                addr_ret = GET_OFFSET();
                PUT_I64_TO_ADDR(frame_lp + addr_ret,
                                GET_I64_FROM_ADDR((uint32 *)global_addr));
                HANDLE_OP_END();
            }
#if WASM_ENABLE_SIMDE != 0
            HANDLE_OP(WASM_OP_GET_GLOBAL_V128)
            {
                global_idx = read_uint32(frame_ip);
                bh_assert(global_idx < module->e->global_count);
                global = globals + global_idx;
                global_addr = global->data;
                addr_ret = GET_OFFSET();
                PUT_V128_TO_ADDR(frame_lp + addr_ret,
                                 GET_V128_FROM_ADDR((uint32 *)global_addr));
                HANDLE_OP_END();
            }
#endif
            HANDLE_OP(WASM_OP_SET_GLOBAL)
            {
                global_idx = read_uint32(frame_ip);
                bh_assert(global_idx < module->e->global_count);
                global = globals + global_idx;
                global_addr = global->data;
                addr1 = GET_OFFSET();
                /* clang-format off */
#if WASM_ENABLE_GC == 0
                *(int32 *)global_addr = frame_lp[addr1];
#else
                if (!wasm_is_type_reftype(global->type))
                    *(int32 *)global_addr = frame_lp[addr1];
                else {
                    PUT_REF_TO_ADDR((uint32 *)global_addr,
                                    GET_REF_FROM_ADDR(frame_lp + addr1));
                }
#endif
                /* clang-format on */
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_SET_GLOBAL_AUX_STACK)
            {
                uint64 aux_stack_top;

                global_idx = read_uint32(frame_ip);
                bh_assert(global_idx < module->e->global_count);
                global = globals + global_idx;
                global_addr = global->data;
                /* TODO: Memory64 the data type depends on mem idx type */
                aux_stack_top = (uint64)frame_lp[GET_OFFSET()];
                if (aux_stack_top <= (uint64)exec_env->aux_stack_boundary) {
                    wasm_set_exception(module, WASM_EXCE_AUX_STACK_OVERFLOW);
                    goto got_exception;
                }
                if (aux_stack_top > (uint64)exec_env->aux_stack_bottom) {
                    wasm_set_exception(module, WASM_EXCE_AUX_STACK_UNDERFLOW);
                    goto got_exception;
                }
                *(int32 *)global_addr = (uint32)aux_stack_top;
#if WASM_ENABLE_MEMORY_PROFILING != 0
                if (module->module->aux_stack_top_global_index != (uint32)-1) {
                    uint32 aux_stack_used =
                        (uint32)(module->module->aux_stack_bottom
                                 - *(uint32 *)global_addr);
                    if (aux_stack_used > module->e->max_aux_stack_used)
                        module->e->max_aux_stack_used = aux_stack_used;
                }
#endif
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_SET_GLOBAL_64)
            {
                global_idx = read_uint32(frame_ip);
                bh_assert(global_idx < module->e->global_count);
                global = globals + global_idx;
                global_addr = global->data;
                addr1 = GET_OFFSET();
                PUT_I64_TO_ADDR((uint32 *)global_addr,
                                GET_I64_FROM_ADDR(frame_lp + addr1));
                HANDLE_OP_END();
            }
#if WASM_ENABLE_SIMDE != 0
            HANDLE_OP(WASM_OP_SET_GLOBAL_V128)
            {
                global_idx = read_uint32(frame_ip);
                bh_assert(global_idx < module->e->global_count);
                global = globals + global_idx;
                global_addr = global->data;
                addr1 = GET_OFFSET();
                PUT_V128_TO_ADDR((uint32 *)global_addr,
                                 GET_V128_FROM_ADDR(frame_lp + addr1));
                HANDLE_OP_END();
            }
#endif

            /* memory load instructions */
/* A load into op_type: where its offset and its result are, and the address */
#define DEF_LOAD_FROM(opcode, offset_pos, result_pos, address, op_type, bytes, \
                      value)                                                   \
    HANDLE_OP(opcode)                                                          \
    {                                                                          \
        uint32 offset = LOAD_U32_WITH_2U16S(frame_ip + offset_pos);            \
        uint32 addr = address;                                                 \
        CHECK_MEMORY_OVERFLOW(bytes);                                          \
        SET_RESULT(op_type, result_pos, value);                                \
        frame_ip += result_pos + 2;                                            \
        HANDLE_OP_END_ACC();                                                   \
    }

#define DEF_LOAD(name, op_type, bytes, value)                                 \
    DEF_LOAD_FROM(WASM_OP_##name, 0, 6, GET_OPERAND(uint32, I32, 4), op_type, \
                  bytes, value)                                               \
    WITH_ACC(DEF_LOAD_FROM(EXT_OP_ACC_##name, 0, 6, (uint32)acc, op_type,     \
                           bytes, value))

/* The operands of the i32.add, the offset of the load, and its result */
#define DEF_ADD_AND_LOAD(name, op_type, bytes, value)                          \
    DEF_LOAD_FROM(EXT_OP_ADD_AND_LOAD_##name, 4, 8,                            \
                  GET_OPERAND(uint32, I32, 2) + GET_OPERAND(uint32, I32, 0),   \
                  op_type, bytes, value)                                       \
    WITH_ACC(DEF_LOAD_FROM(EXT_OP_ACC_ADD_AND_LOAD_##name, 4, 8,               \
                           (uint32)acc + GET_OPERAND(uint32, I32, 0), op_type, \
                           bytes, value))

            DEF_LOAD(I32_LOAD, I32, 4, LOAD_I32(maddr))
            DEF_LOAD(I64_LOAD, I64, 8, LOAD_I64(maddr))
            DEF_LOAD(F32_LOAD, MOVED_F32, 4, LOAD_MOVED_F32(maddr))
            DEF_LOAD(F64_LOAD, MOVED_F64, 8, LOAD_MOVED_F64(maddr))
            DEF_LOAD(I32_LOAD8_S, I32, 1, sign_ext_8_32(*(int8 *)maddr))
            DEF_LOAD(I32_LOAD8_U, I32, 1, *(uint8 *)maddr)
            DEF_LOAD(I32_LOAD16_S, I32, 2, sign_ext_16_32(LOAD_I16(maddr)))
            DEF_LOAD(I32_LOAD16_U, I32, 2, LOAD_U16(maddr))
#if WASM_HAS_WIDE_OPCODES != 0
            DEF_ADD_AND_LOAD(I32, I32, 4, LOAD_I32(maddr))
            DEF_ADD_AND_LOAD(I64, I64, 8, LOAD_I64(maddr))
            DEF_ADD_AND_LOAD(F32, MOVED_F32, 4, LOAD_MOVED_F32(maddr))
            DEF_ADD_AND_LOAD(F64, MOVED_F64, 8, LOAD_MOVED_F64(maddr))
            DEF_ADD_AND_LOAD(S8, I32, 1, sign_ext_8_32(*(int8 *)maddr))
            DEF_ADD_AND_LOAD(U8, I32, 1, *(uint8 *)maddr)
            DEF_ADD_AND_LOAD(S16, I32, 2, sign_ext_16_32(LOAD_I16(maddr)))
            DEF_ADD_AND_LOAD(U16, I32, 2, LOAD_U16(maddr))
#endif

            HANDLE_OP(WASM_OP_I64_LOAD8_S)
            {
                uint32 offset, addr;
                offset = read_uint32(frame_ip);
                addr = GET_OPERAND(uint32, I32, 0);
                frame_ip += 2;
                addr_ret = GET_OFFSET();
                CHECK_MEMORY_OVERFLOW(1);
                PUT_I64_TO_ADDR(frame_lp + addr_ret,
                                sign_ext_8_64(*(int8 *)maddr));
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_I64_LOAD8_U)
            {
                uint32 offset, addr;
                offset = read_uint32(frame_ip);
                addr = GET_OPERAND(uint32, I32, 0);
                frame_ip += 2;
                addr_ret = GET_OFFSET();
                CHECK_MEMORY_OVERFLOW(1);
                PUT_I64_TO_ADDR(frame_lp + addr_ret, (uint64)(*(uint8 *)maddr));
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_I64_LOAD16_S)
            {
                uint32 offset, addr;
                offset = read_uint32(frame_ip);
                addr = GET_OPERAND(uint32, I32, 0);
                frame_ip += 2;
                addr_ret = GET_OFFSET();
                CHECK_MEMORY_OVERFLOW(2);
                PUT_I64_TO_ADDR(frame_lp + addr_ret,
                                sign_ext_16_64(LOAD_I16(maddr)));
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_I64_LOAD16_U)
            {
                uint32 offset, addr;
                offset = read_uint32(frame_ip);
                addr = GET_OPERAND(uint32, I32, 0);
                frame_ip += 2;
                addr_ret = GET_OFFSET();
                CHECK_MEMORY_OVERFLOW(2);
                PUT_I64_TO_ADDR(frame_lp + addr_ret, (uint64)(LOAD_U16(maddr)));
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_I64_LOAD32_S)
            {
                uint32 offset, addr;
                offset = read_uint32(frame_ip);
                addr = GET_OPERAND(uint32, I32, 0);
                frame_ip += 2;
                addr_ret = GET_OFFSET();
                CHECK_MEMORY_OVERFLOW(4);
                PUT_I64_TO_ADDR(frame_lp + addr_ret,
                                sign_ext_32_64(LOAD_I32(maddr)));
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_I64_LOAD32_U)
            {
                uint32 offset, addr;
                offset = read_uint32(frame_ip);
                addr = GET_OPERAND(uint32, I32, 0);
                frame_ip += 2;
                addr_ret = GET_OFFSET();
                CHECK_MEMORY_OVERFLOW(4);
                PUT_I64_TO_ADDR(frame_lp + addr_ret, (uint64)(LOAD_U32(maddr)));
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_I32_STORE)
            HANDLE_OP(WASM_OP_F32_STORE)
            {
                uint32 offset, addr;
                uint32 sval;
                offset = read_uint32(frame_ip);
                sval = GET_OPERAND(uint32, I32, 0);
                addr = GET_OPERAND(uint32, I32, 2);
                frame_ip += 4;
                CHECK_MEMORY_OVERFLOW(4);
                STORE_U32(maddr, sval);
                HANDLE_OP_END();
            }
/* A store whose value is in acc, or in acc_f32 or acc_f64 */
#define DEF_ACC_STORE(name, bytes, store)              \
    HANDLE_OP(EXT_OP_ACC_##name)                       \
    {                                                  \
        uint32 offset = LOAD_U32_WITH_2U16S(frame_ip); \
        uint32 addr = GET_OPERAND(uint32, I32, 6);     \
        CHECK_MEMORY_OVERFLOW(bytes);                  \
        store;                                         \
        frame_ip += 8;                                 \
        HANDLE_OP_END();                               \
    }
            WITH_ACC(DEF_ACC_STORE(I32_STORE, 4, STORE_U32(maddr, (uint32)acc)))
            WITH_ACC(DEF_ACC_STORE(F32_STORE, 4, *(float32 *)maddr = acc_f32))
            WITH_ACC(DEF_ACC_STORE(F64_STORE, 8, *(float64 *)maddr = acc_f64))

            HANDLE_OP(WASM_OP_I32_STORE8)
            {
                uint32 offset, addr;
                uint32 sval;
                offset = read_uint32(frame_ip);
                sval = GET_OPERAND(uint32, I32, 0);
                addr = GET_OPERAND(uint32, I32, 2);
                frame_ip += 4;
                CHECK_MEMORY_OVERFLOW(1);
                STORE_U8(maddr, (uint8_t)sval);
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_I32_STORE16)
            {
                uint32 offset, addr;
                uint32 sval;
                offset = read_uint32(frame_ip);
                sval = GET_OPERAND(uint32, I32, 0);
                addr = GET_OPERAND(uint32, I32, 2);
                frame_ip += 4;
                CHECK_MEMORY_OVERFLOW(2);
                STORE_U16(maddr, (uint16)sval);
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_I64_STORE)
            HANDLE_OP(WASM_OP_F64_STORE)
            {
                uint32 offset, addr;
                uint64 sval;
                offset = read_uint32(frame_ip);
                sval = GET_OPERAND(uint64, I64, 0);
                addr = GET_OPERAND(uint32, I32, 2);
                frame_ip += 4;
                CHECK_MEMORY_OVERFLOW(8);
                STORE_I64(maddr, sval);
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_I64_STORE8)
            {
                uint32 offset, addr;
                uint64 sval;
                offset = read_uint32(frame_ip);
                sval = GET_OPERAND(uint64, I64, 0);
                addr = GET_OPERAND(uint32, I32, 2);
                frame_ip += 4;
                CHECK_MEMORY_OVERFLOW(1);
                *(uint8 *)maddr = (uint8)sval;
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_I64_STORE16)
            {
                uint32 offset, addr;
                uint64 sval;
                offset = read_uint32(frame_ip);
                sval = GET_OPERAND(uint64, I64, 0);
                addr = GET_OPERAND(uint32, I32, 2);
                frame_ip += 4;
                CHECK_MEMORY_OVERFLOW(2);
                STORE_U16(maddr, (uint16)sval);
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_I64_STORE32)
            {
                uint32 offset, addr;
                uint64 sval;
                offset = read_uint32(frame_ip);
                sval = GET_OPERAND(uint64, I64, 0);
                addr = GET_OPERAND(uint32, I32, 2);
                frame_ip += 4;
                CHECK_MEMORY_OVERFLOW(4);
                STORE_U32(maddr, (uint32)sval);
                HANDLE_OP_END();
            }

            /* memory size and memory grow instructions */
            HANDLE_OP(WASM_OP_MEMORY_SIZE)
            {
                uint32 reserved;
                addr_ret = GET_OFFSET();
                frame_lp[addr_ret] = memory->cur_page_count;
                (void)reserved;
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_MEMORY_GROW)
            {
#if WASM_ENABLE_MULTI_MEMORY != 0
                uint32 grow_memidx = read_uint32(frame_ip);
                WASMMemoryInstance *grown = module->memories[grow_memidx];
#else
        uint32 grow_memidx = 0;
        WASMMemoryInstance *grown = memory;
#endif
                uint32 delta, prev_page_count;

                addr1 = GET_OFFSET();
                addr_ret = GET_OFFSET();
                delta = (uint32)frame_lp[addr1];

                if (!wasm_enlarge_memory_with_idx(module, exec_env, delta,
                                                  grow_memidx,
                                                  &prev_page_count)) {
                    /* failed to memory.grow, return -1 */
                    frame_lp[addr_ret] = -1;
                }
                else {
                    /* success, return previous page count */
                    frame_lp[addr_ret] = prev_page_count;
                    /* update memory size, no need to update memory ptr as
                       it isn't changed in wasm_enlarge_memory */
                    if (grown == memory)
                        UPDATE_LINEAR_MEM_SIZE();
                }

                HANDLE_OP_END();
            }

#if WASM_ENABLE_MULTI_MEMORY != 0
            HANDLE_OP(EXT_OP_SET_MEMORY)
            {
                memory = module->memories[read_uint32(frame_ip)];
                UPDATE_LINEAR_MEM_SIZE();
#if WASM_ENABLE_INSTRUCTION_METERING != 0
                /* not a wasm instruction: give back what its dispatch took */
                if (instructions_left >= 0)
                    instructions_left++;
#endif
                HANDLE_OP_END();
            }
#endif

#if WASM_ENABLE_GC != 0
/* struct.get and struct.set of a kind of field: the offset, then the
   operands, the value first for a set. These handlers, and those of arrays
   and casts, move frame_ip once, at the end: where the next instruction is
   depends on every move. */
#define GET_STRUCT_FIELD_ADDR(obj)                                        \
    do {                                                                  \
        struct_obj = (WASMStructObjectRef)(obj);                          \
        if (!struct_obj) {                                                \
            wasm_set_exception(module, WASM_EXCE_NULL_STRUCT);            \
            goto got_exception;                                           \
        }                                                                 \
        field_addr = (uint8 *)struct_obj + LOAD_U32_WITH_2U16S(frame_ip); \
    } while (0)

#define DEF_STRUCT_GET_OF(opcode, obj, op_type, field) \
    HANDLE_OP(opcode)                                  \
    {                                                  \
        GET_STRUCT_FIELD_ADDR(obj);                    \
        SET_RESULT(op_type, 6, field);                 \
        frame_ip += 8;                                 \
        HANDLE_OP_END_ACC();                           \
    }
#define DEF_STRUCT_GET(kind, op_type, field)                                 \
    DEF_STRUCT_GET_OF(EXT_OP_STRUCT_GET_##kind, GET_OPERAND(void *, REF, 4), \
                      op_type, field)                                        \
    WITH_ACC(                                                                \
        DEF_STRUCT_GET_OF(EXT_OP_ACC_STRUCT_GET_##kind, acc, op_type, field))
#define DEF_STRUCT_SET(kind, store_field)                    \
    HANDLE_OP(EXT_OP_STRUCT_SET_##kind)                      \
    {                                                        \
        uint32 *value = frame_lp + *(int16 *)(frame_ip + 4); \
        GET_STRUCT_FIELD_ADDR(GET_OPERAND(void *, REF, 6));  \
        store_field;                                         \
        frame_ip += 8;                                       \
        HANDLE_OP_END();                                     \
    }

            DEF_STRUCT_GET(I32, I32, *(int32 *)field_addr)
            DEF_STRUCT_GET(I64, I64, GET_I64_FROM_ADDR((uint32 *)field_addr))
            DEF_STRUCT_GET(REF, REF, GET_REF_FROM_ADDR((uint32 *)field_addr))
#if WASM_HAS_WIDE_OPCODES != 0
            DEF_STRUCT_GET(F32, MOVED_F32, LOAD_MOVED_F32(field_addr))
            DEF_STRUCT_GET(F64, MOVED_F64, LOAD_MOVED_F64(field_addr))
#endif
            DEF_STRUCT_GET(S8, I32, *(int8 *)field_addr)
            DEF_STRUCT_GET(U8, I32, *(uint8 *)field_addr)
            DEF_STRUCT_GET(S16, I32, *(int16 *)field_addr)
            DEF_STRUCT_GET(U16, I32, *(uint16 *)field_addr)
            HANDLE_OP(EXT_OP_STRUCT_GET_V128)
            {
                GET_STRUCT_FIELD_ADDR(GET_OPERAND(void *, REF, 4));
                bh_memcpy_s(frame_lp + *(int16 *)(frame_ip + 6), sizeof(V128),
                            field_addr, sizeof(V128));
                frame_ip += 8;
                HANDLE_OP_END();
            }
            DEF_STRUCT_SET(I32, *(uint32 *)field_addr = *value)
            DEF_STRUCT_SET(I64, PUT_I64_TO_ADDR((uint32 *)field_addr,
                                                GET_I64_FROM_ADDR(value)))
            DEF_STRUCT_SET(REF, PUT_REF_TO_ADDR((uint32 *)field_addr,
                                                GET_REF_FROM_ADDR(value)))
            DEF_STRUCT_SET(I8, *(uint8 *)field_addr = (uint8)*value)
            DEF_STRUCT_SET(I16, *(uint16 *)field_addr = (uint16)*value)
            DEF_STRUCT_SET(V128, bh_memcpy_s(field_addr, sizeof(V128), value,
                                             sizeof(V128)))
#define DEF_ARRAY_LEN(opcode, obj)                                        \
    HANDLE_OP(opcode)                                                     \
    {                                                                     \
        GET_ARRAY_OPERAND(obj);                                           \
        SET_RESULT(I32, 2, array_obj->length >> WASM_ARRAY_LENGTH_SHIFT); \
        frame_ip += 4;                                                    \
        HANDLE_OP_END_ACC();                                              \
    }

            DEF_ARRAY_LEN(EXT_OP_ARRAY_LEN, GET_OPERAND(void *, REF, 0))
            WITH_ACC(DEF_ARRAY_LEN(EXT_OP_ACC_ARRAY_LEN, acc))
#endif

#if WASM_HAS_WIDE_OPCODES != 0 && WASM_ENABLE_GC != 0
/* The element that the operands at off, its index and the array, give. Its
   size is known, so it isn't read from the array. */
#define GET_ARRAY_ELEM(type, elem, off, idx)            \
    do {                                                \
        uint32 elem_idx = idx;                          \
        array_obj = GET_OPERAND(void *, REF, off + 2);  \
        CHECK_ARRAY_ELEM(elem_idx);                     \
        elem = (type *)array_obj->elem_data + elem_idx; \
    } while (0)

#define DEF_ARRAY_GET_OF(opcode, idx, type, op_type, value) \
    HANDLE_OP(opcode)                                       \
    {                                                       \
        type *elem;                                         \
        GET_ARRAY_ELEM(type, elem, 0, idx);                 \
        SET_RESULT(op_type, 4, value);                      \
        frame_ip += 6;                                      \
        HANDLE_OP_END_ACC();                                \
    }
#define DEF_ARRAY_GET(kind, type, op_type, value)                             \
    DEF_ARRAY_GET_OF(EXT_OP_ARRAY_GET_##kind, GET_OPERAND(uint32, I32, 0),    \
                     type, op_type, value)                                    \
    WITH_ACC(DEF_ARRAY_GET_OF(EXT_OP_ACC_ARRAY_GET_##kind, (uint32)acc, type, \
                              op_type, value))

#define DEF_ARRAY_SET(kind, type, set)                              \
    HANDLE_OP(EXT_OP_ARRAY_SET_##kind)                              \
    {                                                               \
        uint32 *value = frame_lp + *(int16 *)frame_ip;              \
        type *elem;                                                 \
        GET_ARRAY_ELEM(type, elem, 2, GET_OPERAND(uint32, I32, 2)); \
        set;                                                        \
        frame_ip += 6;                                              \
        HANDLE_OP_END();                                            \
    }

#define TEST_OPERANDS_SIZE (sizeof(void *) + 2 * sizeof(int16))

#define DEF_REF_TEST(opcode, null_passes)                               \
    HANDLE_OP(opcode)                                                   \
    {                                                                   \
        WASMType *type = (WASMType *)LOAD_PTR(frame_ip);                \
        gc_obj = GET_OPERAND(void *, REF, sizeof(void *));              \
        SET_OPERAND(I32, sizeof(void *) + 2,                            \
                    gc_obj ? wasm_obj_is_instance_of_type(gc_obj, type) \
                           : (null_passes));                            \
        frame_ip += TEST_OPERANDS_SIZE;                                 \
        HANDLE_OP_END();                                                \
    }

#define DEF_REF_CAST(opcode, obj, null_passes)                   \
    HANDLE_OP(opcode)                                            \
    {                                                            \
        WASMType *type = (WASMType *)LOAD_PTR(frame_ip);         \
        gc_obj = (WASMObjectRef)(obj);                           \
        if (gc_obj ? !wasm_obj_is_instance_of_type(gc_obj, type) \
                   : !(null_passes)) {                           \
            wasm_set_exception(module, WASM_EXCE_CAST_FAILURE);  \
            goto got_exception;                                  \
        }                                                        \
        SET_RESULT(REF, sizeof(void *) + 2, gc_obj);             \
        frame_ip += TEST_OPERANDS_SIZE;                          \
        HANDLE_OP_END_ACC();                                     \
    }

#define DEF_REF_CAST_I31(opcode, obj)                           \
    HANDLE_OP(opcode)                                           \
    {                                                           \
        gc_obj = (WASMObjectRef)(obj);                          \
        if (!((uintptr_t)gc_obj & 1)) {                         \
            wasm_set_exception(module, WASM_EXCE_CAST_FAILURE); \
            goto got_exception;                                 \
        }                                                       \
        SET_RESULT(REF, 2, gc_obj);                             \
        frame_ip += 4;                                          \
        HANDLE_OP_END_ACC();                                    \
    }

/* The type, whether null is of it, where the operand is and where the branch
   and the code after it read it, then the branch */
#define DEF_BR_ON_CAST(opcode, on_cast)                          \
    HANDLE_OP(opcode)                                            \
    {                                                            \
        WASMType *type;                                          \
        uint8 null_passes;                                       \
        CHECK_SUSPEND_FLAGS();                                   \
        type = (WASMType *)LOAD_PTR(frame_ip);                   \
        frame_ip += sizeof(void *);                              \
        READ_BYTE(null_passes);                                  \
        gc_obj = POP_REF();                                      \
        PUSH_REF(gc_obj);                                        \
        if ((gc_obj ? wasm_obj_is_instance_of_type(gc_obj, type) \
                    : null_passes != 0)                          \
            == (on_cast))                                        \
            goto recover_br_info;                                \
        SKIP_BR_INFO();                                          \
        HANDLE_OP_END();                                         \
    }

/* An i31 is the upper 31 bits of the low half of its reference */
#define DEF_I31_GET(opcode, obj, type)                      \
    HANDLE_OP(opcode)                                       \
    {                                                       \
        gc_obj = (WASMObjectRef)(obj);                      \
        if (!gc_obj) {                                      \
            wasm_set_exception(module, WASM_EXCE_NULL_I31); \
            goto got_exception;                             \
        }                                                   \
        SET_RESULT(I32, 2, (type)(uintptr_t)gc_obj >> 1);   \
        frame_ip += 4;                                      \
        HANDLE_OP_END_ACC();                                \
    }

            DEF_ARRAY_GET(S8, int8, I32, (int32)*elem)
            DEF_ARRAY_GET(U8, uint8, I32, (int32)*elem)
            DEF_ARRAY_GET(S16, int16, I32, (int32)*elem)
            DEF_ARRAY_GET(U16, uint16, I32, (int32)*elem)
            DEF_ARRAY_GET(I32, int32, I32, *elem)
            DEF_ARRAY_GET(I64, int64, I64, GET_I64_FROM_ADDR((uint32 *)elem))
            DEF_ARRAY_GET(F32, float32, MOVED_F32, LOAD_MOVED_F32(elem))
            DEF_ARRAY_GET(F64, float64, MOVED_F64, LOAD_MOVED_F64(elem))
            DEF_ARRAY_SET(I8, uint8, *elem = (uint8)*value)
            DEF_ARRAY_SET(I16, uint16, *elem = (uint16)*value)
            DEF_ARRAY_SET(I32, uint32, *elem = *value)
            DEF_ARRAY_SET(
                I64, int64,
                PUT_I64_TO_ADDR((uint32 *)elem, GET_I64_FROM_ADDR(value)))

            /* the rtt type, then the operands, the last field first */
            HANDLE_OP(EXT_OP_STRUCT_NEW)
            {
                WASMRttType *rtt_type = (WASMRttType *)LOAD_PTR(frame_ip);
                WASMStructType *struct_type =
                    (WASMStructType *)rtt_type->defined_type;
                WASMStructFieldType *field =
                    struct_type->fields + struct_type->field_count;

                frame_ip += sizeof(void *);
                SYNC_ALL_TO_FRAME();
                struct_obj = wasm_struct_obj_new_raw(exec_env, rtt_type);
                if (!struct_obj) {
                    wasm_set_exception(module, WASM_EXCE_CREATE_STRUCT);
                    goto got_exception;
                }

                while (field-- > struct_type->fields) {
                    uint32 *value = frame_lp + GET_OFFSET();

                    wasm_gc_field_store((uint8 *)struct_obj
                                            + field->field_offset,
                                        field->field_size, value);
                }
                PUSH_REF(struct_obj);
                HANDLE_OP_END();
            }

            DEF_REF_TEST(EXT_OP_REF_TEST, false)
            DEF_REF_TEST(EXT_OP_REF_TEST_NULL, true)
            HANDLE_OP(EXT_OP_REF_TEST_I31)
            {
                gc_obj = POP_REF();
                /* null has the bit clear */
                PUSH_I32((int32)((uintptr_t)gc_obj & 1));
                HANDLE_OP_END();
            }
            DEF_REF_CAST(EXT_OP_REF_CAST,
                         GET_OPERAND(void *, REF, sizeof(void *)), false)
            DEF_REF_CAST(EXT_OP_REF_CAST_NULL,
                         GET_OPERAND(void *, REF, sizeof(void *)), true)
            DEF_REF_CAST_I31(EXT_OP_REF_CAST_I31, GET_OPERAND(void *, REF, 0))
#if WASM_HAS_ACC != 0
            DEF_REF_CAST(EXT_OP_ACC_REF_CAST, acc, false)
            DEF_REF_CAST(EXT_OP_ACC_REF_CAST_NULL, acc, true)
            DEF_REF_CAST_I31(EXT_OP_ACC_REF_CAST_I31, acc)
#endif
            DEF_BR_ON_CAST(EXT_OP_BR_ON_CAST, true)
            DEF_BR_ON_CAST(EXT_OP_BR_ON_CAST_FAIL, false)

            HANDLE_OP(EXT_OP_REF_I31)
            {
                uint32 i31_val = (uint32)POP_I32();
                PUSH_REF((uintptr_t)((i31_val << 1) | 1));
                HANDLE_OP_END();
            }
            DEF_I31_GET(EXT_OP_I31_GET_S, GET_OPERAND(void *, REF, 0), int32)
            WITH_ACC(DEF_I31_GET(EXT_OP_ACC_I31_GET_S, acc, int32))
            DEF_I31_GET(EXT_OP_I31_GET_U, GET_OPERAND(void *, REF, 0), uint32)
            WITH_ACC(DEF_I31_GET(EXT_OP_ACC_I31_GET_U, acc, uint32))
#endif

            /* constant instructions */
            HANDLE_OP(WASM_OP_F64_CONST)
            HANDLE_OP(WASM_OP_I64_CONST)
            {
                uint8 *orig_ip = frame_ip;

                frame_ip += sizeof(uint64);
                addr_ret = GET_OFFSET();

                bh_memcpy_s(frame_lp + addr_ret, sizeof(uint64), orig_ip,
                            sizeof(uint64));
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_F32_CONST)
            HANDLE_OP(WASM_OP_I32_CONST)
            {
                uint8 *orig_ip = frame_ip;

                frame_ip += sizeof(uint32);
                addr_ret = GET_OFFSET();

                bh_memcpy_s(frame_lp + addr_ret, sizeof(uint32), orig_ip,
                            sizeof(uint32));
                HANDLE_OP_END();
            }

            /* comparison instructions of i32 */
            HANDLE_OP(WASM_OP_I32_EQZ)
            {
                DEF_OP_EQZ(int32, I32);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_I32_EQ)
            {
                DEF_OP_CMP(uint32, I32, ==);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_I32_NE)
            {
                DEF_OP_CMP(uint32, I32, !=);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_I32_LT_S)
            {
                DEF_OP_CMP(int32, I32, <);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_I32_LT_U)
            {
                DEF_OP_CMP(uint32, I32, <);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_I32_GT_S)
            {
                DEF_OP_CMP(int32, I32, >);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_I32_GT_U)
            {
                DEF_OP_CMP(uint32, I32, >);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_I32_LE_S)
            {
                DEF_OP_CMP(int32, I32, <=);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_I32_LE_U)
            {
                DEF_OP_CMP(uint32, I32, <=);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_I32_GE_S)
            {
                DEF_OP_CMP(int32, I32, >=);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_I32_GE_U)
            {
                DEF_OP_CMP(uint32, I32, >=);
                HANDLE_OP_END_ACC();
            }

            /* comparison instructions of i64 */
            HANDLE_OP(WASM_OP_I64_EQZ)
            {
                DEF_OP_EQZ(int64, I64);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_I64_EQ)
            {
                DEF_OP_CMP(uint64, I64, ==);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_I64_NE)
            {
                DEF_OP_CMP(uint64, I64, !=);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_I64_LT_S)
            {
                DEF_OP_CMP(int64, I64, <);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_I64_LT_U)
            {
                DEF_OP_CMP(uint64, I64, <);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_I64_GT_S)
            {
                DEF_OP_CMP(int64, I64, >);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_I64_GT_U)
            {
                DEF_OP_CMP(uint64, I64, >);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_I64_LE_S)
            {
                DEF_OP_CMP(int64, I64, <=);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_I64_LE_U)
            {
                DEF_OP_CMP(uint64, I64, <=);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_I64_GE_S)
            {
                DEF_OP_CMP(int64, I64, >=);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_I64_GE_U)
            {
                DEF_OP_CMP(uint64, I64, >=);
                HANDLE_OP_END_ACC();
            }

            /* comparison instructions of f32 */
            HANDLE_OP(WASM_OP_F32_EQ)
            {
                DEF_OP_CMP(float32, F32, ==);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_F32_NE)
            {
                DEF_OP_CMP(float32, F32, !=);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_F32_LT)
            {
                DEF_OP_CMP(float32, F32, <);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_F32_GT)
            {
                DEF_OP_CMP(float32, F32, >);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_F32_LE)
            {
                DEF_OP_CMP(float32, F32, <=);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_F32_GE)
            {
                DEF_OP_CMP(float32, F32, >=);
                HANDLE_OP_END_ACC();
            }

            /* comparison instructions of f64 */
            HANDLE_OP(WASM_OP_F64_EQ)
            {
                DEF_OP_CMP(float64, F64, ==);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_F64_NE)
            {
                DEF_OP_CMP(float64, F64, !=);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_F64_LT)
            {
                DEF_OP_CMP(float64, F64, <);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_F64_GT)
            {
                DEF_OP_CMP(float64, F64, >);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_F64_LE)
            {
                DEF_OP_CMP(float64, F64, <=);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_F64_GE)
            {
                DEF_OP_CMP(float64, F64, >=);
                HANDLE_OP_END_ACC();
            }

            /* numeric instructions of i32 */
            HANDLE_OP(WASM_OP_I32_CLZ)
            {
                DEF_OP_BIT_COUNT(uint32, I32, clz32);
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_I32_CTZ)
            {
                DEF_OP_BIT_COUNT(uint32, I32, ctz32);
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_I32_POPCNT)
            {
                DEF_OP_BIT_COUNT(uint32, I32, popcount32);
                HANDLE_OP_END();
            }

            DEF_BINARY(I32, ADD, uint32, a + b)
            DEF_BINARY(I32, SUB, uint32, a - b)
            DEF_BINARY(I32, MUL, uint32, a * b)

            HANDLE_OP(WASM_OP_I32_DIV_S)
            {
                int32 a, b;

                b = frame_lp[GET_OFFSET()];
                a = frame_lp[GET_OFFSET()];
                addr_ret = GET_OFFSET();
                if (a == (int32)0x80000000 && b == -1) {
                    wasm_set_exception(module, WASM_EXCE_INTEGER_OVERFLOW);
                    goto got_exception;
                }
                if (b == 0) {
                    wasm_set_exception(module,
                                       WASM_EXCE_INTEGER_DIVIDE_BY_ZERO);
                    goto got_exception;
                }
                frame_lp[addr_ret] = (a / b);
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_I32_DIV_U)
            {
                uint32 a, b;

                addr1 = GET_OFFSET();
                addr2 = GET_OFFSET();
                addr_ret = GET_OFFSET();

                b = (uint32)frame_lp[addr1];
                a = (uint32)frame_lp[addr2];
                if (b == 0) {
                    wasm_set_exception(module,
                                       WASM_EXCE_INTEGER_DIVIDE_BY_ZERO);
                    goto got_exception;
                }
                frame_lp[addr_ret] = (a / b);
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_I32_REM_S)
            {
                int32 a, b;

                addr1 = GET_OFFSET();
                addr2 = GET_OFFSET();
                addr_ret = GET_OFFSET();

                b = frame_lp[addr1];
                a = frame_lp[addr2];
                if (a == (int32)0x80000000 && b == -1) {
                    frame_lp[addr_ret] = 0;
                    HANDLE_OP_END();
                }
                if (b == 0) {
                    wasm_set_exception(module,
                                       WASM_EXCE_INTEGER_DIVIDE_BY_ZERO);
                    goto got_exception;
                }
                frame_lp[addr_ret] = (a % b);
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_I32_REM_U)
            {
                uint32 a, b;

                addr1 = GET_OFFSET();
                addr2 = GET_OFFSET();
                addr_ret = GET_OFFSET();

                b = (uint32)frame_lp[addr1];
                a = (uint32)frame_lp[addr2];
                if (b == 0) {
                    wasm_set_exception(module,
                                       WASM_EXCE_INTEGER_DIVIDE_BY_ZERO);
                    goto got_exception;
                }
                frame_lp[addr_ret] = (a % b);
                HANDLE_OP_END();
            }

            DEF_BINARY(I32, AND, uint32, a & b)
            DEF_BINARY(I32, OR, uint32, a | b)
            DEF_BINARY(I32, XOR, uint32, a ^ b)
            DEF_BINARY(I32, SHL, uint32, a << (b & 31))
            DEF_BINARY(I32, SHR_S, int32, a >> (b & 31))
            DEF_BINARY(I32, SHR_U, uint32, a >> (b & 31))

            HANDLE_OP(WASM_OP_I32_ROTL)
            {
                uint32 a, b;

                b = (uint32)frame_lp[GET_OFFSET()];
                a = (uint32)frame_lp[GET_OFFSET()];
                frame_lp[GET_OFFSET()] = rotl32(a, b);
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_I32_ROTR)
            {
                uint32 a, b;

                b = (uint32)frame_lp[GET_OFFSET()];
                a = (uint32)frame_lp[GET_OFFSET()];
                frame_lp[GET_OFFSET()] = rotr32(a, b);
                HANDLE_OP_END();
            }

            /* numeric instructions of i64 */
            HANDLE_OP(WASM_OP_I64_CLZ)
            {
                DEF_OP_BIT_COUNT(uint64, I64, clz64);
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_I64_CTZ)
            {
                DEF_OP_BIT_COUNT(uint64, I64, ctz64);
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_I64_POPCNT)
            {
                DEF_OP_BIT_COUNT(uint64, I64, popcount64);
                HANDLE_OP_END();
            }

            DEF_BINARY(I64, ADD, uint64, a + b)
            DEF_BINARY(I64, SUB, uint64, a - b)
            DEF_BINARY(I64, MUL, uint64, a * b)

            HANDLE_OP(WASM_OP_I64_DIV_S)
            {
                int64 a, b;

                b = GET_I64_FROM_ADDR(frame_lp + GET_OFFSET());
                a = GET_I64_FROM_ADDR(frame_lp + GET_OFFSET());
                if (a == (int64)0x8000000000000000LL && b == -1) {
                    wasm_set_exception(module, WASM_EXCE_INTEGER_OVERFLOW);
                    goto got_exception;
                }
                if (b == 0) {
                    wasm_set_exception(module,
                                       WASM_EXCE_INTEGER_DIVIDE_BY_ZERO);
                    goto got_exception;
                }
                PUT_I64_TO_ADDR(frame_lp + GET_OFFSET(), a / b);
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_I64_DIV_U)
            {
                uint64 a, b;

                b = GET_I64_FROM_ADDR(frame_lp + GET_OFFSET());
                a = GET_I64_FROM_ADDR(frame_lp + GET_OFFSET());
                if (b == 0) {
                    wasm_set_exception(module,
                                       WASM_EXCE_INTEGER_DIVIDE_BY_ZERO);
                    goto got_exception;
                }
                PUT_I64_TO_ADDR(frame_lp + GET_OFFSET(), a / b);
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_I64_REM_S)
            {
                int64 a, b;

                b = GET_I64_FROM_ADDR(frame_lp + GET_OFFSET());
                a = GET_I64_FROM_ADDR(frame_lp + GET_OFFSET());
                if (a == (int64)0x8000000000000000LL && b == -1) {
                    PUT_I64_TO_ADDR(frame_lp + GET_OFFSET(), 0);
                    HANDLE_OP_END();
                }
                if (b == 0) {
                    wasm_set_exception(module,
                                       WASM_EXCE_INTEGER_DIVIDE_BY_ZERO);
                    goto got_exception;
                }
                PUT_I64_TO_ADDR(frame_lp + GET_OFFSET(), a % b);
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_I64_REM_U)
            {
                uint64 a, b;

                b = GET_I64_FROM_ADDR(frame_lp + GET_OFFSET());
                a = GET_I64_FROM_ADDR(frame_lp + GET_OFFSET());
                if (b == 0) {
                    wasm_set_exception(module,
                                       WASM_EXCE_INTEGER_DIVIDE_BY_ZERO);
                    goto got_exception;
                }
                PUT_I64_TO_ADDR(frame_lp + GET_OFFSET(), a % b);
                HANDLE_OP_END();
            }

            DEF_BINARY(I64, AND, uint64, a & b)
            DEF_BINARY(I64, OR, uint64, a | b)
            DEF_BINARY(I64, XOR, uint64, a ^ b)
            DEF_BINARY(I64, SHL, uint64, a << (b & 63))
            DEF_BINARY(I64, SHR_S, int64, a >> (b & 63))
            DEF_BINARY(I64, SHR_U, uint64, a >> (b & 63))

            HANDLE_OP(WASM_OP_I64_ROTL)
            {
                uint64 a, b;

                b = GET_I64_FROM_ADDR(frame_lp + GET_OFFSET());
                a = GET_I64_FROM_ADDR(frame_lp + GET_OFFSET());
                PUT_I64_TO_ADDR(frame_lp + GET_OFFSET(), rotl64(a, b));
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_I64_ROTR)
            {
                uint64 a, b;

                b = GET_I64_FROM_ADDR(frame_lp + GET_OFFSET());
                a = GET_I64_FROM_ADDR(frame_lp + GET_OFFSET());
                PUT_I64_TO_ADDR(frame_lp + GET_OFFSET(), rotr64(a, b));
                HANDLE_OP_END();
            }

            /* numeric instructions of f32 */
            HANDLE_OP(WASM_OP_F32_ABS)
            {
                DEF_OP_MATH(float32, F32, fabsf);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_F32_NEG)
            {
                uint32 u32 = frame_lp[GET_OFFSET()];
                uint32 sign_bit = u32 & ((uint32)1 << 31);
                addr_ret = GET_OFFSET();
                if (sign_bit)
                    frame_lp[addr_ret] = u32 & ~((uint32)1 << 31);
                else
                    frame_lp[addr_ret] = u32 | ((uint32)1 << 31);
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_F32_CEIL)
            {
                DEF_OP_ROUND(float32, F32, wasm_quiet_nan_f32, ceilf);
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_F32_FLOOR)
            {
                DEF_OP_ROUND(float32, F32, wasm_quiet_nan_f32, floorf);
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_F32_TRUNC)
            {
                DEF_OP_ROUND(float32, F32, wasm_quiet_nan_f32, truncf);
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_F32_NEAREST)
            {
                DEF_OP_ROUND(float32, F32, wasm_quiet_nan_f32, rintf);
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_F32_SQRT)
            {
                DEF_OP_MATH(float32, F32, sqrtf);
                HANDLE_OP_END_ACC();
            }

            DEF_FLOAT_BINARIES(F32, float32)

            HANDLE_OP(WASM_OP_F32_MIN)
            {
                float32 a, b;

                b = *(float32 *)(frame_lp + GET_OFFSET());
                a = *(float32 *)(frame_lp + GET_OFFSET());

                *(float32 *)(frame_lp + GET_OFFSET()) = f32_min(a, b);
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_F32_MAX)
            {
                float32 a, b;

                b = *(float32 *)(frame_lp + GET_OFFSET());
                a = *(float32 *)(frame_lp + GET_OFFSET());

                *(float32 *)(frame_lp + GET_OFFSET()) = f32_max(a, b);
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_F32_COPYSIGN)
            {
                float32 a, b;

                b = *(float32 *)(frame_lp + GET_OFFSET());
                a = *(float32 *)(frame_lp + GET_OFFSET());
                *(float32 *)(frame_lp + GET_OFFSET()) = local_copysignf(a, b);
                HANDLE_OP_END();
            }

            /* numeric instructions of f64 */
            HANDLE_OP(WASM_OP_F64_ABS)
            {
                DEF_OP_MATH(float64, F64, fabs);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_F64_NEG)
            {
                uint64 u64 = GET_I64_FROM_ADDR(frame_lp + GET_OFFSET());
                uint64 sign_bit = u64 & (((uint64)1) << 63);
                if (sign_bit)
                    PUT_I64_TO_ADDR(frame_lp + GET_OFFSET(),
                                    (u64 & ~(((uint64)1) << 63)));
                else
                    PUT_I64_TO_ADDR(frame_lp + GET_OFFSET(),
                                    (u64 | (((uint64)1) << 63)));
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_F64_CEIL)
            {
                DEF_OP_ROUND(float64, F64, wasm_quiet_nan_f64, ceil);
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_F64_FLOOR)
            {
                DEF_OP_ROUND(float64, F64, wasm_quiet_nan_f64, floor);
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_F64_TRUNC)
            {
                DEF_OP_ROUND(float64, F64, wasm_quiet_nan_f64, trunc);
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_F64_NEAREST)
            {
                DEF_OP_ROUND(float64, F64, wasm_quiet_nan_f64, rint);
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_F64_SQRT)
            {
                DEF_OP_MATH(float64, F64, sqrt);
                HANDLE_OP_END_ACC();
            }

            DEF_FLOAT_BINARIES(F64, float64)

            HANDLE_OP(WASM_OP_F64_MIN)
            {
                float64 a, b;

                b = POP_F64();
                a = POP_F64();

                PUSH_F64(f64_min(a, b));
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_F64_MAX)
            {
                float64 a, b;

                b = POP_F64();
                a = POP_F64();

                PUSH_F64(f64_max(a, b));
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_F64_COPYSIGN)
            {
                float64 a, b;

                b = POP_F64();
                a = POP_F64();
                PUSH_F64(local_copysign(a, b));
                HANDLE_OP_END();
            }

            /* conversions of i32 */
/* The conversion of an integer, a */
#define DEF_INT_CONVERT_OF(opcode, operand, dst_op_type, type, value) \
    HANDLE_OP(opcode)                                                 \
    {                                                                 \
        type a = (type)(operand);                                     \
        SET_RESULT(dst_op_type, 2, value);                            \
        frame_ip += 4;                                                \
        HANDLE_OP_END_ACC();                                          \
    }
#define DEF_INT_CONVERT(name, dst_op_type, type, src_op_type, value)      \
    DEF_INT_CONVERT_OF(WASM_OP_##name, GET_OPERAND(type, src_op_type, 0), \
                       dst_op_type, type, value)                          \
    WITH_ACC(                                                             \
        DEF_INT_CONVERT_OF(EXT_OP_ACC_##name, acc, dst_op_type, type, value))

            DEF_INT_CONVERT(I32_WRAP_I64, I32, int64, I64, a)

            HANDLE_OP(WASM_OP_I32_TRUNC_S_F32)
            {
                /* We don't use INT32_MIN/INT32_MAX/UINT32_MIN/UINT32_MAX,
                   since float/double values of ieee754 cannot precisely
                   represent all int32/uint32/int64/uint64 values, e.g.:
                   UINT32_MAX is 4294967295, but (float32)4294967295 is
                   4294967296.0f, but not 4294967295.0f. */
                DEF_OP_TRUNC_F32(-2147483904.0f, 2147483648.0f, true, true);
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_I32_TRUNC_U_F32)
            {
                DEF_OP_TRUNC_F32(-1.0f, 4294967296.0f, true, false);
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_I32_TRUNC_S_F64)
            {
                DEF_OP_TRUNC_F64(-2147483649.0, 2147483648.0, true, true);
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_I32_TRUNC_U_F64)
            {
                DEF_OP_TRUNC_F64(-1.0, 4294967296.0, true, false);
                HANDLE_OP_END();
            }

            /* conversions of i64 */
            DEF_INT_CONVERT(I64_EXTEND_S_I32, I64, int32, I32, (int64)a)

            DEF_INT_CONVERT(I64_EXTEND_U_I32, I64, uint32, I32, (int64)a)

            HANDLE_OP(WASM_OP_I64_TRUNC_S_F32)
            {
                DEF_OP_TRUNC_F32(-9223373136366403584.0f,
                                 9223372036854775808.0f, false, true);
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_I64_TRUNC_U_F32)
            {
                DEF_OP_TRUNC_F32(-1.0f, 18446744073709551616.0f, false, false);
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_I64_TRUNC_S_F64)
            {
                DEF_OP_TRUNC_F64(-9223372036854777856.0, 9223372036854775808.0,
                                 false, true);
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_I64_TRUNC_U_F64)
            {
                DEF_OP_TRUNC_F64(-1.0, 18446744073709551616.0, false, false);
                HANDLE_OP_END();
            }

            /* conversions of f32 */
            HANDLE_OP(WASM_OP_F32_CONVERT_S_I32)
            {
                DEF_OP_CONVERT(float32, F32, int32, I32);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_F32_CONVERT_U_I32)
            {
                DEF_OP_CONVERT(float32, F32, uint32, I32);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_F32_CONVERT_S_I64)
            {
                DEF_OP_CONVERT(float32, F32, int64, I64);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_F32_CONVERT_U_I64)
            {
                DEF_OP_CONVERT(float32, F32, uint64, I64);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_F32_DEMOTE_F64)
            {
                DEF_OP_CONVERT(float32, F32, float64, F64);
                HANDLE_OP_END_ACC();
            }

            /* conversions of f64 */
            HANDLE_OP(WASM_OP_F64_CONVERT_S_I32)
            {
                DEF_OP_CONVERT(float64, F64, int32, I32);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_F64_CONVERT_U_I32)
            {
                DEF_OP_CONVERT(float64, F64, uint32, I32);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_F64_CONVERT_S_I64)
            {
                DEF_OP_CONVERT(float64, F64, int64, I64);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_F64_CONVERT_U_I64)
            {
                DEF_OP_CONVERT(float64, F64, uint64, I64);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_F64_PROMOTE_F32)
            {
                DEF_OP_CONVERT(float64, F64, float32, F32);
                HANDLE_OP_END_ACC();
            }

            /* reinterpretations */
            HANDLE_OP(WASM_OP_I32_REINTERPRET_F32)
            HANDLE_OP(WASM_OP_F32_REINTERPRET_I32)
            {
                DEF_OP_REINTERPRET(uint32, I32);
                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_I64_REINTERPRET_F64)
            HANDLE_OP(WASM_OP_F64_REINTERPRET_I64)
            {
                DEF_OP_REINTERPRET(int64, I64);
                HANDLE_OP_END();
            }

            HANDLE_OP(EXT_OP_COPY_STACK_TOP)
            {
                SET_RESULT(I32, 2, GET_OPERAND(uint32, I32, 0));
                frame_ip += 4;
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(EXT_OP_COPY_STACK_TOP_I64)
            {
                SET_RESULT(I64, 2, GET_OPERAND(uint64, I64, 0));
                frame_ip += 4;
                HANDLE_OP_END_ACC();
            }
#if WASM_HAS_ACC != 0
            HANDLE_OP(EXT_OP_ACC_COPY_STACK_TOP)
            {
                SET_OPERAND(I32, 2, (uint32)acc);
                FORGET_ACC_FLOATS();
                frame_ip += 4;
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(EXT_OP_ACC_COPY_STACK_TOP_I64)
            {
                SET_RESULT(I64, 2, acc);
                frame_ip += 4;
                HANDLE_OP_END_ACC();
            }
#endif
#if WASM_ENABLE_SIMDE != 0
            HANDLE_OP(EXT_OP_COPY_STACK_TOP_V128)
            {
                addr1 = GET_OFFSET();
                addr2 = GET_OFFSET();

                PUT_V128_TO_ADDR(frame_lp + addr2,
                                 GET_V128_FROM_ADDR(frame_lp + addr1));

                HANDLE_OP_END();
            }
#endif

            HANDLE_OP(EXT_OP_COPY_STACK_VALUES)
            {
                uint32 values_count, total_cell;
                uint8 *cells;
                int16 *src_offsets = NULL;
                uint16 *dst_offsets = NULL;

                /* read values_count */
                values_count = read_uint32(frame_ip);
                /* read total cell num */
                total_cell = read_uint32(frame_ip);
                /* cells */
                cells = (uint8 *)frame_ip;
                frame_ip += values_count * CELL_SIZE;
                /* src offsets */
                src_offsets = (int16 *)frame_ip;
                frame_ip += values_count * sizeof(int16);
                /* dst offsets */
                dst_offsets = (uint16 *)frame_ip;
                frame_ip += values_count * sizeof(uint16);

                if (!copy_stack_values(module, frame_lp, values_count,
                                       total_cell, cells, src_offsets,
                                       dst_offsets))
                    goto got_exception;

                HANDLE_OP_END();
            }

            HANDLE_OP(WASM_OP_I32_EXTEND8_S)
            {
                DEF_OP_CONVERT(int32, I32, int8, I32);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_I32_EXTEND16_S)
            {
                DEF_OP_CONVERT(int32, I32, int16, I32);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_I64_EXTEND8_S)
            {
                DEF_OP_CONVERT(int64, I64, int8, I64);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_I64_EXTEND16_S)
            {
                DEF_OP_CONVERT(int64, I64, int16, I64);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_I64_EXTEND32_S)
            {
                DEF_OP_CONVERT(int64, I64, int32, I64);
                HANDLE_OP_END_ACC();
            }

            HANDLE_OP(WASM_OP_MISC_PREFIX)
            {
                GET_OPCODE();
                switch (opcode) {
                    case WASM_OP_I32_TRUNC_SAT_S_F32:
                        DEF_OP_TRUNC_SAT_F32(-2147483904.0f, 2147483648.0f,
                                             true, true);
                        break;
                    case WASM_OP_I32_TRUNC_SAT_U_F32:
                        DEF_OP_TRUNC_SAT_F32(-1.0f, 4294967296.0f, true, false);
                        break;
                    case WASM_OP_I32_TRUNC_SAT_S_F64:
                        DEF_OP_TRUNC_SAT_F64(-2147483649.0, 2147483648.0, true,
                                             true);
                        break;
                    case WASM_OP_I32_TRUNC_SAT_U_F64:
                        DEF_OP_TRUNC_SAT_F64(-1.0, 4294967296.0, true, false);
                        break;
                    case WASM_OP_I64_TRUNC_SAT_S_F32:
                        DEF_OP_TRUNC_SAT_F32(-9223373136366403584.0f,
                                             9223372036854775808.0f, false,
                                             true);
                        break;
                    case WASM_OP_I64_TRUNC_SAT_U_F32:
                        DEF_OP_TRUNC_SAT_F32(-1.0f, 18446744073709551616.0f,
                                             false, false);
                        break;
                    case WASM_OP_I64_TRUNC_SAT_S_F64:
                        DEF_OP_TRUNC_SAT_F64(-9223372036854777856.0,
                                             9223372036854775808.0, false,
                                             true);
                        break;
                    case WASM_OP_I64_TRUNC_SAT_U_F64:
                        DEF_OP_TRUNC_SAT_F64(-1.0, 18446744073709551616.0,
                                             false, false);
                        break;
#if WASM_ENABLE_BULK_MEMORY != 0
                    case WASM_OP_MEMORY_INIT:
                    {
                        uint32 addr, segment;
                        uint64 bytes, offset, seg_len;
                        uint8 *data;

                        segment = read_uint32(frame_ip);

                        bytes = (uint64)(uint32)POP_I32();
                        offset = (uint64)(uint32)POP_I32();
                        addr = POP_I32();

#if WASM_ENABLE_THREAD_MGR != 0
                        linear_mem_size = get_linear_mem_size();
#endif

#ifndef OS_ENABLE_HW_BOUND_CHECK
                        CHECK_BULK_MEMORY_OVERFLOW(addr, bytes, maddr);
#else
                        {
                            if ((uint64)(uint32)addr + bytes > linear_mem_size)
                                goto out_of_bounds;
                            maddr = memory->memory_data + (uint32)addr;
                        }
#endif
                        if (bh_bitmap_get_bit(module->e->common.data_dropped,
                                              segment)) {
                            seg_len = 0;
                            data = NULL;
                        }
                        else {
                            seg_len =
                                (uint64)module->module->data_segments[segment]
                                    ->data_length;
                            data = module->module->data_segments[segment]->data;
                        }
                        if (offset + bytes > seg_len)
                            goto out_of_bounds;

                        bh_memcpy_s(maddr,
                                    CLAMP_U64_TO_U32(linear_mem_size - addr),
                                    data + offset, (uint32)bytes);
                        break;
                    }
                    case WASM_OP_DATA_DROP:
                    {
                        uint32 segment;

                        segment = read_uint32(frame_ip);
                        bh_bitmap_set_bit(module->e->common.data_dropped,
                                          segment);
                        break;
                    }
#endif /* WASM_ENABLE_BULK_MEMORY */
#if WASM_ENABLE_BULK_MEMORY_OPT != 0
                    case WASM_OP_MEMORY_COPY:
                    {
                        uint32 dst, src, len;
                        uint8 *mdst, *msrc;
#if WASM_ENABLE_MULTI_MEMORY != 0
                        WASMMemoryInstance *dst_memory =
                            module->memories[read_uint32(frame_ip)];
                        WASMMemoryInstance *src_memory =
                            module->memories[read_uint32(frame_ip)];
#endif

                        len = POP_I32();
                        src = POP_I32();
                        dst = POP_I32();

#if WASM_ENABLE_MULTI_MEMORY != 0
                        /* each bound is that of its own memory, which may
                           not be the current one */
                        if ((uint64)src + len
                                > GET_LINEAR_MEMORY_SIZE(src_memory)
                            || (uint64)dst + len
                                   > GET_LINEAR_MEMORY_SIZE(dst_memory))
                            goto out_of_bounds;
                        msrc = src_memory->memory_data + src;
                        mdst = dst_memory->memory_data + dst;
#else /* else of WASM_ENABLE_MULTI_MEMORY != 0 */
#if WASM_ENABLE_THREAD_MGR != 0
                        linear_mem_size = get_linear_mem_size();
#endif

#ifndef OS_ENABLE_HW_BOUND_CHECK
                        CHECK_BULK_MEMORY_OVERFLOW(src, len, msrc);
                        CHECK_BULK_MEMORY_OVERFLOW(dst, len, mdst);
#else  /* else of OS_ENABLE_HW_BOUND_CHECK */
                        {
                            if ((uint64)(uint32)src + len > linear_mem_size)
                                goto out_of_bounds;
                            msrc = memory->memory_data + (uint32)src;
                        }

                        {
                            if ((uint64)(uint32)dst + len > linear_mem_size)
                                goto out_of_bounds;
                            mdst = memory->memory_data + (uint32)dst;
                        }
#endif /* end of OS_ENABLE_HW_BOUND_CHECK */
#endif /* end of WASM_ENABLE_MULTI_MEMORY != 0 */

                        /*
                         * avoid unnecessary operations
                         *
                         * a memory without pages has no address, so mdst and
                         * msrc can be NULL, but only if len is 0
                         *
                         * The spec. converts memory.copy into i32.load8 and
                         * i32.store8; the following are runtime-specific
                         * optimizations.
                         *
                         */
                        if (len && mdst != msrc) {
                            /* allowing the destination and source to overlap */
                            memmove(mdst, msrc, len);
                        }
                        break;
                    }
                    case WASM_OP_MEMORY_FILL:
                    {
                        uint32 dst, len;
                        uint8 fill_val, *mdst;

                        len = POP_I32();
                        fill_val = POP_I32();
                        dst = POP_I32();

#if WASM_ENABLE_THREAD_MGR != 0
                        linear_mem_size = get_linear_mem_size();
#endif

#ifndef OS_ENABLE_HW_BOUND_CHECK
                        CHECK_BULK_MEMORY_OVERFLOW(dst, len, mdst);
#else
                        {
                            if ((uint64)(uint32)dst + len > linear_mem_size)
                                goto out_of_bounds;
                            mdst = memory->memory_data + (uint32)dst;
                        }
#endif

                        /* a memory without pages has no address */
                        if (len)
                            memset(mdst, fill_val, len);
                        break;
                    }
#endif /* WASM_ENABLE_BULK_MEMORY_OPT */
#if WASM_ENABLE_REF_TYPES != 0 || WASM_ENABLE_GC != 0
                    case WASM_OP_TABLE_INIT:
                    {
                        uint32 tbl_idx, elem_idx;
                        uint32 n, s, d;
                        WASMTableInstance *tbl_inst;
                        table_elem_type_t *table_elems;
#if WASM_ENABLE_GC != 0
                        WASMObjectRef *tbl_seg_refs;
#else
                        InitializerExpression *tbl_seg_init_values = NULL,
                                              *init_values;
#endif
                        uint64 i;
                        uint32 tbl_seg_len = 0;

                        elem_idx = read_uint32(frame_ip);
                        bh_assert(elem_idx < module->module->table_seg_count);

                        tbl_idx = read_uint32(frame_ip);
                        bh_assert(tbl_idx < module->table_count);

                        tbl_inst = wasm_get_table_inst(module, tbl_idx);

                        n = (uint32)POP_I32();
                        s = (uint32)POP_I32();
                        d = (uint32)POP_I32();

#if WASM_ENABLE_GC != 0
                        wasm_get_elem_seg_view(module, elem_idx, &tbl_seg_refs,
                                               &tbl_seg_len);
#else
                        if (!bh_bitmap_get_bit(module->e->common.elem_dropped,
                                               elem_idx)) {
                            /* table segment isn't dropped */
                            tbl_seg_init_values =
                                module->module->table_segments[elem_idx]
                                    .init_values;
                            tbl_seg_len =
                                module->module->table_segments[elem_idx]
                                    .value_count;
                        }
#endif

                        if (offset_len_out_of_bounds(s, n, tbl_seg_len)
                            || offset_len_out_of_bounds(d, n,
                                                        tbl_inst->cur_size)) {
                            wasm_set_exception(module,
                                               WASM_EXCE_TABLE_OUT_OF_BOUNDS);
                            goto got_exception;
                        }

                        if (!n) {
                            break;
                        }

                        table_elems = tbl_inst->elems + d;
#if WASM_ENABLE_GC != 0
                        for (i = 0; i < n; i++) {
                            table_elems[i] =
                                (table_elem_type_t)tbl_seg_refs[s + i];
                        }
#else
                        init_values = tbl_seg_init_values + s;
                        for (i = 0; i < n; i++) {
                            table_elems[i] =
                                wasm_get_elem_seg_item(module, init_values + i);
                        }
#endif

                        break;
                    }
                    case WASM_OP_ELEM_DROP:
                    {
                        uint32 elem_idx = read_uint32(frame_ip);
                        bh_assert(elem_idx < module->module->table_seg_count);
                        bh_bitmap_set_bit(module->e->common.elem_dropped,
                                          elem_idx);
#if WASM_ENABLE_GC != 0
                        wasm_drop_elem_seg_refs(&module->e->common, elem_idx);
#endif
                        break;
                    }
                    case WASM_OP_TABLE_COPY:
                    {
                        uint32 src_tbl_idx, dst_tbl_idx;
                        uint32 n, s, d;
                        WASMTableInstance *src_tbl_inst, *dst_tbl_inst;

                        dst_tbl_idx = read_uint32(frame_ip);
                        bh_assert(dst_tbl_idx < module->table_count);

                        dst_tbl_inst = wasm_get_table_inst(module, dst_tbl_idx);

                        src_tbl_idx = read_uint32(frame_ip);
                        bh_assert(src_tbl_idx < module->table_count);

                        src_tbl_inst = wasm_get_table_inst(module, src_tbl_idx);

                        n = (uint32)POP_I32();
                        s = (uint32)POP_I32();
                        d = (uint32)POP_I32();

                        if (offset_len_out_of_bounds(d, n,
                                                     dst_tbl_inst->cur_size)
                            || offset_len_out_of_bounds(
                                s, n, src_tbl_inst->cur_size)) {
                            wasm_set_exception(module,
                                               WASM_EXCE_TABLE_OUT_OF_BOUNDS);
                            goto got_exception;
                        }

                        /* if s >= d, copy from front to back */
                        /* if s < d, copy from back to front */
                        /* merge all together */
                        bh_memmove_s((uint8 *)dst_tbl_inst
                                         + offsetof(WASMTableInstance, elems)
                                         + d * sizeof(table_elem_type_t),
                                     (uint32)((dst_tbl_inst->cur_size - d)
                                              * sizeof(table_elem_type_t)),
                                     (uint8 *)src_tbl_inst
                                         + offsetof(WASMTableInstance, elems)
                                         + s * sizeof(table_elem_type_t),
                                     (uint32)(n * sizeof(table_elem_type_t)));
                        break;
                    }
                    case WASM_OP_TABLE_GROW:
                    {
                        uint32 tbl_idx, n, orig_tbl_sz;
                        WASMTableInstance *tbl_inst;
                        table_elem_type_t init_val;

                        tbl_idx = read_uint32(frame_ip);
                        bh_assert(tbl_idx < module->table_count);

                        tbl_inst = wasm_get_table_inst(module, tbl_idx);

                        orig_tbl_sz = tbl_inst->cur_size;

                        n = POP_I32();
#if WASM_ENABLE_GC == 0
                        init_val = POP_I32();
#else
                        init_val = POP_REF();
#endif

                        if (!wasm_enlarge_table(module, tbl_idx, n, init_val)) {
                            PUSH_I32(-1);
                        }
                        else {
                            PUSH_I32(orig_tbl_sz);
                        }

                        break;
                    }
                    case WASM_OP_TABLE_SIZE:
                    {
                        uint32 tbl_idx;
                        WASMTableInstance *tbl_inst;

                        tbl_idx = read_uint32(frame_ip);
                        bh_assert(tbl_idx < module->table_count);

                        tbl_inst = wasm_get_table_inst(module, tbl_idx);

                        PUSH_I32(tbl_inst->cur_size);
                        break;
                    }
                    case WASM_OP_TABLE_FILL:
                    {
                        uint32 tbl_idx, n, i;
                        WASMTableInstance *tbl_inst;
                        table_elem_type_t fill_val;

                        tbl_idx = read_uint32(frame_ip);
                        bh_assert(tbl_idx < module->table_count);

                        tbl_inst = wasm_get_table_inst(module, tbl_idx);

                        n = POP_I32();
#if WASM_ENABLE_GC == 0
                        fill_val = POP_I32();
#else
                        fill_val = POP_REF();
#endif
                        i = POP_I32();

                        if (offset_len_out_of_bounds(i, n,
                                                     tbl_inst->cur_size)) {
                            wasm_set_exception(module,
                                               WASM_EXCE_TABLE_OUT_OF_BOUNDS);
                            goto got_exception;
                        }

                        for (; n != 0; i++, n--) {
                            tbl_inst->elems[i] = fill_val;
                        }

                        break;
                    }
#endif /* WASM_ENABLE_REF_TYPES */
                    default:
                        wasm_set_exception(module,
                                           WASM_EXCE_UNSUPPORTED_OPCODE);
                        goto got_exception;
                }
                HANDLE_OP_END();
            }

#if WASM_ENABLE_SHARED_MEMORY != 0
            HANDLE_OP(WASM_OP_ATOMIC_PREFIX)
            {
                uint32 offset = 0, addr;

                GET_OPCODE();

                if (opcode != WASM_OP_ATOMIC_FENCE) {
                    offset = read_uint32(frame_ip);
                }

                switch (opcode) {
                    case WASM_OP_ATOMIC_NOTIFY:
                    {
                        uint32 notify_count, ret;

                        notify_count = POP_I32();
                        addr = POP_I32();
                        CHECK_MEMORY_OVERFLOW(4);
                        CHECK_ATOMIC_MEMORY_ACCESS(4);

                        ret = wasm_runtime_atomic_notify(
                            (WASMModuleInstanceCommon *)module, maddr,
                            notify_count);
                        if (ret == (uint32)-1)
                            goto got_exception;

                        PUSH_I32(ret);
                        break;
                    }
                    case WASM_OP_ATOMIC_WAIT32:
                    {
                        uint64 timeout;
                        uint32 expect, ret;

                        timeout = POP_I64();
                        expect = POP_I32();
                        addr = POP_I32();
                        CHECK_MEMORY_OVERFLOW(4);
                        CHECK_ATOMIC_MEMORY_ACCESS(4);

                        ret = wasm_runtime_atomic_wait(
                            exec_env, (WASMModuleInstanceCommon *)module, maddr,
                            (uint64)expect, timeout, false);
                        if (ret == (uint32)-1)
                            goto got_exception;

                        CHECK_SUSPEND_FLAGS();

                        PUSH_I32(ret);
                        break;
                    }
                    case WASM_OP_ATOMIC_WAIT64:
                    {
                        uint64 timeout, expect;
                        uint32 ret;

                        timeout = POP_I64();
                        expect = POP_I64();
                        addr = POP_I32();
                        CHECK_MEMORY_OVERFLOW(8);
                        CHECK_ATOMIC_MEMORY_ACCESS(8);

                        ret = wasm_runtime_atomic_wait(
                            exec_env, (WASMModuleInstanceCommon *)module, maddr,
                            expect, timeout, true);
                        if (ret == (uint32)-1)
                            goto got_exception;

                        CHECK_SUSPEND_FLAGS();

                        PUSH_I32(ret);
                        break;
                    }
                    case WASM_OP_ATOMIC_FENCE:
                    {
                        os_atomic_thread_fence(os_memory_order_seq_cst);
                        break;
                    }

                    case WASM_OP_ATOMIC_I32_LOAD:
                    case WASM_OP_ATOMIC_I32_LOAD8_U:
                    case WASM_OP_ATOMIC_I32_LOAD16_U:
                    {
                        uint32 readv;

                        addr = POP_I32();

                        if (opcode == WASM_OP_ATOMIC_I32_LOAD8_U) {
                            CHECK_MEMORY_OVERFLOW(1);
                            CHECK_ATOMIC_MEMORY_ACCESS(1);
                            shared_memory_lock(memory);
                            readv = (uint32)(*(uint8 *)maddr);
                            shared_memory_unlock(memory);
                        }
                        else if (opcode == WASM_OP_ATOMIC_I32_LOAD16_U) {
                            CHECK_MEMORY_OVERFLOW(2);
                            CHECK_ATOMIC_MEMORY_ACCESS(2);
                            shared_memory_lock(memory);
                            readv = (uint32)LOAD_U16(maddr);
                            shared_memory_unlock(memory);
                        }
                        else {
                            CHECK_MEMORY_OVERFLOW(4);
                            CHECK_ATOMIC_MEMORY_ACCESS(4);
                            shared_memory_lock(memory);
                            readv = LOAD_I32(maddr);
                            shared_memory_unlock(memory);
                        }

                        PUSH_I32(readv);
                        break;
                    }

                    case WASM_OP_ATOMIC_I64_LOAD:
                    case WASM_OP_ATOMIC_I64_LOAD8_U:
                    case WASM_OP_ATOMIC_I64_LOAD16_U:
                    case WASM_OP_ATOMIC_I64_LOAD32_U:
                    {
                        uint64 readv;

                        addr = POP_I32();

                        if (opcode == WASM_OP_ATOMIC_I64_LOAD8_U) {
                            CHECK_MEMORY_OVERFLOW(1);
                            CHECK_ATOMIC_MEMORY_ACCESS(1);
                            shared_memory_lock(memory);
                            readv = (uint64)(*(uint8 *)maddr);
                            shared_memory_unlock(memory);
                        }
                        else if (opcode == WASM_OP_ATOMIC_I64_LOAD16_U) {
                            CHECK_MEMORY_OVERFLOW(2);
                            CHECK_ATOMIC_MEMORY_ACCESS(2);
                            shared_memory_lock(memory);
                            readv = (uint64)LOAD_U16(maddr);
                            shared_memory_unlock(memory);
                        }
                        else if (opcode == WASM_OP_ATOMIC_I64_LOAD32_U) {
                            CHECK_MEMORY_OVERFLOW(4);
                            CHECK_ATOMIC_MEMORY_ACCESS(4);
                            shared_memory_lock(memory);
                            readv = (uint64)LOAD_U32(maddr);
                            shared_memory_unlock(memory);
                        }
                        else {
                            CHECK_MEMORY_OVERFLOW(8);
                            CHECK_ATOMIC_MEMORY_ACCESS(8);
                            shared_memory_lock(memory);
                            readv = LOAD_I64(maddr);
                            shared_memory_unlock(memory);
                        }

                        PUSH_I64(readv);
                        break;
                    }
                    case WASM_OP_ATOMIC_I32_STORE:
                    case WASM_OP_ATOMIC_I32_STORE8:
                    case WASM_OP_ATOMIC_I32_STORE16:
                    {
                        uint32 sval;

                        sval = (uint32)POP_I32();
                        addr = POP_I32();

                        if (opcode == WASM_OP_ATOMIC_I32_STORE8) {
                            CHECK_MEMORY_OVERFLOW(1);
                            CHECK_ATOMIC_MEMORY_ACCESS(1);
                            shared_memory_lock(memory);
                            *(uint8 *)maddr = (uint8)sval;
                            shared_memory_unlock(memory);
                        }
                        else if (opcode == WASM_OP_ATOMIC_I32_STORE16) {
                            CHECK_MEMORY_OVERFLOW(2);
                            CHECK_ATOMIC_MEMORY_ACCESS(2);
                            shared_memory_lock(memory);
                            STORE_U16(maddr, (uint16)sval);
                            shared_memory_unlock(memory);
                        }
                        else {
                            CHECK_MEMORY_OVERFLOW(4);
                            CHECK_ATOMIC_MEMORY_ACCESS(4);
                            shared_memory_lock(memory);
                            STORE_U32(maddr, sval);
                            shared_memory_unlock(memory);
                        }
                        break;
                    }

                    case WASM_OP_ATOMIC_I64_STORE:
                    case WASM_OP_ATOMIC_I64_STORE8:
                    case WASM_OP_ATOMIC_I64_STORE16:
                    case WASM_OP_ATOMIC_I64_STORE32:
                    {
                        uint64 sval;

                        sval = (uint64)POP_I64();
                        addr = POP_I32();

                        if (opcode == WASM_OP_ATOMIC_I64_STORE8) {
                            CHECK_MEMORY_OVERFLOW(1);
                            CHECK_ATOMIC_MEMORY_ACCESS(1);
                            shared_memory_lock(memory);
                            *(uint8 *)maddr = (uint8)sval;
                            shared_memory_unlock(memory);
                        }
                        else if (opcode == WASM_OP_ATOMIC_I64_STORE16) {
                            CHECK_MEMORY_OVERFLOW(2);
                            CHECK_ATOMIC_MEMORY_ACCESS(2);
                            shared_memory_lock(memory);
                            STORE_U16(maddr, (uint16)sval);
                            shared_memory_unlock(memory);
                        }
                        else if (opcode == WASM_OP_ATOMIC_I64_STORE32) {
                            CHECK_MEMORY_OVERFLOW(4);
                            CHECK_ATOMIC_MEMORY_ACCESS(4);
                            shared_memory_lock(memory);
                            STORE_U32(maddr, (uint32)sval);
                            shared_memory_unlock(memory);
                        }
                        else {
                            CHECK_MEMORY_OVERFLOW(8);
                            CHECK_ATOMIC_MEMORY_ACCESS(8);
                            shared_memory_lock(memory);
                            STORE_I64(maddr, sval);
                            shared_memory_unlock(memory);
                        }
                        break;
                    }

                    case WASM_OP_ATOMIC_RMW_I32_CMPXCHG:
                    case WASM_OP_ATOMIC_RMW_I32_CMPXCHG8_U:
                    case WASM_OP_ATOMIC_RMW_I32_CMPXCHG16_U:
                    {
                        uint32 readv, sval, expect;

                        sval = POP_I32();
                        expect = POP_I32();
                        addr = POP_I32();

                        if (opcode == WASM_OP_ATOMIC_RMW_I32_CMPXCHG8_U) {
                            CHECK_MEMORY_OVERFLOW(1);
                            CHECK_ATOMIC_MEMORY_ACCESS(1);

                            expect = (uint8)expect;
                            shared_memory_lock(memory);
                            readv = (uint32)(*(uint8 *)maddr);
                            if (readv == expect)
                                *(uint8 *)maddr = (uint8)(sval);
                            shared_memory_unlock(memory);
                        }
                        else if (opcode == WASM_OP_ATOMIC_RMW_I32_CMPXCHG16_U) {
                            CHECK_MEMORY_OVERFLOW(2);
                            CHECK_ATOMIC_MEMORY_ACCESS(2);

                            expect = (uint16)expect;
                            shared_memory_lock(memory);
                            readv = (uint32)LOAD_U16(maddr);
                            if (readv == expect)
                                STORE_U16(maddr, (uint16)(sval));
                            shared_memory_unlock(memory);
                        }
                        else {
                            CHECK_MEMORY_OVERFLOW(4);
                            CHECK_ATOMIC_MEMORY_ACCESS(4);

                            shared_memory_lock(memory);
                            readv = LOAD_I32(maddr);
                            if (readv == expect)
                                STORE_U32(maddr, sval);
                            shared_memory_unlock(memory);
                        }
                        PUSH_I32(readv);
                        break;
                    }
                    case WASM_OP_ATOMIC_RMW_I64_CMPXCHG:
                    case WASM_OP_ATOMIC_RMW_I64_CMPXCHG8_U:
                    case WASM_OP_ATOMIC_RMW_I64_CMPXCHG16_U:
                    case WASM_OP_ATOMIC_RMW_I64_CMPXCHG32_U:
                    {
                        uint64 readv, sval, expect;

                        sval = (uint64)POP_I64();
                        expect = (uint64)POP_I64();
                        addr = POP_I32();

                        if (opcode == WASM_OP_ATOMIC_RMW_I64_CMPXCHG8_U) {
                            CHECK_MEMORY_OVERFLOW(1);
                            CHECK_ATOMIC_MEMORY_ACCESS(1);

                            expect = (uint8)expect;
                            shared_memory_lock(memory);
                            readv = (uint64)(*(uint8 *)maddr);
                            if (readv == expect)
                                *(uint8 *)maddr = (uint8)(sval);
                            shared_memory_unlock(memory);
                        }
                        else if (opcode == WASM_OP_ATOMIC_RMW_I64_CMPXCHG16_U) {
                            CHECK_MEMORY_OVERFLOW(2);
                            CHECK_ATOMIC_MEMORY_ACCESS(2);

                            expect = (uint16)expect;
                            shared_memory_lock(memory);
                            readv = (uint64)LOAD_U16(maddr);
                            if (readv == expect)
                                STORE_U16(maddr, (uint16)(sval));
                            shared_memory_unlock(memory);
                        }
                        else if (opcode == WASM_OP_ATOMIC_RMW_I64_CMPXCHG32_U) {
                            CHECK_MEMORY_OVERFLOW(4);
                            CHECK_ATOMIC_MEMORY_ACCESS(4);

                            expect = (uint32)expect;
                            shared_memory_lock(memory);
                            readv = (uint64)LOAD_U32(maddr);
                            if (readv == expect)
                                STORE_U32(maddr, (uint32)(sval));
                            shared_memory_unlock(memory);
                        }
                        else {
                            CHECK_MEMORY_OVERFLOW(8);
                            CHECK_ATOMIC_MEMORY_ACCESS(8);

                            shared_memory_lock(memory);
                            readv = (uint64)LOAD_I64(maddr);
                            if (readv == expect)
                                STORE_I64(maddr, sval);
                            shared_memory_unlock(memory);
                        }
                        PUSH_I64(readv);
                        break;
                    }

                        DEF_ATOMIC_RMW_OPCODE(ADD, +);
                        DEF_ATOMIC_RMW_OPCODE(SUB, -);
                        DEF_ATOMIC_RMW_OPCODE(AND, &);
                        DEF_ATOMIC_RMW_OPCODE(OR, |);
                        DEF_ATOMIC_RMW_OPCODE(XOR, ^);
                        /* xchg, ignore the read value, and store the given
                          value: readv * 0 + sval */
                        DEF_ATOMIC_RMW_OPCODE(XCHG, *0 +);
                }

                HANDLE_OP_END();
            }
#endif

            HANDLE_OP(WASM_OP_IMPDEP)
            {
                /* the arguments are in their place already */
                callee = cur_func->u.func;
                frame = ALLOC_FRAME(exec_env, WASM_FUNC_FRAME_SIZE(callee),
                                    prev_frame);
                if (!frame)
                    return;
                /* return to native */
                frame->ret_ip = NULL;
                goto init_callee_frame;
            }
#if WASM_ENABLE_SIMDE != 0
#define SIMD_V128_TO_SIMDE_V128(s_v)                                    \
    ({                                                                  \
        bh_assert(sizeof(V128) == sizeof(simde_v128_t));                \
        simde_v128_t se_v;                                              \
        bh_memcpy_s(&se_v, sizeof(simde_v128_t), &(s_v), sizeof(V128)); \
        se_v;                                                           \
    })

#define SIMDE_V128_TO_SIMD_V128(sv, v)                                \
    do {                                                              \
        bh_assert(sizeof(V128) == sizeof(simde_v128_t));              \
        bh_memcpy_s(&(v), sizeof(V128), &(sv), sizeof(simde_v128_t)); \
    } while (0)

            HANDLE_OP(WASM_OP_SIMD_PREFIX)
            {
                GET_OPCODE();

                switch (opcode) {
                    /* Memory */
                    case SIMD_v128_load:
                    {
                        uint32 offset, addr;
                        offset = read_uint32(frame_ip);
                        addr = POP_I32();
                        addr_ret = GET_OFFSET();
                        CHECK_MEMORY_OVERFLOW(16);
                        PUT_V128_TO_ADDR(frame_lp + addr_ret, LOAD_V128(maddr));
                        break;
                    }
#define SIMD_LOAD_OP(simde_func)                       \
    do {                                               \
        uint32 offset, addr;                           \
        offset = read_uint32(frame_ip);                \
        addr = POP_I32();                              \
        addr_ret = GET_OFFSET();                       \
        CHECK_MEMORY_OVERFLOW(8);                      \
                                                       \
        simde_v128_t simde_result = simde_func(maddr); \
                                                       \
        V128 result;                                   \
        SIMDE_V128_TO_SIMD_V128(simde_result, result); \
        PUT_V128_TO_ADDR(frame_lp + addr_ret, result); \
                                                       \
    } while (0)
                    case SIMD_v128_load8x8_s:
                    {
                        SIMD_LOAD_OP(simde_wasm_i16x8_load8x8);
                        break;
                    }
                    case SIMD_v128_load8x8_u:
                    {
                        SIMD_LOAD_OP(simde_wasm_u16x8_load8x8);
                        break;
                    }
                    case SIMD_v128_load16x4_s:
                    {
                        SIMD_LOAD_OP(simde_wasm_i32x4_load16x4);
                        break;
                    }
                    case SIMD_v128_load16x4_u:
                    {
                        SIMD_LOAD_OP(simde_wasm_u32x4_load16x4);
                        break;
                    }
                    case SIMD_v128_load32x2_s:
                    {
                        SIMD_LOAD_OP(simde_wasm_i64x2_load32x2);
                        break;
                    }
                    case SIMD_v128_load32x2_u:
                    {
                        SIMD_LOAD_OP(simde_wasm_u64x2_load32x2);
                        break;
                    }
#define SIMD_LOAD_SPLAT_OP(simde_func, width)          \
    do {                                               \
        uint32 offset, addr;                           \
        offset = read_uint32(frame_ip);                \
        addr = POP_I32();                              \
        addr_ret = GET_OFFSET();                       \
        CHECK_MEMORY_OVERFLOW(width / 8);              \
                                                       \
        simde_v128_t simde_result = simde_func(maddr); \
                                                       \
        V128 result;                                   \
        SIMDE_V128_TO_SIMD_V128(simde_result, result); \
                                                       \
        PUT_V128_TO_ADDR(frame_lp + addr_ret, result); \
    } while (0)

                    case SIMD_v128_load8_splat:
                    {
                        SIMD_LOAD_SPLAT_OP(simde_wasm_v128_load8_splat, 8);
                        break;
                    }
                    case SIMD_v128_load16_splat:
                    {
                        SIMD_LOAD_SPLAT_OP(simde_wasm_v128_load16_splat, 16);
                        break;
                    }
                    case SIMD_v128_load32_splat:
                    {
                        SIMD_LOAD_SPLAT_OP(simde_wasm_v128_load32_splat, 32);
                        break;
                    }
                    case SIMD_v128_load64_splat:
                    {
                        SIMD_LOAD_SPLAT_OP(simde_wasm_v128_load64_splat, 64);
                        break;
                    }
                    case SIMD_v128_store:
                    {
                        uint32 offset, addr;
                        offset = read_uint32(frame_ip);
                        V128 data = POP_V128();
                        addr = POP_I32();

                        CHECK_MEMORY_OVERFLOW(16);
                        STORE_V128(maddr, data);
                        break;
                    }

                    /* Basic */
                    case SIMD_v128_const:
                    {
                        uint8 *orig_ip = frame_ip;

                        frame_ip += sizeof(V128);
                        addr_ret = GET_OFFSET();

                        PUT_V128_TO_ADDR(frame_lp + addr_ret, *(V128 *)orig_ip);
                        break;
                    }
                    /* TODO: Add a faster SIMD implementation */
                    case SIMD_v8x16_shuffle:
                    {
                        V128 indices;
                        bh_memcpy_s(&indices, sizeof(V128), frame_ip,
                                    sizeof(V128));
                        frame_ip += sizeof(V128);

                        V128 v2 = POP_V128();
                        V128 v1 = POP_V128();
                        addr_ret = GET_OFFSET();

                        V128 result;
                        for (int i = 0; i < 16; i++) {
                            uint8_t index = indices.i8x16[i];
                            if (index < 16) {
                                result.i8x16[i] = v1.i8x16[index];
                            }
                            else {
                                result.i8x16[i] = v2.i8x16[index - 16];
                            }
                        }

                        PUT_V128_TO_ADDR(frame_lp + addr_ret, result);
                        break;
                    }
                    case SIMD_v8x16_swizzle:
                    {
                        V128 v2 = POP_V128();
                        V128 v1 = POP_V128();
                        addr_ret = GET_OFFSET();
                        simde_v128_t simde_result = simde_wasm_i8x16_swizzle(
                            SIMD_V128_TO_SIMDE_V128(v1),
                            SIMD_V128_TO_SIMDE_V128(v2));

                        V128 result;
                        SIMDE_V128_TO_SIMD_V128(simde_result, result);

                        PUT_V128_TO_ADDR(frame_lp + addr_ret, result);
                        break;
                    }

                    /* Splat */
#define SIMD_SPLAT_OP(simde_func, pop_func, val_type)  \
    do {                                               \
        val_type v = pop_func();                       \
        addr_ret = GET_OFFSET();                       \
                                                       \
        simde_v128_t simde_result = simde_func(v);     \
                                                       \
        V128 result;                                   \
        SIMDE_V128_TO_SIMD_V128(simde_result, result); \
                                                       \
        PUT_V128_TO_ADDR(frame_lp + addr_ret, result); \
    } while (0)

#define SIMD_SPLAT_OP_I32(simde_func) SIMD_SPLAT_OP(simde_func, POP_I32, uint32)
#define SIMD_SPLAT_OP_I64(simde_func) SIMD_SPLAT_OP(simde_func, POP_I64, uint64)
#define SIMD_SPLAT_OP_F32(simde_func) \
    SIMD_SPLAT_OP(simde_func, POP_F32, float32)
#define SIMD_SPLAT_OP_F64(simde_func) \
    SIMD_SPLAT_OP(simde_func, POP_F64, float64)

                    case SIMD_i8x16_splat:
                    {
                        val = POP_I32();
                        addr_ret = GET_OFFSET();

                        simde_v128_t simde_result = simde_wasm_i8x16_splat(val);

                        V128 result;
                        SIMDE_V128_TO_SIMD_V128(simde_result, result);

                        PUT_V128_TO_ADDR(frame_lp + addr_ret, result);
                        break;
                    }
                    case SIMD_i16x8_splat:
                    {
                        SIMD_SPLAT_OP_I32(simde_wasm_i16x8_splat);
                        break;
                    }
                    case SIMD_i32x4_splat:
                    {
                        SIMD_SPLAT_OP_I32(simde_wasm_i32x4_splat);
                        break;
                    }
                    case SIMD_i64x2_splat:
                    {
                        SIMD_SPLAT_OP_I64(simde_wasm_i64x2_splat);
                        break;
                    }
                    case SIMD_f32x4_splat:
                    {
                        SIMD_SPLAT_OP_F32(simde_wasm_f32x4_splat);
                        break;
                    }
                    case SIMD_f64x2_splat:
                    {
                        SIMD_SPLAT_OP_F64(simde_wasm_f64x2_splat);
                        break;
                    }
#if WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS != 0
#define SIMD_LANE_HANDLE_UNALIGNED_ACCESS()
#else
#define SIMD_LANE_HANDLE_UNALIGNED_ACCESS() (void)*frame_ip++
#endif /* WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS != 0 */

#define SIMD_EXTRACT_LANE_OP(register, return_type, push_elem) \
    do {                                                       \
        uint8 lane = *frame_ip++;                              \
        SIMD_LANE_HANDLE_UNALIGNED_ACCESS();                   \
        V128 v = POP_V128();                                   \
        push_elem((return_type)(v.register[lane]));            \
    } while (0)
#define SIMD_REPLACE_LANE_OP(register, return_type, pop_elem) \
    do {                                                      \
        uint8 lane = *frame_ip++;                             \
        SIMD_LANE_HANDLE_UNALIGNED_ACCESS();                  \
        return_type replacement = pop_elem();                 \
        V128 v = POP_V128();                                  \
        v.register[lane] = replacement;                       \
        addr_ret = GET_OFFSET();                              \
        PUT_V128_TO_ADDR(frame_lp + addr_ret, v);             \
    } while (0)
                    case SIMD_i8x16_extract_lane_s:
                    {
                        SIMD_EXTRACT_LANE_OP(i8x16, int8, PUSH_I32);
                        break;
                    }
                    case SIMD_i8x16_extract_lane_u:
                    {
                        SIMD_EXTRACT_LANE_OP(i8x16, uint8, PUSH_I32);
                        break;
                    }
                    case SIMD_i8x16_replace_lane:
                    {
                        SIMD_REPLACE_LANE_OP(i8x16, int8, POP_I32);
                        break;
                    }
                    case SIMD_i16x8_extract_lane_s:
                    {
                        SIMD_EXTRACT_LANE_OP(i16x8, int16, PUSH_I32);
                        break;
                    }
                    case SIMD_i16x8_extract_lane_u:
                    {
                        SIMD_EXTRACT_LANE_OP(i16x8, uint16, PUSH_I32);
                        break;
                    }
                    case SIMD_i16x8_replace_lane:
                    {
                        SIMD_REPLACE_LANE_OP(i16x8, int16, POP_I32);
                        break;
                    }
                    case SIMD_i32x4_extract_lane:
                    {
                        SIMD_EXTRACT_LANE_OP(i32x4, int32, PUSH_I32);
                        break;
                    }
                    case SIMD_i32x4_replace_lane:
                    {
                        SIMD_REPLACE_LANE_OP(i32x4, int32, POP_I32);
                        break;
                    }
                    case SIMD_i64x2_extract_lane:
                    {
                        SIMD_EXTRACT_LANE_OP(i64x2, int64, PUSH_I64);
                        break;
                    }
                    case SIMD_i64x2_replace_lane:
                    {
                        SIMD_REPLACE_LANE_OP(i64x2, int64, POP_I64);
                        break;
                    }
                    case SIMD_f32x4_extract_lane:
                    {
                        SIMD_EXTRACT_LANE_OP(f32x4, float32, PUSH_F32);
                        break;
                    }
                    case SIMD_f32x4_replace_lane:
                    {
                        SIMD_REPLACE_LANE_OP(f32x4, float32, POP_F32);
                        break;
                    }
                    case SIMD_f64x2_extract_lane:
                    {
                        SIMD_EXTRACT_LANE_OP(f64x2, float64, PUSH_F64);
                        break;
                    }
                    case SIMD_f64x2_replace_lane:
                    {
                        SIMD_REPLACE_LANE_OP(f64x2, float64, POP_F64);
                        break;
                    }

#define SIMD_DOUBLE_OP(simde_func)                                           \
    do {                                                                     \
        V128 v2 = POP_V128();                                                \
        V128 v1 = POP_V128();                                                \
        addr_ret = GET_OFFSET();                                             \
                                                                             \
        simde_v128_t simde_result = simde_func(SIMD_V128_TO_SIMDE_V128(v1),  \
                                               SIMD_V128_TO_SIMDE_V128(v2)); \
                                                                             \
        V128 result;                                                         \
        SIMDE_V128_TO_SIMD_V128(simde_result, result);                       \
                                                                             \
        PUT_V128_TO_ADDR(frame_lp + addr_ret, result);                       \
    } while (0)

                    /* i8x16 comparison operations */
                    case SIMD_i8x16_eq:
                    {
                        V128 v2 = POP_V128();
                        V128 v1 = POP_V128();
                        addr_ret = GET_OFFSET();

                        simde_v128_t simde_result =
                            simde_wasm_i8x16_eq(SIMD_V128_TO_SIMDE_V128(v1),
                                                SIMD_V128_TO_SIMDE_V128(v2));

                        V128 result;
                        SIMDE_V128_TO_SIMD_V128(simde_result, result);

                        PUT_V128_TO_ADDR(frame_lp + addr_ret, result);
                        break;
                    }
                    case SIMD_i8x16_ne:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i8x16_ne);
                        break;
                    }
                    case SIMD_i8x16_lt_s:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i8x16_lt);
                        break;
                    }
                    case SIMD_i8x16_lt_u:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_u8x16_lt);
                        break;
                    }
                    case SIMD_i8x16_gt_s:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i8x16_gt);
                        break;
                    }
                    case SIMD_i8x16_gt_u:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_u8x16_gt);
                        break;
                    }
                    case SIMD_i8x16_le_s:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i8x16_le);
                        break;
                    }
                    case SIMD_i8x16_le_u:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_u8x16_le);
                        break;
                    }
                    case SIMD_i8x16_ge_s:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i8x16_ge);
                        break;
                    }
                    case SIMD_i8x16_ge_u:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_u8x16_ge);
                        break;
                    }

                    /* i16x8 comparison operations */
                    case SIMD_i16x8_eq:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i16x8_eq);
                        break;
                    }
                    case SIMD_i16x8_ne:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i16x8_ne);
                        break;
                    }
                    case SIMD_i16x8_lt_s:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i16x8_lt);
                        break;
                    }
                    case SIMD_i16x8_lt_u:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_u16x8_lt);
                        break;
                    }
                    case SIMD_i16x8_gt_s:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i16x8_gt);
                        break;
                    }
                    case SIMD_i16x8_gt_u:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_u16x8_gt);
                        break;
                    }
                    case SIMD_i16x8_le_s:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i16x8_le);
                        break;
                    }
                    case SIMD_i16x8_le_u:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_u16x8_le);
                        break;
                    }
                    case SIMD_i16x8_ge_s:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i16x8_ge);
                        break;
                    }
                    case SIMD_i16x8_ge_u:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_u16x8_ge);
                        break;
                    }

                    /*  i32x4 comparison operations */
                    case SIMD_i32x4_eq:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i32x4_eq);
                        break;
                    }
                    case SIMD_i32x4_ne:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i32x4_ne);
                        break;
                    }
                    case SIMD_i32x4_lt_s:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i32x4_lt);
                        break;
                    }
                    case SIMD_i32x4_lt_u:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_u32x4_lt);
                        break;
                    }
                    case SIMD_i32x4_gt_s:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i32x4_gt);
                        break;
                    }
                    case SIMD_i32x4_gt_u:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_u32x4_gt);
                        break;
                    }
                    case SIMD_i32x4_le_s:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i32x4_le);
                        break;
                    }
                    case SIMD_i32x4_le_u:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_u32x4_le);
                        break;
                    }
                    case SIMD_i32x4_ge_s:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i32x4_ge);
                        break;
                    }
                    case SIMD_i32x4_ge_u:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_u32x4_ge);
                        break;
                    }

                    /* f32x4 comparison operations */
                    case SIMD_f32x4_eq:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_f32x4_eq);
                        break;
                    }
                    case SIMD_f32x4_ne:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_f32x4_ne);
                        break;
                    }
                    case SIMD_f32x4_lt:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_f32x4_lt);
                        break;
                    }
                    case SIMD_f32x4_gt:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_f32x4_gt);
                        break;
                    }
                    case SIMD_f32x4_le:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_f32x4_le);
                        break;
                    }
                    case SIMD_f32x4_ge:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_f32x4_ge);
                        break;
                    }

                    /* f64x2 comparison operations */
                    case SIMD_f64x2_eq:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_f64x2_eq);
                        break;
                    }
                    case SIMD_f64x2_ne:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_f64x2_ne);
                        break;
                    }
                    case SIMD_f64x2_lt:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_f64x2_lt);
                        break;
                    }
                    case SIMD_f64x2_gt:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_f64x2_gt);
                        break;
                    }
                    case SIMD_f64x2_le:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_f64x2_le);
                        break;
                    }
                    case SIMD_f64x2_ge:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_f64x2_ge);
                        break;
                    }

                    /* v128 bitwise operations */
#define SIMD_V128_BITWISE_OP_COMMON(result_expr_0, result_expr_1) \
    do {                                                          \
        V128 result;                                              \
        result.i64x2[0] = (result_expr_0);                        \
        result.i64x2[1] = (result_expr_1);                        \
        addr_ret = GET_OFFSET();                                  \
        PUT_V128_TO_ADDR(frame_lp + addr_ret, result);            \
    } while (0)

                    case SIMD_v128_not:
                    {
                        V128 value = POP_V128();
                        SIMD_V128_BITWISE_OP_COMMON(~value.i64x2[0],
                                                    ~value.i64x2[1]);
                        break;
                    }
                    case SIMD_v128_and:
                    {
                        V128 v2 = POP_V128();
                        V128 v1 = POP_V128();
                        SIMD_V128_BITWISE_OP_COMMON(v1.i64x2[0] & v2.i64x2[0],
                                                    v1.i64x2[1] & v2.i64x2[1]);
                        break;
                    }
                    case SIMD_v128_andnot:
                    {
                        V128 v2 = POP_V128();
                        V128 v1 = POP_V128();
                        SIMD_V128_BITWISE_OP_COMMON(
                            v1.i64x2[0] & (~v2.i64x2[0]),
                            v1.i64x2[1] & (~v2.i64x2[1]));
                        break;
                    }
                    case SIMD_v128_or:
                    {
                        V128 v2 = POP_V128();
                        V128 v1 = POP_V128();
                        SIMD_V128_BITWISE_OP_COMMON(v1.i64x2[0] | v2.i64x2[0],
                                                    v1.i64x2[1] | v2.i64x2[1]);
                        break;
                    }
                    case SIMD_v128_xor:
                    {
                        V128 v2 = POP_V128();
                        V128 v1 = POP_V128();
                        SIMD_V128_BITWISE_OP_COMMON(v1.i64x2[0] ^ v2.i64x2[0],
                                                    v1.i64x2[1] ^ v2.i64x2[1]);
                        break;
                    }
                    case SIMD_v128_bitselect:
                    {
                        V128 v1 = POP_V128();
                        V128 v2 = POP_V128();
                        V128 v3 = POP_V128();
                        addr_ret = GET_OFFSET();

                        simde_v128_t simde_result = simde_wasm_v128_bitselect(
                            SIMD_V128_TO_SIMDE_V128(v3),
                            SIMD_V128_TO_SIMDE_V128(v2),
                            SIMD_V128_TO_SIMDE_V128(v1));

                        V128 result;
                        SIMDE_V128_TO_SIMD_V128(simde_result, result);

                        PUT_V128_TO_ADDR(frame_lp + addr_ret, result);
                        break;
                    }
                    case SIMD_v128_any_true:
                    {
                        V128 value = POP_V128();
                        addr_ret = GET_OFFSET();
                        frame_lp[addr_ret] =
                            value.i64x2[0] != 0 || value.i64x2[1] != 0;
                        break;
                    }

#define SIMD_LOAD_LANE_COMMON(vec, register, lane, width)            \
    do {                                                             \
        addr_ret = GET_OFFSET();                                     \
        CHECK_MEMORY_OVERFLOW(width / 8);                            \
        if (width == 64) {                                           \
            vec.register[lane] = GET_I64_FROM_ADDR((uint32 *)maddr); \
        }                                                            \
        else {                                                       \
            vec.register[lane] = *(uint##width *)(maddr);            \
        }                                                            \
        PUT_V128_TO_ADDR(frame_lp + addr_ret, vec);                  \
    } while (0)

#define SIMD_LOAD_LANE_OP(register, width)                 \
    do {                                                   \
        uint32 offset, addr;                               \
        offset = read_uint32(frame_ip);                    \
        V128 vec = POP_V128();                             \
        addr = POP_I32();                                  \
        int lane = *frame_ip++;                            \
        SIMD_LANE_HANDLE_UNALIGNED_ACCESS();               \
        SIMD_LOAD_LANE_COMMON(vec, register, lane, width); \
    } while (0)

                    case SIMD_v128_load8_lane:
                    {
                        SIMD_LOAD_LANE_OP(i8x16, 8);
                        break;
                    }
                    case SIMD_v128_load16_lane:
                    {
                        SIMD_LOAD_LANE_OP(i16x8, 16);
                        break;
                    }
                    case SIMD_v128_load32_lane:
                    {
                        SIMD_LOAD_LANE_OP(i32x4, 32);
                        break;
                    }
                    case SIMD_v128_load64_lane:
                    {
                        SIMD_LOAD_LANE_OP(i64x2, 64);
                        break;
                    }
#define SIMD_STORE_LANE_OP(register, width)               \
    do {                                                  \
        uint32 offset, addr;                              \
        offset = read_uint32(frame_ip);                   \
        V128 vec = POP_V128();                            \
        addr = POP_I32();                                 \
        int lane = *frame_ip++;                           \
        SIMD_LANE_HANDLE_UNALIGNED_ACCESS();              \
        CHECK_MEMORY_OVERFLOW(width / 8);                 \
        if (width == 64) {                                \
            STORE_I64(maddr, vec.register[lane]);         \
        }                                                 \
        else {                                            \
            *(uint##width *)(maddr) = vec.register[lane]; \
        }                                                 \
    } while (0)

                    case SIMD_v128_store8_lane:
                    {
                        SIMD_STORE_LANE_OP(i8x16, 8);
                        break;
                    }

                    case SIMD_v128_store16_lane:
                    {
                        SIMD_STORE_LANE_OP(i16x8, 16);
                        break;
                    }

                    case SIMD_v128_store32_lane:
                    {
                        SIMD_STORE_LANE_OP(i32x4, 32);
                        break;
                    }

                    case SIMD_v128_store64_lane:
                    {
                        SIMD_STORE_LANE_OP(i64x2, 64);
                        break;
                    }
#define SIMD_LOAD_ZERO_OP(register, width)                 \
    do {                                                   \
        uint32 offset, addr;                               \
        offset = read_uint32(frame_ip);                    \
        addr = POP_I32();                                  \
        int32 lane = 0;                                    \
        V128 vec = { 0 };                                  \
        SIMD_LOAD_LANE_COMMON(vec, register, lane, width); \
    } while (0)

                    case SIMD_v128_load32_zero:
                    {
                        SIMD_LOAD_ZERO_OP(i32x4, 32);
                        break;
                    }
                    case SIMD_v128_load64_zero:
                    {
                        SIMD_LOAD_ZERO_OP(i64x2, 64);
                        break;
                    }

#define SIMD_SINGLE_OP(simde_func)                                           \
    do {                                                                     \
        V128 v1 = POP_V128();                                                \
        addr_ret = GET_OFFSET();                                             \
                                                                             \
        simde_v128_t simde_result = simde_func(SIMD_V128_TO_SIMDE_V128(v1)); \
                                                                             \
        V128 result;                                                         \
        SIMDE_V128_TO_SIMD_V128(simde_result, result);                       \
                                                                             \
        PUT_V128_TO_ADDR(frame_lp + addr_ret, result);                       \
    } while (0)

                    /* Float conversion */
                    case SIMD_f32x4_demote_f64x2_zero:
                    {
                        SIMD_SINGLE_OP(simde_wasm_f32x4_demote_f64x2_zero);
                        break;
                    }
                    case SIMD_f64x2_promote_low_f32x4_zero:
                    {
                        SIMD_SINGLE_OP(simde_wasm_f64x2_promote_low_f32x4);
                        break;
                    }

                    /* i8x16 operations */
                    case SIMD_i8x16_abs:
                    {
                        SIMD_SINGLE_OP(simd_i8x16_abs);
                        break;
                    }
                    case SIMD_i8x16_neg:
                    {
                        SIMD_SINGLE_OP(simde_wasm_i8x16_neg);
                        break;
                    }
                    case SIMD_i8x16_popcnt:
                    {
                        SIMD_SINGLE_OP(simde_wasm_i8x16_popcnt);
                        break;
                    }
                    case SIMD_i8x16_all_true:
                    {
                        V128 v1 = POP_V128();

                        bool result = simde_wasm_i8x16_all_true(
                            SIMD_V128_TO_SIMDE_V128(v1));

                        addr_ret = GET_OFFSET();
                        frame_lp[addr_ret] = result;
                        break;
                    }

                    case SIMD_i8x16_bitmask:
                    {
                        V128 v1 = POP_V128();

                        uint32_t result = simde_wasm_i8x16_bitmask(
                            SIMD_V128_TO_SIMDE_V128(v1));

                        addr_ret = GET_OFFSET();
                        frame_lp[addr_ret] = result;
                        break;
                    }
                    case SIMD_i8x16_narrow_i16x8_s:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i8x16_narrow_i16x8);
                        break;
                    }
                    case SIMD_i8x16_narrow_i16x8_u:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_u8x16_narrow_i16x8);
                        break;
                    }
                    case SIMD_f32x4_ceil:
                    {
                        SIMD_SINGLE_OP(simde_wasm_f32x4_ceil);
                        break;
                    }
                    case SIMD_f32x4_floor:
                    {
                        SIMD_SINGLE_OP(simde_wasm_f32x4_floor);
                        break;
                    }
                    case SIMD_f32x4_trunc:
                    {
                        SIMD_SINGLE_OP(simde_wasm_f32x4_trunc);
                        break;
                    }
                    case SIMD_f32x4_nearest:
                    {
                        SIMD_SINGLE_OP(simde_wasm_f32x4_nearest);
                        break;
                    }
#define SIMD_LANE_SHIFT(simde_func)                     \
    do {                                                \
        int32 c = POP_I32();                            \
        V128 v1 = POP_V128();                           \
        addr_ret = GET_OFFSET();                        \
                                                        \
        simde_v128_t simde_result =                     \
            simde_func(SIMD_V128_TO_SIMDE_V128(v1), c); \
                                                        \
        V128 result;                                    \
        SIMDE_V128_TO_SIMD_V128(simde_result, result);  \
                                                        \
        PUT_V128_TO_ADDR(frame_lp + addr_ret, result);  \
    } while (0)
                    case SIMD_i8x16_shl:
                    {
                        SIMD_LANE_SHIFT(simde_wasm_i8x16_shl);
                        break;
                    }
                    case SIMD_i8x16_shr_s:
                    {
                        SIMD_LANE_SHIFT(simde_wasm_i8x16_shr);
                        break;
                    }
                    case SIMD_i8x16_shr_u:
                    {
                        SIMD_LANE_SHIFT(simde_wasm_u8x16_shr);
                        break;
                    }
                    case SIMD_i8x16_add:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i8x16_add);
                        break;
                    }
                    case SIMD_i8x16_add_sat_s:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i8x16_add_sat);
                        break;
                    }
                    case SIMD_i8x16_add_sat_u:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_u8x16_add_sat);
                        break;
                    }
                    case SIMD_i8x16_sub:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i8x16_sub);
                        break;
                    }
                    case SIMD_i8x16_sub_sat_s:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i8x16_sub_sat);
                        break;
                    }
                    case SIMD_i8x16_sub_sat_u:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_u8x16_sub_sat);
                        break;
                    }
                    case SIMD_f64x2_ceil:
                    {
                        SIMD_SINGLE_OP(simde_wasm_f64x2_ceil);
                        break;
                    }
                    case SIMD_f64x2_floor:
                    {
                        SIMD_SINGLE_OP(simde_wasm_f64x2_floor);
                        break;
                    }
                    case SIMD_i8x16_min_s:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i8x16_min);
                        break;
                    }
                    case SIMD_i8x16_min_u:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_u8x16_min);
                        break;
                    }
                    case SIMD_i8x16_max_s:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i8x16_max);
                        break;
                    }
                    case SIMD_i8x16_max_u:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_u8x16_max);
                        break;
                    }
                    case SIMD_f64x2_trunc:
                    {
                        SIMD_SINGLE_OP(simde_wasm_f64x2_trunc);
                        break;
                    }
                    case SIMD_i8x16_avgr_u:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_u8x16_avgr);
                        break;
                    }
                    case SIMD_i16x8_extadd_pairwise_i8x16_s:
                    {
                        SIMD_SINGLE_OP(simde_wasm_i16x8_extadd_pairwise_i8x16);
                        break;
                    }
                    case SIMD_i16x8_extadd_pairwise_i8x16_u:
                    {
                        SIMD_SINGLE_OP(simde_wasm_u16x8_extadd_pairwise_u8x16);
                        break;
                    }
                    case SIMD_i32x4_extadd_pairwise_i16x8_s:
                    {
                        SIMD_SINGLE_OP(simde_wasm_i32x4_extadd_pairwise_i16x8);
                        break;
                    }
                    case SIMD_i32x4_extadd_pairwise_i16x8_u:
                    {
                        SIMD_SINGLE_OP(simde_wasm_u32x4_extadd_pairwise_u16x8);
                        break;
                    }

                    /* i16x8 operations */
                    case SIMD_i16x8_abs:
                    {
                        SIMD_SINGLE_OP(simde_wasm_i16x8_abs);
                        break;
                    }
                    case SIMD_i16x8_neg:
                    {
                        SIMD_SINGLE_OP(simde_wasm_i16x8_neg);
                        break;
                    }
                    case SIMD_i16x8_q15mulr_sat_s:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i16x8_q15mulr_sat);
                        break;
                    }
                    case SIMD_i16x8_all_true:
                    {
                        V128 v1 = POP_V128();

                        bool result = simde_wasm_i16x8_all_true(
                            SIMD_V128_TO_SIMDE_V128(v1));

                        addr_ret = GET_OFFSET();
                        frame_lp[addr_ret] = result;
                        break;
                    }
                    case SIMD_i16x8_bitmask:
                    {
                        V128 v1 = POP_V128();

                        uint32_t result = simde_wasm_i16x8_bitmask(
                            SIMD_V128_TO_SIMDE_V128(v1));

                        addr_ret = GET_OFFSET();
                        frame_lp[addr_ret] = result;
                        break;
                    }
                    case SIMD_i16x8_narrow_i32x4_s:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i16x8_narrow_i32x4);
                        break;
                    }
                    case SIMD_i16x8_narrow_i32x4_u:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_u16x8_narrow_i32x4);
                        break;
                    }
                    case SIMD_i16x8_extend_low_i8x16_s:
                    {
                        SIMD_SINGLE_OP(simde_wasm_i16x8_extend_low_i8x16);
                        break;
                    }
                    case SIMD_i16x8_extend_high_i8x16_s:
                    {
                        SIMD_SINGLE_OP(simde_wasm_i16x8_extend_high_i8x16);
                        break;
                    }
                    case SIMD_i16x8_extend_low_i8x16_u:
                    {
                        SIMD_SINGLE_OP(simde_wasm_u16x8_extend_low_u8x16);
                        break;
                    }
                    case SIMD_i16x8_extend_high_i8x16_u:
                    {
                        SIMD_SINGLE_OP(simde_wasm_u16x8_extend_high_u8x16);
                        break;
                    }
                    case SIMD_i16x8_shl:
                    {
                        SIMD_LANE_SHIFT(simde_wasm_i16x8_shl);
                        break;
                    }
                    case SIMD_i16x8_shr_s:
                    {
                        SIMD_LANE_SHIFT(simde_wasm_i16x8_shr);
                        break;
                    }
                    case SIMD_i16x8_shr_u:
                    {
                        SIMD_LANE_SHIFT(simde_wasm_u16x8_shr);
                        break;
                    }
                    case SIMD_i16x8_add:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i16x8_add);
                        break;
                    }
                    case SIMD_i16x8_add_sat_s:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i16x8_add_sat);
                        break;
                    }
                    case SIMD_i16x8_add_sat_u:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_u16x8_add_sat);
                        break;
                    }
                    case SIMD_i16x8_sub:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i16x8_sub);
                        break;
                    }
                    case SIMD_i16x8_sub_sat_s:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i16x8_sub_sat);
                        break;
                    }
                    case SIMD_i16x8_sub_sat_u:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_u16x8_sub_sat);
                        break;
                    }
                    case SIMD_f64x2_nearest:
                    {
                        SIMD_SINGLE_OP(simde_wasm_f64x2_nearest);
                        break;
                    }
                    case SIMD_i16x8_mul:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i16x8_mul);
                        break;
                    }
                    case SIMD_i16x8_min_s:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i16x8_min);
                        break;
                    }
                    case SIMD_i16x8_min_u:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_u16x8_min);
                        break;
                    }
                    case SIMD_i16x8_max_s:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i16x8_max);
                        break;
                    }
                    case SIMD_i16x8_max_u:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_u16x8_max);
                        break;
                    }
                    case SIMD_i16x8_avgr_u:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_u16x8_avgr);
                        break;
                    }
                    case SIMD_i16x8_extmul_low_i8x16_s:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i16x8_extmul_low_i8x16);
                        break;
                    }
                    case SIMD_i16x8_extmul_high_i8x16_s:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i16x8_extmul_high_i8x16);
                        break;
                    }
                    case SIMD_i16x8_extmul_low_i8x16_u:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_u16x8_extmul_low_u8x16);
                        break;
                    }
                    case SIMD_i16x8_extmul_high_i8x16_u:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_u16x8_extmul_high_u8x16);
                        break;
                    }

                    /* i32x4 operations */
                    case SIMD_i32x4_abs:
                    {
                        SIMD_SINGLE_OP(simd_i32x4_abs);
                        break;
                    }
                    case SIMD_i32x4_neg:
                    {
                        SIMD_SINGLE_OP(simde_wasm_i32x4_neg);
                        break;
                    }
                    case SIMD_i32x4_all_true:
                    {
                        V128 v1 = POP_V128();

                        bool result = simde_wasm_i32x4_all_true(
                            SIMD_V128_TO_SIMDE_V128(v1));

                        addr_ret = GET_OFFSET();
                        frame_lp[addr_ret] = result;
                        break;
                    }
                    case SIMD_i32x4_bitmask:
                    {
                        V128 v1 = POP_V128();

                        uint32_t result = simde_wasm_i32x4_bitmask(
                            SIMD_V128_TO_SIMDE_V128(v1));

                        addr_ret = GET_OFFSET();
                        frame_lp[addr_ret] = result;
                        break;
                    }
                    case SIMD_i32x4_extend_low_i16x8_s:
                    {
                        SIMD_SINGLE_OP(simde_wasm_i32x4_extend_low_i16x8);
                        break;
                    }
                    case SIMD_i32x4_extend_high_i16x8_s:
                    {
                        SIMD_SINGLE_OP(simde_wasm_i32x4_extend_high_i16x8);
                        break;
                    }
                    case SIMD_i32x4_extend_low_i16x8_u:
                    {
                        SIMD_SINGLE_OP(simde_wasm_u32x4_extend_low_u16x8);
                        break;
                    }
                    case SIMD_i32x4_extend_high_i16x8_u:
                    {
                        SIMD_SINGLE_OP(simde_wasm_u32x4_extend_high_u16x8);
                        break;
                    }
                    case SIMD_i32x4_shl:
                    {
                        SIMD_LANE_SHIFT(simde_wasm_i32x4_shl);
                        break;
                    }
                    case SIMD_i32x4_shr_s:
                    {
                        SIMD_LANE_SHIFT(simde_wasm_i32x4_shr);
                        break;
                    }
                    case SIMD_i32x4_shr_u:
                    {
                        SIMD_LANE_SHIFT(simde_wasm_u32x4_shr);
                        break;
                    }
                    case SIMD_i32x4_add:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i32x4_add);
                        break;
                    }
                    case SIMD_i32x4_sub:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i32x4_sub);
                        break;
                    }
                    case SIMD_i32x4_mul:
                    {
                        SIMD_DOUBLE_OP(simd_i32x4_mul);
                        break;
                    }
                    case SIMD_i32x4_min_s:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i32x4_min);
                        break;
                    }
                    case SIMD_i32x4_min_u:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_u32x4_min);
                        break;
                    }
                    case SIMD_i32x4_max_s:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i32x4_max);
                        break;
                    }
                    case SIMD_i32x4_max_u:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_u32x4_max);
                        break;
                    }
                    case SIMD_i32x4_dot_i16x8_s:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i32x4_dot_i16x8);
                        break;
                    }
                    case SIMD_i32x4_extmul_low_i16x8_s:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i32x4_extmul_low_i16x8);
                        break;
                    }
                    case SIMD_i32x4_extmul_high_i16x8_s:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i32x4_extmul_high_i16x8);
                        break;
                    }
                    case SIMD_i32x4_extmul_low_i16x8_u:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_u32x4_extmul_low_u16x8);
                        break;
                    }
                    case SIMD_i32x4_extmul_high_i16x8_u:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_u32x4_extmul_high_u16x8);
                        break;
                    }

                    /* i64x2 operations */
                    case SIMD_i64x2_abs:
                    {
                        SIMD_SINGLE_OP(simd_i64x2_abs);
                        break;
                    }
                    case SIMD_i64x2_neg:
                    {
                        SIMD_SINGLE_OP(simde_wasm_i64x2_neg);
                        break;
                    }
                    case SIMD_i64x2_all_true:
                    {
                        V128 v1 = POP_V128();

                        /* simde may compare the lanes as doubles, and then
                           takes 0x8000000000000000, -0.0, for zero */
                        bool result = v1.i64x2[0] != 0 && v1.i64x2[1] != 0;

                        addr_ret = GET_OFFSET();
                        frame_lp[addr_ret] = result;
                        break;
                    }
                    case SIMD_i64x2_bitmask:
                    {
                        V128 v1 = POP_V128();

                        uint32_t result = simde_wasm_i64x2_bitmask(
                            SIMD_V128_TO_SIMDE_V128(v1));

                        addr_ret = GET_OFFSET();
                        frame_lp[addr_ret] = result;
                        break;
                    }
                    case SIMD_i64x2_extend_low_i32x4_s:
                    {
                        SIMD_SINGLE_OP(simde_wasm_i64x2_extend_low_i32x4);
                        break;
                    }
                    case SIMD_i64x2_extend_high_i32x4_s:
                    {
                        SIMD_SINGLE_OP(simde_wasm_i64x2_extend_high_i32x4);
                        break;
                    }
                    case SIMD_i64x2_extend_low_i32x4_u:
                    {
                        SIMD_SINGLE_OP(simde_wasm_u64x2_extend_low_u32x4);
                        break;
                    }
                    case SIMD_i64x2_extend_high_i32x4_u:
                    {
                        SIMD_SINGLE_OP(simde_wasm_u64x2_extend_high_u32x4);
                        break;
                    }
                    case SIMD_i64x2_shl:
                    {
                        SIMD_LANE_SHIFT(simde_wasm_i64x2_shl);
                        break;
                    }
                    case SIMD_i64x2_shr_s:
                    {
                        SIMD_LANE_SHIFT(simde_wasm_i64x2_shr);
                        break;
                    }
                    case SIMD_i64x2_shr_u:
                    {
                        SIMD_LANE_SHIFT(simde_wasm_u64x2_shr);
                        break;
                    }
                    case SIMD_i64x2_add:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i64x2_add);
                        break;
                    }
                    case SIMD_i64x2_sub:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i64x2_sub);
                        break;
                    }
                    case SIMD_i64x2_mul:
                    {
                        SIMD_DOUBLE_OP(simd_i64x2_mul);
                        break;
                    }
                    case SIMD_i64x2_eq:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i64x2_eq);
                        break;
                    }
                    case SIMD_i64x2_ne:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i64x2_ne);
                        break;
                    }
                    case SIMD_i64x2_lt_s:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i64x2_lt);
                        break;
                    }
                    case SIMD_i64x2_gt_s:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i64x2_gt);
                        break;
                    }
                    case SIMD_i64x2_le_s:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i64x2_le);
                        break;
                    }
                    case SIMD_i64x2_ge_s:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i64x2_ge);
                        break;
                    }
                    case SIMD_i64x2_extmul_low_i32x4_s:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i64x2_extmul_low_i32x4);
                        break;
                    }
                    case SIMD_i64x2_extmul_high_i32x4_s:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_i64x2_extmul_high_i32x4);
                        break;
                    }
                    case SIMD_i64x2_extmul_low_i32x4_u:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_u64x2_extmul_low_u32x4);
                        break;
                    }
                    case SIMD_i64x2_extmul_high_i32x4_u:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_u64x2_extmul_high_u32x4);
                        break;
                    }

                    /* f32x4 opertions */
                    case SIMD_f32x4_abs:
                    {
                        SIMD_SINGLE_OP(simde_wasm_f32x4_abs);
                        break;
                    }
                    case SIMD_f32x4_neg:
                    {
                        SIMD_SINGLE_OP(simde_wasm_f32x4_neg);
                        break;
                    }
                    case SIMD_f32x4_sqrt:
                    {
                        SIMD_SINGLE_OP(simde_wasm_f32x4_sqrt);
                        break;
                    }
                    case SIMD_f32x4_add:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_f32x4_add);
                        break;
                    }
                    case SIMD_f32x4_sub:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_f32x4_sub);
                        break;
                    }
                    case SIMD_f32x4_mul:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_f32x4_mul);
                        break;
                    }
                    case SIMD_f32x4_div:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_f32x4_div);
                        break;
                    }
                    case SIMD_f32x4_min:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_f32x4_min);
                        break;
                    }
                    case SIMD_f32x4_max:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_f32x4_max);
                        break;
                    }
                    case SIMD_f32x4_pmin:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_f32x4_pmin);
                        break;
                    }
                    case SIMD_f32x4_pmax:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_f32x4_pmax);
                        break;
                    }

                    /* f64x2 operations */
                    case SIMD_f64x2_abs:
                    {
                        SIMD_SINGLE_OP(simde_wasm_f64x2_abs);
                        break;
                    }
                    case SIMD_f64x2_neg:
                    {
                        SIMD_SINGLE_OP(simde_wasm_f64x2_neg);
                        break;
                    }
                    case SIMD_f64x2_sqrt:
                    {
                        SIMD_SINGLE_OP(simde_wasm_f64x2_sqrt);
                        break;
                    }
                    case SIMD_f64x2_add:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_f64x2_add);
                        break;
                    }
                    case SIMD_f64x2_sub:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_f64x2_sub);
                        break;
                    }
                    case SIMD_f64x2_mul:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_f64x2_mul);
                        break;
                    }
                    case SIMD_f64x2_div:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_f64x2_div);
                        break;
                    }
                    case SIMD_f64x2_min:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_f64x2_min);
                        break;
                    }
                    case SIMD_f64x2_max:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_f64x2_max);
                        break;
                    }
                    case SIMD_f64x2_pmin:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_f64x2_pmin);
                        break;
                    }
                    case SIMD_f64x2_pmax:
                    {
                        SIMD_DOUBLE_OP(simde_wasm_f64x2_pmax);
                        break;
                    }

                    /* Conversion operations */
                    case SIMD_i32x4_trunc_sat_f32x4_s:
                    {
                        SIMD_SINGLE_OP(simde_wasm_i32x4_trunc_sat_f32x4);
                        break;
                    }
                    case SIMD_i32x4_trunc_sat_f32x4_u:
                    {
                        SIMD_SINGLE_OP(simde_wasm_u32x4_trunc_sat_f32x4);
                        break;
                    }
                    case SIMD_f32x4_convert_i32x4_s:
                    {
                        SIMD_SINGLE_OP(simde_wasm_f32x4_convert_i32x4);
                        break;
                    }
                    case SIMD_f32x4_convert_i32x4_u:
                    {
                        SIMD_SINGLE_OP(simde_wasm_f32x4_convert_u32x4);
                        break;
                    }
                    case SIMD_i32x4_trunc_sat_f64x2_s_zero:
                    {
                        SIMD_SINGLE_OP(simde_wasm_i32x4_trunc_sat_f64x2_zero);
                        break;
                    }
                    case SIMD_i32x4_trunc_sat_f64x2_u_zero:
                    {
                        SIMD_SINGLE_OP(simde_wasm_u32x4_trunc_sat_f64x2_zero);
                        break;
                    }
                    case SIMD_f64x2_convert_low_i32x4_s:
                    {
                        SIMD_SINGLE_OP(simde_wasm_f64x2_convert_low_i32x4);
                        break;
                    }
                    case SIMD_f64x2_convert_low_i32x4_u:
                    {
                        SIMD_SINGLE_OP(simde_wasm_f64x2_convert_low_u32x4);
                        break;
                    }

                    default:
                        wasm_set_exception(module,
                                           WASM_EXCE_UNSUPPORTED_SIMD_OPCODE);
                }
                HANDLE_OP_END();
            }
#endif

            HANDLE_OP(WASM_OP_CALL)
            {
                CHECK_SUSPEND_FLAGS();
                fidx = read_uint32(frame_ip);
#if WASM_ENABLE_MULTI_MODULE != 0
                if (fidx >= module->e->function_count) {
                    wasm_set_exception(module, WASM_EXCE_UNKNOWN_FUNCTION);
                    goto got_exception;
                }
#endif
                cur_func = module->e->functions + fidx;
                call_size =
                    sizeof(int16)
                    * ((uint32)cur_func->param_count + cur_func->result_count);
                goto call_func_from_interp;
            }

#if WASM_HAS_WIDE_OPCODES != 0
/* A direct call to a function of this module. The address of its WASMFunction
   and the size of the call are in the code, so that neither the callee's code
   nor the return address waits for the loads of cur_func. The suspend flags are
   checked when the frame of the callee is made. */
#define READ_WASM_CALLEE()                                              \
    do {                                                                \
        callee = (WASMFunction *)LOAD_PTR(frame_ip);                    \
        cur_func = module->e->functions                                 \
                   + LOAD_U32_WITH_2U16S(frame_ip + sizeof(void *));    \
        call_size =                                                     \
            sizeof(int16) * *(uint16 *)(frame_ip + sizeof(void *) + 4); \
        frame_ip += sizeof(void *) + 6;                                 \
    } while (0)

            HANDLE_OP(EXT_OP_CALL_WASM)
            {
                READ_WASM_CALLEE();
                goto call_wasm_func;
            }

#if WASM_ENABLE_TAIL_CALL != 0
            HANDLE_OP(EXT_OP_RETURN_CALL_WASM)
            {
                READ_WASM_CALLEE();
                goto return_call_wasm_func;
            }

            /* The arguments are in the parameters already, and the frame, the
               constants and the memory are those of the next turn. What can
               run the GC stores the ip, as in a loop. After the cells of the
               locals comes the start of the code. */
            HANDLE_OP(EXT_OP_RESTART)
            {
                clear_locals(frame_lp + LOAD_U16(frame_ip),
                             LOAD_U16(frame_ip + sizeof(uint16)));
                SET_NULL_LOCALS(frame_lp, frame->function->u.func);
                frame_ip = (uint8 *)LOAD_PTR(frame_ip + 2 * sizeof(uint16));
                CHECK_SUSPEND_FLAGS();
                HANDLE_OP_END();
            }
#endif
#endif

#if WASM_ENABLE_TAIL_CALL != 0
            HANDLE_OP(WASM_OP_RETURN_CALL)
            {
                CHECK_SUSPEND_FLAGS();
                fidx = read_uint32(frame_ip);
#if WASM_ENABLE_MULTI_MODULE != 0
                if (fidx >= module->e->function_count) {
                    wasm_set_exception(module, WASM_EXCE_UNKNOWN_FUNCTION);
                    goto got_exception;
                }
#endif
                cur_func = module->e->functions + fidx;
                goto call_func_from_return_call;
            }
#endif /* WASM_ENABLE_TAIL_CALL */

#if WASM_ENABLE_LABELS_AS_VALUES == 0
            default:
                wasm_set_exception(module, WASM_EXCE_UNSUPPORTED_OPCODE);
                goto got_exception;
        }
#endif

#if WASM_ENABLE_LABELS_AS_VALUES != 0
#if WASM_ENABLE_TAIL_CALL == 0
        HANDLE_OP(WASM_OP_RETURN_CALL)
        HANDLE_OP(WASM_OP_RETURN_CALL_INDIRECT)
        HANDLE_OP(EXT_OP_RETURN_CALL_WASM)
        HANDLE_OP(EXT_OP_RESTART)
#endif
#if WASM_ENABLE_SHARED_MEMORY == 0
        HANDLE_OP(WASM_OP_ATOMIC_PREFIX)
#endif
#if WASM_ENABLE_REF_TYPES == 0 && WASM_ENABLE_GC == 0
        HANDLE_OP(WASM_OP_TABLE_GET)
        HANDLE_OP(WASM_OP_TABLE_SET)
        HANDLE_OP(WASM_OP_REF_NULL)
        HANDLE_OP(WASM_OP_REF_IS_NULL)
        HANDLE_OP(WASM_OP_REF_FUNC)
#endif
#if WASM_ENABLE_GC == 0
        /* SELECT_T is converted to SELECT or SELECT_64 */
        HANDLE_OP(WASM_OP_SELECT_T)
        HANDLE_OP(WASM_OP_CALL_REF)
        HANDLE_OP(WASM_OP_RETURN_CALL_REF)
        HANDLE_OP(WASM_OP_REF_EQ)
        HANDLE_OP(WASM_OP_REF_AS_NON_NULL)
        HANDLE_OP(WASM_OP_BR_ON_NULL)
        HANDLE_OP(WASM_OP_BR_ON_NON_NULL)
        HANDLE_OP(WASM_OP_GC_PREFIX)
#endif
#if WASM_ENABLE_EXCE_HANDLING == 0
        HANDLE_OP(WASM_OP_THROW)
#endif
#if WASM_ENABLE_EXCE_HANDLING == 0 || WASM_ENABLE_GC == 0
        HANDLE_OP(WASM_OP_THROW_REF)
#endif
        /* the loader refuses the legacy exception handling instructions,
           and a try_table compiles to the code of a block */
        HANDLE_OP(WASM_OP_TRY)
        HANDLE_OP(WASM_OP_CATCH)
        HANDLE_OP(WASM_OP_RETHROW)
        HANDLE_OP(WASM_OP_DELEGATE)
        HANDLE_OP(WASM_OP_CATCH_ALL)
        HANDLE_OP(EXT_OP_TRY)
        HANDLE_OP(WASM_OP_UNUSED_0x16)
        HANDLE_OP(WASM_OP_UNUSED_0x17)
        HANDLE_OP(WASM_OP_UNUSED_0x27)
        /* optimized op code */
        HANDLE_OP(EXT_OP_GET_LOCAL_FAST)
        HANDLE_OP(WASM_OP_GET_LOCAL)
        HANDLE_OP(WASM_OP_SET_LOCAL)
        HANDLE_OP(WASM_OP_TEE_LOCAL)
        HANDLE_OP(EXT_OP_SET_LOCAL_FAST)
        HANDLE_OP(EXT_OP_SET_LOCAL_FAST_I64)
        HANDLE_OP(EXT_OP_TEE_LOCAL_FAST)
        HANDLE_OP(EXT_OP_TEE_LOCAL_FAST_I64)
        HANDLE_OP(WASM_OP_DROP)
        HANDLE_OP(WASM_OP_DROP_64)
        HANDLE_OP(WASM_OP_BLOCK)
        HANDLE_OP(WASM_OP_LOOP)
        HANDLE_OP(WASM_OP_END)
        HANDLE_OP(WASM_OP_NOP)
        HANDLE_OP(EXT_OP_BLOCK)
        HANDLE_OP(EXT_OP_LOOP)
        HANDLE_OP(EXT_OP_IF)
        HANDLE_OP(EXT_OP_BR_TABLE_CACHE)
#if WASM_ENABLE_SIMDE == 0
        HANDLE_OP(WASM_OP_SIMD_PREFIX)
#endif
        {
            wasm_set_exception(module, WASM_EXCE_UNSUPPORTED_OPCODE);
            goto got_exception;
        }
#endif

#if WASM_ENABLE_LABELS_AS_VALUES == 0
        continue;
#else
    FETCH_OPCODE_AND_DISPATCH();
#endif

#if WASM_ENABLE_TAIL_CALL != 0 || WASM_ENABLE_GC != 0
    call_func_from_return_call:
    {
        uint32 *callee_lp, *args, *lp, const_cell_num;

        if (cur_func->is_import_func) {
            callee = NULL;
            if (!prepare_callee(module, cur_func, &const_cell_num))
                goto got_exception;
        }
        else {
            callee = cur_func->u.func;
#if WASM_HAS_WIDE_OPCODES != 0 || WASM_ENABLE_GC != 0
        return_call_wasm_func:
#endif
            if (!ensure_translated(module, module, cur_func, callee))
                goto got_exception;
            const_cell_num = callee->const_cell_num;
        }

        /* The callee's frame replaces this one, which holds the arguments,
           so gather them past its end before any is overwritten. If the
           callee's constants already put its parameters there, that is
           their place. */
        callee_lp = frame->operand + const_cell_num;
        args = wasm_exec_env_wasm_stack_top(exec_env);
        if (args < callee_lp)
            args = callee_lp;
        if ((uint8 *)(args + cur_func->param_cell_num)
            > exec_env->wasm_stack.top_boundary) {
            wasm_set_exception(module, WASM_EXCE_OPERAND_STACK_OVERFLOW);
            goto got_exception;
        }
        lp = args;
        COPY_CALL_PARAMS(lp);
        /* args isn't below callee_lp, so an ascending copy is safe even if
           they overlap. The callee reads the two cells of a wide parameter at
           once, so they are written at once too. */
        if (cur_func->wide_params_valid) {
            uint32 wide = cur_func->wide_params, *dst = callee_lp, *src = args;
            for (; src < lp; wide >>= 1) {
                if (wide & 1) {
                    PUT_I64_TO_ADDR(dst, GET_I64_FROM_ADDR(src));
                    dst += 2;
                    src += 2;
                }
                else
                    *dst++ = *src++;
            }
        }
        else if (lp > args)
            word_copy(callee_lp, args, (uint32)(lp - args));
        FREE_FRAME(exec_env, frame);
        if (callee) {
            WASMInterpFrame *prev = frame->prev_frame;

            /* the new frame is at the same address, and its ret_ip stays */
            if (!ALLOC_FRAME(exec_env, WASM_FUNC_FRAME_SIZE(callee), prev)) {
                wasm_exec_env_set_cur_frame(exec_env, (WASMRuntimeFrame *)prev);
                frame = prev;
                frame_ip = frame->ip;
                goto got_exception;
            }
            goto init_callee_frame;
        }
        frame = frame->prev_frame;
        wasm_exec_env_set_cur_frame(exec_env, (WASMRuntimeFrame *)frame);
        goto call_import_func;
    }
#endif /* WASM_ENABLE_TAIL_CALL != 0 || WASM_ENABLE_GC != 0 */

    call_func_from_interp:
    {
        WASMInterpFrame *callee_frame;
        uint32 *lp;

        if (!cur_func->is_import_func) {
            callee = cur_func->u.func;
#if WASM_HAS_WIDE_OPCODES != 0 || WASM_ENABLE_GC != 0
        call_wasm_func:
#endif
            /* the arguments go right to their place in the callee's frame */
            if (!ensure_translated(module, module, cur_func, callee))
                goto got_exception;
            if (!(callee_frame = ALLOC_FRAME(
                      exec_env, WASM_FUNC_FRAME_SIZE(callee), frame)))
                goto got_exception;
            lp = callee_frame->operand + callee->const_cell_num;
            COPY_CALL_PARAMS_BY_SHAPE(lp, callee->param_shape);
            STORE_RETURN_POINT();
            callee_frame->ret_ip = frame_ip;
            frame = callee_frame;
            goto init_callee_frame;
        }
        else {
            uint32 const_cell_num;

            if (!prepare_callee(module, cur_func, &const_cell_num))
                goto got_exception;
            /* its frame will be there */
            callee_frame = wasm_exec_env_wasm_stack_top(exec_env);
            lp = callee_frame->operand + const_cell_num;
            if ((uint8 *)(lp + cur_func->param_cell_num)
                > exec_env->wasm_stack.top_boundary) {
                wasm_set_exception(module, WASM_EXCE_OPERAND_STACK_OVERFLOW);
                goto got_exception;
            }
            COPY_CALL_PARAMS(lp);
            STORE_RETURN_POINT();
        }
    }

#if WASM_ENABLE_TAIL_CALL != 0 || WASM_ENABLE_GC != 0
    call_import_func:
#endif
    {
        /* frame is the caller's, or with a tail call the one of the
           caller's caller */
#if WASM_ENABLE_MULTI_MODULE != 0
        if (cur_func->import_func_inst) {
            if (!frame->ip)
                LEAVE_TAIL_CALL();
            wasm_interp_call_func_import(module, exec_env, cur_func, frame);
        }
        else
#endif
            wasm_interp_call_func_native(module, exec_env, cur_func, frame);

        if (!frame->ip)
            /* a tail call, and the caller was called from native */
            return;
        RECOVER_CONTEXT(frame, frame->ip);

        /* update memory size, no need to update memory ptr as
           it isn't changed in wasm_enlarge_memory */
        if (memory)
            UPDATE_LINEAR_MEM_SIZE();
        if (wasm_copy_exception(module, NULL)) {
#if WASM_ENABLE_EXCE_HANDLING != 0
            if (wasm_take_exception(module, exec_env)) {
                leave_frames_above(exec_env, frame);
                /* the frame's ip is the next instruction's */
                eh_ip = frame_ip - 1;
                goto find_a_catch_handler;
            }
#endif
            goto got_exception;
        }
        CHECK_SUSPEND_FLAGS();
        HANDLE_OP_END();
    }

    init_callee_frame:
    {
#if WASM_ENABLE_LAZY_TRANSLATION != 0
        /* the caller translated it */
        bh_assert(IS_TRANSLATED(callee));
#endif

        /* Initialize the interpreter context. */
        frame->function = cur_func;
        frame_ip = callee->code_compiled;
        frame_ip_end = frame_ip + callee->code_compiled_size;
        frame_lp = frame->lp = frame->operand + callee->const_cell_num;

        copy_consts(frame->operand, (uint32 *)callee->consts,
                    callee->const_cell_num);
        clear_locals(frame_lp + cur_func->param_cell_num,
                     callee->local_cell_num);

        SET_NULL_LOCALS(frame_lp, callee);

#if WASM_ENABLE_GC != 0
        /* frame->ip is used during GC root set enumeration, so we must
         * initialized this field here */
        frame->ip = frame_ip;
        /* the GC finds the references among the operands from the
           stack maps */
        frame->frame_ref = callee->local_ref_marks;
#endif

        wasm_exec_env_set_cur_frame(exec_env, (WASMRuntimeFrame *)frame);
        RELOAD_HOT_MEMORY(cur_func);
        CHECK_SUSPEND_FLAGS();
        HANDLE_OP_END();
    }

    return_func:
    {
        WASMInterpFrame *prev = frame->prev_frame;

        FREE_FRAME(exec_env, frame);
        wasm_exec_env_set_cur_frame(exec_env, (WASMRuntimeFrame *)prev);

        frame_ip = frame->ret_ip;
        if (!frame_ip)
            /* Called from native. */
            return;
        RECOVER_CONTEXT(prev, frame_ip);
        HANDLE_OP_END();
    }

#if WASM_ENABLE_EXCE_HANDLING != 0
    find_a_catch_handler:
    {
        WASMInterpFrame *prev = frame->prev_frame;
        uint32 cell_num;
        WASMFastEHClause *clause = fast_eh_find_clause(
            module, exec_env, frame->function->u.func, eh_ip);

        if (clause) {
            uint32 *dst = frame_lp + clause->dst_offset;

            cell_num = clause->cell_num;
#if WASM_ENABLE_GC != 0
            if (clause->with_exnref) {
                /* the frame is at the throw or at the call, whose stack
                   map has what is below the try_table */
                if (!(gc_obj = wasm_create_exn_obj(module, exec_env)))
                    goto got_exception;
                cell_num -= REF_CELL_NUM;
                PUT_REF_TO_ADDR(dst + cell_num, gc_obj);
            }
#endif
            /* what a br to the clause's label does */
            if (cell_num > 0)
                word_copy(dst, exec_env->exception_cells, cell_num);
            exec_env->exception_tag = NULL;
            frame_ip = clause->u.target;
            HANDLE_OP_END();
        }

        /* not caught in this function: leave it, the way a return does */
        FREE_FRAME(exec_env, frame);
        wasm_exec_env_set_cur_frame(exec_env, (WASMRuntimeFrame *)prev);

        if (!prev->ip) {
            /* the caller is the host or another module's call, which sees
               the exception still pending in exec_env; no trap yet,
               so not one for the other threads */
            wasm_set_exception_local(module, WASM_EXCE_UNCAUGHT);
            return;
        }

        RECOVER_CONTEXT(prev, prev->ip);
        /* the caller stopped at a call, with its ip at the next
           instruction, which may be a try_table's start or end */
        eh_ip = frame_ip - 1;
        goto find_a_catch_handler;
    }
#endif

        (void)frame_ip_end;

#if WASM_ENABLE_SHARED_MEMORY != 0
    unaligned_atomic:
        wasm_set_exception(module, WASM_EXCE_UNALIGNED_ATOMIC);
        goto got_exception;
#endif

#if !defined(OS_ENABLE_HW_BOUND_CHECK)              \
    || WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS == 0 \
    || WASM_ENABLE_BULK_MEMORY_OPT != 0
    out_of_bounds:
        wasm_set_exception(module, WASM_EXCE_MEMORY_OUT_OF_BOUNDS);
#endif

    got_exception:
        SYNC_ALL_TO_FRAME();
        return;

#if WASM_ENABLE_LABELS_AS_VALUES == 0
    }
#else
    FETCH_OPCODE_AND_DISPATCH();
#endif
}

#if WASM_ENABLE_LABELS_AS_VALUES != 0
void **
wasm_interp_get_handle_table(void)
{
    WASMModuleInstance module;
    memset(&module, 0, sizeof(WASMModuleInstance));
    wasm_interp_call_func_bytecode(&module, NULL, NULL, NULL);
    return global_handle_table;
}
#endif

void
wasm_interp_call_wasm(WASMModuleInstance *module_inst, WASMExecEnv *exec_env,
                      WASMFunctionInstance *function, uint32 argc,
                      uint32 argv[])
{
    WASMRuntimeFrame *prev_frame = wasm_exec_env_get_cur_frame(exec_env);
    WASMInterpFrame *frame, *outs_area;

    /* Allocate sufficient cells for all kinds of return values.  */
    unsigned all_cell_num =
                 function->ret_cell_num > 2 ? function->ret_cell_num : 2,
             i;
    /* This frame won't be used by JITed code, so only allocate interp
       frame here.  */
    unsigned frame_size;
    uint32 const_cell_num;

    frame_size = wasm_interp_interp_frame_size(all_cell_num);

    if (argc < function->param_cell_num) {
        char buf[128];
        snprintf(buf, sizeof(buf),
                 "invalid argument count %" PRIu32
                 ", must be no smaller than %" PRIu32,
                 argc, (uint32)function->param_cell_num);
        wasm_set_exception_text(module_inst, WASM_EXCE_ARGUMENT_COUNT, buf);
        return;
    }
    argc = function->param_cell_num;

#if defined(OS_ENABLE_HW_BOUND_CHECK) && WASM_DISABLE_STACK_HW_BOUND_CHECK == 0
    /*
     * wasm_runtime_detect_native_stack_overflow is done by
     * call_wasm_with_hw_bound_check.
     */
#else
    if (!wasm_runtime_detect_native_stack_overflow(exec_env)) {
        return;
    }
#endif

    if (!(frame =
              ALLOC_FRAME(exec_env, frame_size, (WASMInterpFrame *)prev_frame)))
        return;

    outs_area = wasm_exec_env_wasm_stack_top(exec_env);
    frame->function = NULL;
    frame->ip = NULL;
    /* There is no local variable. */
    frame->lp = frame->operand + 0;
    frame->ret_offset = 0;

    if (!prepare_callee(module_inst, function, &const_cell_num))
        goto output;

    if ((uint8 *)(outs_area->operand + const_cell_num + argc)
        > exec_env->wasm_stack.top_boundary) {
        wasm_set_exception(module_inst, WASM_EXCE_OPERAND_STACK_OVERFLOW);
        goto output;
    }

    if (argc > 0)
        word_copy(outs_area->operand + const_cell_num, argv, argc);

    wasm_exec_env_set_cur_frame(exec_env, frame);

#if defined(os_writegsbase)
    {
        WASMMemoryInstance *memory_inst = wasm_get_default_memory(module_inst);
        if (memory_inst)
            /* write base addr of linear memory to GS segment register */
            os_writegsbase(memory_inst->memory_data);
    }
#endif

    if (function->is_import_func) {
#if WASM_ENABLE_MULTI_MODULE != 0
        if (function->import_module_inst) {
            LOG_DEBUG("it is a function of a sub module");
            wasm_interp_call_func_import(module_inst, exec_env, function,
                                         frame);
        }
        else
#endif
        {
            LOG_DEBUG("it is an native function");
            wasm_interp_call_func_native(module_inst, exec_env, function,
                                         frame);
        }
    }
    else {
        wasm_interp_call_func_bytecode(module_inst, exec_env, function, frame);
#if WASM_ENABLE_MULTI_MODULE != 0
        call_tail_callee(module_inst, exec_env, frame);
#endif
    }

#if WASM_ENABLE_EXCE_HANDLING != 0
    /* The host sees an uncaught exception as a trap. A call made from a
       native function keeps it pending, for that function's caller to catch
       if the function returns with the exception still set. */
    if (!prev_frame)
        wasm_trap_held_exception(module_inst, exec_env);
#endif

output:
    wasm_interp_report_stop(module_inst, exec_env);
    /* Output the return value to the caller */
    if (!wasm_copy_exception(module_inst, NULL)) {
        for (i = 0; i < function->ret_cell_num; i++)
            argv[i] = *(frame->lp + i);
    }
    else {
#if WASM_ENABLE_DUMP_CALL_STACK != 0
        wasm_interp_report_failed_call(exec_env);
#endif
    }

    wasm_exec_env_set_cur_frame(exec_env, prev_frame);
    FREE_FRAME(exec_env, frame);
#if WASM_ENABLE_OPCODE_COUNTER != 0
    wasm_interp_dump_op_count();
#endif
}
