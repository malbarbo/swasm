/*
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#include "runtime/wasm_error.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

void
wasm_set_error(WASMError *error, WASMErrorKind kind, const char *prefix,
               const char *format, ...)
{
    va_list args;
    size_t size;

    if (!error)
        return;
    memset(error, 0, sizeof(*error));
    error->kind = kind;
    snprintf(error->text, sizeof(error->text), "%s", prefix);
    size = strlen(error->text);
    error->reason = (uint32_t)size;
    va_start(args, format);
    vsnprintf(error->text + size, sizeof(error->text) - size, format, args);
    va_end(args);
}

void
wasm_set_error_trap(WASMError *error, const char *prefix, WASMExceptionId id,
                    const char *text)
{
    wasm_set_error(error, WASM_ERROR_TRAP, prefix, "%s", text);
    if (error)
        error->exception = id;
}
