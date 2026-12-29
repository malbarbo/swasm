/*
 * Copyright (C) 2024 Amazon Inc.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 * Changed by the authors of swasm from the file of WAMR
 */

#ifndef _WASM_LOADER_COMMON_H
#define _WASM_LOADER_COMMON_H

#include "platform/platform_common.h"
#include "interp/wasm.h"

#ifdef __cplusplus
extern "C" {
#endif

#if WASM_ENABLE_MEMORY64 != 0
/* Whether the memory of the module, if it has one, is addressed with an i64 */
bool
wasm_loader_has_memory64(const WASMModule *module);

/* check consistency of memory64 flags across all memories,
 * they must be either all wasm64 or all wasm32 */
bool
check_memory64_flags_consistency(WASMModule *module, char *error_buf,
                                 uint32 error_buf_size, bool is_aot);
#endif

bool
wasm_memory_check_flags(const uint8 mem_flag, char *error_buf,
                        uint32 error_buf_size, bool is_aot);

bool
wasm_table_check_flags(const uint8 table_flag, char *error_buf,
                       uint32 error_buf_size, bool is_aot);

bool
is_valid_value_type(uint8 value_tpye);

bool
is_valid_value_type_for_interpreter(uint8 value_tpye);

bool
is_valid_func_type(const WASMFuncType *func_type);

bool
is_valid_packed_type(uint8 packed_type);

bool
is_valid_field_type(uint8 field_type);

bool
is_indices_overflow(uint32 import, uint32 other, char *error_buf,
                    uint32 error_buf_size);

bool
read_leb(uint8 **p_buf, const uint8 *buf_end, uint32 maxbits, bool sign,
         uint64 *p_result, char *error_buf, uint32 error_buf_size);

bool
read_long_leb_in_section(uint8 **p_buf, const uint8 *buf_end, uint32 maxbits,
                         bool sign, uint64 *p_result, char *error_buf,
                         uint32 error_buf_size);

/*
 * Read a LEB where `buf_end` is the end of a section or of a function body,
 * which is what every read the loader makes after the section list is built
 * runs against.  Most of them are of one byte, read here without a call.
 */
static inline bool
read_leb_in_section(uint8 **p_buf, const uint8 *buf_end, uint32 maxbits,
                    bool sign, uint64 *p_result, char *error_buf,
                    uint32 error_buf_size)
{
    const uint8 *p = *p_buf;

    if (p < buf_end && *p < 0x80) {
        /* bit 6 is the sign */
        *p_result = sign && (*p & 0x40) ? *p | ~(uint64)0x7f : *p;
        (*p_buf)++;
        return true;
    }
    return read_long_leb_in_section(p_buf, buf_end, maxbits, sign, p_result,
                                    error_buf, error_buf_size);
}

void
wasm_loader_set_error_buf(char *error_buf, uint32 error_buf_size,
                          const char *string, bool is_aot);

#if WASM_ENABLE_EXTENDED_CONST_EXPR != 0
void
destroy_init_expr_recursive(InitializerExpression *expr);
#endif

/* Allocate a zeroed block for the operands of a constant expression, which the
   module owns until it is unloaded, also when the load fails */
void *
wasm_loader_const_expr_malloc(WASMModule *module, uint64 size, char *error_buf,
                              uint32 error_buf_size);

void
wasm_loader_free_const_exprs(WASMModule *module);

/* Find the functions with which the module allocates in its memory, among those
   that it defines and exports: malloc and free, or __new, __pin and __unpin of
   AssemblyScript, whose older versions have __retain and __release */
void
wasm_loader_resolve_malloc_free(WASMModule *module);

/* Give each param and each local of func its cell, in local_offsets, which the
   caller allocated. The params are one after the other, as a call copies them.
   With align, a local of 8 bytes or more starts at an even cell, so that it
   doesn't cross the end of a page, and local_cell_num grows by one if that
   leaves a cell that no local takes. */
void
wasm_loader_place_locals(WASMFunction *func, bool align);

/* Put a block in the cache, in the place of the oldest of its set if it is
   full */
void
wasm_loader_cache_block_addr(BlockAddr *block_addr_cache,
                             const BlockAddr *block_addr);

#if WASM_HAS_BLOCK_ENDS != 0
/* Find the else and the end of the block that starts at start_addr among
   the large blocks of func, and put it in the cache */
bool
wasm_loader_lookup_block_end(BlockAddr *block_addr_cache,
                             const WASMFunction *func, const uint8 *start_addr,
                             uint8 **p_else_addr, uint8 **p_end_addr);
#endif

#ifdef __cplusplus
}
#endif

#endif /* end of _WASM_LOADER_COMMON_H */
