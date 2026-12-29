/*
 * Copyright (C) 2026 The authors of swasm.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#include "platform/platform_api_vmcore.h"

unsigned
os_getpagesize(void)
{
    static unsigned page_size;

    if (page_size == 0) {
        SYSTEM_INFO info;
        GetSystemInfo(&info);
        page_size = info.dwPageSize;
    }
    return page_size;
}

void *
os_mmap(void *hint, size_t size, int prot, int flags, os_file_handle file)
{
    (void)flags;
    (void)file;
    assert(prot == MMAP_PROT_NONE
           || prot == (MMAP_PROT_READ | MMAP_PROT_WRITE));
    return prot == MMAP_PROT_NONE
               ? VirtualAlloc(hint, size, MEM_RESERVE, PAGE_NOACCESS)
               : VirtualAlloc(hint, size, MEM_RESERVE | MEM_COMMIT,
                              PAGE_READWRITE);
}

void
os_munmap(void *addr, size_t size)
{
    /* it always gives back all that os_mmap took */
    (void)size;
    if (addr != NULL)
        VirtualFree(addr, 0, MEM_RELEASE);
}

int
os_mem_commit(void *addr, size_t size)
{
    /* no pages are an error for VirtualAlloc */
    return size == 0 || VirtualAlloc(addr, size, MEM_COMMIT, PAGE_READWRITE)
               ? 0
               : -1;
}
