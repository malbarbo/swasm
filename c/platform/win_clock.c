/*
 * Copyright (C) 2026 The authors of swasm.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#include "platform/platform_api_extension.h"
#include "platform/platform_api_vmcore.h"
#include "platform/win_time.h"

#define SECOND ((uint64)1000000000)

static uint64
counter_frequency(void)
{
    LARGE_INTEGER frequency;

    /* it never fails, nor does the counter */
    QueryPerformanceFrequency(&frequency);
    return (uint64)frequency.QuadPart;
}

static uint64
monotonic_time(void)
{
    LARGE_INTEGER counter;
    uint64 frequency = counter_frequency(), count;

    QueryPerformanceCounter(&counter);
    count = (uint64)counter.QuadPart;
    /* the whole count in nanoseconds does not fit in 64 bits */
    return count / frequency * SECOND + count % frequency * SECOND / frequency;
}

uint64
os_time_get_boot_us(void)
{
    return monotonic_time() / 1000;
}

__wasi_errno_t
os_clock_res_get(__wasi_clockid_t clock_id, __wasi_timestamp_t *resolution)
{
    switch (clock_id) {
        case __WASI_CLOCK_REALTIME:
            *resolution = TICK;
            return __WASI_ESUCCESS;
        case __WASI_CLOCK_MONOTONIC:
        {
            uint64 frequency = counter_frequency();
            *resolution = frequency < SECOND ? SECOND / frequency : 1;
            return __WASI_ESUCCESS;
        }
        case __WASI_CLOCK_PROCESS_CPUTIME_ID:
        case __WASI_CLOCK_THREAD_CPUTIME_ID:
        {
            /* the time between two interrupts of the clock */
            DWORD adjustment, increment;
            BOOL disabled;

            if (!GetSystemTimeAdjustment(&adjustment, &increment, &disabled))
                return __WASI_EINVAL;
            *resolution = (uint64)increment * TICK;
            return __WASI_ESUCCESS;
        }
        default:
            return __WASI_EINVAL;
    }
}

__wasi_errno_t
os_clock_time_get(__wasi_clockid_t clock_id, __wasi_timestamp_t precision,
                  __wasi_timestamp_t *time)
{
    FILETIME created, exited, kernel, user;
    BOOL got;

    (void)precision;
    switch (clock_id) {
        case __WASI_CLOCK_REALTIME:
        {
            FILETIME now;
            GetSystemTimePreciseAsFileTime(&now);
            *time = timestamp_of_ticks(filetime_ticks(now));
            return __WASI_ESUCCESS;
        }
        case __WASI_CLOCK_MONOTONIC:
            *time = monotonic_time();
            return __WASI_ESUCCESS;
        case __WASI_CLOCK_PROCESS_CPUTIME_ID:
            got = GetProcessTimes(GetCurrentProcess(), &created, &exited,
                                  &kernel, &user);
            break;
        case __WASI_CLOCK_THREAD_CPUTIME_ID:
            got = GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel,
                                 &user);
            break;
        default:
            return __WASI_EINVAL;
    }
    if (!got)
        return __WASI_EINVAL;
    /* these two are lengths, and not dates */
    *time = (filetime_ticks(kernel) + filetime_ticks(user)) * TICK;
    return __WASI_ESUCCESS;
}

int
os_usleep(uint32 usec)
{
    Sleep(usec / 1000 + (usec % 1000 != 0));
    return 0;
}
