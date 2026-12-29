/*
 * Copyright (C) 2026 The authors of swasm.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#include "platform/platform_api_extension.h"
#include "platform/platform_api_vmcore.h"

int
os_mutex_init(korp_mutex *mutex)
{
    InitializeSRWLock(mutex);
    return BHT_OK;
}

int
os_mutex_destroy(korp_mutex *mutex)
{
    (void)mutex;
    return BHT_OK;
}

int
os_mutex_lock(korp_mutex *mutex)
{
    AcquireSRWLockExclusive(mutex);
    return BHT_OK;
}

int
os_mutex_unlock(korp_mutex *mutex)
{
    ReleaseSRWLockExclusive(mutex);
    return BHT_OK;
}

int
os_rwlock_init(korp_rwlock *lock)
{
    InitializeSRWLock(&lock->lock);
    lock->exclusive = false;
    return BHT_OK;
}

int
os_rwlock_rdlock(korp_rwlock *lock)
{
    AcquireSRWLockShared(&lock->lock);
    return BHT_OK;
}

int
os_rwlock_wrlock(korp_rwlock *lock)
{
    AcquireSRWLockExclusive(&lock->lock);
    lock->exclusive = true;
    return BHT_OK;
}

int
os_rwlock_unlock(korp_rwlock *lock)
{
    /* Only who has it exclusively changes `exclusive`, so it is stable here */
    if (lock->exclusive) {
        lock->exclusive = false;
        ReleaseSRWLockExclusive(&lock->lock);
    }
    else {
        ReleaseSRWLockShared(&lock->lock);
    }
    return BHT_OK;
}

int
os_rwlock_destroy(korp_rwlock *lock)
{
    (void)lock;
    return BHT_OK;
}

int
os_cond_init(korp_cond *cond)
{
    InitializeConditionVariable(cond);
    return BHT_OK;
}

int
os_cond_destroy(korp_cond *cond)
{
    (void)cond;
    return BHT_OK;
}

int
os_cond_wait(korp_cond *cond, korp_mutex *mutex)
{
    return SleepConditionVariableSRW(cond, mutex, INFINITE, 0) ? BHT_OK
                                                               : BHT_ERROR;
}

int
os_cond_reltimedwait(korp_cond *cond, korp_mutex *mutex, uint64 useconds)
{
    uint64 milliseconds = useconds / 1000 + (useconds % 1000 != 0);

    if (useconds == BHT_WAIT_FOREVER || milliseconds >= INFINITE)
        return os_cond_wait(cond, mutex);
    if (SleepConditionVariableSRW(cond, mutex, (DWORD)milliseconds, 0))
        return BHT_OK;
    return GetLastError() == ERROR_TIMEOUT ? BHT_TIMED_OUT : BHT_ERROR;
}

int
os_cond_signal(korp_cond *cond)
{
    WakeConditionVariable(cond);
    return BHT_OK;
}

korp_tid
os_self_thread(void)
{
    return GetCurrentThreadId();
}

/* The crate makes no thread: a module has no function of WASI for it, and the
   threads of a program that uses the crate are its own. */

int
os_thread_create(korp_tid *tid, thread_start_routine_t start, void *arg,
                 unsigned int stack_size)
{
    (void)tid;
    (void)start;
    (void)arg;
    (void)stack_size;
    return BHT_ERROR;
}

int
os_thread_join(korp_tid thread, void **retval)
{
    (void)thread;
    (void)retval;
    return BHT_ERROR;
}

int
os_thread_detach(korp_tid thread)
{
    (void)thread;
    return BHT_ERROR;
}

void
os_thread_exit(void *retval)
{
    (void)retval;
    assert(!"a thread that os_thread_create did not make");
    abort();
}

uint8 *
os_thread_get_stack_boundary(void)
{
    static os_thread_local_attribute uint8 *boundary = NULL;

    if (boundary == NULL) {
        ULONG_PTR low, high;
        /* with 0 it changes nothing, and says what the handler of a stack
           overflow keeps, as the one of Rust */
        ULONG kept = 0;

        GetCurrentThreadStackLimits(&low, &high);
        if (!SetThreadStackGuarantee(&kept))
            kept = 0;
        /* a page that is never usable, the ones of the guard and one more */
        boundary = (uint8 *)low + kept + 5 * (size_t)os_getpagesize();
    }
    return boundary;
}
