/*
 * Copyright (C) 2019 Intel Corporation.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/* A library for LD_PRELOAD that moves the start of the wasm stack of the runner
   by STACK_START bytes, less than a page. run.py uses it. */

#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>

/* The stack is inside a block that only its size tells apart: that of
   --stack-size=67108864 and of what the exec env has before the stack. */
#define STACK_SIZE ((size_t)64 << 20)
#define MAX_HEADER_SIZE ((size_t)1 << 20)
#define PAGE_SIZE 4096

/* The block that is moved now: the runner frees one before it allocates
 * another. */
static char *real_block;
static char *moved_block;
static unsigned moved_count;

void *
malloc(size_t size)
{
    static void *(*next_malloc)(size_t);

    if (!next_malloc)
        next_malloc = dlsym(RTLD_NEXT, "malloc");
    if (size < STACK_SIZE || size > STACK_SIZE + MAX_HEADER_SIZE)
        return next_malloc(size);

    if (moved_block) {
        fprintf(stderr, "stack_start: two stacks at the same time\n");
        abort();
    }
    if (!(real_block = next_malloc(size + PAGE_SIZE)))
        return NULL;
    moved_block = real_block + atoi(getenv("STACK_START"));
    moved_count++;
    return moved_block;
}

void
free(void *block)
{
    static void (*next_free)(void *);

    if (!next_free)
        next_free = dlsym(RTLD_NEXT, "free");
    if (block && block == moved_block) {
        block = real_block;
        moved_block = NULL;
    }
    next_free(block);
}

__attribute__((destructor)) static void
report(void)
{
    fprintf(stderr, "stack_start: moved %u\n", moved_count);
}
