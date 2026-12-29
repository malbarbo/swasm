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

#include "platform/platform_api_extension.h"
#include "platform/libc_errno.h"

#ifdef __APPLE__

__wasi_errno_t
os_random_buf(void *buf, size_t len)
{
    arc4random_buf(buf, len);
    return __WASI_ESUCCESS;
}

/* GLIBC has it from 2.25 */
#elif defined(__linux__)                     \
    && (!defined(__GLIBC__) || __GLIBC__ > 2 \
        || __GLIBC__ == 2 && __GLIBC_MINOR__ >= 25)

#include <sys/random.h>

__wasi_errno_t
os_random_buf(void *buf, size_t len)
{
    for (;;) {
        ssize_t x = getrandom(buf, len, 0);
        if (x < 0) {
            if (errno == EINTR)
                continue;
            return convert_errno(errno);
        }
        if ((size_t)x == len)
            break;
        buf = (void *)((unsigned char *)buf + x);
        len -= (size_t)x;
    }
    return __WASI_ESUCCESS;
}

#else

static int urandom = -1;
static __wasi_errno_t urandom_error = __WASI_ESUCCESS;

static void
open_urandom(void)
{
    urandom = open("/dev/urandom", O_RDONLY);
    if (urandom < 0)
        urandom_error = convert_errno(errno);
}

__wasi_errno_t
os_random_buf(void *buf, size_t len)
{
    static pthread_once_t open_once = PTHREAD_ONCE_INIT;
    int pthread_ret = pthread_once(&open_once, open_urandom);

    if (pthread_ret != 0)
        return convert_errno(pthread_ret);

    if (urandom < 0)
        return urandom_error;

    size_t bytes_read = 0;

    while (bytes_read < len) {
        ssize_t bytes_read_now =
            read(urandom, buf + bytes_read, len - bytes_read);

        if (bytes_read_now < 0)
            return convert_errno(errno);

        bytes_read += (size_t)bytes_read_now;
    }

    return __WASI_ESUCCESS;
}

#endif
