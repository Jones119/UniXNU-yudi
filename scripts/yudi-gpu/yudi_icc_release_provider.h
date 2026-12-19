/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* ICC release source platform snapshot provider contract (host-tested core).
 *
 * Builds YudiIccReleasePlanSource from platform-owned real data: current boot
 * session UUID, ADT-derived apps RSC/cmd-db geometry, read-only cmd-db bytes,
 * configured ICC command plan and software ledger generation. It performs no
 * MMIO and must be fed by a real XNU/ADT provider. Every invalid/missing input
 * fails closed (no placeholder/constant bytes). */
#ifndef YUDI_ICC_RELEASE_PROVIDER_H
#define YUDI_ICC_RELEASE_PROVIDER_H

#include <stddef.h>
#include <stdint.h>

#include "yudi_icc_release_source.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_IRP_PROVIDER_VERSION 1u
#define YUDI_IRP_TOPOLOGY_MAGIC 0x59544f50u /* "YTOP" */
#define YUDI_IRP_TOPOLOGY_VERSION 1u
#define YUDI_IRP_CMD_DB_REVISION 1u
#define YUDI_IRP_TCS_CONFIG_CELLS 10u
#define YUDI_IRP_MAX_CMD_DB_BYTES 0x20000u
#define YUDI_IRP_MAX_COMMANDS 16u
#define YUDI_IRP_TOPOLOGY_BYTES 88u

/* Canonical ADT-derived RSC/cmd-db topology snapshot input. All values must
 * come from the platform device tree (no board constants in the provider). */
typedef struct {
    uint32_t drv_id;
    uint32_t tcs_offset;
    uint32_t wait_mask;
    uint32_t controller_base;
    uint32_t controller_size;
    uint32_t drv_window_base;
    uint32_t drv_window_size;
    uint32_t cmd_db_base;
    uint32_t cmd_db_size;
    uint32_t tcs_config[YUDI_IRP_TCS_CONFIG_CELLS];
    uint32_t total_tcs;
} YudiIccTopology;

typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint8_t boot_session[YUDI_IRS_SESSION_BYTES];
    uint32_t tcs;
    uint64_t software_ledger_generation;
    const YudiIccTopology *topology;
    const uint8_t *cmd_db_bytes;
    uint32_t cmd_db_bytes_len;
    const YudiIccLeaseCommand *commands;
    uint32_t command_count;
} YudiIccReleaseProviderInput;

typedef struct {
    YudiIccReleaseProviderInput input;
    uint8_t topology_snapshot[YUDI_IRP_TOPOLOGY_BYTES];
} YudiIccReleaseProvider;

/* Serialize and validate topology into the canonical 88-byte snapshot.
 * Returns 0 on success, -1 on invalid geometry/TCS layout. */
int yudi_irp_topology_serialize(const YudiIccTopology *topology,
                                uint8_t out[YUDI_IRP_TOPOLOGY_BYTES]);

/* Validate and store provider input (pointers stay platform-owned and are
 * revalidated on every snapshot). Returns 0 or -1. */
int yudi_irp_provider_init(YudiIccReleaseProvider *provider,
                           const YudiIccReleaseProviderInput *input);

/* YudiIccReleaseSnapshotOps.snapshot callback. Revalidates every input field
 * and emits hashes/bytes through the release source module. Returns 0 only
 * when all real values are valid. */
int yudi_irp_provider_snapshot(void *ctx, YudiIccReleasePlanSource *out);

#ifdef __cplusplus
}
#endif
#endif
