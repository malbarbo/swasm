/*
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/* What libFuzzer runs for each input: a byte that says which allocation fails,
   0 for none, and a module. The module is loaded, translated and unloaded. With
   no failure, the answer is compared with the one of a load with lazy
   validation and with the one of wasmparser. An error of the sanitizers ends
   the process, and so does finding(). */

#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "include/wasm_export.h"
#include "interp/wasm.h"
#include "interp/wasm_loader.h"
#include "util/bh_atomic.h"

#if WASM_ENABLE_LAZY_TRANSLATION != 0 && BH_ATOMIC_PTR_IS_ATOMIC == 0
#error "the loader does not translate later without an atomic pointer"
#endif

/* The clang of nixpkgs does not find their headers */
void
__sanitizer_print_stack_trace(void);
void
__lsan_do_leak_check(void);

/* What a module may hold. The largest one of the spec suites holds under
   1 MiB. */
#define MAX_HELD ((size_t)64 << 20)

static size_t held;
static size_t blocks;
/* The allocation that fails, counted from 1, or 0 */
static unsigned failing;

/* run.py reads it, and the first function of the stack that is in c/ */
static void
finding(const char *what)
{
    fprintf(stderr, "finding: %s\n", what);
    __sanitizer_print_stack_trace();
    abort();
}

static void *
fuzz_realloc(void *old, unsigned int size)
{
    size_t old_size = old ? malloc_usable_size(old) : 0;
    void *new;

    if (failing > 0 && --failing == 0)
        return NULL;
    if (held - old_size + size > MAX_HELD)
        finding("too much memory");
    if (!(new = realloc(old, size)))
        finding("no memory for the fuzzer");
    held = held - old_size + malloc_usable_size(new);
    blocks += old == NULL;
    return new;
}

static void *
fuzz_malloc(unsigned int size)
{
    return fuzz_realloc(NULL, size);
}

static void
fuzz_free(void *block)
{
    if (block) {
        held -= malloc_usable_size(block);
        blocks--;
        free(block);
    }
}

/* The types of the GC and the registered modules are of the process: a runtime
   for each module makes a finding happen again alone. */
static void
start_runtime(void)
{
    RuntimeInitArgs args = { 0 };

    args.mem_alloc_type = Alloc_With_Allocator;
    args.mem_alloc_option.allocator.malloc_func = (void *)fuzz_malloc;
    args.mem_alloc_option.allocator.realloc_func = (void *)fuzz_realloc;
    args.mem_alloc_option.allocator.free_func = (void *)fuzz_free;
    if (!wasm_runtime_full_init(&args))
        finding("the runtime does not start");
    wasm_runtime_set_log_level(WASM_LOG_LEVEL_FATAL);
}

static void
end_runtime(void)
{
    wasm_runtime_destroy();
    if (blocks > 0) {
        /* It says where they come from, and ends the process */
        __lsan_do_leak_check();
        finding("blocks that are left, with a pointer to them");
    }
}

/* From here to reference_answer: as in reference/src/lib.rs */
enum Verdict { REFUSED, ACCEPTED, PAST_LIMIT };

enum Cause {
    ZERO_IN_NAME = 1 << 0,
    SPECTEST = 1 << 1,
    NON_NULL_TABLE = 1 << 2,
    WASI = 1 << 3,
    WASI_WITHOUT_MEMORY = 1 << 4,
    EXACT_FUNC = 1 << 5,
    LARGE_FUNC = 1 << 6,
};

struct Answer {
    enum Verdict verdict;
    uint32 causes;
    char message[256];
};

struct Answer
reference_answer(const uint8 *module, size_t size, bool classic);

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
    static const char prefix[] = "WASM module load failed: ";
    struct Answer answer =
        reference_answer(bytes, size, WASM_ENABLE_FAST_INTERP == 0);
    bool accepted = error[0] == '\0';
    size_t i;

    if (answer.verdict == PAST_LIMIT
        || accepted == (answer.verdict == ACCEPTED))
        return;
    if (accepted)
        different("an invalid module is accepted", "", answer.message);
    if (strncmp(error, prefix, sizeof(prefix) - 1) == 0)
        error += sizeof(prefix) - 1;
    for (i = 0; i < sizeof(allowed_refusals) / sizeof(*allowed_refusals); i++) {
        if ((answer.causes & allowed_refusals[i].cause)
            && strcmp(error, allowed_refusals[i].message) == 0)
            return;
    }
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
    start_runtime();
    failing = input[0];
    load(input + 1, size - 1, false, error);
    failing = 0;
    end_runtime();
    if (input[0] != 0)
        return 0;

#if WASM_ENABLE_LAZY_TRANSLATION != 0
    start_runtime();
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
