/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Offline known-writer, lock, generation and floor evidence classification.
 * This module performs no MMIO, RPMh, display, CM3 or transport operation.
 * UNKNOWN is zero: absent evidence can never be read as idle/complete/owner=0. */
#ifndef YUDI_ICC_CENSUS_H
#define YUDI_ICC_CENSUS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_ICC_CENSUS_DOMAIN "yudi-icc-census-v1"
/* Stage30 keeps its existing strict record/summary domain unchanged. */
#define YUDI_ICC_CENSUS_STAGE30_DOMAIN "yudi-icc-sampler-v1"

enum {
    YUDI_ICC_CENSUS_OK = 0,
    YUDI_ICC_CENSUS_ERR_INPUT = -60,
    YUDI_ICC_CENSUS_ERR_FULL = -61,
    YUDI_ICC_CENSUS_ERR_DUPLICATE = -62,
    YUDI_ICC_CENSUS_ERR_UNKNOWN_WRITER = -63,
    YUDI_ICC_CENSUS_ERR_SESSION = -64,
    YUDI_ICC_CENSUS_ERR_STALE = -65,
};

enum {
    YUDI_ICC_CENSUS_UNKNOWN = 0,
    YUDI_ICC_CENSUS_NOT_ATTEMPTED = 1,
    YUDI_ICC_CENSUS_OBSERVED = 2,
    YUDI_ICC_CENSUS_FAILED = 3,
};

enum {
    YUDI_ICC_CENSUS_RSC_APPS = 0,
    YUDI_ICC_CENSUS_RSC_DISPLAY = 1,
};

enum {
    YUDI_ICC_CENSUS_WRITER_UNKNOWN = 0,
    YUDI_ICC_CENSUS_WRITER_KEYBOARD = 1,
    YUDI_ICC_CENSUS_WRITER_DISPLAY_VOTER1 = 2,
    YUDI_ICC_CENSUS_WRITER_GPU_DIAGNOSTIC = 3,
    YUDI_ICC_CENSUS_WRITER_FUTURE_DDR = 4,
};

enum {
    YUDI_ICC_CENSUS_WRITER_UNKNOWN_KIND = 0,
    YUDI_ICC_CENSUS_WRITER_DIRECT_RPMH = 1,
    YUDI_ICC_CENSUS_WRITER_DISPLAY = 2,
    YUDI_ICC_CENSUS_WRITER_READ_ONLY_DIAG = 3,
    YUDI_ICC_CENSUS_WRITER_FUTURE_ICC = 4,
};

enum {
    YUDI_ICC_CENSUS_SUBMISSION_UNKNOWN = 0,
    YUDI_ICC_CENSUS_NOT_SUBMITTED = 1,
    YUDI_ICC_CENSUS_SUBMITTED = 2,
};

enum {
    YUDI_ICC_CENSUS_UNKNOWN_WRITERS = 0,
    YUDI_ICC_CENSUS_NO_UNKNOWN_WRITERS = 1,
    YUDI_ICC_CENSUS_UNKNOWN_WRITERS_PRESENT = 2,
};

enum {
    YUDI_ICC_CENSUS_FRESH_UNKNOWN = 0,
    YUDI_ICC_CENSUS_FRESH_READ_STABLE_ONLY = 1,
    YUDI_ICC_CENSUS_FRESH_CURRENT = 2,
};

enum {
    YUDI_ICC_CENSUS_FLOOR_UNKNOWN = 0,
    YUDI_ICC_CENSUS_FLOOR_EXPLICIT_ZERO = 1,
    YUDI_ICC_CENSUS_FLOOR_RUNTIME_OBSERVED = 2,
    YUDI_ICC_CENSUS_FLOOR_STOCK_ZERO_PATH = 3,
};

#define YUDI_ICC_CENSUS_MAX_WRITERS 16u
#define YUDI_ICC_CENSUS_MAX_FLOORS 160u

typedef struct {
    uint32_t id, domain, voter_index, kind;
    uint8_t static_known;
    uint8_t runtime_observed;       /* phase state, not proof of absence */
    uint32_t runtime_sequence;
    const char *name;
    const char *evidence;
} YudiIccCensusWriter;

typedef struct {
    YudiIccCensusWriter writers[YUDI_ICC_CENSUS_MAX_WRITERS];
    unsigned count;
    uint8_t all_system_writers_complete; /* always UNKNOWN in this offline registry */
    uint8_t unknown_writers;             /* UNKNOWN, PRESENT or known-absent state */
} YudiIccCensusRegistry;

typedef struct {
    uint8_t boot_session[16];
    uint32_t read_sequence;
} YudiIccCensusIdentity;

typedef struct {
    uint8_t state;
    int rc;
} YudiIccCensusPhase;

typedef struct {
    YudiIccCensusIdentity identity;
    uint32_t writer_id, domain, voter_index, tcs;
    uint32_t command_count, expected_commands, complete_commands;
    uint32_t cleaned_commands;
    uint32_t ledger_generation, observed_generation, rsc_generation;
    uint8_t rsc_generation_valid;
    uint8_t freshness;
    uint8_t submission_reported;
    uint8_t transport_submission;
    int transport_rc, cleanup_rc;
    uint32_t transport_calls, polls, tcs_status;
    YudiIccCensusPhase selection;
    YudiIccCensusPhase msgid_write;
    YudiIccCensusPhase addr_write;
    YudiIccCensusPhase data_write;
    YudiIccCensusPhase command_enable;
    YudiIccCensusPhase wait_write;
    YudiIccCensusPhase trigger;
    YudiIccCensusPhase completion;
    YudiIccCensusPhase cleanup;
} YudiIccCensusWrite;

typedef struct {
    YudiIccCensusIdentity identity;
    uint32_t writer_id, domain, voter_index;
    uint32_t ledger_generation, observed_generation, rsc_generation;
    uint8_t ownership, generation, unified_lock, cross_voter_order;
    uint8_t all_writers_current, unknown_writers_absent;
    uint8_t unknown_writer_present;
    uint8_t floor_ready;
} YudiIccCensusLock;

typedef struct {
    uint32_t node_id, domain;
    uint8_t provenance;
    uint8_t runtime_observed;
    uint8_t stock_path_verified;
    uint8_t stock_evidence_current;
} YudiIccCensusFloor;

typedef struct {
    YudiIccCensusIdentity identity;
    uint32_t domain, voter_index;
    uint32_t ledger_generation, observed_generation, rsc_generation;
    uint8_t rsc_generation_valid;
} YudiIccCensusFloorSnapshot;

typedef struct {
    uint32_t last_sequence, current_generation;
    uint8_t boot_session[16];
    uint8_t floor_valid, floor_ready;
    uint32_t floor_sequence, floor_domain, floor_voter;
    uint32_t floor_ledger_generation, floor_observed_generation;
    uint32_t floor_rsc_generation;
    uint8_t floor_rsc_generation_valid;
} YudiIccCensusLedger;

typedef struct {
    unsigned valid, bound, identity_ok, session_ok, stale_sequence;
    unsigned generation_current, freshness_current;
    unsigned payload_complete, cleanup_ok, complete;
    unsigned retained, safe_reject, timeout, protocol_error;
    uint8_t submission;
    unsigned commit_eligible;
} YudiIccCensusClassification;

typedef struct {
    unsigned static_known_writers, runtime_observed_writers;
    unsigned all_system_writers_complete, unknown_writers;
    unsigned ownership_current, rsc_generation_valid;
    unsigned unified_lock_held, cross_voter_order_valid;
    unsigned all_writers_current, floor_source_ready, floor_bound;
    unsigned floor_nodes, floor_runtime_observed_nodes;
    unsigned floor_stock_zero_equivalent_nodes, floor_unresolved_nodes;
    unsigned floor_runtime_current, floor_stock_zero_equivalent;
    unsigned commit_eligible;
    /* These are hard guarantees of this model, not runtime observations. */
    unsigned send_allowed, real_ddr_commit, absolute_commit_allowed;
} YudiIccCensusSummary;

/* Install only the four statically known source-level entries. This is not a
 * complete enumeration of Linux/XNU clients, display writers or other RPMh
 * writers. unknown_writers remains UNKNOWN. */
int yudi_icc_census_registry_known_init(YudiIccCensusRegistry *);
int yudi_icc_census_registry_add(YudiIccCensusRegistry *,
                                 const YudiIccCensusWriter *);
int yudi_icc_census_registry_summarize(const YudiIccCensusRegistry *,
                                       YudiIccCensusSummary *);

/* ledger may be NULL only for isolated transport classification. isolated
 * results have bound=0 and can never be commit_eligible. With a ledger, both
 * ledger and evidence sessions must be nonzero and equal, current_generation
 * must be nonzero for eligibility, and sequence must strictly increase.
 * Identity failures do not advance last_sequence; valid business observations
 * do advance it even when cleanup/generation/freshness later blocks commit. */
int yudi_icc_census_classify_write(YudiIccCensusLedger *,
                                   const YudiIccCensusWrite *,
                                   YudiIccCensusClassification *);
int yudi_icc_census_classify_lock(YudiIccCensusLedger *,
                                  const YudiIccCensusLock *,
                                  YudiIccCensusSummary *);

/* Classify one coherent floor snapshot. Every node belongs to snapshot.domain;
 * node provenance never supplies its own sequence or identity. With a ledger,
 * snapshot identity/generations are validated and the latest accepted snapshot
 * (including an unresolved one) replaces ledger floor state and advances the
 * sequence high-water mark. NULL ledger is unbound isolated classification. */
int yudi_icc_census_classify_floors(YudiIccCensusLedger *,
                                    const YudiIccCensusFloorSnapshot *,
                                    const YudiIccCensusFloor *, unsigned count,
                                    YudiIccCensusSummary *);

#ifdef __cplusplus
}
#endif
#endif
