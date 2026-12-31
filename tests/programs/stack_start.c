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
#include <sys/mman.h>

/* The stack is inside a block that only its size tells apart: that of
   --stack-size=67108864 and of what the exec env has before the stack. The
   block is mapped, or of malloc in an older runner. A page of a linear memory
   has 64 KiB, so no linear memory has a size between the two limits. */
#define STACK_SIZE ((size_t)64 << 20)
#define MAX_HEADER_SIZE ((size_t)64 << 10)
#define PAGE_SIZE 4096

/* The block that is moved now: the runner frees one before it allocates
 * another. */
static char *real_block;
static char *moved_block;
static unsigned moved_count;

static int
has_stack(size_t size)
{
    return size > STACK_SIZE && size < STACK_SIZE + MAX_HEADER_SIZE;
}

/* Keep a block that has a page more than what was asked, and give the start
   that the runner sees. */
static void *
move(char *block)
{
    if (moved_block) {
        fprintf(stderr, "stack_start: two stacks at the same time\n");
        abort();
    }
    real_block = block;
    moved_block = real_block + atoi(getenv("STACK_START"));
    moved_count++;
    return moved_block;
}

void *
malloc(size_t size)
{
    static void *(*next_malloc)(size_t);
    char *block;

    if (!next_malloc)
        next_malloc = dlsym(RTLD_NEXT, "malloc");
    if (!has_stack(size))
        return next_malloc(size);
    block = next_malloc(size + PAGE_SIZE);
    return block ? move(block) : NULL;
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

void *
mmap(void *hint, size_t size, int prot, int flags, int file, off_t offset)
{
    static void *(*next_mmap)(void *, size_t, int, int, int, off_t);
    char *block;

    if (!next_mmap)
        next_mmap = dlsym(RTLD_NEXT, "mmap");
    if (!has_stack(size) || !(flags & MAP_ANONYMOUS))
        return next_mmap(hint, size, prot, flags, file, offset);
    block = next_mmap(hint, size + PAGE_SIZE, prot, flags, file, offset);
    return block != MAP_FAILED ? move(block) : MAP_FAILED;
}

int
munmap(void *block, size_t size)
{
    static int (*next_munmap)(void *, size_t);

    if (!next_munmap)
        next_munmap = dlsym(RTLD_NEXT, "munmap");
    if (block && block == moved_block) {
        block = real_block;
        size += PAGE_SIZE;
        moved_block = NULL;
    }
    return next_munmap(block, size);
}

__attribute__((destructor)) static void
report(void)
{
    fprintf(stderr, "stack_start: moved %u\n", moved_count);
}
