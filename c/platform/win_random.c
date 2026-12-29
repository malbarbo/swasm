/*
 * Copyright (C) 2026 The authors of swasm.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#include "platform/platform_api_extension.h"

#include <bcrypt.h>

__wasi_errno_t
os_random_buf(void *buf, size_t len)
{
    /* a memory of 4 GiB has one byte more than the count can say */
    while (len > 0) {
        ULONG part = len < UINT32_MAX ? (ULONG)len : UINT32_MAX;

        if (BCryptGenRandom(NULL, buf, part, BCRYPT_USE_SYSTEM_PREFERRED_RNG)
            != 0)
            return __WASI_EIO;
        buf = (uint8 *)buf + part;
        len -= part;
    }
    return __WASI_ESUCCESS;
}
