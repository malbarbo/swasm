/*
 * Copyright (C) 2026 The authors of swasm.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/* The time of Windows: ticks of 100 nanoseconds from the year 1601 */

#ifndef _WIN_TIME_H
#define _WIN_TIME_H

#include "platform/platform_common.h"

#define TICK ((uint64)100)
/* 134774 days, from 1601 to 1970 */
#define TICKS_TO_1970 ((uint64)134774 * 86400 * 10000000)

static inline uint64
filetime_ticks(FILETIME time)
{
    return (uint64)time.dwHighDateTime << 32 | time.dwLowDateTime;
}

/* The nanoseconds from 1970, as in WASI. As on the other systems a time before
   is 0, and one that does not fit is the last. */
static inline uint64
timestamp_of_ticks(uint64 ticks)
{
    if (ticks < TICKS_TO_1970)
        return 0;
    ticks -= TICKS_TO_1970;
    return ticks > UINT64_MAX / TICK ? UINT64_MAX : ticks * TICK;
}

/* Any time of WASI fits */
static inline uint64
ticks_of_timestamp(uint64 timestamp)
{
    return timestamp / TICK + TICKS_TO_1970;
}

#endif /* end of _WIN_TIME_H */
