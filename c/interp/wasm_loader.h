/*
 * Copyright (C) 2019 Intel Corporation.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 * Changed by the authors of swasm from the file of WAMR
 */
#ifndef _WASM_LOADER_H
#define _WASM_LOADER_H

#include "interp/wasm.h"
#include "util/bh_hashmap.h"
#include "runtime/wasm_runtime_common.h"

/* Each use says why the function is not inlined */
#if defined(__GNUC__) || defined(__clang__)
#define WASM_NOINLINE __attribute__((noinline))
#else
#define WASM_NOINLINE
#endif

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Load a WASM module from a specified byte buffer.
 *
 * @param buf the byte buffer which contains the WASM binary data
 * @param size the size of the buffer
 * @param linker who gives the values of the imports, or NULL to look for them
 * by their names
 * @param error output of why it failed, or NULL
 *
 * @return return module loaded, NULL if failed
 */
WASMModule *
wasm_loader_load(uint8 *buf, uint32 size,
#if WASM_ENABLE_MULTI_MODULE != 0
                 bool main_module, struct WASMImportLinker *linker,
#endif
                 const LoadArgs *args, WASMError *error);

/**
 * Load a WASM module from a specified WASM section list.
 *
 * @param section_list the section list which contains each section data
 * @param error output of why it failed, or NULL
 *
 * @return return WASM module loaded, NULL if failed
 */
WASMModule *
wasm_loader_load_from_sections(WASMSection *section_list, WASMError *error);

/**
 * Unload a WASM module.
 *
 * @param module the module to be unloaded
 */
void
wasm_loader_unload(WASMModule *module);

/* Whether the string is UTF-8 with no 0, as the names of a module have to be */
bool
wasm_check_utf8_str(const uint8 *str, uint32 len);

#if WASM_ENABLE_MULTI_MODULE != 0
/* An import has no value, or has one of another type */
void
wasm_set_error_no_import(WASMError *error);

void
wasm_set_error_import_type(WASMError *error);
#endif

#if WASM_ENABLE_LAZY_TRANSLATION != 0
/**
 * Translate a function of the module for fast-interp, on its first call.
 * Safe to call from several threads, and for a function translated already.
 *
 * @param module the module the function belongs to
 * @param func_idx the index of the function in module->functions
 * @param error output of why it failed, or NULL
 *
 * @return true if the function is translated, false otherwise
 */
bool
wasm_loader_translate_function(WASMModule *module, uint32 func_idx,
                               WASMError *error);
#endif

/**
 * Find address of related else opcode and end opcode of opcode block/loop/if
 * according to the start address of opcode.
 *
 * @param module the module to find
 * @param func the function of the block, whose block_ends are searched
 *        before its code is read, or NULL
 * @param start_addr the next address of opcode block/loop/if
 * @param code_end_addr the end address of function code block
 * @param block_type the type of block, 0/1/2 denotes block/loop/if
 * @param p_else_addr returns the else addr if found
 * @param p_end_addr returns the end addr if found
 *
 * @return true if success, false otherwise
 */

bool
wasm_loader_find_block_addr(WASMExecEnv *exec_env, BlockAddr *block_addr_cache,
                            const WASMFunction *func, const uint8 *start_addr,
                            const uint8 *code_end_addr, uint8 block_type,
                            uint8 **p_else_addr, uint8 **p_end_addr);

/* The name of a value type, for a message */
const char *
wasm_loader_type_name(uint8 type);

#ifdef __cplusplus
}
#endif

#endif /* end of _WASM_LOADER_H */
