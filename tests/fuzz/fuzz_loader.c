/*
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/* What libFuzzer runs for each input: a byte that says which allocation fails,
   0 for none, and a module. The module is loaded, translated and unloaded. With
   no failure, the answer is compared with the one of a load with lazy
   validation and with the one of wasmparser. An error of the sanitizers ends
   the process, and so does finding(). */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "include/wasm_export.h"
#include "interp/wasm.h"
#include "interp/wasm_loader.h"
#include "util/bh_atomic.h"
#include "reference.h"
#include "runtime.h"

#if WASM_ENABLE_LAZY_TRANSLATION != 0 && BH_ATOMIC_PTR_IS_ATOMIC == 0
#error "the loader does not translate later without an atomic pointer"
#endif

/* What the loader says, or an empty text if it accepts the module */
typedef char LoadError[128];

/* The load only validates the functions but for those that the start function
   calls. */
static void
translate(WASMModule *module, LoadError error)
{
#if WASM_ENABLE_LAZY_TRANSLATION != 0
    uint32 i;

    for (i = 0; i < module->function_count; i++) {
        if (!wasm_loader_translate_function(module, i, error,
                                            sizeof(LoadError)))
            return;
        /* A function with too many cells is translated twice, and the first
           time leaves its message */
        error[0] = '\0';
    }
#endif
}

static void
load(const uint8 *bytes, size_t size, bool lazy, LoadError error)
{
    /* With the options of the crate */
    LoadArgs args = { .name = "", .lazy_validation = lazy };
    /* Of the exact size, for ASan. The loader writes to it, and the module uses
       it until it is unloaded. */
    uint8 *copy = malloc(size);
    wasm_module_t module;

    error[0] = '\0';
    memcpy(copy, bytes, size);
    if ((module = wasm_runtime_load_ex(copy, (uint32)size, &args, error,
                                       sizeof(LoadError)))) {
        /* A warning of an import with no value */
        error[0] = '\0';
        translate((WASMModule *)module, error);
        if (!wasm_runtime_unload_registered_module(module))
            finding("a module that does not unload");
    }
    else if (error[0] == '\0')
        finding("a refusal with no message");
    free(copy);
}

/* A finding of two answers, each with its message */
static void
different(const char *what, const char *loader, const char *other)
{
    fprintf(stderr, "finding: %s | %s | %s\n", what, loader, other);
    abort();
}

static void
compare_with_reference(const uint8 *bytes, size_t size, const char *error)
{
    struct Answer answer =
        reference_answer(bytes, size, WASM_ENABLE_FAST_INTERP == 0);
    bool accepted = error[0] == '\0';

    if (answer.verdict == PAST_LIMIT
        || accepted == (answer.verdict == ACCEPTED))
        return;
    if (accepted)
        different("an invalid module is accepted", "", answer.message);
    if (is_allowed_refusal(error, answer.causes))
        return;
    different("a valid module is refused", error, "");
}

int
LLVMFuzzerTestOneInput(const uint8_t *input, size_t size)
{
    LoadError error;
#if WASM_ENABLE_LAZY_TRANSLATION != 0
    LoadError lazy_error;
#endif

    /* With no module there is no block for the copy */
    if (size < 2)
        return -1;
    start_runtime(0);
    failing = input[0];
    load(input + 1, size - 1, false, error);
    failing = 0;
    end_runtime();
    if (input[0] != 0)
        return 0;

#if WASM_ENABLE_LAZY_TRANSLATION != 0
    start_runtime(0);
    load(input + 1, size - 1, true, lazy_error);
    end_runtime();
    /* Of a module with two errors, each load may say the other one */
    if ((error[0] == '\0') != (lazy_error[0] == '\0'))
        different("the lazy translation answers another thing", error,
                  lazy_error);
#endif
    compare_with_reference(input + 1, size - 1, error);
    return 0;
}
