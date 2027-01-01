/*
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#ifndef _WASM_ERROR_H
#define _WASM_ERROR_H

#include <stdarg.h>

#include "include/wasm_exception.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Each of these writes error, which may be NULL. The text is prefix, and then
   the reason. */

#ifdef __GNUC__
__attribute__((format(printf, 4, 5)))
#endif
void
wasm_set_error(WASMError *error, WASMErrorKind kind, const char *prefix,
               const char *format, ...);

void
wasm_set_error_args(WASMError *error, WASMErrorKind kind, const char *prefix,
                    const char *format, va_list args);

/* The error of code that stopped with the exception id, or of what comes before
   it. The reason is text. */
void
wasm_set_error_trap(WASMError *error, const char *prefix, WASMExceptionId id,
                    const char *text);

#ifdef __cplusplus
}
#endif

#endif /* end of _WASM_ERROR_H */
