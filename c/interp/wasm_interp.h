/*
 * Copyright (C) 2019 Intel Corporation.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 * Changed by the authors of swasm from the file of WAMR
 */

#ifndef _WASM_INTERP_H
#define _WASM_INTERP_H

#include "interp/wasm.h"

/* Who reads the ip of a frame that waits for a function of another module */
#if WASM_ENABLE_MULTI_MODULE != 0 \
    && (WASM_ENABLE_GC != 0 || WASM_HAS_CALL_SITES != 0)
#define WASM_HAS_IMPORT_CALL_IP 1
#else
#define WASM_HAS_IMPORT_CALL_IP 0
#endif

#ifdef __cplusplus
extern "C" {
#endif

struct WASMModuleInstance;
struct WASMFunctionInstance;
struct WASMExecEnv;

typedef struct WASMInterpFrame {
    /* The frame of the caller that are calling the current function. */
    struct WASMInterpFrame *prev_frame;

    /* The current WASM function. */
    struct WASMFunctionInstance *function;

    /* Instruction pointer of the bytecode array.  */
    uint8 *ip;

#if WASM_ENABLE_PERF_PROFILING != 0
    uint64 time_started;
#endif

#if WASM_ENABLE_FAST_INTERP != 0
    /* Return offset of the first return value of current frame,
       the callee will put return values here continuously */
    uint32 ret_offset;
    uint32 *lp;
    /* The ip of the caller's frame, to return with one load instead of two in
       a row */
    uint8 *ret_ip;
#if WASM_ENABLE_GC != 0
    uint8 *frame_ref;
#endif
#if WASM_HAS_IMPORT_CALL_IP != 0
    /* The ip while the frame calls a function of another module, when ip is
       NULL */
    uint8 *import_call_ip;
#endif
    uint32 operand[1];
#else /* else of WASM_ENABLE_FAST_INTERP != 0 */
#if WASM_HAS_IMPORT_CALL_IP != 0
    /* The ip while the frame calls a function of another module, when ip is
       NULL */
    uint8 *import_call_ip;
#endif
    /* Operand stack top pointer of the current frame. The bottom of
       the stack is the next cell after the last local variable. */
    uint32 *sp_bottom;
    uint32 *sp_boundary;
    uint32 *sp;

    WASMBranchBlock *csp_bottom;
    WASMBranchBlock *csp_boundary;
    WASMBranchBlock *csp;

    /**
     * Frame data, the layout is:
     *  lp: parameters and local variables
     *  sp_bottom to sp_boundary: wasm operand stack
     *  csp_bottom to csp_boundary: wasm label stack, from an even cell on
     *  jit spill cache: only available for fast jit
     *
     * With GC, the references among the params and locals of a wasm
     * function are marked in its local_ref_marks, and those of the operand
     * stack in its stack maps. A native function's frame has the marks of
     * its params after them (wasm_interp_call_func_native).
     */
    uint32 lp[1];
#endif /* end of WASM_ENABLE_FAST_INTERP != 0 */
} WASMInterpFrame;

/* Where a frame that waits for a call is, or NULL if it has not run */
static inline const uint8 *
wasm_interp_get_waiting_ip(const WASMInterpFrame *frame)
{
#if WASM_HAS_IMPORT_CALL_IP != 0
    if (!frame->ip)
        return frame->import_call_ip;
#endif
    return frame->ip;
}

/* The cells of a frame, its constants, params, locals and operands, start at
   a multiple of this, so that a value of 8 bytes at an even cell doesn't cross
   the end of a page or of a cache line, which would be slow. Nothing else may
   need it: other values of 8 bytes are at an odd cell. The fast interpreter
   writes the constants, which come first, 16 bytes at a time. */
#if WASM_ENABLE_FAST_INTERP == 0
#define WASM_INTERP_FRAME_ALIGN 8
#else
#define WASM_INTERP_FRAME_ALIGN 16
#endif

/* The offset of the cells of a frame */
#if WASM_ENABLE_FAST_INTERP == 0
#define WASM_INTERP_FRAME_CELLS_OFFSET ((uint32)offsetof(WASMInterpFrame, lp))
#else
#define WASM_INTERP_FRAME_CELLS_OFFSET \
    ((uint32)offsetof(WASMInterpFrame, operand))
#endif

/**
 * Calculate the size of interpreter area of frame of a function.
 *
 * @param all_cell_num number of all cells including local variables
 * and the working stack slots
 *
 * @return the size of interpreter area of the frame, a multiple of
 * WASM_INTERP_FRAME_ALIGN
 */
static inline unsigned
wasm_interp_interp_frame_size(unsigned all_cell_num)
{
    return align_uint(WASM_INTERP_FRAME_CELLS_OFFSET + all_cell_num * 4,
                      WASM_INTERP_FRAME_ALIGN);
}

/**
 * Set the quiet bit of a NaN, and leave anything else alone.
 *
 * The spec has every instruction that produces a NaN of its own produce an
 * arithmetic one, which is a NaN with that bit set.  libm's rounding functions
 * carry a signalling NaN through untouched instead, so the operand is quieted
 * before they are handed it.
 */
static inline float32
wasm_quiet_nan_f32(float32 f)
{
    union {
        float32 f;
        uint32 i;
    } u;

    u.f = f;
    /* a NaN: every exponent bit set, and a significand that is not zero */
    if ((u.i & 0x7F800000) == 0x7F800000 && (u.i & 0x007FFFFF) != 0)
        u.i |= 0x00400000;
    return u.f;
}

static inline float64
wasm_quiet_nan_f64(float64 f)
{
    union {
        float64 f;
        uint64 i;
    } u;

    u.f = f;
    if ((u.i & 0x7FF0000000000000ULL) == 0x7FF0000000000000ULL
        && (u.i & 0x000FFFFFFFFFFFFFULL) != 0)
        u.i |= 0x0008000000000000ULL;
    return u.f;
}

void
wasm_interp_call_wasm(struct WASMModuleInstance *module_inst,
                      struct WASMExecEnv *exec_env,
                      struct WASMFunctionInstance *function, uint32 argc,
                      uint32 argv[]);

#if WASM_ENABLE_GC != 0
bool
wasm_interp_traverse_gc_rootset(struct WASMExecEnv *exec_env, void *heap);

uint8 *
wasm_interp_get_frame_ref(WASMInterpFrame *frame);
#endif

#ifdef __cplusplus
}
#endif

#endif /* end of _WASM_INTERP_H */
