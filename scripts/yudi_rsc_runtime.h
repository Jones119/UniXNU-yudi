/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Unique apps RSC DRV2 runtime entry shared by keyboard/GPU/ICC writers.
 * C linkage only. The device archive supplies exactly one singleton; host
 * tests may supply a separate platform lock implementation.
 */
#ifndef YUDI_RSC_RUNTIME_H
#define YUDI_RSC_RUNTIME_H

#include <stdint.h>
#include "yudi_icc_lease.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_RSC_DRV_APPS 2u
#define YUDI_RSC_LOCK_DOMAIN_APPS 2u
#define YUDI_RSC_WRITER_KEYBOARD 1u
#define YUDI_RSC_WRITER_GPU_POWER 2u
#define YUDI_RSC_WRITER_GPU_CLOCK 3u
#define YUDI_RSC_WRITER_ICC 4u
#define YUDI_RSC_MAX_WRITERS 8u

enum {
    YUDI_RSC_RUNTIME_UNINITIALIZED = 0,
    YUDI_RSC_RUNTIME_INITIALIZING = 1,
    YUDI_RSC_RUNTIME_READY = 2,
    YUDI_RSC_RUNTIME_FAILED = 3,
};

typedef struct {
    uint32_t writer_id;
    uint32_t drv;
    uint32_t uses_same_lock_entry;
    uint32_t registered;
} YudiRscWriterInfo;

typedef struct {
    uint32_t registered;
    uint32_t same_lock;
    uint32_t drv;
} YudiRscWriterObservation;

/* Diagnostics-only coherent copy.  Counts describe boot-local lease/TCS
 * state, never hardware RSC generation or global ownership. */
typedef struct {
    uint32_t init_state;
    uint32_t unregistered_known_writers;
    uint32_t lease_state;
    uint32_t owner_id;
    uint32_t tcs;
    uint32_t release_count;
    uint32_t retained_count;
    int32_t last_release_rc;
    uint32_t last_release_owner;
    uint32_t last_release_tcs;
    uint32_t last_release_cleanup_complete;
    uint32_t tcs_blocked[YUDI_IL_TCS_COUNT];
    YudiRscWriterObservation writers[3];
} YudiRscRegistrySnapshot;

/* Platform implementation supplied by yudi_rsc_runtime_xnu.cpp or host test. */
int yudi_rsc_platform_lock_alloc(YudiIccRuntimeOps *ops);

/* Atomic one-time initialization. Repeated calls never reallocate or clear a
 * live registry. Failure is sticky until boot end; no runtime destruction. */
int yudi_rsc_runtime_initialize(void);
unsigned yudi_rsc_runtime_available(void);
uint32_t yudi_rsc_runtime_init_state(void);

int yudi_rsc_runtime_register_writer(uint32_t writer_id, uint32_t drv,
                                     unsigned uses_same_lock_entry);
int yudi_rsc_runtime_writer_info(uint32_t writer_id, YudiRscWriterInfo *out);
int yudi_rsc_runtime_registry_snapshot(YudiRscRegistrySnapshot *out);
uint32_t yudi_rsc_runtime_same_drv_unregistered_count(void);

int yudi_rsc_runtime_acquire(const YudiIccLeaseAcquire *acquire);
int yudi_rsc_runtime_bind(uint32_t owner_id, uint32_t tcs);
int yudi_rsc_runtime_release(uint32_t owner_id, unsigned cleanup_complete);
/* Last-resort mutex balance after a failed release validation.  The lease and
 * TCS quarantine remain unchanged; this never substitutes for a successful
 * release and must not be called after one. */
int yudi_rsc_runtime_abandon_after_release_failure(uint32_t owner_id);
unsigned yudi_rsc_runtime_tcs_available(uint32_t tcs);

/* Snapshot for host tests and diagnostics; pointer remains boot-live. */
const YudiIccRuntime *yudi_rsc_runtime_snapshot(void);

#ifdef __cplusplus
}
#endif
#endif
