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
#define YUDI_IRP_SESSION_DIGEST_BYTES 32u

/* Explicit fail-closed reasons. A provider that cannot prove every input
 * returns one of these instead of a generic failure, and the authority
 * binding latches poison so the same boot cannot later report success. */
enum {
    YUDI_IRP_OK = 0,
    YUDI_IRP_ERR_INPUT = -1,
    YUDI_IRP_ERR_MISSING_NODE = -2,
    YUDI_IRP_ERR_TOPOLOGY = -3,
    YUDI_IRP_ERR_CMD_DB = -4,
    YUDI_IRP_ERR_PARTIAL = -5,
    YUDI_IRP_ERR_HASH = -6,
    YUDI_IRP_ERR_SESSION = -7,
    YUDI_IRP_ERR_GENERATION = -8,
    YUDI_IRP_ERR_REPLAY = -9,
    YUDI_IRP_ERR_POISONED = -10,
    YUDI_IRP_ERR_UNBOUND = -11,
};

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

/* Boot-lifetime authority binding for the real platform provider.
 *
 * arm() takes the first platform snapshot (boot session, ADT topology,
 * read-only cmd-db bytes, ledger generation) and freezes the boot session
 * digest plus the topology/cmd-db hashes computed from those bytes. Every
 * later observe() must supply a strictly larger read sequence, the same boot
 * session, the same ledger generation and byte-identical topology/cmd-db
 * content. Any mismatch poisons this binding for the rest of the boot: all
 * arm/observe calls then return YUDI_IRP_ERR_POISONED. Poison is never cleared
 * by this module; only a reboot starts a new binding. No MMIO and no RPMh
 * command is performed here. */
typedef struct {
    uint32_t armed;
    uint32_t poisoned;
    int32_t poison_reason;
    uint32_t observations;
    uint64_t first_read_sequence;
    uint64_t last_read_sequence;
    uint64_t software_ledger_generation;
    uint8_t boot_session[YUDI_IRS_SESSION_BYTES];
    uint8_t session_digest[YUDI_IRP_SESSION_DIGEST_BYTES];
    uint8_t topology_hash[YUDI_IRS_HASH_BYTES];
    uint8_t cmd_db_hash[YUDI_IRS_HASH_BYTES];
} YudiIccReleaseAuthority;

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
 * when all real values are valid, otherwise the specific YUDI_IRP_ERR_*. */
int yudi_irp_provider_snapshot(void *ctx, YudiIccReleasePlanSource *out);

/* Freeze the first snapshot. read_sequence must be non-zero and the cmd-db
 * length must equal the ADT cmd-db window. Failure returns the specific
 * reason and poisons the binding. Re-arm of an armed binding returns
 * YUDI_IRP_ERR_UNBOUND without poisoning. */
int yudi_irp_authority_arm(YudiIccReleaseAuthority *authority,
                           const YudiIccReleaseProviderInput *input,
                           uint64_t read_sequence);

/* Verify one later snapshot against the frozen binding. A repeated/decreasing
 * sequence, changed boot session, changed ledger generation, changed
 * topology/cmd-db bytes or a partial cmd-db returns the specific reason and
 * poisons the binding. */
int yudi_irp_authority_observe(YudiIccReleaseAuthority *authority,
                               const YudiIccReleaseProviderInput *input,
                               uint64_t read_sequence);

/* Latch poison with reason and return that reason (or YUDI_IRP_ERR_POISONED
 * when already poisoned and no earlier reason was recorded). */
int yudi_irp_authority_poison(YudiIccReleaseAuthority *authority, int reason);

/* 1 while this boot's binding is poisoned; 0 otherwise. */
unsigned yudi_irp_authority_poisoned(const YudiIccReleaseAuthority *authority);

#ifdef __cplusplus
}
#endif
#endif
