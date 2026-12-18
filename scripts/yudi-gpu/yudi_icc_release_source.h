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
 * Trust model:
 *   - YudiIccReleaseSource is only a handle. All authoritative state, the
 *     per-source secret and the release authorization bit live in module
 *     private storage keyed by (slot, cookie). Editing public handle fields or
 *     output binding fields never changes a decision.
 *   - plan/topology/cmd-db hashes are computed here from snapshot bytes
 *     returned by the trusted platform provider. Provider attachment is
 *     compiled only when the platform image defines YUDI_IRS_TRUSTED_PLATFORM;
 *     the ordinary public surface has no attach API. A caller that merely
 *     includes this header cannot mount its own bytes, and install_plan()
 *     then fails with YUDI_IRS_ERR_SOURCE. This is an integration/API gate,
 *     not hardware attestation.
 *   - expected/binding seals include the private per-source secret. Values in
 *     public structs are insufficient to recompute a seal.
 *   - binding validation compares the supplied struct byte-for-byte with the
 *     privately stored emission before checking the seal.
 *   - release readiness requires a private authorization bit that no current
 *     API can set. `authenticated`, `host_only` and other binding fields are
 *     diagnostic only and never authorize a release.
 *   - only the host fake adapter is registrable. Real RPMh registration
 *     returns YUDI_IRS_ERR_UNSUPPORTED, so every binding this round remains
 *     unauthenticated and release_ready() stays 0.
 *
 * Explicit limitations:
 *   - The handle is a bearer capability. Copying it byte-for-byte shares the
 *     same private slot; the module cannot distinguish copies from the
 *     original caller.
 *   - The per-source secret is deterministically derived from module-private
 *     state and the provider session. The authoritative seal check is the
 *     private byte-for-byte emission comparison; the secret is defence in
 *     depth, not an entropy or hardware root of trust.
 *   - The module has fixed capacity (YUDI_IRS_MAX_SOURCES) and no release API.
 *     A boot that begins more sources gets YUDI_IRS_ERR_STATE. Production
 *     expects one collector source per boot; host tests fork per case.
 *   - Static state has no internal locking. The platform must serialize all
 *     calls; concurrent callers are outside the contract.
 *
 * Known cross-ownership dependency: the production lease layer currently
 * refuses YUDI_IL_PURPOSE_ICC_TRANSPORT_EVIDENCE in yudi_il_runtime_acquire()
 * (YUDI_IL_ERR_UNSUPPORTED_TRANSPORT). A real collector cannot run on device
 * until the lease/runtime owners add that path. This module cannot bypass it.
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
#define YUDI_IRS_MAX_SOURCES 8u
#define YUDI_IRS_MAGIC 0x59495253u /* "YIRS" */
#define YUDI_IRS_DOMAIN_APPS 0u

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
    /* Diagnostic value only; the install API has no caller-supplied kind. */
    YUDI_IRS_SOURCE_PLATFORM_SNAPSHOT = 1,
} YudiIccReleaseSourceKind;

typedef enum {
    YUDI_IRS_BACKEND_NONE = 0,
    /* Host/fake adapter. May exercise the state machine, never authorizes a
     * release. */
    YUDI_IRS_BACKEND_FAKE_HOST = 1,
    /* Reserved for a future real transport. Registration is refused for now. */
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

/* Snapshot provider output. Pointers are read once during install_plan and not
 * retained. There is deliberately no source-kind field: the module invokes the
 * provider itself, so a caller cannot label arbitrary bytes as a platform
 * snapshot. domain must be YUDI_IRS_DOMAIN_APPS. */
typedef struct {
    uint8_t boot_session[YUDI_IRS_SESSION_BYTES];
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

typedef struct {
    int (*snapshot)(void *ctx, YudiIccReleasePlanSource *out);
    void *ctx;
} YudiIccReleaseSnapshotOps;

/* Handle only. All authoritative state is private to the module. */
typedef struct {
    uint32_t magic;
    uint32_t initialized;
    uint32_t slot;
    uint32_t reserved;
    uint64_t cookie;
} YudiIccReleaseSource;

/* Expected-side contribution to stage31 release evidence. Every hash is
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

/* Observed/bound evidence. Produced only by yudi_irs_execute(). `authenticated`
 * is diagnostic; readiness uses private state and never this field. */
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
    /* 64-bit private ownership epoch produced from runtime/lease/writer state
     * only; never accepted from the caller or copied from expected. */
    uint64_t owner_epoch;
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

/* Request handed to the transport adapter. plan_hash was computed by this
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

/* Adapter output. Zero-initialized by this module before the call. Leaving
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

/* Diagnostics only. These values never authorize a transport or release. */
typedef struct {
    uint32_t plan_installed;
    uint32_t read_seen;
    uint32_t retained;
    uint32_t tcs_blocked;
    uint32_t expected_emitted;
    uint32_t binding_emitted;
    uint32_t release_authorized;
    uint32_t rejected_caller_sources;
    uint32_t rejected_seals;
    uint32_t provider_calls;
    uint64_t boot_session_generation;
    uint64_t first_read_sequence;
    uint64_t last_read_sequence;
    uint64_t authority_seal;
    uint32_t domain;
    uint32_t drv;
    uint32_t tcs;
    uint32_t topology_revision;
    uint32_t cmd_db_revision;
    uint64_t software_ledger_generation;
    uint64_t owner_epoch;
    uint8_t plan_hash[YUDI_IRS_HASH_BYTES];
    uint8_t topology_hash[YUDI_IRS_HASH_BYTES];
    uint8_t cmd_db_hash[YUDI_IRS_HASH_BYTES];
} YudiIccReleaseDiagnostics;

/* Deterministic SHA-256 over a byte range. Exposed so host tests can prove
 * that the topology/cmd-db hashes are recomputed from bytes, not copied. */
int yudi_irs_digest(const void *bytes, size_t length,
                    uint8_t out[YUDI_IRS_HASH_BYTES]);

/* Allocate one boot-session handle. The boot session itself comes from the
 * snapshot provider at install time, not from the caller. A handle may be
 * begun once; re-begin is rejected. */
int yudi_irs_begin(YudiIccReleaseSource *source);

/* Attach the trusted platform snapshot provider before install. This
 * declaration exists only in images built with YUDI_IRS_TRUSTED_PLATFORM; the
 * ordinary public header exposes no provider-attachment path. The provider is
 * invoked by install_plan(); install_plan() itself accepts no bytes. */
#if defined(YUDI_IRS_TRUSTED_PLATFORM)
int yudi_irs_attach_snapshot_source(YudiIccReleaseSource *source,
                                    const YudiIccReleaseSnapshotOps *ops);
#endif

/* Invoke the attached provider, validate its snapshot, compute the three
 * hashes and freeze the plan. Allowed once, before the first read. */
int yudi_irs_install_plan(YudiIccReleaseSource *source);

/* Record one read-only observation. sequence must be new and monotonically
 * increasing for this boot; ledger and observed generations must equal the
 * installed authority generation. */
int yudi_irs_observe_read(YudiIccReleaseSource *source, uint64_t sequence,
                          uint64_t ledger_generation,
                          uint64_t observed_generation);

/* Emit the sealed expected side. Requires an installed plan and at least one
 * read; minimum_read_sequence is the first observed sequence. */
int yudi_irs_expected(const YudiIccReleaseSource *source,
                      YudiIccReleaseExpected *out);
int yudi_irs_expected_validate(const YudiIccReleaseSource *source,
                               const YudiIccReleaseExpected *expected);

/* Compute the lease transaction hash bound to this plan. The lease acquirer
 * must call this after install_plan() and put the value in
 * YudiIccLeaseAcquire.transaction_hash; execute rejects unrelated values. */
int yudi_irs_transaction_hash(const YudiIccReleaseSource *source,
                              uint64_t lease_id, uint64_t *out);

/* Attach the transport adapter. Only the host fake is registrable in this
 * round; REAL_RPMH is refused with YUDI_IRS_ERR_UNSUPPORTED. */
int yudi_irs_attach_transport(YudiIccReleaseSource *source,
                              const YudiIccReleaseTransportOps *ops);

/* Validate boot-session/sequence/ledger/lease/TCS and known-writer
 * preconditions, invoke the attached adapter exactly once, classify the
 * outcome (including partial/retained), and emit a sealed binding. Retained
 * outcomes also quarantine the TCS in the runtime and in module-private boot
 * state; the return code is YUDI_IRS_ERR_RETAINED and no retry is possible. */
int yudi_irs_execute(YudiIccReleaseSource *source,
                     YudiIccRuntime *lease_runtime,
                     const YudiRscRegistrySnapshot *writers, uint64_t now,
                     uint32_t timeout_us, YudiIccReleaseBinding *out);

/* Compare against the privately stored emission and reseal. Rejects zeroed,
 * caller-filled, copied, edited and cross-source bindings. */
int yudi_irs_binding_validate(const YudiIccReleaseSource *source,
                              const YudiIccReleaseBinding *binding);

/* Re-read the platform snapshot through the provider installed in the private
 * slot (trusted builds only), recompute plan/topology/cmd-db hashes, compare
 * them with expected/binding, recheck minimum_read_sequence and live lease,
 * expiry and writer state. Ordinary builds compile an explicit stub returning
 * YUDI_IRS_ERR_SOURCE; callers cannot pass a callback, bytes or platform flag.
 * The test-only readiness build may skip the live lease/writer checks for a
 * constructed retained-class binding (see Phase 0 v7 §4.1). */
int yudi_irs_revalidate(const YudiIccReleaseSource *source,
                        const YudiIccReleaseExpected *expected,
                        const YudiIccReleaseBinding *binding,
                        YudiIccRuntime *runtime,
                        const YudiRscRegistrySnapshot *writers,
                        uint64_t now);

/* Produce/advance the authoritative 64-bit owner epoch from private source
 * history and live runtime/lease/writer state. It advances only when the
 * ownership tuple (lease_id, owner_id, TCS/DRV/domain, software generation,
 * session and writer census) changes, never wraps, and has no caller epoch
 * input. execute() consumes this before emitting a sealed binding. */
int yudi_irs_owner_epoch_produce(YudiIccReleaseSource *source,
                                 const YudiIccRuntime *runtime,
                                 const YudiRscRegistrySnapshot *writers,
                                 uint64_t *out_epoch);

/* Read-only recomputation for revalidate()/gate: the live ownership state must
 * still equal the state recorded when the epoch was produced, and the stored
 * epoch is returned without mutating it. */
int yudi_irs_owner_epoch_recompute(const YudiIccReleaseSource *source,
                                   const YudiIccRuntime *runtime,
                                   const YudiRscRegistrySnapshot *writers,
                                   uint64_t *out_epoch);

/* 1 only if the binding validates and the private release authorization bit is
 * set. Always 0 in production builds; no production API can set that bit. */
unsigned yudi_irs_release_ready(const YudiIccReleaseSource *source,
                                const YudiIccReleaseBinding *binding);

/* Host test-only readiness seam (Phase 0 v7 §4.1). Present only when both
 * YUDI_IRS_TRUSTED_PLATFORM and YUDI_IRS_HOST_TEST_READINESS are defined in a
 * test build. Production archives must not define the readiness macro and must
 * not export these symbols. */
#if defined(YUDI_IRS_TRUSTED_PLATFORM) && defined(YUDI_IRS_HOST_TEST_READINESS)
int yudi_irs_test_binding_construct(YudiIccReleaseSource *source,
                                    const YudiIccReleaseExpected *expected,
                                    const YudiIccReleaseBinding *fields,
                                    YudiIccReleaseBinding *out_binding);
int yudi_irs_test_release_authorize(YudiIccReleaseSource *source,
                                    const YudiIccReleaseBinding *binding);
int yudi_irs_test_release_reset(YudiIccReleaseSource *source);
/* Host-only owner-epoch fixtures: seed a near-wrap history or drift the
 * private epoch to prove revalidate/gate recompute and reject. */
int yudi_irs_test_owner_epoch_seed(YudiIccReleaseSource *source,
                                   const YudiIccRuntime *runtime,
                                   const YudiRscRegistrySnapshot *writers,
                                   uint64_t epoch);
int yudi_irs_test_owner_epoch_drift(YudiIccReleaseSource *source,
                                    uint64_t epoch);
#endif

int yudi_irs_diagnostics(const YudiIccReleaseSource *source,
                         YudiIccReleaseDiagnostics *out);

#ifdef __cplusplus
}
#endif
#endif
