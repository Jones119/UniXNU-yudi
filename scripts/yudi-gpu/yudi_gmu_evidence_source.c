/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stage31 platform evidence source binding.  Freestanding: no libc calls, no
 * MMIO, no ICC/RPMh/SMMU access.  See yudi_gmu_evidence_source.h. */
#include "yudi_gmu_evidence_source.h"

#define FNV_OFFSET 1469598103934665603ull
#define FNV_PRIME 1099511628211ull

static void zero_bytes(void *destination, size_t bytes)
{
    uint8_t *p = (uint8_t *)destination;
    for (size_t i = 0; i < bytes; ++i) p[i] = 0;
}

static size_t text_len(const char *text)
{
    size_t n = 0;
    if (!text) return 0;
    while (text[n]) ++n;
    return n;
}

static uint64_t fnv(uint64_t hash, const void *bytes, size_t len)
{
    const uint8_t *p = (const uint8_t *)bytes;
    if (!p) return hash;
    for (size_t i = 0; i < len; ++i) {
        hash ^= (uint64_t)p[i];
        hash *= FNV_PRIME;
    }
    return hash;
}

uint64_t yudi_ges_digest(const void *bytes, size_t len)
{
    return fnv(FNV_OFFSET, bytes, len);
}

/* Domain separation only; this is a checksum, not authentication. */
static uint64_t tagged_digest(const char *tag, const void *bytes, size_t len)
{
    return fnv(fnv(FNV_OFFSET, tag, text_len(tag)), bytes, len);
}

static void put_le64(uint8_t *out, uint64_t value)
{
    for (unsigned i = 0; i < 8; ++i) out[i] = (uint8_t)(value >> (8u * i));
}

static int any_nonzero(const uint8_t *bytes, size_t len)
{
    for (size_t i = 0; i < len; ++i)
        if (bytes[i]) return 1;
    return 0;
}

static uint64_t receipt_of(const YudiGmuReleaseExpected *expected,
                           uint64_t boot_digest, uint64_t ledger_digest,
                           uint64_t topology_digest, uint64_t lease_id)
{
    uint8_t fields[9 * 8];
    put_le64(&fields[0], expected->session_id);
    put_le64(&fields[8], expected->boot_session_generation);
    put_le64(&fields[16], expected->minimum_read_sequence);
    put_le64(&fields[24], expected->software_ledger_generation);
    put_le64(&fields[32], expected->topology_revision);
    put_le64(&fields[40], boot_digest);
    put_le64(&fields[48], ledger_digest);
    put_le64(&fields[56], topology_digest);
    put_le64(&fields[64], lease_id);
    return tagged_digest("gmu31-receipt", fields, sizeof(fields));
}

/* A failure after the first source read means the observation may be torn, so
 * the instance keeps failing.  Input errors are excluded: nothing was read. */
static int fail_poison(YudiGmuEvidenceCollector *c, int rc)
{
    if (c && rc != YUDI_GES_OK && rc != YUDI_GES_ERR_INPUT) {
        c->poisoned = 1;
        c->poison_reason = rc;
    }
    return rc;
}

static int validate_binding_sources(const YudiGmuEvidenceCollector *c,
                                    const YudiGmuEvidenceSources *s)
{
    if (!c || !s) return YUDI_GES_ERR_INPUT;
    if (c->magic != YUDI_GES_MAGIC ||
        c->schema_version != YUDI_GES_SCHEMA_VERSION)
        return YUDI_GES_ERR_INPUT;
    if (c->poisoned) return YUDI_GES_ERR_POISONED;
    if (!s->boot_session || !s->read_sequence || !s->ledger_snapshot ||
        !s->topology_snapshot || !s->lease_snapshot)
        return YUDI_GES_ERR_INPUT;
    return YUDI_GES_OK;
}

static int validate_evidence_sources(const YudiGmuEvidenceSources *s)
{
    if (!s) return YUDI_GES_ERR_INPUT;
    if (!s->commit_report || !s->writer_registry || !s->direct_read ||
        !s->firmware_report || !s->memory_session)
        return YUDI_GES_ERR_INPUT;
    return YUDI_GES_OK;
}

static int bytes_equal(const uint8_t *a, const uint8_t *b, size_t len)
{
    if (!a || !b) return 0;
    for (size_t i = 0; i < len; ++i)
        if (a[i] != b[i]) return 0;
    return 1;
}

/* Raw platform boot identity.  Callers that must compare against a platform
 * token (memory session) use the 16 bytes directly; release evidence uses the
 * derived digest.  Both are returned so a caller cannot accidentally compare a
 * token with a digest, or skip the digest check. */
static int read_boot_raw(const YudiGmuEvidenceSources *s,
                         uint8_t out[YUDI_GES_SESSION_BYTES],
                         uint64_t *digest_out, uint64_t *generation_out)
{
    uint64_t generation = 0;
    uint64_t digest = 0;

    zero_bytes(out, YUDI_GES_SESSION_BYTES);
    if (s->boot_session(s->cookie, out, &generation))
        return YUDI_GES_ERR_SOURCE;
    if (!any_nonzero(out, YUDI_GES_SESSION_BYTES) || !generation)
        return YUDI_GES_ERR_WILDCARD;
    digest = tagged_digest("gmu31-boot", out, YUDI_GES_SESSION_BYTES);
    if (!digest) return YUDI_GES_ERR_WILDCARD;
    *digest_out = digest;
    *generation_out = generation;
    return YUDI_GES_OK;
}

static int read_boot(const YudiGmuEvidenceSources *s, uint64_t *digest_out,
                     uint64_t *generation_out)
{
    uint8_t session[YUDI_GES_SESSION_BYTES];

    return read_boot_raw(s, session, digest_out, generation_out);
}

static int read_sequence(YudiGmuEvidenceCollector *c,
                         const YudiGmuEvidenceSources *s, uint64_t *out)
{
    uint64_t sequence = 0;

    if (s->read_sequence(s->cookie, &sequence)) return YUDI_GES_ERR_SOURCE;
    if (!sequence) return YUDI_GES_ERR_WILDCARD;
    /* Equal is a replayed observation; lower is stale.  Neither may authorize
     * a release, and neither may be retried into one. */
    if (sequence <= c->last_sequence) return YUDI_GES_ERR_SEQUENCE;
    c->last_sequence = sequence;
    *out = sequence;
    return YUDI_GES_OK;
}

/* The declared digest must equal the digest recomputed over the same bytes, so
 * a hardcoded constant only passes when it really is that snapshot's hash.
 * The public digest function is used here, so the platform can compute the
 * declared value with the same helper. */
static int read_snapshot(const YudiGesSnapshot *snapshot,
                         uint64_t *digest_out, uint64_t *revision_out)
{
    uint64_t recomputed;

    if (!snapshot->bytes || !snapshot->bytes_len ||
        snapshot->bytes_len > YUDI_GES_MAX_SNAPSHOT_BYTES)
        return YUDI_GES_ERR_WILDCARD;
    if (!any_nonzero(snapshot->bytes, snapshot->bytes_len) ||
        !snapshot->generation)
        return YUDI_GES_ERR_WILDCARD;
    recomputed = yudi_ges_digest(snapshot->bytes, snapshot->bytes_len);
    if (!recomputed) return YUDI_GES_ERR_WILDCARD;
    if (!snapshot->declared_digest || snapshot->declared_digest != recomputed)
        return YUDI_GES_ERR_DIGEST;
    *digest_out = recomputed;
    *revision_out = snapshot->generation;
    return YUDI_GES_OK;
}

static int read_lease(const YudiGmuEvidenceSources *s, YudiGesLease *out)
{
    YudiGesLease lease;

    zero_bytes(&lease, sizeof(lease));
    if (s->lease_snapshot(s->cookie, &lease)) return YUDI_GES_ERR_SOURCE;
    if (!lease.lease_id) return YUDI_GES_ERR_WILDCARD;
    if (!lease.owner_epoch || lease.tcs_index >= YUDI_GES_MAX_TCS)
        return YUDI_GES_ERR_SOURCE;
    *out = lease;
    return YUDI_GES_OK;
}

int yudi_ges_collector_init(YudiGmuEvidenceCollector *c)
{
    if (!c) return YUDI_GES_ERR_INPUT;
    if (c->magic == YUDI_GES_MAGIC && c->poisoned)
        return YUDI_GES_ERR_POISONED;
    zero_bytes(c, sizeof(*c));
    c->magic = YUDI_GES_MAGIC;
    c->schema_version = YUDI_GES_SCHEMA_VERSION;
    return YUDI_GES_OK;
}

int yudi_ges_bind(YudiGmuEvidenceCollector *c,
                  const YudiGmuEvidenceSources *s,
                  YudiGmuEvidenceBinding *out)
{
    YudiGmuEvidenceBinding binding;
    YudiGesSnapshot ledger;
    YudiGesSnapshot topology;
    YudiGesLease lease;
    uint64_t boot_digest = 0;
    uint64_t boot_generation = 0;
    uint64_t ledger_digest = 0;
    uint64_t ledger_generation = 0;
    uint64_t topology_digest = 0;
    uint64_t topology_revision = 0;
    uint64_t sequence = 0;
    int rc;

    rc = validate_binding_sources(c, s);
    if (rc) return rc;
    if (!out) return YUDI_GES_ERR_INPUT;

    zero_bytes(&binding, sizeof(binding));
    zero_bytes(&ledger, sizeof(ledger));
    zero_bytes(&topology, sizeof(topology));
    zero_bytes(&lease, sizeof(lease));
    binding.schema_version = YUDI_GES_SCHEMA_VERSION;

    rc = read_boot(s, &boot_digest, &boot_generation);
    if (rc) return fail_poison(c, rc);

    if (s->ledger_snapshot(s->cookie, &ledger)) {
        return fail_poison(c, YUDI_GES_ERR_SOURCE);
    }
    rc = read_snapshot(&ledger, &ledger_digest,
                       &ledger_generation);
    if (rc) return fail_poison(c, rc);

    if (s->topology_snapshot(s->cookie, &topology))
        return fail_poison(c, YUDI_GES_ERR_SOURCE);
    rc = read_snapshot(&topology, &topology_digest,
                       &topology_revision);
    if (rc) return fail_poison(c, rc);

    rc = read_sequence(c, s, &sequence);
    if (rc) return fail_poison(c, rc);

    rc = read_lease(s, &lease);
    if (rc) return fail_poison(c, rc);

    binding.boot_digest = boot_digest;
    binding.ledger_digest = ledger_digest;
    binding.topology_digest = topology_digest;
    binding.sequence = sequence;
    binding.lease_id = lease.lease_id;
    binding.tcs_index = lease.tcs_index;
    /* Every expected field is derived here; the caller never supplies one. */
    binding.expected.session_id = boot_digest;
    binding.expected.boot_session_generation = boot_generation;
    binding.expected.minimum_read_sequence = sequence;
    binding.expected.software_ledger_generation = ledger_generation;
    binding.expected.topology_revision = topology_revision;
    binding.receipt = receipt_of(&binding.expected, boot_digest, ledger_digest,
                                 topology_digest, lease.lease_id);
    binding.source_mask = YUDI_GES_SRC_BINDING;
    binding.state = YUDI_GES_BINDING_BOUND;
    *out = binding;
    c->binds++;
    return YUDI_GES_OK;
}

int yudi_ges_verify(YudiGmuEvidenceCollector *c,
                    const YudiGmuEvidenceSources *s,
                    const YudiGmuEvidenceBinding *binding)
{
    const YudiGmuReleaseExpected *expected;
    YudiGesSnapshot ledger;
    YudiGesSnapshot topology;
    YudiGesLease lease;
    uint64_t boot_digest = 0;
    uint64_t boot_generation = 0;
    uint64_t ledger_digest = 0;
    uint64_t ledger_generation = 0;
    uint64_t topology_digest = 0;
    uint64_t topology_revision = 0;
    uint64_t sequence = 0;
    int rc;

    rc = validate_binding_sources(c, s);
    if (rc) return rc;
    if (!binding || binding->schema_version != YUDI_GES_SCHEMA_VERSION ||
        binding->state != YUDI_GES_BINDING_BOUND ||
        binding->source_mask != YUDI_GES_SRC_BINDING)
        return YUDI_GES_ERR_INPUT;

    zero_bytes(&ledger, sizeof(ledger));
    zero_bytes(&topology, sizeof(topology));
    zero_bytes(&lease, sizeof(lease));

    rc = read_boot(s, &boot_digest, &boot_generation);
    if (rc) return fail_poison(c, rc);
    if (s->ledger_snapshot(s->cookie, &ledger))
        return fail_poison(c, YUDI_GES_ERR_SOURCE);
    rc = read_snapshot(&ledger, &ledger_digest,
                       &ledger_generation);
    if (rc) return fail_poison(c, rc);
    if (s->topology_snapshot(s->cookie, &topology))
        return fail_poison(c, YUDI_GES_ERR_SOURCE);
    rc = read_snapshot(&topology, &topology_digest,
                       &topology_revision);
    if (rc) return fail_poison(c, rc);
    rc = read_sequence(c, s, &sequence);
    if (rc) return fail_poison(c, rc);
    rc = read_lease(s, &lease);
    if (rc) return fail_poison(c, rc);

    expected = &binding->expected;
    /* A zero expected field is a wildcard attempt, never a match. */
    if (!expected->session_id || !expected->boot_session_generation ||
        !expected->minimum_read_sequence ||
        !expected->software_ledger_generation || !expected->topology_revision)
        return fail_poison(c, YUDI_GES_ERR_WILDCARD);
    /* Self-consistency: any edited expected field breaks the receipt. */
    if (receipt_of(expected, binding->boot_digest, binding->ledger_digest,
                   binding->topology_digest, binding->lease_id) !=
        binding->receipt)
        return fail_poison(c, YUDI_GES_ERR_DIGEST);
    if (binding->boot_digest != boot_digest ||
        binding->ledger_digest != ledger_digest ||
        binding->topology_digest != topology_digest)
        return fail_poison(c, YUDI_GES_ERR_DIGEST);
    if (expected->session_id != boot_digest ||
        expected->minimum_read_sequence != binding->sequence)
        return fail_poison(c, YUDI_GES_ERR_DIGEST);
    if (binding->sequence > sequence) return fail_poison(c, YUDI_GES_ERR_SEQUENCE);
    if (expected->boot_session_generation != boot_generation ||
        expected->software_ledger_generation != ledger_generation ||
        expected->topology_revision != topology_revision ||
        binding->lease_id != lease.lease_id ||
        binding->tcs_index != lease.tcs_index)
        return fail_poison(c, YUDI_GES_ERR_GENERATION);
    return YUDI_GES_OK;
}

static void classify_commit(const YudiGesCommit *commit,
                            YudiGmuReleaseEvidence *evidence)
{
    if (!commit->submitted) {
        evidence->transport_state = commit->transport_rc < 0
                                        ? YUDI_GMU_TRANSPORT_FAILED
                                        : YUDI_GMU_TRANSPORT_NOT_RUN;
    } else if (commit->retained) {
        evidence->transport_state = YUDI_GMU_TRANSPORT_RETAINED;
    } else if (commit->completed > commit->submitted) {
        /* More completions than sends is contradictory, never COMPLETE. */
        evidence->transport_state = YUDI_GMU_TRANSPORT_FAILED;
    } else if (commit->completed < commit->submitted) {
        evidence->transport_state = YUDI_GMU_TRANSPORT_PARTIAL;
    } else if (commit->transport_rc == 0) {
        evidence->transport_state = YUDI_GMU_TRANSPORT_COMPLETE;
    } else {
        evidence->transport_state = YUDI_GMU_TRANSPORT_FAILED;
    }

    if (!commit->cleanup_attempted) {
        evidence->cleanup_state = YUDI_GMU_CLEANUP_NOT_RUN;
    } else if (commit->retained) {
        evidence->cleanup_state = YUDI_GMU_CLEANUP_RETAINED;
    } else if (commit->cleanup_complete && commit->cleanup_rc == 0) {
        evidence->cleanup_state = YUDI_GMU_CLEANUP_COMPLETE;
    } else if (commit->cleanup_rc != 0) {
        evidence->cleanup_state = YUDI_GMU_CLEANUP_FAILED;
    } else {
        evidence->cleanup_state = YUDI_GMU_CLEANUP_UNKNOWN;
    }

    if (evidence->transport_state != YUDI_GMU_TRANSPORT_COMPLETE) {
        if (!commit->submitted && commit->transport_rc < 0)
            evidence->ddr_state = YUDI_GMU_DDR_STATE_REJECTED;
        else if (commit->retained || commit->transport_rc < 0 ||
                 commit->completed > commit->submitted)
            evidence->ddr_state = YUDI_GMU_DDR_STATE_FAILED;
        else if (commit->timed_out && commit->completed < commit->submitted)
            evidence->ddr_state = YUDI_GMU_DDR_STATE_TIMEOUT;
        else if (commit->submitted && commit->completed < commit->submitted)
            evidence->ddr_state = YUDI_GMU_DDR_STATE_PENDING;
        else
            evidence->ddr_state = YUDI_GMU_DDR_STATE_NOT_RUN;
        return;
    }
    /* A completed transport is still not a completed DDR commit until the
     * segment cleanup is proven. */
    evidence->ddr_state = evidence->cleanup_state == YUDI_GMU_CLEANUP_COMPLETE
                              ? YUDI_GMU_DDR_STATE_COMPLETE
                              : YUDI_GMU_DDR_STATE_PENDING;
}

/* A readback is current only when its own platform read counter is strictly
 * greater than the binding sequence; a pre-bind or zero counter is a replay. */
static uint32_t direct_state(const YudiGmuEvidenceSources *s, unsigned kind,
                             uint64_t minimum_sequence)
{
    YudiGesDirectRead read;

    zero_bytes(&read, sizeof(read));
    if (s->direct_read(s->cookie, kind, &read))
        return YUDI_GMU_EVIDENCE_UNKNOWN;
    /* mask==0 would make any observed value match: the wildcard case. */
    if (!read.mask || (read.expected & ~read.mask))
        return YUDI_GMU_EVIDENCE_UNKNOWN;
    if (!read.read_sequence || read.read_sequence <= minimum_sequence)
        return YUDI_GMU_EVIDENCE_UNKNOWN;
    return (read.observed & read.mask) == read.expected
               ? YUDI_GMU_EVIDENCE_VERIFIED
               : YUDI_GMU_EVIDENCE_UNKNOWN;
}

int yudi_ges_collect(YudiGmuEvidenceCollector *c,
                     const YudiGmuEvidenceSources *s,
                     const YudiGmuEvidenceBinding *binding,
                     YudiGmuReleaseEvidence *out)
{
    YudiGmuReleaseEvidence evidence;
    YudiGesSnapshot ledger;
    YudiGesSnapshot topology;
    YudiGesLease lease;
    YudiGesCommit commit;
    YudiGesWriters writers;
    YudiGesFirmware firmware;
    YudiGesMemory memory;
    uint64_t ledger_digest = 0;
    uint64_t ledger_generation = 0;
    uint64_t topology_digest = 0;
    uint64_t topology_revision = 0;
    int rc;

    /* Wiring and output errors are checked before verify() so a missing
     * callback or a null output cannot consume a read sequence first. */
    if (!out) return YUDI_GES_ERR_INPUT;
    rc = validate_evidence_sources(s);
    if (rc) return rc;
    rc = yudi_ges_verify(c, s, binding);
    if (rc) return rc;

    zero_bytes(&evidence, sizeof(evidence));
    zero_bytes(&ledger, sizeof(ledger));
    zero_bytes(&topology, sizeof(topology));
    zero_bytes(&lease, sizeof(lease));
    zero_bytes(&commit, sizeof(commit));
    zero_bytes(&writers, sizeof(writers));
    zero_bytes(&firmware, sizeof(firmware));
    zero_bytes(&memory, sizeof(memory));

    evidence.struct_version = YUDI_GMU_RELEASE_EVIDENCE_VERSION;
    evidence.evidence_size = sizeof(evidence);
    evidence.session_id = binding->expected.session_id;
    evidence.boot_session_generation = binding->expected.boot_session_generation;
    /* c->last_sequence was consumed by verify() in this same call. */
    evidence.read_sequence = c->last_sequence;
    evidence.software_ledger_generation =
        binding->expected.software_ledger_generation;
    evidence.topology_revision = binding->expected.topology_revision;
    evidence.lease_id = binding->lease_id;

    /* Independent re-read: the "observed" generation must still be the bound
     * one, otherwise the ledger moved during collection. */
    if (s->ledger_snapshot(s->cookie, &ledger))
        return fail_poison(c, YUDI_GES_ERR_SOURCE);
    rc = read_snapshot(&ledger, &ledger_digest,
                       &ledger_generation);
    if (rc) return fail_poison(c, rc);
    if (ledger_generation != evidence.software_ledger_generation ||
        ledger_digest != binding->ledger_digest)
        return fail_poison(c, YUDI_GES_ERR_GENERATION);
    evidence.observed_software_generation = ledger_generation;

    if (s->topology_snapshot(s->cookie, &topology))
        return fail_poison(c, YUDI_GES_ERR_SOURCE);
    rc = read_snapshot(&topology, &topology_digest,
                       &topology_revision);
    if (rc) return fail_poison(c, rc);
    if (topology_revision != evidence.topology_revision ||
        topology_digest != binding->topology_digest)
        return fail_poison(c, YUDI_GES_ERR_GENERATION);

    /* Lease: a different lease id or TCS means the bound lease moved.  A lease
     * that is merely no longer owned stays UNKNOWN so the gate blocks
     * WRITERS. */
    if (s->lease_snapshot(s->cookie, &lease))
        return fail_poison(c, YUDI_GES_ERR_SOURCE);
    if (lease.lease_id != binding->lease_id ||
        lease.tcs_index != binding->tcs_index)
        return fail_poison(c, YUDI_GES_ERR_GENERATION);
    evidence.tcs_lease_state = (lease.owner_epoch &&
                                lease.tcs_index < YUDI_GES_MAX_TCS)
                                   ? YUDI_GMU_EVIDENCE_LEASED
                                   : YUDI_GMU_EVIDENCE_UNKNOWN;

    if (s->writer_registry(s->cookie, &writers))
        return fail_poison(c, YUDI_GES_ERR_SOURCE);
    /* No registered writer, an unpublished census (epoch 0) or any observer
     * that is not on the shared lock entry is not VERIFIED. */
    evidence.writer_registry_state =
        (writers.registered && !writers.unregistered && writers.epoch)
            ? YUDI_GMU_EVIDENCE_VERIFIED
            : YUDI_GMU_EVIDENCE_UNKNOWN;

    if (s->commit_report(s->cookie, &commit))
        return fail_poison(c, YUDI_GES_ERR_SOURCE);
    classify_commit(&commit, &evidence);
    if (commit.submitted) {
        if (commit.generation_before != evidence.software_ledger_generation ||
            commit.generation_after != evidence.software_ledger_generation)
            return fail_poison(c, YUDI_GES_ERR_GENERATION);
        evidence.generation_before = commit.generation_before;
        evidence.generation_after = commit.generation_after;
    } else {
        /* Nothing was submitted, so there is no ledger edge; the DDR state
         * above is NOT_RUN/REJECTED and the gate still refuses release. */
        evidence.generation_before = evidence.software_ledger_generation;
        evidence.generation_after = evidence.software_ledger_generation;
    }

    /* The direct readbacks must have been taken after the binding; the binding
     * sequence is the floor for every per-read counter. */
    evidence.pdc_aop_state =
        direct_state(s, YUDI_GES_DIRECT_PDC_AOP, binding->sequence);
    evidence.gbif_halt_state =
        direct_state(s, YUDI_GES_DIRECT_GBIF_HALT, binding->sequence);
    evidence.clock_reset_state =
        direct_state(s, YUDI_GES_DIRECT_CLOCK_RESET, binding->sequence);
    evidence.smmu_state =
        direct_state(s, YUDI_GES_DIRECT_SMMU, binding->sequence);

    if (s->firmware_report(s->cookie, &firmware))
        return fail_poison(c, YUDI_GES_ERR_SOURCE);
    evidence.firmware_prealloc_state =
        (firmware.payload_blocks == YUDI_GES_FW_PAYLOAD_BLOCKS &&
         firmware.payload_bytes == YUDI_GES_FW_PAYLOAD_BYTES &&
         firmware.prealloc_blocks == YUDI_GES_FW_PREALLOC_BLOCKS &&
         firmware.barrier_done)
            ? YUDI_GMU_EVIDENCE_VERIFIED
            : YUDI_GMU_EVIDENCE_UNKNOWN;

    if (s->memory_session(s->cookie, &memory))
        return fail_poison(c, YUDI_GES_ERR_SOURCE);
    /* The memory session is bound to the platform boot token, not to the
     * derived session digest: a real backend returns its own 16-byte token.
     * The current boot must also still hash to the bound digest, otherwise a
     * same-generation UUID swap would let this read pass against a session
     * the rest of the evidence was not collected under. */
    {
        uint8_t boot_session[YUDI_GES_SESSION_BYTES];
        uint64_t boot_generation = 0;
        uint64_t boot_digest = 0;

        rc = read_boot_raw(s, boot_session, &boot_digest, &boot_generation);
        if (rc) return fail_poison(c, rc);
        if (boot_generation != binding->expected.boot_session_generation ||
            boot_digest != binding->boot_digest)
            return fail_poison(c, YUDI_GES_ERR_GENERATION);
        evidence.memory_session_state =
            (memory.owned &&
             bytes_equal(memory.boot_session, boot_session,
                         YUDI_GES_SESSION_BYTES))
                ? YUDI_GMU_EVIDENCE_VERIFIED
                : YUDI_GMU_EVIDENCE_UNKNOWN;
    }

    *out = evidence;
    c->collects++;
    return YUDI_GES_OK;
}
