/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* XNU-only platform adapter. No keyboard/GPU policy or MMIO access lives here. */
#include "yudi_rsc_runtime.h"

#ifndef YUDI_RSC_RUNTIME_HOST
#include <IOKit/IOLocks.h>

static void rsc_lock_lock(void *context)
{
    IORecursiveLockLock(static_cast<IORecursiveLock *>(context));
}

static void rsc_lock_unlock(void *context)
{
    IORecursiveLockUnlock(static_cast<IORecursiveLock *>(context));
}

static unsigned rsc_lock_have(void *context)
{
    return IORecursiveLockHaveLock(static_cast<const IORecursiveLock *>(context));
}
#endif

extern "C" int yudi_rsc_platform_lock_alloc(YudiIccRuntimeOps *ops)
{
    if (!ops) return YUDI_IL_ERR_INPUT;
#ifdef YUDI_RSC_RUNTIME_HOST
    /* Host tests install their own platform allocator. */
    return YUDI_IL_ERR_RUNTIME_UNINITIALIZED;
#else
    IORecursiveLock *lock = IORecursiveLockAlloc();
    if (!lock) return YUDI_IL_ERR_RUNTIME_UNINITIALIZED;
    ops->context = lock;
    ops->lock = rsc_lock_lock;
    ops->unlock = rsc_lock_unlock;
    ops->have_lock = rsc_lock_have;
    return YUDI_IL_OK;
#endif
}
