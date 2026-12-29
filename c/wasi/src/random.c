// Part of the Wasmtime Project, under the Apache License v2.0 with LLVM
// Exceptions. See
// https://github.com/bytecodealliance/wasmtime/blob/main/LICENSE for license
// information.
//
// Significant parts of this file are derived from cloudabi-utils. See
// https://github.com/bytecodealliance/wasmtime/blob/main/lib/wasi/sandboxed-system-primitives/src/LICENSE
// for license information.
//
// The upstream file contains the following copyright notice:
//
// Copyright (c) 2016 Nuxi, https://nuxi.nl/
// Changed by the authors of swasm from the file of WAMR

#include "wasi/src/ssp_config.h"
#include "util/bh_platform.h"
#include "platform/platform_api_extension.h"
#include "wasi/src/random.h"

// Calculates a random number within the range [0, upper - 1] without
// any modulo bias.
//
// The function below repeatedly obtains a random number from
// arc4random() until it lies within the range [2^k % upper, 2^k). As
// this range has length k * upper, we can safely obtain a number
// without any modulo bias.
__wasi_errno_t
random_uniform(uintmax_t upper, uintmax_t *out)
{
    // Compute 2^k % upper
    //      == (2^k - upper) % upper
    //      == -upper % upper.
    uintmax_t lower = -upper % upper;
    for (;;) {
        uintmax_t value;
        __wasi_errno_t error = os_random_buf(&value, sizeof(value));

        if (error != __WASI_ESUCCESS)
            return error;

        if (value >= lower) {
            *out = value % upper;
            return error;
        }
    }
}
