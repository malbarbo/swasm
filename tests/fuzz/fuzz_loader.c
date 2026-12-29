/*
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/* What libFuzzer runs for each input: a byte that says which allocation fails,
   0 for none, and a module. The module is loaded, translated and unloaded. An
   error of the sanitizers ends the process, and so does finding(). */

#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "include/wasm_export.h"
#include "interp/wasm.h"
#include "interp/wasm_loader.h"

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

/* The load only validates the functions but for those that the start function
   calls. */
static bool
translate(WASMModule *module, char *error, uint32 error_size)
{
#if WASM_ENABLE_LAZY_TRANSLATION != 0
    uint32 i;

    for (i = 0; i < module->function_count; i++) {
        if (!wasm_loader_translate_function(module, i, error, error_size))
            return false;
    }
#endif
    return true;
}

static void
load(const uint8 *bytes, size_t size)
{
    char error[128] = { 0 };
    /* Of the exact size, for ASan. The loader writes to it, and the module uses
       it until it is unloaded. */
    uint8 *copy = malloc(size);
    wasm_module_t module;

    memcpy(copy, bytes, size);
    if ((module =
             wasm_runtime_load(copy, (uint32)size, error, sizeof(error)))) {
        translate((WASMModule *)module, error, sizeof(error));
        if (!wasm_runtime_unload_registered_module(module))
            finding("a module that does not unload");
    }
    free(copy);
}

int
LLVMFuzzerTestOneInput(const uint8_t *input, size_t size)
{
    /* With no module there is no block for the copy */
    if (size < 2)
        return -1;
    start_runtime();
    failing = input[0];
    load(input + 1, size - 1);
    failing = 0;
    end_runtime();
    return 0;
}
