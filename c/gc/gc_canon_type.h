/*
 * Copyright (C) 2026 Intel Corporation. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#ifndef _GC_CANON_TYPE_H_
#define _GC_CANON_TYPE_H_

#include "gc/gc_type.h"

#if WASM_ENABLE_MULTI_MODULE != 0

#ifdef __cplusplus
extern "C" {
#endif

/**
 * The table of the rec groups of all the modules of the process, which gives
 * equal types of different modules the same WASMType.canon_id.
 */

bool
wasm_canon_types_init(void);

void
wasm_canon_types_destroy(void);

/**
 * Set the canon_id of the types of a rec group, and count one more user of its
 * entry in the table. The types outside the group that it refers to have a
 * canon_id already.
 *
 * @param types the types of the module
 * @param begin the index of the first type of the group
 *
 * @return true if success, false otherwise, and then no canon_id is set
 */
bool
wasm_canon_types_add_group(WASMType *const *types, uint32 begin,
                           char *error_buf, uint32 error_buf_size);

/**
 * Count one user less of the entry of a rec group, and free it with the last
 *
 * @param type the first type of the group
 */
void
wasm_canon_types_remove_group(const WASMType *type);

/* The number of rec groups in the table */
uint32
wasm_canon_types_get_group_count(void);

#ifdef __cplusplus
}
#endif

#endif /* end of WASM_ENABLE_MULTI_MODULE != 0 */

#endif /* end of _GC_CANON_TYPE_H_ */
