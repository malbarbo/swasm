/*
 * Copyright (C) 2026 The authors of swasm.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/* The types of the system on Windows, for platform_internal.h */

#ifndef _WIN_INTERNAL_H
#define _WIN_INTERNAL_H

/* Windows 10, the oldest one of Rust */
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <malloc.h>
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <time.h>

#ifndef PATH_MAX
#define PATH_MAX MAX_PATH
#endif

typedef SSIZE_T ssize_t;

#define BH_APPLET_PRESERVED_STACK_SIZE (32 * 1024)
#define BH_THREAD_DEFAULT_PRIORITY 0

typedef DWORD korp_tid;
typedef DWORD korp_thread;
typedef SRWLOCK korp_mutex;
typedef CONDITION_VARIABLE korp_cond;
typedef HANDLE korp_sem;
typedef struct {
    SRWLOCK lock;
    /* who unlocks it does not say how it was locked */
    bool exclusive;
} korp_rwlock;

#define OS_THREAD_MUTEX_INITIALIZER SRWLOCK_INIT

#define os_thread_local_attribute _Thread_local

/* os_mmap with MMAP_PROT_NONE only reserves address space, and os_mem_commit
   makes pages of it usable: a GC heap can grow in place */
#define OS_ENABLE_MEM_RESERVE

unsigned
os_getpagesize(void);

/* Make reserved pages usable. 0 is a success. */
int
os_mem_commit(void *addr, size_t size);

#define strtok_r strtok_s
#define sched_yield() (SwitchToThread(), 0)
#define htonl(x) __builtin_bswap32(x)
#define ntohl(x) __builtin_bswap32(x)
#define htons(x) __builtin_bswap16(x)
#define ntohs(x) __builtin_bswap16(x)

/* An open file, a pipe, a console or another device */
typedef struct os_file *os_file_handle;
typedef HANDLE os_raw_file_handle;
typedef struct os_listed_dir *os_dir_stream;
#define bh_socket_t os_file_handle

static inline os_file_handle
os_get_invalid_handle(void)
{
    return NULL;
}

/* The components of a path that a module gives */
#define OS_PATH_SEPARATORS "/\\"

/* poll, whose names winsock2.h also has */
#define POLLIN 0x1
#define POLLOUT 0x4
#define POLLERR 0x8
#define POLLHUP 0x10
#define POLLNVAL 0x20
#define FIONREAD 1
typedef struct {
    os_file_handle fd;
    short events, revents;
} os_poll_file_handle;
typedef size_t os_nfds_t;

#endif /* end of _WIN_INTERNAL_H */
