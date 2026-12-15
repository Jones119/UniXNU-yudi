/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_rsc_runtime.h"

static YudiIccRuntime g_runtime;
static volatile uint32_t g_init_state;
static YudiRscWriterInfo g_writers[YUDI_RSC_MAX_WRITERS];

static int init_once(void)
{
    uint32_t state = __atomic_load_n(&g_init_state, __ATOMIC_ACQUIRE);
    uint32_t expected = YUDI_RSC_RUNTIME_UNINITIALIZED;
    YudiIccRuntimeOps ops;
    int rc;

    if (state == YUDI_RSC_RUNTIME_READY) return YUDI_IL_OK;
    if (state == YUDI_RSC_RUNTIME_FAILED)
        return YUDI_IL_ERR_RUNTIME_UNINITIALIZED;
    if (state == YUDI_RSC_RUNTIME_INITIALIZING) {
        /* Platform allocation is short and must not be recursively entered by
         * another writer. Spin only on this init state, never on an RSC lease. */
        while (__atomic_load_n(&g_init_state, __ATOMIC_ACQUIRE) ==
               YUDI_RSC_RUNTIME_INITIALIZING) {
        }
        return __atomic_load_n(&g_init_state, __ATOMIC_ACQUIRE) ==
               YUDI_RSC_RUNTIME_READY ? YUDI_IL_OK :
               YUDI_IL_ERR_RUNTIME_UNINITIALIZED;
    }
    if (!__atomic_compare_exchange_n(&g_init_state, &expected,
                                     YUDI_RSC_RUNTIME_INITIALIZING, 0,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        while (__atomic_load_n(&g_init_state, __ATOMIC_ACQUIRE) ==
               YUDI_RSC_RUNTIME_INITIALIZING) {
        }
        return __atomic_load_n(&g_init_state, __ATOMIC_ACQUIRE) ==
               YUDI_RSC_RUNTIME_READY ? YUDI_IL_OK :
               YUDI_IL_ERR_RUNTIME_UNINITIALIZED;
    }

    for (unsigned i = 0; i < YUDI_RSC_MAX_WRITERS; ++i) {
        g_writers[i].writer_id = i + 1;
        g_writers[i].drv = YUDI_RSC_DRV_APPS;
        g_writers[i].registered = 0;
        g_writers[i].uses_same_lock_entry = 0;
    }
    rc = yudi_rsc_platform_lock_alloc(&ops);
    if (rc == 0)
        rc = yudi_il_runtime_init(&g_runtime, YUDI_RSC_LOCK_DOMAIN_APPS,
                                  YUDI_RSC_DRV_APPS, &ops);
    __atomic_store_n(&g_init_state,
                     rc == 0 ? YUDI_RSC_RUNTIME_READY :
                     YUDI_RSC_RUNTIME_FAILED, __ATOMIC_RELEASE);
    return rc;
}

int yudi_rsc_runtime_initialize(void)
{
    return init_once();
}

unsigned yudi_rsc_runtime_available(void)
{
    return __atomic_load_n(&g_init_state, __ATOMIC_ACQUIRE) ==
           YUDI_RSC_RUNTIME_READY;
}

uint32_t yudi_rsc_runtime_init_state(void)
{
    return __atomic_load_n(&g_init_state, __ATOMIC_ACQUIRE);
}

int yudi_rsc_runtime_register_writer(uint32_t writer_id, uint32_t drv,
                                     unsigned uses_same_lock_entry)
{
    YudiRscWriterInfo *w;
    uint32_t expected;
    int rc = init_once();
    if (rc != 0) return rc;
    if (writer_id == 0 || writer_id > YUDI_RSC_MAX_WRITERS ||
        drv != YUDI_RSC_DRV_APPS)
        return YUDI_IL_ERR_RUNTIME_DOMAIN;
    w = &g_writers[writer_id - 1];
    if (__atomic_load_n(&w->drv, __ATOMIC_ACQUIRE) != drv)
        return YUDI_IL_ERR_RUNTIME_DOMAIN;
    /* Registration is idempotent and never clears lease/TCS state.  A known
     * observer may later upgrade 0 -> 1 when its lock entry is implemented;
     * downgrading an active same-lock writer is rejected. */
    if (__atomic_load_n(&w->registered, __ATOMIC_ACQUIRE)) {
        if (!uses_same_lock_entry &&
            __atomic_load_n(&w->uses_same_lock_entry, __ATOMIC_ACQUIRE))
            return YUDI_IL_ERR_RUNTIME_OWNER;
        if (uses_same_lock_entry)
            __atomic_store_n(&w->uses_same_lock_entry, 1, __ATOMIC_RELEASE);
        return YUDI_IL_OK;
    }
    __atomic_store_n(&w->uses_same_lock_entry,
                     uses_same_lock_entry != 0, __ATOMIC_RELEASE);
    expected = 0;
    if (!__atomic_compare_exchange_n(&w->registered, &expected, 1, 0,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        if (!uses_same_lock_entry &&
            __atomic_load_n(&w->uses_same_lock_entry, __ATOMIC_ACQUIRE))
            return YUDI_IL_ERR_RUNTIME_OWNER;
        if (uses_same_lock_entry)
            __atomic_store_n(&w->uses_same_lock_entry, 1, __ATOMIC_RELEASE);
    }
    return YUDI_IL_OK;
}

int yudi_rsc_runtime_writer_info(uint32_t writer_id, YudiRscWriterInfo *out)
{
    const YudiRscWriterInfo *w;
    if (!out || writer_id == 0 || writer_id > YUDI_RSC_MAX_WRITERS)
        return YUDI_IL_ERR_INPUT;
    w = &g_writers[writer_id - 1];
    out->writer_id = writer_id;
    out->drv = __atomic_load_n(&w->drv, __ATOMIC_ACQUIRE);
    out->uses_same_lock_entry =
        __atomic_load_n(&w->uses_same_lock_entry, __ATOMIC_ACQUIRE);
    out->registered = __atomic_load_n(&w->registered, __ATOMIC_ACQUIRE);
    return YUDI_IL_OK;
}

uint32_t yudi_rsc_runtime_same_drv_unregistered_count(void)
{
    uint32_t count = 0;
    /* GPU power and clock are known same-DRV writers but have not entered the
     * shared lock entry. ICC is not counted until a real writer is installed. */
    for (uint32_t id = YUDI_RSC_WRITER_GPU_POWER;
         id <= YUDI_RSC_WRITER_GPU_CLOCK; ++id) {
        const YudiRscWriterInfo *w = &g_writers[id - 1];
        if (!__atomic_load_n(&w->registered, __ATOMIC_ACQUIRE) ||
            !__atomic_load_n(&w->uses_same_lock_entry, __ATOMIC_ACQUIRE))
            ++count;
    }
    return count;
}

int yudi_rsc_runtime_acquire(const YudiIccLeaseAcquire *acquire)
{
    int rc = init_once();
    if (rc != 0) return rc;
    if (!acquire || acquire->drv != YUDI_RSC_DRV_APPS)
        return YUDI_IL_ERR_RUNTIME_DOMAIN;
    if (acquire->owner_id == 0 ||
        acquire->owner_id > YUDI_RSC_MAX_WRITERS ||
        !__atomic_load_n(&g_writers[acquire->owner_id - 1].registered,
                         __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&g_writers[acquire->owner_id - 1].uses_same_lock_entry,
                          __ATOMIC_ACQUIRE))
        return YUDI_IL_ERR_RUNTIME_OWNER;
    return yudi_il_runtime_acquire(&g_runtime, acquire);
}

int yudi_rsc_runtime_bind(uint32_t owner_id, uint32_t tcs)
{
    if (!yudi_rsc_runtime_available())
        return YUDI_IL_ERR_RUNTIME_UNINITIALIZED;
    if (owner_id == 0 || owner_id > YUDI_RSC_MAX_WRITERS)
        return YUDI_IL_ERR_RUNTIME_OWNER;
    return yudi_il_runtime_bind_tcs(&g_runtime, owner_id, tcs);
}

int yudi_rsc_runtime_release(uint32_t owner_id, unsigned cleanup_complete)
{
    if (!yudi_rsc_runtime_available())
        return YUDI_IL_ERR_RUNTIME_UNINITIALIZED;
    if (owner_id == 0 || owner_id > YUDI_RSC_MAX_WRITERS)
        return YUDI_IL_ERR_RUNTIME_OWNER;
    return yudi_il_runtime_release(&g_runtime, owner_id, cleanup_complete);
}

unsigned yudi_rsc_runtime_tcs_available(uint32_t tcs)
{
    if (!yudi_rsc_runtime_available()) return 0;
    return yudi_il_runtime_tcs_available(&g_runtime, tcs);
}

const YudiIccRuntime *yudi_rsc_runtime_snapshot(void)
{
    return &g_runtime;
}
