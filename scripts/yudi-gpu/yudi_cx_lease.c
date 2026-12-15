/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_cx_lease.h"
#include <stddef.h>

extern char bootsessionuuid_string[37];

/* Freestanding arm64 build: no libc headers in the kernel include path. */
static void cx_lease_zero(void *ptr, unsigned size)
{
    unsigned char *p = (unsigned char *)ptr;
    while (size--) *p++ = 0;
}

static unsigned tcs_available(void *ctx, unsigned tcs)
{
    (void)ctx;
    return yudi_rsc_runtime_tcs_available(tcs);
}

int yudi_cx_vote_with_lease(const YudiMmio *rsc, unsigned *tcs,
                            const YudiCxLeaseClient *client,
                            unsigned lock_enabled, int *selected_out,
                            int *cleanup_out)
{
    int rc = 0, acquired = 0, selected = 0, cleanup_complete = 0;
    int released = 0;
    unsigned i;

    if (!rsc || !tcs || !client || client->owner_id == 0 ||
        client->observer_count >
            sizeof(client->observer_ids) / sizeof(client->observer_ids[0]))
        return YUDI_IL_ERR_INPUT;
    if (selected_out) *selected_out = 0;
    if (cleanup_out) *cleanup_out = 0;

    if (!lock_enabled) {
        rc = yudi_rsc_find_active_tcs(rsc, tcs);
        if (!rc) {
            selected = 1;
            rc = yudi_rsc_send_single(rsc, *tcs, YUDI_CX_CMD_DB_ADDR,
                                      YUDI_CX_HLVL_180);
            cleanup_complete = rc == 0;
        }
        goto done;
    }

    rc = yudi_rsc_runtime_initialize();
    if (!rc)
        rc = yudi_rsc_runtime_register_writer(client->owner_id,
                                              YUDI_RSC_DRV_APPS, 1);
    for (i = 0; !rc && i < client->observer_count; ++i)
        rc = yudi_rsc_runtime_register_writer(client->observer_ids[i],
                                              YUDI_RSC_DRV_APPS, 0);
    /* Register/validate the owner and each known observer.  Observer requests
     * deliberately use same=0 and never require that writer to hold the lock.
     * Existing SAME_LOCK bits remain monotonic inside the shared registry. */
    if (rc) return rc;

    {
        YudiIccLeaseAcquire a;
        cx_lease_zero(&a, sizeof(a));
        a.purpose = YUDI_IL_PURPOSE_BOOT_LOCAL_MUTEX;
        a.drv = YUDI_RSC_DRV_APPS;
        a.owner_id = client->owner_id;
        a.software_generation = 1;
        a.tcs = YUDI_IL_TCS_ANY;
        a.now = 0;
        a.expires_at = UINT64_MAX;
        a.transaction_hash = 0;
        rc = yudi_il_parse_session(bootsessionuuid_string, a.session);
        if (!rc) rc = yudi_rsc_runtime_acquire(&a);
        if (rc) return rc;
    }
    acquired = 1;

    rc = yudi_rsc_find_active_tcs_filtered(rsc, tcs, tcs_available, NULL);
    if (rc) goto release;
    selected = 1;
    rc = yudi_rsc_runtime_bind(client->owner_id, *tcs);
    if (rc) goto release;
    if (client->on_selected)
        client->on_selected(client->on_selected_ctx, *tcs);
    rc = yudi_rsc_send_single(rsc, *tcs, YUDI_CX_CMD_DB_ADDR,
                              YUDI_CX_HLVL_180);
    cleanup_complete = rc == 0;

release:
    if (acquired) {
        const int clean = !selected || cleanup_complete;
        const int release_rc = yudi_rsc_runtime_release(client->owner_id,
                                                        clean ? 1u : 0u);
        if (client->on_release)
            client->on_release(client->on_release_ctx, clean, release_rc);
        released = release_rc == 0;
        if (release_rc) {
            (void)yudi_rsc_runtime_abandon_after_release_failure(
                client->owner_id);
            rc = release_rc;
        }
    }
    if (rc || (acquired && !released)) {
        if (!rc) rc = YUDI_IL_ERR_RUNTIME_RELEASE;
    }

done:
    if (selected_out) *selected_out = selected;
    if (cleanup_out) *cleanup_out = cleanup_complete;
    return rc;
}
