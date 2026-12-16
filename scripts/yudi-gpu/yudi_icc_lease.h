/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Additive software-generation and known-writer lease evidence model.
 *
 * Field mapping / compatibility:
 *   old ledger_generation / observed_generation / current_generation and
 *   recompute_generation -> software ledger generations only;
 *   read_sequence -> per-boot software evidence sequence;
 *   topology/cmd_db revision and hashes -> command-input version only.
 *
 * None of those values may be copied into hardware_rsc_generation or used to
 * set rsc_generation_valid.  The existing census rsc_generation* remains an
 * UNKNOWN hardware-evidence field until separate vendor/hardware evidence
 * exists.  This model does not prove that undocumented hardware IDs do not
 * exist; it only refuses to invent them.
 *
 * This module validates evidence.  It does not implement a real lock/lease
 * registry, MMIO transport, RPMh send, CM3 release or stage31 permission.
 * scoped_transfer_eligible can never become true without a future transport
 * backend; global_commit_eligible and stage31_release_eligible are always 0.
 */
#ifndef YUDI_ICC_LEASE_H
#define YUDI_ICC_LEASE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_IL_SESSION_BYTES 16
#define YUDI_IL_HASH_BYTES 32
#define YUDI_IL_MAX_WRITERS 8
#define YUDI_IL_MAX_COMMANDS 16

enum {
    YUDI_IL_PURPOSE_NONE = 0,
    /* Start-local mutual exclusion/TCS quarantine only.  Its constant
     * generation/expiry/zero hash are not ledger or transport evidence. */
    YUDI_IL_PURPOSE_BOOT_LOCAL_MUTEX = 1,
    /* Authenticated future ICC transport evidence.  Never inferred from a
     * boot-local lease or installed by memcpy from runtime snapshot. */
    YUDI_IL_PURPOSE_ICC_TRANSPORT_EVIDENCE = 2,
};

enum {
    YUDI_IL_OK = 0,
    YUDI_IL_ERR_INPUT = -120,
    YUDI_IL_ERR_SESSION = -121,
    YUDI_IL_ERR_STALE_SEQUENCE = -122,
    YUDI_IL_ERR_GENERATION = -123,
    YUDI_IL_ERR_TOPOLOGY = -124,
    YUDI_IL_ERR_HARDWARE_GENERATION = -125,
    YUDI_IL_ERR_LEASE = -126,
    YUDI_IL_ERR_LEASE_CONFLICT = -127,
    YUDI_IL_ERR_LOCK = -128,
    YUDI_IL_ERR_UNKNOWN_WRITER = -129,
    YUDI_IL_ERR_SAME_DRV_UNREGISTERED = -132,
    YUDI_IL_ERR_COMMAND_MISMATCH = -130,
    YUDI_IL_ERR_TRANSACTION = -131,
    YUDI_IL_ERR_RUNTIME_UNINITIALIZED = -140,
    YUDI_IL_ERR_RUNTIME_DOMAIN = -141,
    YUDI_IL_ERR_RUNTIME_NESTED = -142,
    YUDI_IL_ERR_RUNTIME_OWNER = -143,
    YUDI_IL_ERR_RUNTIME_RELEASE = -144,
    YUDI_IL_ERR_RUNTIME_TCS_RETAINED = -145,
    YUDI_IL_ERR_PURPOSE = -146,
    YUDI_IL_ERR_UNSUPPORTED_TRANSPORT = -147,
};

#define YUDI_IL_TCS_COUNT 3
#define YUDI_IL_TCS_ANY 0xFFFFFFFFu

typedef enum {
    YUDI_IL_SCOPE_KNOWN_WRITERS = 1,
    YUDI_IL_SCOPE_GLOBAL_ALL_SYSTEM = 2,
} YudiIccLeaseScope;

typedef enum {
    YUDI_IL_LEASE_UNKNOWN = 0,
    YUDI_IL_LEASE_NOT_HELD = 1,
    YUDI_IL_LEASE_REQUESTED = 2,
    YUDI_IL_LEASE_HELD = 3,
    YUDI_IL_LEASE_RELEASED = 4,
    YUDI_IL_LEASE_EXPIRED = 5,
    YUDI_IL_LEASE_LOST = 6,
    YUDI_IL_LEASE_RETAINED = 7,
} YudiIccLeaseState;

typedef enum {
    YUDI_IL_LOCK_UNKNOWN = 0,
    YUDI_IL_LOCK_OBSERVED = 1,
    YUDI_IL_LOCK_NOT_OBSERVED = 2,
} YudiIccSharedLockState;

typedef enum {
    YUDI_IL_LOCK_EVIDENCE_NONE = 0,
    YUDI_IL_LOCK_EVIDENCE_DOCUMENTATION = 1,
    YUDI_IL_LOCK_EVIDENCE_DECODER_FIELD = 2,
    YUDI_IL_LOCK_EVIDENCE_RUNTIME_REGISTRY = 3,
} YudiIccLockEvidence;

typedef enum {
    YUDI_IL_UNKNOWN_UNKNOWN = 0,
    YUDI_IL_UNKNOWN_NO_OTHER_WRITERS = 1,
    YUDI_IL_UNKNOWN_PRESENT = 2,
} YudiIccUnknownWriters;

typedef enum {
    YUDI_IL_TRANSPORT_NONE = 0,
    YUDI_IL_TRANSPORT_FAKE_FOR_TEST = 1,
    YUDI_IL_TRANSPORT_REAL_RPMH = 2,
} YudiIccTransportBackend;

/* Fail-closed result bits.  scoped_preconditions_met is not permission. */
enum {
    YUDI_IL_BLOCK_NONE = 0,
    YUDI_IL_BLOCK_TRANSPORT_UNAVAILABLE = 1u << 0,
    YUDI_IL_BLOCK_TRANSPORT_INCOMPLETE = 1u << 1,
    YUDI_IL_BLOCK_GENERATION_CHANGED = 1u << 2,
};

typedef struct {
    uint8_t boot_session[YUDI_IL_SESSION_BYTES];
    uint32_t purpose;
    uint32_t domain;
    uint32_t drv;
    uint32_t tcs;
    uint32_t owner_id;
    uint64_t lease_id;
    uint64_t software_generation;
    uint8_t plan_hash[YUDI_IL_HASH_BYTES];
    uint8_t transaction_hash[YUDI_IL_HASH_BYTES];
    uint64_t expires_at;
    YudiIccLeaseState state;
    YudiIccLeaseScope scope;
} YudiIccLease;

typedef struct {
    uint32_t writer_id;
    uint32_t domain;
    uint32_t drv;
    uint32_t tcs;
    unsigned uses_same_lock_entry;
} YudiIccRegisteredWriter;

typedef struct {
    uint32_t tcs;
    uint32_t slot;
    uint32_t msgid;
    uint32_t address;
    uint32_t data;
} YudiIccLeaseCommand;

typedef struct {
    uint32_t domain;
    uint32_t drv;
    uint32_t tcs;
    uint32_t topology_revision;
    uint32_t cmd_db_revision;
    uint8_t topology_hash[YUDI_IL_HASH_BYTES];
    uint8_t cmd_db_hash[YUDI_IL_HASH_BYTES];
    uint8_t plan_hash[YUDI_IL_HASH_BYTES];
    YudiIccLeaseCommand commands[YUDI_IL_MAX_COMMANDS];
    uint32_t command_count;
} YudiIccLeasePlan;

typedef struct {
    uint8_t boot_session[YUDI_IL_SESSION_BYTES];
    uint32_t read_sequence;
    uint64_t software_ledger_generation;
    uint64_t observed_software_generation;
    uint64_t current_software_generation;
    uint64_t software_generation_after;
    uint32_t topology_revision;
    uint32_t cmd_db_revision;
    uint8_t topology_hash[YUDI_IL_HASH_BYTES];
    uint8_t cmd_db_hash[YUDI_IL_HASH_BYTES];

    /* Must remain 0/UNKNOWN in this additive model.  A nonzero value or a
     * valid flag rejects rather than accepting a software/hardware mixup. */
    uint64_t hardware_rsc_generation;
    unsigned rsc_generation_valid;

    YudiIccLease lease;
    uint32_t purpose;
    uint64_t now_monotonic;
    unsigned conflicting_leases;

    YudiIccRegisteredWriter writers[YUDI_IL_MAX_WRITERS];
    uint32_t writer_count;
    YudiIccSharedLockState shared_lock_state;
    YudiIccLockEvidence shared_lock_evidence;
    YudiIccUnknownWriters unknown_writers;
    /* Known XNU writers in this DRV/TCS conflict domain that have not entered
     * this registry. They are distinct from global unknown EE/other clients. */
    uint32_t same_drv_unregistered_writers;

    YudiIccLeaseCommand commands[YUDI_IL_MAX_COMMANDS];
    uint32_t command_count;
    uint8_t transaction_hash[YUDI_IL_HASH_BYTES];

    unsigned submitted;
    unsigned completed;
    unsigned cleanup_complete;
    YudiIccTransportBackend transport_backend;
} YudiIccLeaseInput;

typedef struct {
    uint8_t boot_session[YUDI_IL_SESSION_BYTES];
    uint32_t purpose;
    uint32_t read_sequence;
    uint64_t software_ledger_generation;
    uint64_t current_software_generation;
    uint32_t topology_revision;
    uint32_t cmd_db_revision;

    uint64_t hardware_rsc_generation;
    unsigned rsc_generation_valid;

    uint64_t lease_id;
    YudiIccLeaseState lease_state;
    YudiIccLeaseScope lock_scope;
    YudiIccSharedLockState shared_lock_observed;
    unsigned registered_writers_lock_bound;
    YudiIccUnknownWriters unknown_writers;
    uint32_t global_owner;
    uint32_t cross_voter_order;
    uint32_t all_writers_current;
    uint32_t freshness;

    unsigned scoped_preconditions_met;
    unsigned scoped_transfer_eligible;
    unsigned global_commit_eligible;
    unsigned stage31_release_eligible;
    uint32_t block_reasons;
} YudiIccLeaseResult;

typedef struct {
    YudiIccLeasePlan plan;
    uint8_t boot_session[YUDI_IL_SESSION_BYTES];
    uint32_t last_read_sequence;
    uint64_t current_software_generation;
    uint64_t last_now_monotonic;
    unsigned initialized;
} YudiIccLeaseModel;

/* Platform mutex callbacks. Production supplies IORecursiveLock; host tests
 * supply pthread. The registry never spins and never allocates a lock here. */
typedef struct {
    void *context;
    void (*lock)(void *context);
    void (*unlock)(void *context);
    unsigned (*have_lock)(void *context);
} YudiIccRuntimeOps;

typedef struct {
    uint8_t session[YUDI_IL_SESSION_BYTES];
    uint32_t purpose;
    uint32_t drv;
    uint32_t owner_id;
    uint64_t software_generation;
    uint64_t transaction_hash;
    uint32_t tcs;
    uint64_t now;
    uint64_t expires_at;
    unsigned conflicting;
} YudiIccLeaseAcquire;

typedef struct {
    unsigned initialized;
    uint32_t purpose;
    uint32_t lock_domain;
    uint32_t drv;
    YudiIccRuntimeOps ops;

    YudiIccLeaseState state;
    uint64_t lease_id;
    uint32_t owner_id;
    uint32_t tcs;
    uint8_t session[YUDI_IL_SESSION_BYTES];
    uint64_t software_generation;
    uint64_t transaction_hash;
    uint64_t expires_at;

    unsigned duplicate_acquire;
    unsigned conflicts;
    unsigned expired_or_lost;
    unsigned release_count;
    unsigned retained_count;
    unsigned failed_acquire;
    unsigned tcs_blocked[YUDI_IL_TCS_COUNT];
} YudiIccRuntime;

int yudi_il_runtime_init(YudiIccRuntime *rt, uint32_t purpose,
                         uint32_t lock_domain, uint32_t drv,
                         const YudiIccRuntimeOps *ops);

/* On success the platform mutex is held and state=HELD. tcs may be ANY for
 * the keyboard scan interval; bind_tcs records the selected TCS afterward. */
int yudi_il_runtime_acquire(YudiIccRuntime *rt,
                            const YudiIccLeaseAcquire *acquire);
int yudi_il_runtime_bind_tcs(YudiIccRuntime *rt, uint32_t owner_id,
                             uint32_t tcs);

/* cleanup_complete=1 performs exactly one clean release. 0 releases the
 * mutual-exclusion lock but retains/quarantines the selected TCS and lease. */
int yudi_il_runtime_release(YudiIccRuntime *rt, uint32_t owner_id,
                            unsigned cleanup_complete);
/* Fail-closed TCS quarantine after a transport may have written. Idempotent;
 * does not release the lease, clear other TCS state or perform cleanup. Future
 * acquires of this TCS on the runtime are rejected with
 * YUDI_IL_ERR_RUNTIME_TCS_RETAINED. */
int yudi_il_runtime_quarantine_tcs(YudiIccRuntime *rt, uint32_t tcs);
unsigned yudi_il_runtime_tcs_available(const YudiIccRuntime *rt, uint32_t tcs);

int yudi_il_parse_session(const char *text,
                          uint8_t out[YUDI_IL_SESSION_BYTES]);
void yudi_il_model_init(YudiIccLeaseModel *model);
int yudi_il_set_plan(YudiIccLeaseModel *model,
                     const YudiIccLeasePlan *plan);

/* Evaluate one candidate against the frozen plan and replay high-water marks.
 * On any error, *out is zeroed and all three eligibility values are false.
 * A successful evaluation advances only software replay state. */
int yudi_il_evaluate(YudiIccLeaseModel *model,
                     const YudiIccLeaseInput *input,
                     YudiIccLeaseResult *out);

#ifdef __cplusplus
}
#endif
#endif
