/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host-tested stage31 gate and GMU local-only evidence collector.
 * Freestanding: no libc, no MMIO, no RPMh send, no CM3 write.  The low-level
 * yudi_gmu_start_stage31() call is only reached after every gate step passes
 * and is a normal undefined symbol for host tests to replace/observe. */
#include "yudi_gmu31_gate.h"

#include "yudi_gmu31_xnu.h"

#define GATE_FNV_OFFSET 1469598103934665603ull
#define GATE_FNV_PRIME 1099511628211ull

#define GATE_SLOT_COUNT 8u

typedef struct {
    unsigned used;
    uint64_t cookie;
    const YudiIccReleaseSource *source;
} GateSlot;

static GateSlot g_gate_slots[GATE_SLOT_COUNT];
static uint64_t g_gate_cookie_counter = 0x47u;

static void zero_bytes(void *destination, size_t bytes)
{
    unsigned char *out = (unsigned char *)destination;
    for (size_t i = 0; i < bytes; ++i) out[i] = 0;
}

static uint64_t gate_fnv(uint64_t hash, const void *bytes, size_t len)
{
    const unsigned char *p = (const unsigned char *)bytes;
    for (size_t i = 0; i < len; ++i) {
        hash ^= (uint64_t)p[i];
        hash *= GATE_FNV_PRIME;
    }
    return hash;
}

static uint64_t tagged_digest(const char *tag, const void *bytes, size_t len)
{
    size_t tag_len = 0;
    while (tag[tag_len]) ++tag_len;
    uint64_t hash = gate_fnv(GATE_FNV_OFFSET, tag, tag_len);
    return gate_fnv(hash, bytes, len);
}

static void put_le32(unsigned char *out, uint32_t value)
{
    for (unsigned i = 0; i < 4u; ++i)
        out[i] = (unsigned char)(value >> (8u * i));
}

static void put_le64(unsigned char *out, uint64_t value)
{
    for (unsigned i = 0; i < 8u; ++i)
        out[i] = (unsigned char)(value >> (8u * i));
}

static unsigned any_nonzero(const void *bytes, size_t len)
{
    const unsigned char *p = (const unsigned char *)bytes;
    for (size_t i = 0; i < len; ++i)
        if (p[i]) return 1u;
    return 0u;
}

static unsigned bytes_equal(const void *a, const void *b, size_t len)
{
    const unsigned char *pa = (const unsigned char *)a;
    const unsigned char *pb = (const unsigned char *)b;
    for (size_t i = 0; i < len; ++i)
        if (pa[i] != pb[i]) return 0u;
    return 1u;
}

/* ------------------------------------------------------------------------- */
/* GMU local-only collector                                                  */
/* ------------------------------------------------------------------------- */

static uint64_t local_direct_digest(const YudiGmuLocalRawEvidence *raw)
{
    unsigned char fields[YUDI_GES_DIRECT_COUNT * 12u];
    for (unsigned i = 0; i < YUDI_GES_DIRECT_COUNT; ++i) {
        put_le32(&fields[i * 12u + 0u], raw->direct[i].mask);
        put_le32(&fields[i * 12u + 4u], raw->direct[i].expected);
        put_le32(&fields[i * 12u + 8u], raw->direct[i].observed);
    }
    return tagged_digest("gmu31-local-direct", fields, sizeof(fields));
}

static uint64_t local_firmware_digest(const YudiGesFirmware *fw)
{
    unsigned char fields[16];
    put_le32(&fields[0], fw->payload_blocks);
    put_le32(&fields[4], fw->payload_bytes);
    put_le32(&fields[8], fw->prealloc_blocks);
    put_le32(&fields[12], fw->barrier_done);
    return tagged_digest("gmu31-local-firmware", fields, sizeof(fields));
}

static uint64_t local_memory_digest(const YudiGesMemory *memory)
{
    unsigned char fields[YUDI_GES_SESSION_BYTES + 4u];
    for (size_t i = 0; i < YUDI_GES_SESSION_BYTES; ++i)
        fields[i] = memory->boot_session[i];
    put_le32(&fields[YUDI_GES_SESSION_BYTES], memory->owned);
    return tagged_digest("gmu31-local-memory", fields, sizeof(fields));
}

static uint64_t local_stable_digest(const YudiGmuLocalRawEvidence *raw,
                                    uint32_t source_mask)
{
    unsigned char fields[4u * 4u + 3u * 8u];
    put_le32(&fields[0], source_mask);
    put_le32(&fields[4], raw->direct_valid_mask);
    put_le32(&fields[8], raw->firmware_valid);
    put_le32(&fields[12], raw->memory_valid);
    put_le64(&fields[16], local_direct_digest(raw));
    put_le64(&fields[24], local_firmware_digest(&raw->firmware));
    put_le64(&fields[32], local_memory_digest(&raw->memory));
    return tagged_digest("gmu31-local-stable", fields, sizeof(fields));
}

static uint64_t local_receipt_digest(uint64_t stable_digest,
                                     uint32_t source_mask)
{
    unsigned char fields[12];
    put_le64(&fields[0], stable_digest);
    put_le32(&fields[8], source_mask);
    return tagged_digest("gmu31-local-receipt", fields, sizeof(fields));
}

static int local_poison(YudiGmu31LocalCollector *collector, int rc)
{
    if (collector && rc != YUDI_GES_ERR_INPUT) {
        collector->poisoned = 1u;
        collector->poison_reason = rc;
    }
    return rc;
}

static int local_validate_binding(const YudiGmu31LocalBinding *binding)
{
    if (!binding) return YUDI_GES_ERR_INPUT;
    if (binding->magic != YUDI_GMU31_LOCAL_BINDING_MAGIC ||
        binding->version != YUDI_GMU31_LOCAL_BINDING_VERSION)
        return YUDI_GES_ERR_INPUT;
    if (binding->state == YUDI_GMU31_LOCAL_BINDING_POISONED)
        return YUDI_GES_ERR_POISONED;
    if (binding->state != YUDI_GMU31_LOCAL_BINDING_BOUND)
        return YUDI_GES_ERR_INPUT;
    if (binding->source_mask != YUDI_GMU31_LOCAL_SRC_ALL)
        return YUDI_GES_ERR_WILDCARD;
    if (!binding->local_baseline_sequence)
        return YUDI_GES_ERR_WILDCARD;
    if (local_receipt_digest(binding->stable_digest, binding->source_mask) !=
        binding->local_receipt)
        return YUDI_GES_ERR_DIGEST;
    return YUDI_GES_OK;
}

/* Compare stable fields and explicit digests without calling a provider.
 * Implemented separately to keep local_validate_binding read-only. */
static uint64_t local_stable_digest_from_digests(uint32_t source_mask,
                                                 uint32_t direct_valid,
                                                 uint32_t firmware_valid,
                                                 uint32_t memory_valid,
                                                 uint64_t direct_digest,
                                                 uint64_t firmware_digest,
                                                 uint64_t memory_digest)
{
    unsigned char fields[4u * 4u + 3u * 8u];
    put_le32(&fields[0], source_mask);
    put_le32(&fields[4], direct_valid);
    put_le32(&fields[8], firmware_valid);
    put_le32(&fields[12], memory_valid);
    put_le64(&fields[16], direct_digest);
    put_le64(&fields[24], firmware_digest);
    put_le64(&fields[32], memory_digest);
    return tagged_digest("gmu31-local-stable", fields, sizeof(fields));
}

/* Check that binding's stable_digest equals the recomputation that includes
 * the valid masks.  local_collect/bind compare full fresh raw digests. */
static int local_validate_digests_consistent(const YudiGmu31LocalBinding *b)
{
    if (!b->direct_digest || !b->firmware_digest || !b->memory_digest ||
        !b->stable_digest)
        return YUDI_GES_ERR_WILDCARD;
    if (local_receipt_digest(b->stable_digest, b->source_mask) !=
        b->local_receipt)
        return YUDI_GES_ERR_DIGEST;
    uint64_t expected = local_stable_digest_from_digests(
        b->source_mask, 0xfu, 1u, 1u, b->direct_digest, b->firmware_digest,
        b->memory_digest);
    if (expected != b->stable_digest)
        return YUDI_GES_ERR_DIGEST;
    return YUDI_GES_OK;
}

static int local_validate_sources(const YudiGmu31LocalSources *sources)
{
    if (!sources) return YUDI_GES_ERR_INPUT;
    if (!sources->direct_read || !sources->firmware_report ||
        !sources->memory_session)
        return YUDI_GES_ERR_INPUT;
    return YUDI_GES_OK;
}

static int local_validate_raw_shape(const YudiGmuLocalRawEvidence *raw)
{
    if (!raw) return YUDI_GES_ERR_INPUT;
    if (raw->direct_valid_mask != 0xfu || raw->firmware_valid != 1u ||
        raw->memory_valid != 1u)
        return YUDI_GES_ERR_WILDCARD;
    for (unsigned i = 0; i < YUDI_GES_DIRECT_COUNT; ++i) {
        const YudiGesDirectRead *d = &raw->direct[i];
        if (!d->mask || (d->expected & ~d->mask) || !d->read_sequence)
            return YUDI_GES_ERR_WILDCARD;
    }
    if (raw->firmware.payload_blocks != YUDI_GES_FW_PAYLOAD_BLOCKS ||
        raw->firmware.payload_bytes != YUDI_GES_FW_PAYLOAD_BYTES ||
        raw->firmware.prealloc_blocks != YUDI_GES_FW_PREALLOC_BLOCKS ||
        raw->firmware.barrier_done != 1u)
        return YUDI_GES_ERR_WILDCARD;
    if (raw->memory.owned != 1u)
        return YUDI_GES_ERR_WILDCARD;
    return YUDI_GES_OK;
}

static int local_validate_batch_sequences(const YudiGmuLocalRawEvidence *raw,
                                          uint64_t floor)
{
    uint64_t previous = floor;
    for (unsigned i = 0; i < YUDI_GES_DIRECT_COUNT; ++i) {
        uint64_t seq = raw->direct[i].read_sequence;
        if (seq <= floor || seq <= previous)
            return YUDI_GES_ERR_SEQUENCE;
        previous = seq;
    }
    return YUDI_GES_OK;
}

static int local_read_sources(const YudiGmu31LocalSources *sources,
                              YudiGmuLocalRawEvidence *raw)
{
    zero_bytes(raw, sizeof(*raw));
    for (unsigned i = 0; i < YUDI_GES_DIRECT_COUNT; ++i) {
        if (sources->direct_read(sources->cookie, i, &raw->direct[i]))
            return YUDI_GES_ERR_SOURCE;
    }
    if (sources->firmware_report(sources->cookie, &raw->firmware))
        return YUDI_GES_ERR_SOURCE;
    if (sources->memory_session(sources->cookie, &raw->memory))
        return YUDI_GES_ERR_SOURCE;
    raw->direct_valid_mask = 0xfu;
    raw->firmware_valid = 1u;
    raw->memory_valid = 1u;
    return YUDI_GES_OK;
}

int yudi_gmu31_local_collector_init(YudiGmu31LocalCollector *collector)
{
    if (!collector) return YUDI_GES_ERR_INPUT;
    if (collector->magic == YUDI_GES_MAGIC && collector->poisoned)
        return YUDI_GES_ERR_POISONED;
    zero_bytes(collector, sizeof(*collector));
    collector->magic = YUDI_GES_MAGIC;
    return YUDI_GES_OK;
}

int yudi_gmu31_local_bind(YudiGmu31LocalCollector *collector,
                          const YudiGmu31LocalSources *sources,
                          YudiGmu31LocalBinding *binding,
                          YudiGmuLocalRawEvidence *raw)
{
    if (!collector || !sources || !binding || !raw)
        return YUDI_GES_ERR_INPUT;
    if (collector->magic != YUDI_GES_MAGIC)
        return YUDI_GES_ERR_INPUT;
    if (collector->poisoned) return YUDI_GES_ERR_POISONED;
    int rc = local_validate_sources(sources);
    if (rc != YUDI_GES_OK) return local_poison(collector, rc);
    zero_bytes(binding, sizeof(*binding));
    zero_bytes(raw, sizeof(*raw));

    YudiGmuLocalRawEvidence fresh;
    rc = local_read_sources(sources, &fresh);
    if (rc != YUDI_GES_OK) return local_poison(collector, rc);
    rc = local_validate_raw_shape(&fresh);
    if (rc != YUDI_GES_OK) return local_poison(collector, rc);
    if (!any_nonzero(fresh.memory.boot_session, YUDI_GES_SESSION_BYTES))
        return local_poison(collector, YUDI_GES_ERR_WILDCARD);
    rc = local_validate_batch_sequences(&fresh, collector->last_local_sequence);
    if (rc != YUDI_GES_OK) return local_poison(collector, rc);

    uint64_t baseline =
        fresh.direct[YUDI_GES_DIRECT_COUNT - 1u].read_sequence;
    binding->magic = YUDI_GMU31_LOCAL_BINDING_MAGIC;
    binding->version = YUDI_GMU31_LOCAL_BINDING_VERSION;
    binding->state = YUDI_GMU31_LOCAL_BINDING_BOUND;
    binding->source_mask = YUDI_GMU31_LOCAL_SRC_ALL;
    binding->direct_digest = local_direct_digest(&fresh);
    binding->firmware_digest = local_firmware_digest(&fresh.firmware);
    binding->memory_digest = local_memory_digest(&fresh.memory);
    binding->stable_digest = local_stable_digest(&fresh, binding->source_mask);
    binding->local_baseline_sequence = baseline;
    binding->local_receipt =
        local_receipt_digest(binding->stable_digest, binding->source_mask);
    *raw = fresh;
    collector->last_local_sequence = baseline;
    ++collector->binds;
    return YUDI_GES_OK;
}

int yudi_gmu31_local_verify(YudiGmu31LocalCollector *collector,
                            const YudiGmu31LocalSources *sources,
                            const YudiGmu31LocalBinding *binding)
{
    if (!collector || !sources || !binding) return YUDI_GES_ERR_INPUT;
    if (collector->magic != YUDI_GES_MAGIC) return YUDI_GES_ERR_INPUT;
    if (collector->poisoned) return YUDI_GES_ERR_POISONED;
    int rc = local_validate_sources(sources);
    if (rc != YUDI_GES_OK) return rc;
    rc = local_validate_binding(binding);
    if (rc != YUDI_GES_OK) return rc;
    return local_validate_digests_consistent(binding);
}

int yudi_gmu31_local_collect(YudiGmu31LocalCollector *collector,
                             const YudiGmu31LocalSources *sources,
                             const YudiGmu31LocalBinding *binding,
                             YudiGmuLocalRawEvidence *raw,
                             YudiGmuLocalEvidence *evidence)
{
    if (!collector || !sources || !binding || !raw || !evidence)
        return YUDI_GES_ERR_INPUT;
    if (collector->magic != YUDI_GES_MAGIC)
        return YUDI_GES_ERR_INPUT;
    if (collector->poisoned) return YUDI_GES_ERR_POISONED;
    int rc = local_validate_sources(sources);
    if (rc != YUDI_GES_OK) return local_poison(collector, rc);
    rc = local_validate_binding(binding);
    if (rc != YUDI_GES_OK) return local_poison(collector, rc);
    rc = local_validate_digests_consistent(binding);
    if (rc != YUDI_GES_OK) return local_poison(collector, rc);
    zero_bytes(raw, sizeof(*raw));
    zero_bytes(evidence, sizeof(*evidence));

    YudiGmuLocalRawEvidence fresh;
    rc = local_read_sources(sources, &fresh);
    if (rc != YUDI_GES_OK) return local_poison(collector, rc);
    rc = local_validate_raw_shape(&fresh);
    if (rc != YUDI_GES_OK) return local_poison(collector, rc);
    if (!any_nonzero(fresh.memory.boot_session, YUDI_GES_SESSION_BYTES))
        return local_poison(collector, YUDI_GES_ERR_WILDCARD);

    uint64_t direct_digest = local_direct_digest(&fresh);
    uint64_t firmware_digest = local_firmware_digest(&fresh.firmware);
    uint64_t memory_digest = local_memory_digest(&fresh.memory);
    uint64_t stable_digest =
        local_stable_digest(&fresh, YUDI_GMU31_LOCAL_SRC_ALL);
    if (direct_digest != binding->direct_digest ||
        firmware_digest != binding->firmware_digest ||
        memory_digest != binding->memory_digest ||
        stable_digest != binding->stable_digest)
        return local_poison(collector, YUDI_GES_ERR_DIGEST);

    uint64_t floor = collector->last_local_sequence;
    if (binding->local_baseline_sequence > floor)
        floor = binding->local_baseline_sequence;
    rc = local_validate_batch_sequences(&fresh, floor);
    if (rc != YUDI_GES_OK) return local_poison(collector, rc);
    uint64_t maximum =
        fresh.direct[YUDI_GES_DIRECT_COUNT - 1u].read_sequence;
    if (maximum <= collector->last_local_sequence)
        return local_poison(collector, YUDI_GES_ERR_SEQUENCE);

    YudiGmuLocalEvidence fresh_evidence;
    zero_bytes(&fresh_evidence, sizeof(fresh_evidence));
    fresh_evidence.struct_version = YUDI_GMU_LOCAL_EVIDENCE_VERSION;
    fresh_evidence.struct_size = sizeof(fresh_evidence);
    fresh_evidence.pdc_aop_state = YUDI_GMU_EVIDENCE_VERIFIED;
    fresh_evidence.gbif_halt_state = YUDI_GMU_EVIDENCE_VERIFIED;
    fresh_evidence.clock_reset_state = YUDI_GMU_EVIDENCE_VERIFIED;
    fresh_evidence.smmu_state = YUDI_GMU_EVIDENCE_VERIFIED;
    fresh_evidence.firmware_prealloc_state = YUDI_GMU_EVIDENCE_VERIFIED;
    fresh_evidence.memory_session_state = YUDI_GMU_EVIDENCE_VERIFIED;
    fresh_evidence.memory_owned = 1u;
    for (size_t i = 0; i < YUDI_GES_SESSION_BYTES; ++i)
        fresh_evidence.memory_boot_session[i] =
            fresh.memory.boot_session[i];

    *raw = fresh;
    *evidence = fresh_evidence;
    collector->last_local_sequence = maximum;
    ++collector->collects;
    return YUDI_GES_OK;
}

/* ------------------------------------------------------------------------- */
/* Gate result/error mapping                                                 */
/* ------------------------------------------------------------------------- */

static void gate_block_result(YudiGmuResult *result, uint32_t reason)
{
    zero_bytes(result, sizeof(*result));
    result->stage = YUDI_GMU_STAGE_PREREQUISITE;
    result->cm3_release_attempted = 0u;
    result->release_blocked = 1u;
    result->release_reason = reason ? reason : YUDI_GMU_BLOCK_ABI;
}

static int map_irs_error(int rc, uint32_t *reason)
{
    switch (rc) {
    case YUDI_IRS_OK:
        return YUDI_GMU31_GATE_OK;
    case YUDI_IRS_ERR_INPUT:
    case YUDI_IRS_ERR_SOURCE:
    case YUDI_IRS_ERR_STATE:
    case YUDI_IRS_ERR_SEAL:
        *reason = YUDI_GMU_BLOCK_ABI;
        return YUDI_GMU31_GATE_ERR_ICC_SEAL;
    case YUDI_IRS_ERR_SESSION:
        *reason = YUDI_GMU_BLOCK_SESSION;
        return YUDI_GMU31_GATE_ERR_ICC_SEAL;
    case YUDI_IRS_ERR_SEQUENCE:
    case YUDI_IRS_ERR_TOPOLOGY:
    case YUDI_IRS_ERR_GENERATION:
        *reason = YUDI_GMU_BLOCK_GENERATION;
        return YUDI_GMU31_GATE_ERR_MAPPING;
    case YUDI_IRS_ERR_RUNTIME:
    case YUDI_IRS_ERR_WRITERS:
        *reason = YUDI_GMU_BLOCK_WRITERS;
        return YUDI_GMU31_GATE_ERR_ICC_NOT_READY;
    case YUDI_IRS_ERR_UNSUPPORTED:
        *reason = YUDI_GMU_BLOCK_TRANSPORT;
        return YUDI_GMU31_GATE_ERR_ICC_NOT_READY;
    case YUDI_IRS_ERR_RETAINED:
        *reason = YUDI_GMU_BLOCK_TRANSPORT;
        return YUDI_GMU31_GATE_ERR_BLOCKED;
    default:
        *reason = YUDI_GMU_BLOCK_ABI;
        return YUDI_GMU31_GATE_ERR_ICC_SEAL;
    }
}

static int map_il_or_irs_error(int rc, uint32_t *reason)
{
    if (rc <= -180 && rc >= -191) return map_irs_error(rc, reason);
    switch (rc) {
    case YUDI_IL_OK:
        return YUDI_GMU31_GATE_OK;
    case YUDI_IL_ERR_INPUT:
        *reason = YUDI_GMU_BLOCK_ABI;
        return YUDI_GMU31_GATE_ERR_ICC_SEAL;
    case YUDI_IL_ERR_SESSION:
        *reason = YUDI_GMU_BLOCK_SESSION;
        return YUDI_GMU31_GATE_ERR_ICC_SEAL;
    case YUDI_IL_ERR_STALE_SEQUENCE:
    case YUDI_IL_ERR_GENERATION:
    case YUDI_IL_ERR_TOPOLOGY:
    case YUDI_IL_ERR_HARDWARE_GENERATION:
        *reason = YUDI_GMU_BLOCK_GENERATION;
        return YUDI_GMU31_GATE_ERR_MAPPING;
    case YUDI_IL_ERR_COMMAND_MISMATCH:
    case YUDI_IL_ERR_TRANSACTION:
        *reason = YUDI_GMU_BLOCK_ABI;
        return YUDI_GMU31_GATE_ERR_ICC_SEAL;
    case YUDI_IL_ERR_RUNTIME_TCS_RETAINED:
        *reason = YUDI_GMU_BLOCK_TRANSPORT;
        return YUDI_GMU31_GATE_ERR_BLOCKED;
    case YUDI_IL_ERR_LEASE:
    case YUDI_IL_ERR_LEASE_CONFLICT:
    case YUDI_IL_ERR_LOCK:
    case YUDI_IL_ERR_UNKNOWN_WRITER:
    case YUDI_IL_ERR_SAME_DRV_UNREGISTERED:
    case YUDI_IL_ERR_RUNTIME_UNINITIALIZED:
    case YUDI_IL_ERR_RUNTIME_DOMAIN:
    case YUDI_IL_ERR_RUNTIME_NESTED:
    case YUDI_IL_ERR_RUNTIME_OWNER:
    case YUDI_IL_ERR_RUNTIME_RELEASE:
    case YUDI_IL_ERR_PURPOSE:
        *reason = YUDI_GMU_BLOCK_WRITERS;
        return YUDI_GMU31_GATE_ERR_ICC_NOT_READY;
    case YUDI_IL_ERR_UNSUPPORTED_TRANSPORT:
        *reason = YUDI_GMU_BLOCK_TRANSPORT;
        return YUDI_GMU31_GATE_ERR_ICC_NOT_READY;
    default:
        *reason = YUDI_GMU_BLOCK_ABI;
        return YUDI_GMU31_GATE_ERR_ICC_SEAL;
    }
}

static int map_ges_error(int rc, unsigned role, uint32_t *reason)
{
    switch (rc) {
    case YUDI_GES_OK:
        return YUDI_GMU31_GATE_OK;
    case YUDI_GES_ERR_INPUT:
    case YUDI_GES_ERR_POISONED:
        *reason = YUDI_GMU_BLOCK_ABI;
        return YUDI_GMU31_GATE_ERR_LOCAL;
    case YUDI_GES_ERR_SOURCE:
    case YUDI_GES_ERR_WILDCARD:
        *reason = role == 1u ? YUDI_GMU_BLOCK_FIRMWARE
                  : role == 2u ? YUDI_GMU_BLOCK_SESSION
                               : YUDI_GMU_BLOCK_HARDWARE_PRECONDITIONS;
        return YUDI_GMU31_GATE_ERR_LOCAL;
    case YUDI_GES_ERR_DIGEST:
        *reason = YUDI_GMU_BLOCK_ABI;
        return YUDI_GMU31_GATE_ERR_LOCAL;
    case YUDI_GES_ERR_SEQUENCE:
    case YUDI_GES_ERR_GENERATION:
        *reason = YUDI_GMU_BLOCK_GENERATION;
        return YUDI_GMU31_GATE_ERR_MAPPING;
    default:
        *reason = YUDI_GMU_BLOCK_ABI;
        return YUDI_GMU31_GATE_ERR_LOCAL;
    }
}

/* ------------------------------------------------------------------------- */
/* Gate precheck steps                                                       */
/* ------------------------------------------------------------------------- */

static int gate_validate_request(const YudiGmu31GateRequest *request)
{
    if (!request) return YUDI_GMU31_GATE_ERR_INPUT;
    if (request->struct_version != YUDI_GMU31_GATE_REQUEST_VERSION ||
        request->struct_size != sizeof(*request))
        return YUDI_GMU31_GATE_ERR_INPUT;
    if (!request->icc_source || !request->icc_expected ||
        !request->icc_binding || !request->icc_runtime ||
        !request->icc_writers || !request->gmu_local_collector ||
        !request->gmu_local_sources || !request->gmu_local_binding ||
        !request->gmu_local_raw || !request->gmu_local_evidence ||
        !request->icc_boot_source_id || !request->gmu_memory_source_id ||
        !request->device || !request->ops)
        return YUDI_GMU31_GATE_ERR_INPUT;
    if (!request->now || !request->poll_count || request->poll_count > 1000u)
        return YUDI_GMU31_GATE_ERR_INPUT;
    return YUDI_GMU31_GATE_OK;
}

static int gate_check_icc_result(const YudiIccReleaseBinding *binding,
                                 uint32_t *reason)
{
    /* submission UNKNOWN(0) may have been written; NOT_SUBMITTED(1) is a
     * deterministic pre-write refusal; neither authorizes release. */
    if (binding->submission != YUDI_IRS_SUBMISSION_SUBMITTED) {
        *reason = YUDI_GMU_BLOCK_TRANSPORT;
        return YUDI_GMU31_GATE_ERR_BLOCKED;
    }
    if (binding->retained || binding->partial_seen) {
        *reason = YUDI_GMU_BLOCK_TRANSPORT;
        return YUDI_GMU31_GATE_ERR_BLOCKED;
    }
    if (binding->generation_changed) {
        *reason = YUDI_GMU_BLOCK_GENERATION;
        return YUDI_GMU31_GATE_ERR_BLOCKED;
    }
    if (binding->transport_state != YUDI_IRS_TRANSPORT_COMPLETE) {
        *reason = YUDI_GMU_BLOCK_TRANSPORT;
        return YUDI_GMU31_GATE_ERR_BLOCKED;
    }
    if (binding->cleanup_state != YUDI_IRS_CLEANUP_COMPLETE) {
        *reason = YUDI_GMU_BLOCK_CLEANUP;
        return YUDI_GMU31_GATE_ERR_BLOCKED;
    }
    if (binding->ddr_state != YUDI_IRS_DDR_COMPLETE) {
        *reason = YUDI_GMU_BLOCK_DDR;
        return YUDI_GMU31_GATE_ERR_BLOCKED;
    }
    if (!binding->software_ledger_generation ||
        binding->generation_before != binding->software_ledger_generation ||
        binding->generation_after != binding->software_ledger_generation ||
        binding->observed_software_generation !=
            binding->software_ledger_generation) {
        *reason = YUDI_GMU_BLOCK_GENERATION;
        return YUDI_GMU31_GATE_ERR_BLOCKED;
    }
    if (!binding->writer_registry_verified ||
        binding->same_drv_unregistered_writers ||
        !binding->registered_writers_lock_bound ||
        binding->other_writers_state != YUDI_IRS_OTHER_WRITERS_NONE) {
        *reason = YUDI_GMU_BLOCK_WRITERS;
        return YUDI_GMU31_GATE_ERR_BLOCKED;
    }
    if (binding->lease_state != YUDI_IL_LEASE_HELD ||
        !binding->lease_id || !binding->owner_id ||
        binding->domain != YUDI_IRS_DOMAIN_APPS ||
        binding->drv != YUDI_RSC_DRV_APPS ||
        binding->tcs >= YUDI_IL_TCS_COUNT) {
        *reason = YUDI_GMU_BLOCK_WRITERS;
        return YUDI_GMU31_GATE_ERR_ICC_NOT_READY;
    }
    unsigned backend_ok = binding->backend == YUDI_IRS_BACKEND_REAL_RPMH;
#if defined(YUDI_IRS_TRUSTED_PLATFORM) && defined(YUDI_IRS_HOST_TEST_READINESS)
    if (binding->backend == YUDI_IRS_BACKEND_FAKE_HOST && binding->host_only)
        backend_ok = 1u;
#endif
    if (!backend_ok) {
        *reason = YUDI_GMU_BLOCK_TRANSPORT;
        return YUDI_GMU31_GATE_ERR_BLOCKED;
    }
    return YUDI_GMU31_GATE_OK;
}

static int map_transport_state(uint32_t value, uint32_t *out)
{
    switch (value) {
    case YUDI_IRS_TRANSPORT_NOT_RUN: *out = YUDI_GMU_TRANSPORT_NOT_RUN; return 1;
    case YUDI_IRS_TRANSPORT_COMPLETE: *out = YUDI_GMU_TRANSPORT_COMPLETE; return 1;
    case YUDI_IRS_TRANSPORT_PARTIAL: *out = YUDI_GMU_TRANSPORT_PARTIAL; return 1;
    case YUDI_IRS_TRANSPORT_FAILED: *out = YUDI_GMU_TRANSPORT_FAILED; return 1;
    case YUDI_IRS_TRANSPORT_RETAINED: *out = YUDI_GMU_TRANSPORT_RETAINED; return 1;
    case YUDI_IRS_TRANSPORT_UNKNOWN: *out = YUDI_GMU_TRANSPORT_UNKNOWN; return 1;
    default: return 0;
    }
}

static int map_ddr_state(uint32_t value, uint32_t *out)
{
    switch (value) {
    case YUDI_IRS_DDR_NOT_RUN: *out = YUDI_GMU_DDR_STATE_NOT_RUN; return 1;
    case YUDI_IRS_DDR_COMPLETE: *out = YUDI_GMU_DDR_STATE_COMPLETE; return 1;
    case YUDI_IRS_DDR_REJECTED: *out = YUDI_GMU_DDR_STATE_REJECTED; return 1;
    case YUDI_IRS_DDR_FAILED: *out = YUDI_GMU_DDR_STATE_FAILED; return 1;
    case YUDI_IRS_DDR_UNKNOWN: *out = YUDI_GMU_DDR_STATE_UNKNOWN; return 1;
    default: return 0;
    }
}

static int map_cleanup_state(uint32_t value, uint32_t *out)
{
    switch (value) {
    case YUDI_IRS_CLEANUP_NOT_RUN: *out = YUDI_GMU_CLEANUP_NOT_RUN; return 1;
    case YUDI_IRS_CLEANUP_COMPLETE: *out = YUDI_GMU_CLEANUP_COMPLETE; return 1;
    case YUDI_IRS_CLEANUP_FAILED: *out = YUDI_GMU_CLEANUP_FAILED; return 1;
    case YUDI_IRS_CLEANUP_RETAINED: *out = YUDI_GMU_CLEANUP_RETAINED; return 1;
    case YUDI_IRS_CLEANUP_UNKNOWN: *out = YUDI_GMU_CLEANUP_UNKNOWN; return 1;
    default: return 0;
    }
}

static int gate_map_receipts(const YudiGmu31GateRequest *request,
                             YudiGmuReleaseExpected *want,
                             YudiGmuReleaseEvidence *ev, uint32_t *reason)
{
    const YudiIccReleaseExpected *expected = request->icc_expected;
    const YudiIccReleaseBinding *binding = request->icc_binding;
    const YudiGmuLocalEvidence *local = request->gmu_local_evidence;

    zero_bytes(want, sizeof(*want));
    zero_bytes(ev, sizeof(*ev));
    if (!any_nonzero(expected->boot_session, YUDI_IRS_SESSION_BYTES) ||
        !bytes_equal(expected->boot_session, binding->boot_session,
                     YUDI_IRS_SESSION_BYTES)) {
        *reason = YUDI_GMU_BLOCK_SESSION;
        return YUDI_GMU31_GATE_ERR_MAPPING;
    }
    if (!expected->boot_session_generation ||
        expected->boot_session_generation !=
            binding->boot_session_generation) {
        *reason = YUDI_GMU_BLOCK_SESSION;
        return YUDI_GMU31_GATE_ERR_MAPPING;
    }
    if (!expected->minimum_read_sequence || !binding->read_sequence ||
        binding->read_sequence < expected->minimum_read_sequence) {
        *reason = YUDI_GMU_BLOCK_GENERATION;
        return YUDI_GMU31_GATE_ERR_MAPPING;
    }
    if (!expected->software_ledger_generation ||
        expected->software_ledger_generation !=
            binding->software_ledger_generation ||
        binding->observed_software_generation !=
            binding->software_ledger_generation) {
        *reason = YUDI_GMU_BLOCK_GENERATION;
        return YUDI_GMU31_GATE_ERR_MAPPING;
    }
    if (!expected->topology_revision ||
        expected->topology_revision != binding->topology_revision ||
        !expected->cmd_db_revision ||
        expected->cmd_db_revision != binding->cmd_db_revision) {
        *reason = YUDI_GMU_BLOCK_GENERATION;
        return YUDI_GMU31_GATE_ERR_MAPPING;
    }
    if (!any_nonzero(expected->plan_hash, YUDI_IRS_HASH_BYTES) ||
        !any_nonzero(expected->topology_hash, YUDI_IRS_HASH_BYTES) ||
        !any_nonzero(expected->cmd_db_hash, YUDI_IRS_HASH_BYTES) ||
        !bytes_equal(expected->plan_hash, binding->plan_hash,
                     YUDI_IRS_HASH_BYTES) ||
        !bytes_equal(expected->topology_hash, binding->topology_hash,
                     YUDI_IRS_HASH_BYTES) ||
        !bytes_equal(expected->cmd_db_hash, binding->cmd_db_hash,
                     YUDI_IRS_HASH_BYTES)) {
        *reason = YUDI_GMU_BLOCK_GENERATION;
        return YUDI_GMU31_GATE_ERR_MAPPING;
    }
    if (!local ||
        local->struct_version != YUDI_GMU_LOCAL_EVIDENCE_VERSION ||
        local->struct_size != sizeof(*local)) {
        *reason = YUDI_GMU_BLOCK_ABI;
        return YUDI_GMU31_GATE_ERR_MAPPING;
    }

    want->session_id =
        tagged_digest("gmu31-boot", binding->boot_session,
                      YUDI_IRS_SESSION_BYTES);
    if (!want->session_id) {
        *reason = YUDI_GMU_BLOCK_SESSION;
        return YUDI_GMU31_GATE_ERR_MAPPING;
    }
    want->boot_session_generation = binding->boot_session_generation;
    want->minimum_read_sequence = expected->minimum_read_sequence;
    want->software_ledger_generation = binding->software_ledger_generation;
    want->topology_revision = (uint64_t)binding->topology_revision;

    ev->struct_version = YUDI_GMU_RELEASE_EVIDENCE_VERSION;
    ev->evidence_size = sizeof(*ev);
    ev->session_id = want->session_id;
    ev->boot_session_generation = binding->boot_session_generation;
    ev->read_sequence = binding->read_sequence;
    ev->software_ledger_generation = binding->software_ledger_generation;
    ev->observed_software_generation = binding->observed_software_generation;
    ev->topology_revision = (uint64_t)binding->topology_revision;
    ev->lease_id = binding->lease_id;

    uint32_t mapped = 0;
    if (!map_transport_state(binding->transport_state, &mapped)) {
        *reason = YUDI_GMU_BLOCK_TRANSPORT;
        return YUDI_GMU31_GATE_ERR_MAPPING;
    }
    ev->transport_state = mapped;
    if (!map_cleanup_state(binding->cleanup_state, &mapped)) {
        *reason = YUDI_GMU_BLOCK_CLEANUP;
        return YUDI_GMU31_GATE_ERR_MAPPING;
    }
    ev->cleanup_state = mapped;
    if (!map_ddr_state(binding->ddr_state, &mapped)) {
        *reason = YUDI_GMU_BLOCK_DDR;
        return YUDI_GMU31_GATE_ERR_MAPPING;
    }
    ev->ddr_state = mapped;
    ev->generation_before = binding->generation_before;
    ev->generation_after = binding->generation_after;
    ev->writer_registry_state = YUDI_GMU_EVIDENCE_VERIFIED;
    ev->tcs_lease_state = YUDI_GMU_EVIDENCE_LEASED;
    ev->pdc_aop_state = local->pdc_aop_state;
    ev->gbif_halt_state = local->gbif_halt_state;
    ev->clock_reset_state = local->clock_reset_state;
    ev->smmu_state = local->smmu_state;
    ev->firmware_prealloc_state = local->firmware_prealloc_state;
    ev->memory_session_state = local->memory_session_state;
    return YUDI_GMU31_GATE_OK;
}

static int gate_validate_local_evidence(const YudiGmuLocalRawEvidence *raw,
                                        const YudiGmuLocalEvidence *ev,
                                        const YudiIccReleaseExpected *expected,
                                        uint32_t *reason)
{
    if (!raw || !ev || !expected) {
        *reason = YUDI_GMU_BLOCK_ABI;
        return YUDI_GMU31_GATE_ERR_LOCAL;
    }
    if (ev->struct_version != YUDI_GMU_LOCAL_EVIDENCE_VERSION ||
        ev->struct_size != sizeof(*ev)) {
        *reason = YUDI_GMU_BLOCK_ABI;
        return YUDI_GMU31_GATE_ERR_LOCAL;
    }
    for (unsigned i = 0; i < YUDI_GES_DIRECT_COUNT; ++i) {
        if (!raw->direct[i].mask || !raw->direct_valid_mask ||
            (raw->direct[i].expected & ~raw->direct[i].mask)) {
            *reason = YUDI_GMU_BLOCK_HARDWARE_PRECONDITIONS;
            return YUDI_GMU31_GATE_ERR_LOCAL;
        }
    }
    if (raw->firmware.payload_blocks != YUDI_GES_FW_PAYLOAD_BLOCKS ||
        raw->firmware.payload_bytes != YUDI_GES_FW_PAYLOAD_BYTES ||
        raw->firmware.prealloc_blocks != YUDI_GES_FW_PREALLOC_BLOCKS ||
        raw->firmware.barrier_done != 1u) {
        *reason = YUDI_GMU_BLOCK_FIRMWARE;
        return YUDI_GMU31_GATE_ERR_LOCAL;
    }
    if (ev->pdc_aop_state != YUDI_GMU_EVIDENCE_VERIFIED ||
        ev->gbif_halt_state != YUDI_GMU_EVIDENCE_VERIFIED ||
        ev->clock_reset_state != YUDI_GMU_EVIDENCE_VERIFIED ||
        ev->smmu_state != YUDI_GMU_EVIDENCE_VERIFIED) {
        *reason = YUDI_GMU_BLOCK_HARDWARE_PRECONDITIONS;
        return YUDI_GMU31_GATE_ERR_LOCAL;
    }
    if (ev->firmware_prealloc_state != YUDI_GMU_EVIDENCE_VERIFIED) {
        *reason = YUDI_GMU_BLOCK_FIRMWARE;
        return YUDI_GMU31_GATE_ERR_LOCAL;
    }
    if (ev->memory_session_state != YUDI_GMU_EVIDENCE_VERIFIED ||
        ev->memory_owned != 1u ||
        !any_nonzero(ev->memory_boot_session, YUDI_GES_SESSION_BYTES) ||
        !bytes_equal(ev->memory_boot_session, expected->boot_session,
                     YUDI_GES_SESSION_BYTES)) {
        *reason = YUDI_GMU_BLOCK_SESSION;
        return YUDI_GMU31_GATE_ERR_LOCAL;
    }
    return YUDI_GMU31_GATE_OK;
}

static int raw_stable_equal(const YudiGmuLocalRawEvidence *a,
                            const YudiGmuLocalRawEvidence *b)
{
    if (a->direct_valid_mask != b->direct_valid_mask ||
        a->firmware_valid != b->firmware_valid ||
        a->memory_valid != b->memory_valid)
        return 0;
    for (unsigned i = 0; i < YUDI_GES_DIRECT_COUNT; ++i) {
        if (a->direct[i].mask != b->direct[i].mask ||
            a->direct[i].expected != b->direct[i].expected ||
            a->direct[i].observed != b->direct[i].observed)
            return 0;
    }
    if (a->firmware.payload_blocks != b->firmware.payload_blocks ||
        a->firmware.payload_bytes != b->firmware.payload_bytes ||
        a->firmware.prealloc_blocks != b->firmware.prealloc_blocks ||
        a->firmware.barrier_done != b->firmware.barrier_done)
        return 0;
    if (!bytes_equal(a->memory.boot_session, b->memory.boot_session,
                     YUDI_GES_SESSION_BYTES) ||
        a->memory.owned != b->memory.owned)
        return 0;
    return 1;
}

static int evidence_local_equal(const YudiGmuLocalEvidence *a,
                                const YudiGmuLocalEvidence *b)
{
    if (a->struct_version != b->struct_version ||
        a->struct_size != b->struct_size ||
        a->pdc_aop_state != b->pdc_aop_state ||
        a->gbif_halt_state != b->gbif_halt_state ||
        a->clock_reset_state != b->clock_reset_state ||
        a->smmu_state != b->smmu_state ||
        a->firmware_prealloc_state != b->firmware_prealloc_state ||
        a->memory_session_state != b->memory_session_state ||
        a->memory_owned != b->memory_owned)
        return 0;
    return bytes_equal(a->memory_boot_session, b->memory_boot_session,
                       YUDI_GES_SESSION_BYTES);
}

static int gate_local_precheck(const YudiGmu31GateRequest *request,
                               YudiGmuLocalRawEvidence *fresh_raw,
                               YudiGmuLocalEvidence *fresh_ev,
                               uint32_t *reason)
{
    int rc = gate_validate_local_evidence(request->gmu_local_raw,
                                          request->gmu_local_evidence,
                                          request->icc_expected, reason);
    if (rc != YUDI_GMU31_GATE_OK) return rc;

    if (request->icc_boot_source_id == request->gmu_memory_source_id) {
        *reason = YUDI_GMU_BLOCK_SESSION;
        return YUDI_GMU31_GATE_ERR_LOCAL;
    }

    rc = yudi_gmu31_local_verify(request->gmu_local_collector,
                                 request->gmu_local_sources,
                                 request->gmu_local_binding);
    if (rc != YUDI_GES_OK) return map_ges_error(rc, 0u, reason);

    YudiGmu31LocalCollector *collector = request->gmu_local_collector;
    uint64_t pre_collect_baseline = collector->last_local_sequence;
    uint64_t binding_baseline =
        request->gmu_local_binding->local_baseline_sequence;
    if (!binding_baseline || !pre_collect_baseline ||
        binding_baseline > pre_collect_baseline) {
        *reason = YUDI_GMU_BLOCK_GENERATION;
        return YUDI_GMU31_GATE_ERR_MAPPING;
    }

    rc = yudi_gmu31_local_collect(collector, request->gmu_local_sources,
                                  request->gmu_local_binding, fresh_raw,
                                  fresh_ev);
    if (rc != YUDI_GES_OK) return map_ges_error(rc, 0u, reason);

    if (!raw_stable_equal(request->gmu_local_raw, fresh_raw)) {
        *reason = YUDI_GMU_BLOCK_ABI;
        return YUDI_GMU31_GATE_ERR_LOCAL;
    }
    if (!evidence_local_equal(request->gmu_local_evidence, fresh_ev)) {
        *reason = YUDI_GMU_BLOCK_ABI;
        return YUDI_GMU31_GATE_ERR_LOCAL;
    }
    if (fresh_ev->memory_session_state != YUDI_GMU_EVIDENCE_VERIFIED ||
        !fresh_ev->memory_owned || !fresh_ev->struct_size ||
        !bytes_equal(fresh_ev->memory_boot_session,
                     request->icc_expected->boot_session,
                     YUDI_GES_SESSION_BYTES)) {
        *reason = YUDI_GMU_BLOCK_SESSION;
        return YUDI_GMU31_GATE_ERR_LOCAL;
    }
    if (!any_nonzero(fresh_raw->memory.boot_session, YUDI_GES_SESSION_BYTES) ||
        !bytes_equal(fresh_raw->memory.boot_session,
                     request->icc_expected->boot_session,
                     YUDI_GES_SESSION_BYTES)) {
        *reason = YUDI_GMU_BLOCK_SESSION;
        return YUDI_GMU31_GATE_ERR_LOCAL;
    }

    uint64_t floor = pre_collect_baseline;
    if (binding_baseline > floor) floor = binding_baseline;
    if (request->icc_binding->read_sequence > floor)
        floor = request->icc_binding->read_sequence;
    uint64_t previous = floor;
    for (unsigned i = 0; i < YUDI_GES_DIRECT_COUNT; ++i) {
        uint64_t seq = fresh_raw->direct[i].read_sequence;
        uint64_t old_seq = request->gmu_local_raw->direct[i].read_sequence;
        if (seq <= floor || seq <= previous || seq <= old_seq) {
            *reason = YUDI_GMU_BLOCK_GENERATION;
            return YUDI_GMU31_GATE_ERR_MAPPING;
        }
        previous = seq;
    }
    uint64_t maximum =
        fresh_raw->direct[YUDI_GES_DIRECT_COUNT - 1u].read_sequence;
    if (collector->last_local_sequence != maximum ||
        maximum <= pre_collect_baseline) {
        *reason = YUDI_GMU_BLOCK_GENERATION;
        return YUDI_GMU31_GATE_ERR_MAPPING;
    }
    return YUDI_GMU31_GATE_OK;
}

static int gate_precheck(const YudiGmu31GateRequest *request,
                         YudiGmuReleaseExpected *want,
                         YudiGmuReleaseEvidence *ev, uint32_t *reason)
{
    int rc;
    *reason = YUDI_GMU_BLOCK_NONE;

    rc = gate_validate_request(request);
    if (rc != YUDI_GMU31_GATE_OK) {
        *reason = YUDI_GMU_BLOCK_ABI;
        return rc;
    }

    rc = yudi_irs_expected_validate(request->icc_source,
                                    request->icc_expected);
    if (rc != YUDI_IRS_OK) return map_irs_error(rc, reason);
    rc = yudi_irs_binding_validate(request->icc_source,
                                   request->icc_binding);
    if (rc != YUDI_IRS_OK) return map_irs_error(rc, reason);
    rc = yudi_irs_revalidate(request->icc_source, request->icc_expected,
                             request->icc_binding, request->icc_runtime,
                             request->icc_writers, request->now);
    if (rc != YUDI_IRS_OK) return map_il_or_irs_error(rc, reason);
    if (!yudi_irs_release_ready(request->icc_source, request->icc_binding)) {
        *reason = YUDI_GMU_BLOCK_TRANSPORT;
        return YUDI_GMU31_GATE_ERR_ICC_NOT_READY;
    }

    rc = gate_check_icc_result(request->icc_binding, reason);
    if (rc != YUDI_GMU31_GATE_OK) return rc;

    rc = gate_map_receipts(request, want, ev, reason);
    if (rc != YUDI_GMU31_GATE_OK) return rc;

    YudiGmuLocalRawEvidence fresh_raw;
    YudiGmuLocalEvidence fresh_ev;
    rc = gate_local_precheck(request, &fresh_raw, &fresh_ev, reason);
    if (rc != YUDI_GMU31_GATE_OK) return rc;

    YudiGmuStatus recommended = YUDI_GMU_PREREQUISITE;
    uint32_t block = yudi_gmu_release_evidence_check(want, ev, &recommended);
    if (block != YUDI_GMU_BLOCK_NONE) {
        *reason = block;
        if (block & (YUDI_GMU_BLOCK_TRANSPORT | YUDI_GMU_BLOCK_DDR |
                     YUDI_GMU_BLOCK_CLEANUP | YUDI_GMU_BLOCK_GENERATION))
            return YUDI_GMU31_GATE_ERR_BLOCKED;
        return YUDI_GMU31_GATE_ERR_LOCAL;
    }

    YudiGmu31Decision decision = yudi_gmu31_decide_release(
        YUDI_GES_OK, request->gmu_local_binding->state, block, YUDI_GMU_OK,
        1u, 1u, 0u, request->gmu_local_collector->poisoned,
        request->gmu_local_binding->state ==
            YUDI_GMU31_LOCAL_BINDING_POISONED);
    if (decision != YUDI_GMU31_DECISION_CALL) {
        *reason = YUDI_GMU_BLOCK_ABI;
        return YUDI_GMU31_GATE_ERR_LOCAL;
    }
    (void)fresh_ev;
    return YUDI_GMU31_GATE_OK;
}

/* ------------------------------------------------------------------------- */
/* Ticket state machine                                                      */
/* ------------------------------------------------------------------------- */

static unsigned ticket_is_empty(const YudiGmu31ReleaseTicket *ticket)
{
    if (!ticket->magic && !ticket->version && !ticket->reserved &&
        !ticket->cookie && ticket->state == YUDI_GMU31_TICKET_EMPTY)
        return 1u;
    if (ticket->magic == YUDI_GMU31_TICKET_MAGIC &&
        ticket->version == YUDI_GMU31_TICKET_VERSION &&
        ticket->state == YUDI_GMU31_TICKET_EMPTY &&
        !ticket->reserved && !ticket->cookie)
        return 1u;
    return 0u;
}

static void ticket_set_failed(YudiGmu31ReleaseTicket *ticket,
                              YudiGmu31TicketState state)
{
    ticket->magic = YUDI_GMU31_TICKET_MAGIC;
    ticket->version = YUDI_GMU31_TICKET_VERSION;
    ticket->state = (uint32_t)state;
    ticket->reserved = 0u;
}

static void ticket_slot_clear(uint64_t cookie)
{
    for (unsigned i = 0; i < GATE_SLOT_COUNT; ++i) {
        if (g_gate_slots[i].used && g_gate_slots[i].cookie == cookie) {
            zero_bytes(&g_gate_slots[i], sizeof(g_gate_slots[i]));
        }
    }
}

static int ticket_slot_lookup(const YudiGmu31ReleaseTicket *ticket,
                              const YudiGmu31GateRequest *request)
{
    if (ticket->magic != YUDI_GMU31_TICKET_MAGIC ||
        ticket->version != YUDI_GMU31_TICKET_VERSION ||
        ticket->state != YUDI_GMU31_TICKET_CHECKED ||
        ticket->reserved || !ticket->cookie)
        return YUDI_GMU31_GATE_ERR_TICKET;
    for (unsigned i = 0; i < GATE_SLOT_COUNT; ++i) {
        if (g_gate_slots[i].used &&
            g_gate_slots[i].cookie == ticket->cookie) {
            if (g_gate_slots[i].source != request->icc_source)
                return YUDI_GMU31_GATE_ERR_TICKET;
            return YUDI_GMU31_GATE_OK;
        }
    }
    return YUDI_GMU31_GATE_ERR_TICKET;
}

static uint64_t ticket_slot_allocate(const YudiIccReleaseSource *source)
{
    uint64_t cookie = 0;
    for (unsigned attempt = 0; attempt < GATE_SLOT_COUNT; ++attempt) {
        ++g_gate_cookie_counter;
        if (!g_gate_cookie_counter) ++g_gate_cookie_counter;
        cookie = g_gate_cookie_counter ^ 0x9e3779b97f4a7c15ull;
        unsigned slot = (unsigned)(g_gate_cookie_counter % GATE_SLOT_COUNT);
        if (!g_gate_slots[slot].used) {
            g_gate_slots[slot].used = 1u;
            g_gate_slots[slot].cookie = cookie;
            g_gate_slots[slot].source = source;
            return cookie;
        }
    }
    /* Replace a slot; old CHECKED tickets fail the cookie check. */
    unsigned slot = (unsigned)(g_gate_cookie_counter % GATE_SLOT_COUNT);
    g_gate_slots[slot].used = 1u;
    g_gate_slots[slot].cookie = cookie;
    g_gate_slots[slot].source = source;
    return cookie;
}

int yudi_gmu31_ticket_prepare(const YudiGmu31GateRequest *request,
                              YudiGmu31ReleaseTicket *out_ticket,
                              YudiGmuResult *out_result)
{
    if (!out_result) return YUDI_GMU31_GATE_ERR_INPUT;
    if (!request || !out_ticket) {
        gate_block_result(out_result, YUDI_GMU_BLOCK_ABI);
        return YUDI_GMU31_GATE_ERR_INPUT;
    }
    *out_result = (YudiGmuResult){0};
    if (gate_validate_request(request) != YUDI_GMU31_GATE_OK) {
        gate_block_result(out_result, YUDI_GMU_BLOCK_ABI);
        return YUDI_GMU31_GATE_ERR_INPUT;
    }
    if (!ticket_is_empty(out_ticket)) {
        gate_block_result(out_result, YUDI_GMU_BLOCK_ABI);
        return YUDI_GMU31_GATE_ERR_TICKET;
    }

    YudiGmuReleaseExpected want;
    YudiGmuReleaseEvidence ev;
    uint32_t reason = YUDI_GMU_BLOCK_NONE;
    int rc = gate_precheck(request, &want, &ev, &reason);
    if (rc != YUDI_GMU31_GATE_OK) {
        ticket_set_failed(out_ticket, YUDI_GMU31_TICKET_FAILED_PRE_WRITE);
        out_ticket->cookie = 0u;
        gate_block_result(out_result, reason ? reason : YUDI_GMU_BLOCK_ABI);
        return rc;
    }
    zero_bytes(out_ticket, sizeof(*out_ticket));
    out_ticket->magic = YUDI_GMU31_TICKET_MAGIC;
    out_ticket->version = YUDI_GMU31_TICKET_VERSION;
    out_ticket->state = YUDI_GMU31_TICKET_CHECKED;
    out_ticket->cookie = ticket_slot_allocate(request->icc_source);
    return YUDI_GMU31_GATE_OK;
}

int yudi_gmu31_ticket_check(YudiGmu31ReleaseTicket *ticket,
                            const YudiGmu31GateRequest *request,
                            YudiGmuResult *out_result)
{
    if (!out_result) return YUDI_GMU31_GATE_ERR_INPUT;
    if (!ticket || !request) {
        gate_block_result(out_result, YUDI_GMU_BLOCK_ABI);
        return YUDI_GMU31_GATE_ERR_INPUT;
    }
    *out_result = (YudiGmuResult){0};
    if (gate_validate_request(request) != YUDI_GMU31_GATE_OK) {
        gate_block_result(out_result, YUDI_GMU_BLOCK_ABI);
        return YUDI_GMU31_GATE_ERR_INPUT;
    }
    if (ticket_slot_lookup(ticket, request) != YUDI_GMU31_GATE_OK) {
        gate_block_result(out_result, YUDI_GMU_BLOCK_ABI);
        return YUDI_GMU31_GATE_ERR_TICKET;
    }

    YudiGmuReleaseExpected want;
    YudiGmuReleaseEvidence ev;
    uint32_t reason = YUDI_GMU_BLOCK_NONE;
    int rc = gate_precheck(request, &want, &ev, &reason);
    if (rc != YUDI_GMU31_GATE_OK) {
        ticket_slot_clear(ticket->cookie);
        ticket_set_failed(ticket, YUDI_GMU31_TICKET_FAILED_PRE_WRITE);
        ticket->cookie = 0u;
        gate_block_result(out_result, reason ? reason : YUDI_GMU_BLOCK_ABI);
        return rc;
    }
    return YUDI_GMU31_GATE_OK;
}

int yudi_gmu31_start_checked(YudiGmu31ReleaseTicket *ticket,
                             const YudiGmu31GateRequest *request,
                             YudiGmuResult *out_result)
{
    if (!out_result) return YUDI_GMU31_GATE_ERR_INPUT;
    if (!ticket || !request) {
        gate_block_result(out_result, YUDI_GMU_BLOCK_ABI);
        return YUDI_GMU31_GATE_ERR_INPUT;
    }
    *out_result = (YudiGmuResult){0};
    if (gate_validate_request(request) != YUDI_GMU31_GATE_OK) {
        gate_block_result(out_result, YUDI_GMU_BLOCK_ABI);
        return YUDI_GMU31_GATE_ERR_INPUT;
    }
    if (ticket_slot_lookup(ticket, request) != YUDI_GMU31_GATE_OK) {
        gate_block_result(out_result, YUDI_GMU_BLOCK_ABI);
        return YUDI_GMU31_GATE_ERR_TICKET;
    }

    YudiGmuReleaseExpected want;
    YudiGmuReleaseEvidence ev;
    uint32_t reason = YUDI_GMU_BLOCK_NONE;
    int rc = gate_precheck(request, &want, &ev, &reason);
    if (rc != YUDI_GMU31_GATE_OK) {
        ticket_slot_clear(ticket->cookie);
        ticket_set_failed(ticket, YUDI_GMU31_TICKET_FAILED_PRE_WRITE);
        ticket->cookie = 0u;
        gate_block_result(out_result, reason ? reason : YUDI_GMU_BLOCK_ABI);
        return rc;
    }

    uint64_t cookie = ticket->cookie;
    ticket->state = YUDI_GMU31_TICKET_CONSUMED;
    ticket->cookie = 0u;
    ticket_slot_clear(cookie);
    *out_result = (YudiGmuResult){0};

    YudiGmuStatus status = yudi_gmu_start_stage31(
        request->device, request->ops, &want, &ev, request->poll_count,
        out_result);
    if (status == YUDI_GMU_OK) return YUDI_GMU31_GATE_OK;
    if (out_result->cm3_release_attempted)
        ticket->state = YUDI_GMU31_TICKET_FAILED_POST_WRITE;
    else
        ticket->state = YUDI_GMU31_TICKET_FAILED_PRE_WRITE;
    return (int)status;
}
