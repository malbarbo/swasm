/*
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#include <string.h>

#include "reference.h"

/* The valid modules that the loader refuses: what it says, and what the module
   has to have. The message alone would hide a defect with the same one. */
static const struct {
    const char *message;
    enum Cause cause;
} allowed_refusals[] = {
    /* The C has the names as strings */
    { "invalid UTF-8 encoding", ZERO_IN_NAME },
    /* The loader knows the limits of what the spec suites import */
    { "incompatible import type", SPECTEST },
    { "incompatible import type or unknown import", SPECTEST },
    /* Nothing gives such a table its elements */
    { "type mismatch: non-nullable table without init expr", NON_NULL_TABLE },
    /* What a program of WASI has to export */
    { "a module with WASI apis must export memory by default",
      WASI_WITHOUT_MEMORY },
    { "the builtin _start function can not be an import function", WASI },
    { "the signature of builtin _start function is wrong", WASI },
    { "the builtin _initialize function can not be an import function", WASI },
    { "the signature of builtin _initialize function is wrong", WASI },
    /* wasmparser takes it with its proposal off */
    { "invalid import kind", EXACT_FUNC },
    /* The offsets of the cells have 16 bits */
    { "local count too large", LARGE_FUNC },
    { "fast interpreter offset overflow", LARGE_FUNC },
};

bool
is_allowed_refusal(const char *message, uint32_t causes)
{
    static const char prefix[] = "WASM module load failed: ";
    size_t i;

    if (strncmp(message, prefix, sizeof(prefix) - 1) == 0)
        message += sizeof(prefix) - 1;
    for (i = 0; i < sizeof(allowed_refusals) / sizeof(*allowed_refusals); i++) {
        if ((causes & allowed_refusals[i].cause)
            && strcmp(message, allowed_refusals[i].message) == 0)
            return true;
    }
    return false;
}
