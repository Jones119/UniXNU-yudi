/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_rsc_runtime.h"

static YudiIccRuntime g_runtime;
static volatile uint32_t g_init_state;
static YudiRscWriterInfo g_writers[YUDI_RSC_MAX_WRITERS];
/* registered and uses_same_lock_entry are one atomic state.  SAME is monotonic.
 * A later observer registration preserves it instead of clearing it. */
#define WRITER_STATE_REGISTERED (1u << 0)
#define WRITER_STATE_SAME_LOCK  (1u << 1)
static uint32_t g_writer_states[YUDI_RSC_MAX_WRITERS];
static int32_t g_last_release_rc;
static uint32_t g_last_release_owner;
static uint32_t g_last_release_tcs = YUDI_IL_TCS_ANY;
static uint32_t g_last_release_cleanup_complete;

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
        g_writer_states[i] = 0;
    }
    rc = yudi_rsc_platform_lock_alloc(&ops);
    if (rc == 0)
        rc = yudi_il_runtime_init(&g_runtime,
                                  YUDI_IL_PURPOSE_BOOT_LOCAL_MUTEX,
                                  YUDI_RSC_LOCK_DOMAIN_APPS,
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
    uint32_t *state;
    uint32_t observed;
    uint32_t wanted = WRITER_STATE_REGISTERED |
                      (uses_same_lock_entry ? WRITER_STATE_SAME_LOCK : 0);
    int rc = init_once();
    if (rc != 0) return rc;
    if (writer_id == 0 || writer_id > YUDI_RSC_MAX_WRITERS ||
        drv != YUDI_RSC_DRV_APPS ||
        g_writers[writer_id - 1].drv != drv)
        return YUDI_IL_ERR_RUNTIME_DOMAIN;
    state = &g_writer_states[writer_id - 1];
    observed = __atomic_load_n(state, __ATOMIC_ACQUIRE);
    for (;;) {
        /* OR only adds bits: registration is idempotent and SAME_LOCK cannot
         * be downgraded by a concurrent/late observer registration. */
        const uint32_t updated = observed | wanted;
        if (updated == observed) return YUDI_IL_OK;
        if (__atomic_compare_exchange_n(state, &observed, updated, 0,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            return YUDI_IL_OK;
    }
}

int yudi_rsc_runtime_writer_info(uint32_t writer_id, YudiRscWriterInfo *out)
{
    uint32_t state;
    if (!out || writer_id == 0 || writer_id > YUDI_RSC_MAX_WRITERS)
        return YUDI_IL_ERR_INPUT;
    state = __atomic_load_n(&g_writer_states[writer_id - 1], __ATOMIC_ACQUIRE);
    out->writer_id = writer_id;
    out->drv = g_writers[writer_id - 1].drv;
    out->registered = (state & WRITER_STATE_REGISTERED) != 0;
    out->uses_same_lock_entry = (state & WRITER_STATE_SAME_LOCK) != 0;
    return YUDI_IL_OK;
}

uint32_t yudi_rsc_runtime_same_drv_unregistered_count(void)
{
    uint32_t count = 0;
    /* Keyboard, GPU power and GPU clock are the three known same-DRV writers
     * in this boot.  ICC is counted by its future real transport registration,
     * not by this boot-local writer census. */
    for (uint32_t id = YUDI_RSC_WRITER_KEYBOARD;
         id <= YUDI_RSC_WRITER_GPU_CLOCK; ++id) {
        const uint32_t state =
            __atomic_load_n(&g_writer_states[id - 1], __ATOMIC_ACQUIRE);
        if (!(state & WRITER_STATE_REGISTERED) ||
            !(state & WRITER_STATE_SAME_LOCK))
            ++count;
    }
    return count;
}

int yudi_rsc_runtime_registry_snapshot(YudiRscRegistrySnapshot *out)
{
    if (!out) return YUDI_IL_ERR_INPUT;
    for (unsigned i = 0; i < sizeof(*out); ++i)
        ((unsigned char *)out)[i] = 0;
    out->init_state = yudi_rsc_runtime_init_state();
    out->unregistered_known_writers =
        yudi_rsc_runtime_same_drv_unregistered_count();
    out->lease_state = (uint32_t)g_runtime.state;
    out->owner_id = g_runtime.owner_id;
    out->tcs = g_runtime.tcs;
    out->release_count = g_runtime.release_count;
    out->retained_count = g_runtime.retained_count;
    out->last_release_rc = __atomic_load_n(&g_last_release_rc,
                                            __ATOMIC_ACQUIRE);
    out->last_release_owner = __atomic_load_n(&g_last_release_owner,
                                              __ATOMIC_ACQUIRE);
    out->last_release_tcs = __atomic_load_n(&g_last_release_tcs,
                                            __ATOMIC_ACQUIRE);
    out->last_release_cleanup_complete =
        __atomic_load_n(&g_last_release_cleanup_complete, __ATOMIC_ACQUIRE);
    for (unsigned tcs = 0; tcs < YUDI_IL_TCS_COUNT; ++tcs)
        out->tcs_blocked[tcs] = g_runtime.tcs_blocked[tcs];
    for (uint32_t id = YUDI_RSC_WRITER_KEYBOARD;
         id <= YUDI_RSC_WRITER_GPU_CLOCK; ++id) {
        const uint32_t state = __atomic_load_n(&g_writer_states[id - 1],
                                               __ATOMIC_ACQUIRE);
        YudiRscWriterObservation *writer = &out->writers[id - 1];
        writer->registered = (state & WRITER_STATE_REGISTERED) != 0;
        writer->same_lock = (state & WRITER_STATE_SAME_LOCK) != 0;
        writer->drv = g_writers[id - 1].drv;
    }
    return YUDI_IL_OK;
}

int yudi_rsc_runtime_acquire(const YudiIccLeaseAcquire *acquire)
{
    int rc = init_once();
    if (rc != 0) return rc;
    if (!acquire) return YUDI_IL_ERR_INPUT;
    if (acquire->purpose != YUDI_IL_PURPOSE_BOOT_LOCAL_MUTEX)
        return YUDI_IL_ERR_PURPOSE;
    if (acquire->drv != YUDI_RSC_DRV_APPS)
        return YUDI_IL_ERR_RUNTIME_DOMAIN;
    if (acquire->owner_id == 0 ||
        acquire->owner_id > YUDI_RSC_MAX_WRITERS)
        return YUDI_IL_ERR_RUNTIME_OWNER;
    {
        const uint32_t state = __atomic_load_n(
            &g_writer_states[acquire->owner_id - 1], __ATOMIC_ACQUIRE);
        if ((state & (WRITER_STATE_REGISTERED | WRITER_STATE_SAME_LOCK)) !=
            (WRITER_STATE_REGISTERED | WRITER_STATE_SAME_LOCK))
            return YUDI_IL_ERR_RUNTIME_OWNER;
    }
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
    const uint32_t release_tcs = g_runtime.tcs;
    const int rc = yudi_il_runtime_release(&g_runtime, owner_id,
                                           cleanup_complete);
    __atomic_store_n(&g_last_release_tcs, release_tcs, __ATOMIC_RELEASE);
    __atomic_store_n(&g_last_release_owner, owner_id, __ATOMIC_RELEASE);
    __atomic_store_n(&g_last_release_cleanup_complete,
                     cleanup_complete != 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_last_release_rc, rc, __ATOMIC_RELEASE);
    return rc;
}

int yudi_rsc_runtime_abandon_after_release_failure(uint32_t owner_id)
{
    if (!yudi_rsc_runtime_available() || owner_id == 0 ||
        owner_id > YUDI_RSC_MAX_WRITERS ||
        g_runtime.owner_id != owner_id ||
        g_runtime.state != YUDI_IL_LEASE_HELD)
        return YUDI_IL_ERR_RUNTIME_OWNER;
    /* Balance only the validated current holder's mutex acquisition.  Do not
     * clear owner/state/blocked bits: a later acquire must see the stale HELD
     * lease and fail closed. */
    if (!g_runtime.ops.have_lock(g_runtime.ops.context))
        return YUDI_IL_ERR_RUNTIME_RELEASE;
    g_runtime.ops.unlock(g_runtime.ops.context);
    return YUDI_IL_OK;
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
