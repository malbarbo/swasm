/*
 * Copyright (C) 2019 Intel Corporation. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#pragma once

#include <cstdlib>
#include <cstring>

#include "gtest/gtest.h"
#include "module_bytes.h"
#include "wasm_export.h"

/* An allocator for the runtime that counts the blocks alive and fails the
   allocation that comes after failing_alloc_after others, when it is not
   negative */
inline int64_t failing_alloc_live_blocks;
inline int failing_alloc_after = -1;

inline void *
failing_alloc_malloc(unsigned int size)
{
    if (failing_alloc_after >= 0 && failing_alloc_after-- == 0)
        return NULL;
    void *p = malloc(size);
    if (p)
        failing_alloc_live_blocks++;
    return p;
}

inline void *
failing_alloc_realloc(void *ptr, unsigned int size)
{
    if (failing_alloc_after >= 0 && failing_alloc_after-- == 0)
        return NULL;
    void *p = realloc(ptr, size);
    if (p && !ptr)
        failing_alloc_live_blocks++;
    return p;
}

inline void
failing_alloc_free(void *ptr)
{
    if (ptr)
        failing_alloc_live_blocks--;
    free(ptr);
}

inline MemAllocOption
failing_alloc_option()
{
    MemAllocOption option;

    memset(&option, 0, sizeof(option));
    option.allocator.malloc_func = (void *)failing_alloc_malloc;
    option.allocator.realloc_func = (void *)failing_alloc_realloc;
    option.allocator.free_func = (void *)failing_alloc_free;
    return option;
}

/* Initialize the runtime with the allocator above */
inline bool
failing_alloc_runtime_init()
{
    RuntimeInitArgs init_args;

    memset(&init_args, 0, sizeof(init_args));
    init_args.mem_alloc_type = Alloc_With_Allocator;
    init_args.mem_alloc_option = failing_alloc_option();
    failing_alloc_after = -1;
    return wasm_runtime_full_init(&init_args);
}

/* Fails the allocation of call that comes after n others. Returns whether call
   got to it. */
template<typename Call>
inline bool
fails_allocation(int n, Call call)
{
    failing_alloc_after = n;
    call();
    bool failed = failing_alloc_after < 0;
    failing_alloc_after = -1;
    return failed;
}

/* A test whose runtime has the allocator above */
class FailingAllocTest : public testing::Test
{
  protected:
    virtual void SetUp() { ASSERT_TRUE(failing_alloc_runtime_init()); }

    virtual void TearDown() { wasm_runtime_destroy(); }
};

/* Load wasm failing each allocation of the load in turn, until a load needs
   no more: whichever fails, the module is refused or does without it, and
   nothing leaks. Returns how many loads were refused. */
inline uint32_t
load_failing_each_allocation(const Bytes &wasm)
{
    int64_t blocks = failing_alloc_live_blocks;
    bool failed = true;
    uint32_t refused = 0;

    for (int n = 0; failed; n++) {
        /* the loader may write into the bytes */
        Bytes bytes = wasm;
        WASMError error = {};
        failing_alloc_after = n;
        wasm_module_t module =
            wasm_runtime_load(bytes.data(), (uint32_t)bytes.size(), &error);
        failed = failing_alloc_after < 0;
        failing_alloc_after = -1;
        if (module)
#if defined(WASM_ENABLE_MULTI_MODULE) && WASM_ENABLE_MULTI_MODULE != 0
            wasm_runtime_unload_registered_module(module);
#else
            wasm_runtime_unload(module);
#endif
        else {
            EXPECT_TRUE(failed) << error.text;
            EXPECT_EQ(error.kind, WASM_ERROR_NO_MEMORY) << error.text;
            refused++;
        }
        EXPECT_EQ(failing_alloc_live_blocks, blocks) << n;
    }
    return refused;
}
