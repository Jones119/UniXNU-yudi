/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * ICC/transport-side authenticated source and binding format for stage31
 * release evidence.
 *
 * This module defines where each ICC/transport release-evidence value may come
 * from and how the observed transport result is bound to the expected side.
 * It performs no MMIO, no RPMh send, no SMMU/CP operation and no CM3 write. It
 * does not change any eligibility or stage gate.
 *
 * Source rules (all mechanically enforced here):
 *   - plan_hash, topology_hash and cmd_db_hash are computed from the snapshot
 *     bytes installed in this module.  There is deliberately no API field for
 *     a caller-supplied hash.
 *   - the expected side is sealed from a platform snapshot installed here.
 *   - the observed side exists only as the adapter result of a call this
 *     module makes itself.  There is no API that accepts a caller-built
 *     observation, so a struct copied from the expected side has no live
 *     observation.
 *   - every emitted binding carries a seal over the authority seal, the
 *     module-owned observation serial and every field.  An all-zero, caller
 *     filled, copied or edited binding fails validation even when it is
 *     field-for-field equal to the expected side.
 *   - the only registrable adapter class in this round is the host fake.
 *     Real RPMh registration returns YUDI_IRS_ERR_UNSUPPORTED, therefore
 *     `authenticated` and release readiness remain 0 for every binding this
 *     module can currently produce.
 *
 * The numeric transport/cleanup/DDR state values intentionally match the
 * stage31 GMU enums so a future collector can map by value without this module
 * depending on the GMU header.
 */
#ifndef YUDI_ICC_RELEASE_SOURCE_H
#define YUDI_ICC_RELEASE_SOURCE_H

#include <stddef.h>
#include <stdint.h>

#include "yudi_icc_lease.h"
#include "yudi_rsc_runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_IRS_VERSION 1u
#define YUDI_IRS_SESSION_BYTES 16
#define YUDI_IRS_HASH_BYTES 32
#define YUDI_IRS_MAX_COMMANDS 16
#define YUDI_IRS_MAX_TIMEOUT_US 10000000u
#define YUDI_IRS_MAGIC 0x59495253u /* "YIRS" */

enum {
    YUDI_IRS_OK = 0,
    YUDI_IRS_ERR_INPUT = -180,
    YUDI_IRS_ERR_SOURCE = -181,
    YUDI_IRS_ERR_STATE = -182,
    YUDI_IRS_ERR_SESSION = -183,
    YUDI_IRS_ERR_SEQUENCE = -184,
    YUDI_IRS_ERR_TOPOLOGY = -185,
    YUDI_IRS_ERR_GENERATION = -186,
    YUDI_IRS_ERR_RUNTIME = -187,
    YUDI_IRS_ERR_WRITERS = -188,
    YUDI_IRS_ERR_UNSUPPORTED = -189,
    YUDI_IRS_ERR_SEAL = -190,
    YUDI_IRS_ERR_RETAINED = -191,
};

typedef enum {
    YUDI_IRS_SOURCE_NONE = 0,
    /* The only accepted origin: bytes captured by the platform read-only
     * topology/cmd-db path in this boot. */
    YUDI_IRS_SOURCE_PLATFORM_SNAPSHOT = 1,
    /* Caller-assembled or memcpy'd snapshot.  Always rejected. */
    YUDI_IRS_SOURCE_CALLER_COPY = 2,
} YudiIccReleaseSourceKind;

typedef enum {
    YUDI_IRS_BACKEND_NONE = 0,
    /* Host/fake adapter.  May exercise the state machine, never authorizes a
     * release. */
    YUDI_IRS_BACKEND_FAKE_HOST = 1,
    /* Reserved for a future real transport.  Registration is refused for now. */
    YUDI_IRS_BACKEND_REAL_RPMH = 2,
} YudiIccReleaseBackend;

typedef enum {
    YUDI_IRS_SUBMISSION_UNKNOWN = 0,
    YUDI_IRS_SUBMISSION_NOT_SUBMITTED = 1,
    YUDI_IRS_SUBMISSION_SUBMITTED = 2,
} YudiIccReleaseSubmission;

typedef enum {
    YUDI_IRS_TRANSPORT_NOT_RUN = 0,
    YUDI_IRS_TRANSPORT_COMPLETE = 1,
    YUDI_IRS_TRANSPORT_PARTIAL = 2,
    YUDI_IRS_TRANSPORT_FAILED = 3,
    YUDI_IRS_TRANSPORT_RETAINED = 4,
    YUDI_IRS_TRANSPORT_UNKNOWN = 5,
} YudiIccReleaseTransportState;

typedef enum {
    YUDI_IRS_CLEANUP_NOT_RUN = 0,
    YUDI_IRS_CLEANUP_COMPLETE = 1,
    YUDI_IRS_CLEANUP_FAILED = 2,
    YUDI_IRS_CLEANUP_RETAINED = 3,
    YUDI_IRS_CLEANUP_UNKNOWN = 4,
} YudiIccReleaseCleanupState;

typedef enum {
    YUDI_IRS_DDR_NOT_RUN = 0,
    YUDI_IRS_DDR_COMPLETE = 1,
    YUDI_IRS_DDR_REJECTED = 4,
    YUDI_IRS_DDR_FAILED = 5,
    YUDI_IRS_DDR_UNKNOWN = 6,
} YudiIccReleaseDdrState;

/* Other-writer knowledge is reported, never upgraded to "none" here. */
typedef enum {
    YUDI_IRS_OTHER_WRITERS_UNKNOWN = 0,
    YUDI_IRS_OTHER_WRITERS_NONE = 1,
    YUDI_IRS_OTHER_WRITERS_PRESENT = 2,
} YudiIccReleaseOtherWriters;

/* Install input.  Pointers are read once during install_plan; they are not
 * retained.  source_kind must be PLATFORM_SNAPSHOT. */
typedef struct {
    uint32_t source_kind;
    uint32_t domain;
    uint32_t drv;
    uint32_t tcs;
    uint32_t topology_revision;
    uint32_t cmd_db_revision;
    const uint8_t *topology_snapshot;
    uint32_t topology_bytes;
    const uint8_t *cmd_db_snapshot;
    uint32_t cmd_db_bytes;
    uint64_t software_ledger_generation;
    YudiIccLeaseCommand commands[YUDI_IRS_MAX_COMMANDS];
    uint32_t command_count;
} YudiIccReleasePlanSource;

/* Expected-side contribution to stage31 release evidence.  Every hash is
 * module-computed, never supplied by the caller. */
typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint8_t boot_session[YUDI_IRS_SESSION_BYTES];
    uint64_t boot_session_generation;
    uint64_t minimum_read_sequence;
    uint64_t software_ledger_generation;
    uint32_t topology_revision;
    uint32_t cmd_db_revision;
    uint8_t plan_hash[YUDI_IRS_HASH_BYTES];
    uint8_t topology_hash[YUDI_IRS_HASH_BYTES];
    uint8_t cmd_db_hash[YUDI_IRS_HASH_BYTES];
    uint64_t authority_seal;
} YudiIccReleaseExpected;

/* Observed/bound evidence.  Produced only by yudi_irs_execute(). */
typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint8_t boot_session[YUDI_IRS_SESSION_BYTES];
    uint64_t boot_session_generation;
    uint64_t read_sequence;
    uint64_t software_ledger_generation;
    uint64_t observed_software_generation;
    uint64_t generation_before;
    uint64_t generation_after;
    uint32_t topology_revision;
    uint32_t cmd_db_revision;
    uint8_t plan_hash[YUDI_IRS_HASH_BYTES];
    uint8_t topology_hash[YUDI_IRS_HASH_BYTES];
    uint8_t cmd_db_hash[YUDI_IRS_HASH_BYTES];
    uint64_t lease_id;
    uint64_t owner_id;
    uint32_t tcs;
    uint32_t domain;
    uint32_t drv;
    uint32_t lease_state;
    uint32_t transport_state;
    uint32_t ddr_state;
    uint32_t cleanup_state;
    uint32_t source_kind;
    uint32_t backend;
    uint32_t submission;
    uint32_t writer_registry_verified;
    uint32_t same_drv_unregistered_writers;
    uint32_t registered_writers_lock_bound;
    uint32_t other_writers_state;
    uint32_t global_owner;
    uint32_t cross_voter_order;
    uint32_t authenticated;
    uint32_t host_only;
    uint32_t retained;
    uint32_t partial_seen;
    uint32_t generation_changed;
    uint32_t command_count;
    uint64_t binding_seal;
} YudiIccReleaseBinding;

/* Request handed to the transport adapter.  plan_hash was computed by this
 * module; the adapter must not derive or alter plan identity. */
typedef struct {
    uint32_t timeout_us;
    uint32_t tcs;
    uint32_t command_count;
    const YudiIccLeaseCommand *commands;
    uint8_t plan_hash[YUDI_IRS_HASH_BYTES];
    uint64_t lease_id;
    uint64_t owner_id;
    uint64_t software_ledger_generation;
    uint64_t read_sequence;
    uint64_t generation_before;
} YudiIccReleaseExecute;

/* Adapter output.  Zero-initialized by this module before the call.  Leaving
 * submission as UNKNOWN means "may have been written". */
typedef struct {
    uint32_t submission;
    uint32_t complete;
    uint32_t cleanup_complete;
    int transport_rc;
    int cleanup_rc;
    uint64_t generation_after;
} YudiIccReleaseExecuteResult;

typedef struct {
    uint32_t backend;
    const char *adapter_id; /* informational only, may be NULL */
    int (*execute)(void *ctx, const YudiIccReleaseExecute *,
                   YudiIccReleaseExecuteResult *);
    void *ctx;
} YudiIccReleaseTransportOps;

typedef struct {
    uint32_t magic;
    uint32_t initialized;

    uint8_t boot_session[YUDI_IRS_SESSION_BYTES];
    uint64_t boot_session_generation;

    uint32_t plan_installed;
    uint32_t domain;
    uint32_t drv;
    uint32_t tcs;
    uint32_t topology_revision;
    uint32_t cmd_db_revision;
    uint64_t software_ledger_generation;
    YudiIccLeaseCommand commands[YUDI_IRS_MAX_COMMANDS];
    uint32_t command_count;
    uint8_t plan_hash[YUDI_IRS_HASH_BYTES];
    uint8_t topology_hash[YUDI_IRS_HASH_BYTES];
    uint8_t cmd_db_hash[YUDI_IRS_HASH_BYTES];
    uint64_t authority_seal;

    uint32_t read_seen;
    uint64_t first_read_sequence;
    uint64_t last_read_sequence;
    uint64_t observed_software_generation;

    uint32_t transport_attached;
    YudiIccReleaseTransportOps transport;

    uint32_t execute_started;
    uint32_t execute_finished;
    uint32_t retained;
    uint32_t tcs_blocked;
    uint64_t observation_serial;
    YudiIccReleaseExecuteResult last_result;

    uint32_t binding_emitted;
    YudiIccReleaseBinding binding;

    /* Diagnostics only. */
    uint32_t rejected_caller_sources;
    uint32_t rejected_seals;
} YudiIccReleaseSource;

/* Deterministic SHA-256 over a byte range.  Exposed so host tests can prove
 * that the topology/cmd-db hashes are recomputed from bytes, not copied. */
int yudi_irs_digest(const void *bytes, size_t length,
                    uint8_t out[YUDI_IRS_HASH_BYTES]);

/* Begin one boot session.  A source may be begun once; re-begin is rejected.
 * boot_session_generation is module-assigned and increases per begun source. */
int yudi_irs_begin(YudiIccReleaseSource *source,
                   const uint8_t boot_session[YUDI_IRS_SESSION_BYTES]);

/* Install the platform topology/cmd-db/plan snapshot.  Allowed only after
 * begin and before the first read.  Re-install replaces the authority but
 * cannot revive a source that already observed a read or ran a transport. */
int yudi_irs_install_plan(YudiIccReleaseSource *source,
                          const YudiIccReleasePlanSource *plan);

/* Record one read-only observation.  sequence must be new and monotonically
 * increasing for this boot; ledger and observed generations must equal the
 * installed authority generation. */
int yudi_irs_observe_read(YudiIccReleaseSource *source, uint64_t sequence,
                          uint64_t ledger_generation,
                          uint64_t observed_generation);

/* Emit the sealed expected side.  Requires an installed plan and at least one
 * read; minimum_read_sequence is the first observed sequence. */
int yudi_irs_expected(const YudiIccReleaseSource *source,
                      YudiIccReleaseExpected *out);
int yudi_irs_expected_validate(const YudiIccReleaseSource *source,
                               const YudiIccReleaseExpected *expected);

/* Attach the transport adapter.  Only the host fake is registrable in this
 * round; REAL_RPMH is refused with YUDI_IRS_ERR_UNSUPPORTED. */
int yudi_irs_attach_transport(YudiIccReleaseSource *source,
                              const YudiIccReleaseTransportOps *ops);

/* Validate the boot-session/sequence/ledger/lease/TCS and known-writer
 * preconditions, invoke the attached adapter exactly once, classify the
 * outcome (including partial/retained), and emit a sealed binding.  The
 * binding is emitted for retained outcomes too, but the return code is
 * YUDI_IRS_ERR_RETAINED and release readiness is 0.  No retry is possible. */
int yudi_irs_execute(YudiIccReleaseSource *source,
                     const YudiIccRuntime *lease_runtime,
                     const YudiRscRegistrySnapshot *writers, uint64_t now,
                     uint32_t timeout_us, YudiIccReleaseBinding *out);

/* Recompute and compare the binding seal.  Rejects zeroed, caller-filled,
 * copied, edited and cross-source bindings. */
int yudi_irs_binding_validate(const YudiIccReleaseSource *source,
                              const YudiIccReleaseBinding *binding);

/* 1 only if the binding validates and every direct-evidence precondition is
 * met.  Always 0 in this round because `authenticated` is never set. */
unsigned yudi_irs_release_ready(const YudiIccReleaseSource *source,
                                const YudiIccReleaseBinding *binding);

#ifdef __cplusplus
}
#endif
#endif
