/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Host-only stage31 CM3-pre-write gate (Phase 0 v7 §2/§3/§4).
 *
 * This module validates ICC expected/binding receipts and GMU local-only
 * evidence before any CM3_SYSRESET write, using the frozen API shapes in
 * docs/gpu-phase0-authority-freeze.md. It performs no real MMIO, no RPMh send,
 * no SMMU/CP operation and changes no eligibility or stage gate. Production
 * paths cannot authorize a release: yudi_irs_release_ready() stays 0 unless a
 * host-test readiness seam is compiled in, and REAL_RPMH remains unsupported.
 */
#ifndef YUDI_GMU31_GATE_H
#define YUDI_GMU31_GATE_H

#include <stdint.h>

#include "yudi_gmu.h"
#include "yudi_gmu_evidence_source.h"
#include "yudi_icc_release_source.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_GMU31_TICKET_MAGIC 0x59475431u /* "YGT1" */
#define YUDI_GMU31_TICKET_VERSION 1u
#define YUDI_GMU31_LOCAL_BINDING_MAGIC 0x59474c42u /* "YGLB" */
#define YUDI_GMU31_LOCAL_BINDING_VERSION 1u
#define YUDI_GMU31_GATE_VERSION 1u
#define YUDI_GMU31_LOCAL_EVIDENCE_VERSION 1u
#define YUDI_GMU31_LOCAL_COLLECTOR_MAGIC 0x59474c43u /* "YGLC" */
#define YUDI_GMU31_LOCAL_COLLECTOR_VERSION 1u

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

/* GMU local-only callbacks: direct/firmware/memory only; never boot/ledger/
 * topology/lease/writer/commit. commit_report is projected read-only from the
 * ICC receipt and has no GMU callback or snapshot here. */
typedef struct {
    void *cookie;
    int (*direct_read)(void *cookie, unsigned kind, YudiGesDirectRead *out);
    int (*firmware_report)(void *cookie, YudiGesFirmware *out);
    int (*memory_session)(void *cookie, YudiGesMemory *out);
} YudiGmu31LocalSources;

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t state;       /* 0=EMPTY, 1=BOUND, 2=POISONED */
    uint32_t source_mask; /* DIRECT|FIRMWARE|MEMORY only */
    uint64_t direct_digest;    /* stable fields excluding read_sequence */
    uint64_t firmware_digest;  /* stable fields excluding read_sequence */
    uint64_t memory_digest;    /* stable fields excluding read_sequence */
    uint64_t stable_digest;    /* all local stable fields + valid masks */
    uint64_t local_baseline_sequence; /* bind baseline, outside stable_digest */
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

    /* ICC authority inputs: gate steps 2/3/5. */
    const YudiIccReleaseSource *icc_source;
    const YudiIccReleaseExpected *icc_expected;
    const YudiIccReleaseBinding *icc_binding;
    YudiIccRuntime *icc_runtime;
    const YudiRscRegistrySnapshot *icc_writers;
    uint64_t now;

    /* GMU local-only inputs. */
    YudiGmu31LocalCollector *gmu_local_collector;
    const YudiGmu31LocalSources *gmu_local_sources;
    const YudiGmu31LocalBinding *gmu_local_binding;
    const YudiGmuLocalRawEvidence *gmu_local_raw;
    const YudiGmuLocalEvidence *gmu_local_evidence;
    const void *icc_boot_source_id;
    const void *gmu_memory_source_id;

    /* Low-level call parameters; only start_checked uses them. */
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

int yudi_gmu31_ticket_prepare(const YudiGmu31GateRequest *request,
                              YudiGmu31ReleaseTicket *out_ticket,
                              YudiGmuResult *out_result);
int yudi_gmu31_ticket_check(YudiGmu31ReleaseTicket *ticket,
                            const YudiGmu31GateRequest *request,
                            YudiGmuResult *out_result);
int yudi_gmu31_start_checked(YudiGmu31ReleaseTicket *ticket,
                             const YudiGmu31GateRequest *request,
                             YudiGmuResult *out_result);

#if defined(YUDI_IRS_TRUSTED_PLATFORM) && defined(YUDI_IRS_HOST_TEST_READINESS)
/* Host-test-only seam: inject decision-core inputs (prepared, cm3_reset,
 * device_poisoned) so tests cover DO_NOT_CALL and CALL outcomes. Production
 * objects do not compile these symbols; the owner_epoch producer and
 * release_ready/backend fail-closed gates still apply in every build. */
void yudi_gmu31_test_decision_set(unsigned prepared, uint32_t cm3_reset,
                                  unsigned device_poisoned);
void yudi_gmu31_test_decision_reset(void);
#endif

#ifdef __cplusplus
}
#endif
#endif
