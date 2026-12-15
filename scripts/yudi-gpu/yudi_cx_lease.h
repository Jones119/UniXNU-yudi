/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Shared CX-vote transaction wrapper for boot-local keyboard/GPU writers. */
#ifndef YUDI_CX_LEASE_H
#define YUDI_CX_LEASE_H

#include "yudi_cx_power.h"
#include "yudi_rsc_runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t owner_id;
    /* Other known writers registered as request-0 observers. */
    uint32_t observer_ids[2];
    unsigned observer_count;
    /* Optional probe log between successful bind and MMIO issue. */
    void (*on_selected)(void *ctx, unsigned tcs);
    void *on_selected_ctx;
    void (*on_release)(void *ctx, unsigned cleanup_complete, int rc);
    void *on_release_ctx;
} YudiCxLeaseClient;

/* lock_enabled=0 preserves the legacy find/send path and never initializes
 * the runtime.  lock_enabled=1 covers scan/select/bind/send/cleanup/release.
 * On return the mutex is balanced; a failed release retains HELD and blocks
 * later hardware stages.  *selected reports whether a TCS was chosen. */
int yudi_cx_vote_with_lease(const YudiMmio *rsc, unsigned *tcs,
                            const YudiCxLeaseClient *client,
                            unsigned lock_enabled, int *selected,
                            int *cleanup_complete);

#ifdef __cplusplus
}
#endif
#endif
