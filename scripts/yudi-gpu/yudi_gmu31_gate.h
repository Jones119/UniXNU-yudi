/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stage31 gated release API and GMU local-only evidence collector.
 *
 * This is the Phase B host-side gate contract frozen by
 * docs/gpu-phase0-authority-freeze.md (v7).  The gate consumes ICC expected /
 * binding receipts only after yudi_irs_expected_validate(),
 * yudi_irs_binding_validate(), yudi_irs_revalidate() and
 * yudi_irs_release_ready() succeed, then maps them into the existing GMU
 * decision core.  It performs no MMIO, no RPMh send, no CM3 write and never
 * calls yudi_gmu_start_stage31() from the GMU module itself: the production
 * archive links the real low-level symbol, host tests stub it.
 *
 * yudi_irs_revalidate() is owned by the ICC module (S0) and is still a stub
 * declaration here so host tests can link their own implementation with the
 * exact v7 signature while the ICC header lands separately.
 */
#ifndef YUDI_GMU31_GATE_H
#define YUDI_GMU31_GATE_H

#include <stddef.h>
#include <stdint.h>

#include "yudi_gmu.h"
#include "yudi_gmu_evidence_source.h"
#include "yudi_icc_release_source.h"
#include "yudi_rsc_runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_GMU31_TICKET_MAGIC          0x59475431u /* "YGT1" */
#define YUDI_GMU31_TICKET_VERSION        1u
#define YUDI_GMU31_LOCAL_BINDING_MAGIC   0x59474c42u /* "YGLB" */
#define YUDI_GMU31_LOCAL_BINDING_VERSION 1u

/* Gate request ABI version/size checked at gate entry. */
#define YUDI_GMU31_GATE_REQUEST_VERSION 1u
/* YudiGmuLocalEvidence.struct_version used by local_collect(). */
#define YUDI_GMU_LOCAL_EVIDENCE_VERSION 1u

enum {
    YUDI_GMU31_LOCAL_BINDING_EMPTY = 0,
    YUDI_GMU31_LOCAL_BINDING_BOUND = 1,
    YUDI_GMU31_LOCAL_BINDING_POISONED = 2
};

enum {
    YUDI_GMU31_LOCAL_SRC_DIRECT = 1u << 0,
    YUDI_GMU31_LOCAL_SRC_FIRMWARE = 1u << 1,
    YUDI_GMU31_LOCAL_SRC_MEMORY = 1u << 2,
    YUDI_GMU31_LOCAL_SRC_ALL = YUDI_GMU31_LOCAL_SRC_DIRECT |
                               YUDI_GMU31_LOCAL_SRC_FIRMWARE |
                               YUDI_GMU31_LOCAL_SRC_MEMORY
};

typedef enum {
    YUDI_GMU31_TICKET_EMPTY = 0,
    YUDI_GMU31_TICKET_CHECKED = 1,
    YUDI_GMU31_TICKET_CONSUMED = 2,
    YUDI_GMU31_TICKET_FAILED_PRE_WRITE = 3,
    YUDI_GMU31_TICKET_FAILED_POST_WRITE = 4
} YudiGmu31TicketState;

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t state;      /* YudiGmu31TicketState */
    uint32_t reserved;
    uint64_t cookie;     /* module-private slot lookup, not a seal */
} YudiGmu31ReleaseTicket;

/* GMU local-only callbacks: only direct/firmware/memory.  No shared
 * boot/ledger/topology/lease/writer/commit callback is permitted here. */
typedef struct {
    void *cookie;
    int (*direct_read)(void *cookie, unsigned kind, YudiGesDirectRead *out);
    int (*firmware_report)(void *cookie, YudiGesFirmware *out);
    int (*memory_session)(void *cookie, YudiGesMemory *out);
} YudiGmu31LocalSources;

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t state;       /* EMPTY=0, BOUND=1, POISONED=2 */
    uint32_t source_mask; /* only DIRECT|FIRMWARE|MEMORY bits */
    uint64_t direct_digest;    /* stable fields (read_sequence excluded) */
    uint64_t firmware_digest;  /* stable fields (read_sequence excluded) */
    uint64_t memory_digest;    /* stable fields (read_sequence excluded) */
    uint64_t stable_digest;    /* all local stable fields + valid mask */
    uint64_t local_baseline_sequence; /* bind-time local baseline */
    uint64_t local_receipt; /* covers stable_digest/source_mask only */
} YudiGmu31LocalBinding;

typedef struct {
    YudiGesDirectRead direct[YUDI_GES_DIRECT_COUNT];
    uint32_t direct_valid_mask;
    YudiGesFirmware firmware;
    uint32_t firmware_valid;
    YudiGesMemory memory;
    uint32_t memory_valid;
} YudiGmuLocalRawEvidence;

typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t pdc_aop_state;
    uint32_t gbif_halt_state;
    uint32_t clock_reset_state;
    uint32_t smmu_state;
    uint32_t firmware_prealloc_state;
    uint32_t memory_session_state;
    uint32_t memory_owned;
    uint8_t memory_boot_session[YUDI_GES_SESSION_BYTES];
} YudiGmuLocalEvidence;

typedef struct {
    uint32_t magic;
    uint32_t version;
    unsigned poisoned;
    int poison_reason;
    uint64_t last_local_sequence;
    unsigned binds;
    unsigned collects;
} YudiGmu31LocalCollector;

int yudi_gmu31_local_collector_init(YudiGmu31LocalCollector *);
int yudi_gmu31_local_bind(YudiGmu31LocalCollector *,
                          const YudiGmu31LocalSources *,
                          YudiGmu31LocalBinding *,
                          YudiGmuLocalRawEvidence *);
int yudi_gmu31_local_verify(YudiGmu31LocalCollector *,
                            const YudiGmu31LocalSources *,
                            const YudiGmu31LocalBinding *);
int yudi_gmu31_local_collect(YudiGmu31LocalCollector *,
                             const YudiGmu31LocalSources *,
                             const YudiGmu31LocalBinding *,
                             YudiGmuLocalRawEvidence *,
                             YudiGmuLocalEvidence *);

typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;

    /* ICC authority inputs: all consumed by gate steps 2/3/5. */
    const YudiIccReleaseSource *icc_source;
    const YudiIccReleaseExpected *icc_expected;   /* required; has minimum_read_sequence */
    const YudiIccReleaseBinding *icc_binding;     /* required; has no minimum_read_sequence */
    YudiIccRuntime *icc_runtime;                  /* live lease/TCS state */
    const YudiRscRegistrySnapshot *icc_writers;   /* live registry snapshot */
    uint64_t now;                                 /* monotonic time, lease expiry */

    /* GMU local-only inputs. */
    YudiGmu31LocalCollector *gmu_local_collector;
    const YudiGmu31LocalSources *gmu_local_sources;
    const YudiGmu31LocalBinding *gmu_local_binding;
    const YudiGmuLocalRawEvidence *gmu_local_raw;
    const YudiGmuLocalEvidence *gmu_local_evidence;
    const void *icc_boot_source_id;    /* independent from memory source id */
    const void *gmu_memory_source_id;

    /* Low-level arguments; only start_checked calls the low-level function. */
    YudiGmuDevice *device;
    const YudiGmuOps *ops;
    unsigned poll_count;
} YudiGmu31GateRequest;

enum {
    YUDI_GMU31_GATE_OK = 0,
    YUDI_GMU31_GATE_ERR_INPUT = -1,
    YUDI_GMU31_GATE_ERR_TICKET = -2,
    YUDI_GMU31_GATE_ERR_ICC_SEAL = -3,
    YUDI_GMU31_GATE_ERR_ICC_NOT_READY = -4,
    YUDI_GMU31_GATE_ERR_MAPPING = -5,
    YUDI_GMU31_GATE_ERR_LOCAL = -6,
    YUDI_GMU31_GATE_ERR_BLOCKED = -7
};

/* ICC provider re-read helper (Phase B S0 ownership; signature frozen in v7).
 * Declared here only so the gate calls the real symbol once S0 provides it and
 * host tests can provide a same-signature stub. */
int yudi_irs_revalidate(const YudiIccReleaseSource *source,
                        const YudiIccReleaseExpected *expected,
                        const YudiIccReleaseBinding *binding,
                        YudiIccRuntime *runtime,
                        const YudiRscRegistrySnapshot *writers,
                        uint64_t now);

/* Ticket gate API.  prepare() requires a zero/EMPTY ticket; check() and
 * start_checked() require CHECKED.  All pre-write failures clear *out_result,
 * set stage=PREREQUISITE, attempted=0, blocked=1 and the matching reason.
 * start_checked() sets the ticket CONSUMED before invoking the low-level
 * yudi_gmu_start_stage31() and returns its YudiGmuStatus value on low-level
 * failure (0 == YUDI_GMU31_GATE_OK on success); any nonzero result never
 * retries and post-write failure becomes FAILED_POST_WRITE with the lower
 * cm3_release_attempted value preserved. */
int yudi_gmu31_ticket_prepare(const YudiGmu31GateRequest *request,
                              YudiGmu31ReleaseTicket *out_ticket,
                              YudiGmuResult *out_result);
int yudi_gmu31_ticket_check(YudiGmu31ReleaseTicket *ticket,
                            const YudiGmu31GateRequest *request,
                            YudiGmuResult *out_result);
int yudi_gmu31_start_checked(YudiGmu31ReleaseTicket *ticket,
                             const YudiGmu31GateRequest *request,
                             YudiGmuResult *out_result);

#ifdef __cplusplus
}
#endif
#endif
