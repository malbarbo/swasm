/*
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#include "gtest/gtest.h"

#include <cstdint>
#include <cstring>

#include "ems_gc.h"

/* A build with no GC has no count nor time of the collections */
TEST(HeapStats, EachOneIsWritten)
{
    static uint64_t buffer[1024];
    gc_handle_t heap = gc_init_with_pool((char *)buffer, sizeof(buffer));
    uint32 stats[GC_STAT_MAX];

    ASSERT_NE(nullptr, heap);
    memset(stats, 0xff, sizeof(stats));
    EXPECT_EQ(heap, gc_heap_stats(heap, stats, GC_STAT_MAX));
    EXPECT_LT(0u, stats[GC_STAT_TOTAL]);
    EXPECT_EQ(0u, stats[GC_STAT_COUNT]);
    EXPECT_EQ(0u, stats[GC_STAT_TIME]);
    gc_destroy_with_pool(heap);
}
