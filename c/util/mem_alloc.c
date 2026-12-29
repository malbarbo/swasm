/*
 * Copyright (C) 2019 Intel Corporation.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 * Changed by the authors of swasm from the file of WAMR
 */

#include "util/mem_alloc.h"
#include <stdbool.h>

#include "util/ems_gc.h"

mem_allocator_t
mem_allocator_create(void *mem, uint32_t size)
{
    return gc_init_with_pool((char *)mem, size);
}

mem_allocator_t
mem_allocator_create_with_struct_and_pool(void *struct_buf,
                                          uint32_t struct_buf_size,
                                          void *pool_buf,
                                          uint32_t pool_buf_size)
{
    return gc_init_with_struct_and_pool((char *)struct_buf, struct_buf_size,
                                        pool_buf, pool_buf_size);
}

int
mem_allocator_destroy(mem_allocator_t allocator)
{
    return gc_destroy_with_pool((gc_handle_t)allocator);
}

uint32
mem_allocator_get_heap_struct_size()
{
    return gc_get_heap_struct_size();
}

void *
mem_allocator_malloc(mem_allocator_t allocator, uint32_t size)
{
    return gc_alloc_vo((gc_handle_t)allocator, size);
}

void *
mem_allocator_realloc(mem_allocator_t allocator, void *ptr, uint32_t size)
{
    return gc_realloc_vo((gc_handle_t)allocator, ptr, size);
}

void
mem_allocator_free(mem_allocator_t allocator, void *ptr)
{
    if (ptr)
        gc_free_vo((gc_handle_t)allocator, ptr);
}

#if BH_ENABLE_GC_VERIFY == 0
void *
mem_allocator_malloc_aligned(mem_allocator_t allocator, uint32_t size,
                             uint32_t alignment)
{
    return gc_alloc_vo_aligned((gc_handle_t)allocator, size, alignment);
}
#else
void *
mem_allocator_malloc_aligned_internal(mem_allocator_t allocator, uint32_t size,
                                      uint32_t alignment, const char *file,
                                      int line)
{
    return gc_alloc_vo_aligned_internal((gc_handle_t)allocator, size, alignment,
                                        file, line);
}
#endif

#if WASM_ENABLE_GC != 0
void *
mem_allocator_malloc_with_gc(mem_allocator_t allocator, uint32_t size)
{
    return gc_alloc_wo((gc_handle_t)allocator, size);
}

#if WASM_GC_MANUALLY != 0
void
mem_allocator_free_with_gc(mem_allocator_t allocator, void *ptr)
{
    if (ptr)
        gc_free_wo((gc_handle_t)allocator, ptr);
}
#endif

void
mem_allocator_enable_gc_reclaim(mem_allocator_t allocator, void *heap_owner)
{
    gc_enable_gc_reclaim((gc_handle_t)allocator, heap_owner);
}

void
mem_allocator_enable_growth(mem_allocator_t allocator, void *pool_end,
                            mem_allocator_commit_t commit)
{
    gc_enable_growth((gc_handle_t)allocator, (char *)pool_end, commit);
}

int
mem_allocator_add_root(mem_allocator_t allocator, WASMObjectRef obj)
{
    return gc_add_root((gc_handle_t)allocator, (gc_object_t)obj);
}

bool
mem_allocator_is_in_heap(mem_allocator_t allocator, WASMObjectRef obj)
{
    return gc_is_in_heap((gc_handle_t)allocator, (gc_object_t)obj);
}
#endif

int
mem_allocator_migrate(mem_allocator_t allocator, char *pool_buf_new,
                      uint32 pool_buf_size)
{
    return gc_migrate((gc_handle_t)allocator, pool_buf_new, pool_buf_size);
}

bool
mem_allocator_is_heap_corrupted(mem_allocator_t allocator)
{
    return gc_is_heap_corrupted((gc_handle_t)allocator);
}

bool
mem_allocator_get_alloc_info(mem_allocator_t allocator, void *mem_alloc_info)
{
    gc_heap_stats((gc_handle_t)allocator, mem_alloc_info, 3);
    return true;
}

#if WASM_ENABLE_GC != 0
bool
mem_allocator_set_gc_finalizer(mem_allocator_t allocator, void *obj,
                               gc_finalizer_t cb, void *data)
{
    return gc_set_finalizer((gc_handle_t)allocator, (gc_object_t)obj, cb, data);
}

void
mem_allocator_unset_gc_finalizer(mem_allocator_t allocator, void *obj)
{
    gc_unset_finalizer((gc_handle_t)allocator, (gc_object_t)obj);
}

#if WASM_ENABLE_GC_PERF_PROFILING != 0
void
mem_allocator_dump_perf_profiling(mem_allocator_t allocator)
{
    gc_dump_perf_profiling((gc_handle_t)allocator);
}
#endif

#endif
