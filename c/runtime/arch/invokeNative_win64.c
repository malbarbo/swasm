/*
 * Copyright (C) 2026 The authors of swasm.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#include "runtime/wasm_runtime_common.h"

/* The functions of WASI, the only ones that the crate calls here, take only
   integers and pointers: each argument is a register or a slot of the stack.
   The caller frees the stack on Windows, so a function can get more than it
   has.

   `args` is what wasm_runtime_invoke_native fills for Linux: 8 floats, 6
   integers and then the ones of the stack. path_open has the most, 10. */
#define MAX_STACK_ARGS 6

typedef uint64 (*Function)(uint64, uint64, uint64, uint64, uint64, uint64,
                           uint64, uint64, uint64, uint64, uint64, uint64);

uint64
invokeNative(void (*function)(void), uint64 *args, uint64 stack_args)
{
    const uint64 *integers = args + 8;
    uint64 stack[MAX_STACK_ARGS] = { 0 };

    if (stack_args > MAX_STACK_ARGS)
        abort();
    memcpy(stack, integers + 6, stack_args * sizeof(*stack));
    return ((Function)(uintptr_t)function)(
        integers[0], integers[1], integers[2], integers[3], integers[4],
        integers[5], stack[0], stack[1], stack[2], stack[3], stack[4],
        stack[5]);
}
