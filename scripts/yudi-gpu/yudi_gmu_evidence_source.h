/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* yudi stage31 platform evidence source binding (schema v1, host contract).
 *
 * Purpose: yudi_gmu_start_stage31() takes YudiGmuReleaseExpected from its
 * caller, so a caller can type the "independent" values itself and the v2
 * gate cannot tell that apart from a platform snapshot.  This module is the
 * only sanctioned producer of those values: every expected field is derived
 * from a platform-owned source and sealed with a receipt digest, and
 * yudi_ges_verify() recomputes the receipt so a caller-edited expected field
 * is rejected before any CM3 write.
 *
 * What this module does NOT do:
 *   - it does not release CM3, write MMIO, touch RPMh/DDR/SMMU or call
 *     yudi_gmu_start*();  it only reads through caller-supplied callbacks;
 *   - it does not certify that a callback tells the truth.  Authenticity of a
 *     DIRECT read depends on the platform backend owning the window; a
 *     callback that returns fabricated bytes defeats it.  What the API does
 *     guarantee is that no *evidence enum* is ever accepted from the caller:
 *     states are derived from raw primitives (bytes/digests, counters, masked
 *     readbacks, rc values) so "declare VERIFIED" is not expressible;
 *   - it does not widen the stage31 gate and changes nothing in yudi_gmu.c.
 *     stage31 stays CM3 release + FW_INIT only; HFI INIT is stage32.
 *
 * Fail-closed rules (host-tested):
 *   WILDCARD: zero length, all-zero bytes, zero generation/revision, zero
 *     boot uuid, zero lease id, zero boot generation, zero read sequence and
 *     mask==0 readbacks are refused, never treated as "match anything".
 *   DIGEST: a declared snapshot digest must equal the digest recomputed over
 *     the snapshot bytes the same callback returned; a hardcoded constant
 *     therefore fails unless it really is that snapshot's hash.
 *   SEQUENCE: the platform read sequence must strictly increase per collection;
 *     a repeat or a regression is a replay and fails.
 *   POISON: after any failure that happened after a source read started, the
 *     collector keeps failing and yudi_ges_collector_init() refuses to reset
 *     it, so a later good snapshot cannot launder a torn observation.
 */
#ifndef YUDI_GMU_EVIDENCE_SOURCE_H
#define YUDI_GMU_EVIDENCE_SOURCE_H

#include <stddef.h>
#include <stdint.h>

#include "yudi_gmu.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    YUDI_GES_SCHEMA_VERSION = 1u,
    YUDI_GES_SESSION_BYTES = 16u,
    YUDI_GES_MAX_TCS = 8u,
    /* A snapshot larger than this is a caller bug, not platform evidence. */
    YUDI_GES_MAX_SNAPSHOT_BYTES = 65536u,
    YUDI_GES_MAGIC = 0x59474553u /* YGES */
};

enum {
    YUDI_GES_OK = 0,
    /* Null pointer, bad schema, absent callback or unbound binding.  Nothing
     * was read, so the collector is not poisoned. */
    YUDI_GES_ERR_INPUT = -1,
    /* A required source callback failed before any evidence value existed. */
    YUDI_GES_ERR_SOURCE = -2,
    /* Zero/absent value that would act as a wildcard. */
    YUDI_GES_ERR_WILDCARD = -3,
    /* Declared digest != digest recomputed over the returned snapshot, or the
     * receipt/expected fields disagree with the recomputation. */
    YUDI_GES_ERR_DIGEST = -4,
    /* Read sequence did not strictly increase: replayed or stale snapshot. */
    YUDI_GES_ERR_SEQUENCE = -5,
    /* A previous failure poisoned this collector instance. */
    YUDI_GES_ERR_POISONED = -6,
    /* A ledger/topology/boot value moved between bind and collect. */
    YUDI_GES_ERR_GENERATION = -7
};

/* Source roles.  Every role except DIRECT/COMMIT/WRITERS/FIRMWARE/MEMORY is
 * needed just to derive the expected release values. */
enum {
    YUDI_GES_SRC_BOOT = 1u << 0,
    YUDI_GES_SRC_SEQUENCE = 1u << 1,
    YUDI_GES_SRC_LEDGER = 1u << 2,
    YUDI_GES_SRC_TOPOLOGY = 1u << 3,
    YUDI_GES_SRC_LEASE = 1u << 4,
    YUDI_GES_SRC_COMMIT = 1u << 5,
    YUDI_GES_SRC_WRITERS = 1u << 6,
    YUDI_GES_SRC_DIRECT = 1u << 7,
    YUDI_GES_SRC_FIRMWARE = 1u << 8,
    YUDI_GES_SRC_MEMORY = 1u << 9,
    YUDI_GES_SRC_BINDING = YUDI_GES_SRC_BOOT | YUDI_GES_SRC_SEQUENCE |
                          YUDI_GES_SRC_LEDGER | YUDI_GES_SRC_TOPOLOGY |
                          YUDI_GES_SRC_LEASE,
    YUDI_GES_SRC_ALL = YUDI_GES_SRC_BINDING | YUDI_GES_SRC_COMMIT |
                       YUDI_GES_SRC_WRITERS | YUDI_GES_SRC_DIRECT |
                       YUDI_GES_SRC_FIRMWARE | YUDI_GES_SRC_MEMORY
};

/* DIRECT hardware precondition kinds.  Each one needs its own readback; none
 * of them may be inferred from another kind. */
enum {
    YUDI_GES_DIRECT_PDC_AOP = 0,
    YUDI_GES_DIRECT_GBIF_HALT,
    YUDI_GES_DIRECT_CLOCK_RESET,
    YUDI_GES_DIRECT_SMMU,
    YUDI_GES_DIRECT_COUNT
};

/* Stock yudi gen7 firmware load shape from yudi_gmu_load_firmware(): four
 * required payload blocks / 57032 bytes and six non-ignored prealloc blocks,
 * followed by the final barrier.  These are shape constants, not evidence:
 * the firmware report must match them *and* come from the current session. */
enum {
    YUDI_GES_FW_PAYLOAD_BLOCKS = 4,
    YUDI_GES_FW_PAYLOAD_BYTES = 57032,
    YUDI_GES_FW_PREALLOC_BLOCKS = 6
};

/* Ledger/topology snapshot.  bytes stays owned by the platform; the module
 * only reads it during the call.  declared_digest is what the platform says
 * the hash is; it must equal yudi_ges_digest(bytes) or the snapshot is
 * rejected.  generation (ledger) / revision (topology) must be nonzero. */
typedef struct {
    const uint8_t *bytes;
    size_t bytes_len;
    uint64_t generation;
    uint64_t declared_digest;
} YudiGesSnapshot;

/* ICC lease/TCS ownership.  owner_epoch is nonzero only while *this* boot
 * holds the TCS; cmd_status is carried for the log only and is never used to
 * derive DDR/RSC completion (TCS CMD_STATUS COMPLETE is not global
 * completion). */
typedef struct {
    uint64_t lease_id;
    uint32_t tcs_index;
    uint32_t owner_epoch;
    uint32_t cmd_status;
    uint32_t cmd_status_valid;
} YudiGesLease;

/* Raw DDR/RPMh transport outcome.  ddr_state/transport_state/cleanup_state are
 * derived from these primitives; the caller cannot pass the enums. */
typedef struct {
    uint32_t submitted;
    uint32_t completed;
    uint32_t retained;
    uint32_t timed_out;
    int32_t transport_rc;
    uint32_t cleanup_attempted;
    uint32_t cleanup_complete;
    int32_t cleanup_rc;
    uint64_t generation_before;
    uint64_t generation_after;
} YudiGesCommit;

/* Known-writer registry census.  epoch must be nonzero: a census that was
 * never published is not evidence. */
typedef struct {
    uint32_t registered;
    uint32_t unregistered;
    uint32_t epoch;
} YudiGesWriters;

/* One masked readback.  mask != 0 is mandatory so a zero observed value stays
 * meaningful (e.g. a cleared GBIF halt) without becoming an all-zero
 * wildcard; expected must be a subset of mask.  read_sequence is the platform
 * counter for this single read and must be strictly greater than the binding
 * sequence, so a readback taken before the binding cannot be replayed as
 * current evidence.  It is 64-bit because the platform counter is 64-bit:
 * truncating it to 32 bits turns every read after 0xffffffff into a stale
 * replay. */
typedef struct {
    uint32_t mask;
    uint32_t expected;
    uint32_t observed;
    uint64_t read_sequence;
} YudiGesDirectRead;

typedef struct {
    uint32_t payload_blocks;
    uint32_t payload_bytes;
    uint32_t prealloc_blocks;
    uint32_t barrier_done;
} YudiGesFirmware;

/* Memory session identity: the platform boot token the memory session was
 * opened under, not the derived session digest.  Comparing a platform token
 * with an internal digest would always mismatch on a real backend. */
typedef struct {
    uint8_t boot_session[YUDI_GES_SESSION_BYTES];
    uint32_t owned;
} YudiGesMemory;

/* Platform sources.  boot_session/read_sequence/ledger/topology/lease are the
 * binding roles; the rest are evidence roles and are all required by
 * yudi_ges_collect().  A missing callback is an ERR_INPUT wiring bug; a
 * callback that runs but returns no usable data never produces VERIFIED. */
typedef struct {
    void *cookie;
    /* 16-byte current boot session plus a nonzero platform boot generation.
     * It must fail rather than invent a session when the platform cannot name
     * the current boot. */
    int (*boot_session)(void *cookie, uint8_t out[YUDI_GES_SESSION_BYTES],
                        uint64_t *boot_generation);
    /* Monotonic platform observation counter; strictly increasing per read. */
    int (*read_sequence)(void *cookie, uint64_t *out);
    int (*ledger_snapshot)(void *cookie, YudiGesSnapshot *out);
    int (*topology_snapshot)(void *cookie, YudiGesSnapshot *out);
    int (*lease_snapshot)(void *cookie, YudiGesLease *out);
    int (*commit_report)(void *cookie, YudiGesCommit *out);
    int (*writer_registry)(void *cookie, YudiGesWriters *out);
    int (*direct_read)(void *cookie, unsigned kind, YudiGesDirectRead *out);
    int (*firmware_report)(void *cookie, YudiGesFirmware *out);
    int (*memory_session)(void *cookie, YudiGesMemory *out);
} YudiGmuEvidenceSources;

enum {
    YUDI_GES_BINDING_EMPTY = 0,
    YUDI_GES_BINDING_BOUND = 1
};

/* Sealed expected values.  receipt is a digest over every expected field, the
 * three source digests and the lease id, so editing one expected field breaks
 * it.  yudi_ges_verify() recomputes all of it from the platform sources. */
typedef struct {
    uint32_t schema_version;
    uint32_t state;
    uint32_t source_mask;
    uint64_t boot_digest;   /* digest over the 16-byte platform session */
    uint64_t ledger_digest; /* recomputed over the ledger snapshot bytes */
    uint64_t topology_digest;
    uint64_t sequence;      /* platform sequence at bind time */
    uint64_t lease_id;
    uint32_t tcs_index;     /* bound TCS; moving to another TCS is churn */
    uint32_t reserved;
    uint64_t receipt;
    YudiGmuReleaseExpected expected;
} YudiGmuEvidenceBinding;

typedef struct {
    uint32_t magic;
    uint32_t schema_version;
    unsigned poisoned;
    int poison_reason;
    uint64_t last_sequence;
    unsigned binds;
    unsigned collects;
} YudiGmuEvidenceCollector;

/* FNV-1a 64 over bytes.  Deterministic and freestanding; not a cryptographic
 * hash and explicitly not an authentication mechanism. */
uint64_t yudi_ges_digest(const void *bytes, size_t len);

/* Initialises a collector.  Refuses (ERR_POISONED) to re-initialise a poisoned
 * instance so a caller cannot clear a torn observation by re-init. */
int yudi_ges_collector_init(YudiGmuEvidenceCollector *);

/* Derives every YudiGmuReleaseExpected field from platform sources and seals
 * them into *binding.  Fills nothing on error and poisons after a partial
 * read. */
int yudi_ges_bind(YudiGmuEvidenceCollector *,
                  const YudiGmuEvidenceSources *,
                  YudiGmuEvidenceBinding *);

/* Re-reads the sources and refuses a binding whose expected fields, digests or
 * receipt do not match the recomputation.  This is the check that makes a
 * caller-typed YudiGmuReleaseExpected unusable. */
int yudi_ges_verify(YudiGmuEvidenceCollector *,
                    const YudiGmuEvidenceSources *,
                    const YudiGmuEvidenceBinding *);

/* verify() + derive YudiGmuReleaseEvidence from the evidence roles.  A
 * callback that returns rc!=0 is ERR_SOURCE (fail closed); a callback that
 * returns data which does not match the binding yields an UNKNOWN state with a
 * successful return, so the existing yudi_gmu_release_evidence_check() reports
 * the block reason and never sees VERIFIED.  Generation/lease churn between
 * bind and collect is an error, not a state. */
int yudi_ges_collect(YudiGmuEvidenceCollector *,
                     const YudiGmuEvidenceSources *,
                     const YudiGmuEvidenceBinding *,
                     YudiGmuReleaseEvidence *);

#ifdef __cplusplus
}
#endif
#endif
