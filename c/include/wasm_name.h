/*
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#ifndef _WASM_NAME_H
#define _WASM_NAME_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A name of a module: its bytes, which no 0 has to end. bytes is NULL if there
   is no name. */
typedef struct WASMName {
    const char *bytes;
    uint32_t size;
} WASMName;

/* The name of a string of C, or no name for NULL */
static inline WASMName
wasm_name_of(const char *str)
{
    WASMName name = { str, str ? (uint32_t)strlen(str) : 0 };
    return name;
}

/* The same, of a literal, for the value that a variable starts with */
#define WASM_NAME(literal) { literal "", sizeof(literal) - 1 }

/* No name and the empty name are equal */
static inline bool
wasm_name_equal(WASMName a, WASMName b)
{
    return a.size == b.size && (!a.size || !memcmp(a.bytes, b.bytes, a.size));
}

/* The order of the bytes, as strcmp, and then of the sizes, for qsort and
   bsearch */
static inline int
wasm_name_cmp(WASMName a, WASMName b)
{
    uint32_t size = a.size < b.size ? a.size : b.size;
    int cmp = size ? memcmp(a.bytes, b.bytes, size) : 0;

    return cmp ? cmp : (a.size > b.size) - (a.size < b.size);
}

/* Says if a name is the one of a string of C */
static inline bool
wasm_name_is(WASMName name, const char *str)
{
    return wasm_name_equal(name, wasm_name_of(str));
}

/* For the "%.*s" of a printf, which stops at a NUL of the name */
#define WASM_NAME_ARGS(name) \
    (int)((name).size < INT32_MAX ? (name).size : INT32_MAX), (name).bytes

#ifdef __cplusplus
}
#endif

#endif /* end of _WASM_NAME_H */
