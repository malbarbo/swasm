/*
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>

#include "include/wasm_export.h"
#include "runtime.h"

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
unsigned failing;

void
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

void
start_runtime(uint32_t gc_heap_size)
{
    RuntimeInitArgs args = { 0 };

    args.gc_heap_size = gc_heap_size;
    args.mem_alloc_type = Alloc_With_Allocator;
    args.mem_alloc_option.allocator.malloc_func = (void *)fuzz_malloc;
    args.mem_alloc_option.allocator.realloc_func = (void *)fuzz_realloc;
    args.mem_alloc_option.allocator.free_func = (void *)fuzz_free;
    if (!wasm_runtime_full_init(&args))
        finding("the runtime does not start");
    wasm_runtime_set_log_level(WASM_LOG_LEVEL_FATAL);
}

void
end_runtime(void)
{
    wasm_runtime_destroy();
    if (blocks > 0) {
        /* It says where they come from, and ends the process */
        __lsan_do_leak_check();
        finding("blocks that are left, with a pointer to them");
    }
}
