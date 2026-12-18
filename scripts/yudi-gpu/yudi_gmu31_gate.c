/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Host-only stage31 CM3-pre-write gate implementation (Phase 0 v7 §2/§3/§4).
 * No real MMIO, no RPMh send, no CM3 write on host tests. The low-level call
 * requires the real 64-bit owner_epoch producer to match the sealed binding;
 * production still fails closed at release_ready (always 0 without device
 * authorization) and at the unavailable REAL_RPMH backend. No eligibility or
 * stage gate is changed.
 */
#include "yudi_gmu31_gate.h"
#include "yudi_gmu31_xnu.h"

#include <stddef.h>

/* Test seams require all three macros; production objects define none. */
#if defined(YUDI_IRS_TRUSTED_PLATFORM) && \
    defined(YUDI_IRS_HOST_TEST_READINESS) && \
    defined(YUDI_IRS_HOST_TEST_SEAM)
#define YUDI_GMU31_TEST_SEAM_BUILD 1
#endif

#define YUDI_GMU31_FNV_OFFSET 1469598103934665603ull
#define YUDI_GMU31_FNV_PRIME 1099511628211ull

/* Internal poison_reason role markers for local source failures. */
enum {
    LOCAL_POISON_DIRECT = 101,
    LOCAL_POISON_FIRMWARE = 102,
    LOCAL_POISON_MEMORY = 103,
};

static void gate_zero_bytes(void *destination, size_t bytes)
{
    unsigned char *p = (unsigned char *)destination;
    for (size_t i = 0; i < bytes; ++i) p[i] = 0;
}

static void gate_copy_bytes(void *destination, const void *source,
                            size_t bytes)
{
    unsigned char *d = (unsigned char *)destination;
    const unsigned char *s = (const unsigned char *)source;
    for (size_t i = 0; i < bytes; ++i) d[i] = s[i];
}

static int gate_same_bytes(const void *a, const void *b, size_t bytes)
{
    const unsigned char *pa = (const unsigned char *)a;
    const unsigned char *pb = (const unsigned char *)b;
    unsigned char diff = 0;
    for (size_t i = 0; i < bytes; ++i) diff |= (unsigned char)(pa[i] ^ pb[i]);
    return diff == 0;
}

static int gate_any_nonzero(const void *bytes, size_t length)
{
    const unsigned char *p = (const unsigned char *)bytes;
    unsigned char bits = 0;
    for (size_t i = 0; i < length; ++i) bits |= p[i];
    return bits != 0;
}

/* ------------------------------------------------------------------ */
/* FNV-1a 64 with the repository's non-standard offset basis.          */
/* ------------------------------------------------------------------ */

typedef struct {
    uint64_t value;
} GateFnv;

static void fnv_init(GateFnv *f)
{
    f->value = YUDI_GMU31_FNV_OFFSET;
}

static void fnv_bytes(GateFnv *f, const void *bytes, size_t length)
{
    const uint8_t *p = (const uint8_t *)bytes;
    for (size_t i = 0; i < length; ++i) {
        f->value ^= (uint64_t)p[i];
        f->value *= YUDI_GMU31_FNV_PRIME;
    }
}

static void fnv_u32(GateFnv *f, uint32_t value)
{
    uint8_t bytes[4];
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
    bytes[2] = (uint8_t)(value >> 16);
    bytes[3] = (uint8_t)(value >> 24);
    fnv_bytes(f, bytes, sizeof(bytes));
}

static void fnv_u64(GateFnv *f, uint64_t value)
{
    uint8_t bytes[8];
    for (unsigned i = 0; i < 8; ++i) bytes[i] = (uint8_t)(value >> (i * 8u));
    fnv_bytes(f, bytes, sizeof(bytes));
}

static uint64_t gmu31_session_id(const uint8_t session[16])
{
    static const char tag[] = "gmu31-boot";
    GateFnv f;
    fnv_init(&f);
    fnv_bytes(&f, tag, sizeof(tag) - 1u);
    fnv_bytes(&f, session, 16u);
    return f.value;
}

/* ------------------------------------------------------------------ */
/* Local raw/evidence stable digests (exclude every read_sequence).    */
/* ------------------------------------------------------------------ */

static uint64_t local_direct_digest(const YudiGmuLocalRawEvidence *raw)
{
    GateFnv f;
    fnv_init(&f);
    fnv_u32(&f, raw->direct_valid_mask);
    for (unsigned i = 0; i < YUDI_GES_DIRECT_COUNT; ++i) {
        if (!(raw->direct_valid_mask & (1u << i))) continue;
        fnv_u32(&f, raw->direct[i].mask);
        fnv_u32(&f, raw->direct[i].expected);
        fnv_u32(&f, raw->direct[i].observed);
    }
    return f.value;
}

static uint64_t local_firmware_digest(const YudiGmuLocalRawEvidence *raw)
{
    GateFnv f;
    fnv_init(&f);
    fnv_u32(&f, raw->firmware.payload_blocks);
    fnv_u32(&f, raw->firmware.payload_bytes);
    fnv_u32(&f, raw->firmware.prealloc_blocks);
    fnv_u32(&f, raw->firmware.barrier_done);
    return f.value;
}

static uint64_t local_memory_digest(const YudiGmuLocalRawEvidence *raw)
{
    GateFnv f;
    fnv_init(&f);
    fnv_bytes(&f, raw->memory.boot_session, YUDI_GES_SESSION_BYTES);
    fnv_u32(&f, raw->memory.owned);
    return f.value;
}

static uint64_t local_stable_digest(const YudiGmuLocalRawEvidence *raw)
{
    GateFnv f;
    fnv_init(&f);
    fnv_u32(&f, raw->direct_valid_mask);
    fnv_u32(&f, raw->firmware_valid);
    fnv_u32(&f, raw->memory_valid);
    fnv_u64(&f, local_direct_digest(raw));
    fnv_u64(&f, local_firmware_digest(raw));
    fnv_u64(&f, local_memory_digest(raw));
    return f.value;
}

static uint64_t local_receipt_value(uint64_t stable_digest,
                                    uint32_t source_mask)
{
    GateFnv f;
    fnv_init(&f);
    fnv_u64(&f, stable_digest);
    fnv_u32(&f, source_mask);
    return f.value;
}

static void local_poison(YudiGmu31LocalCollector *collector, int reason)
{
    if (!collector) return;
    if (!collector->poisoned) {
        collector->poisoned = 1u;
        collector->poison_reason = reason;
    }
}

static int local_collector_valid(const YudiGmu31LocalCollector *collector)
{
    if (!collector) return 0;
    return collector->magic == YUDI_GMU31_LOCAL_COLLECTOR_MAGIC &&
           collector->version == YUDI_GMU31_LOCAL_COLLECTOR_VERSION;
}

static int local_sources_valid(const YudiGmu31LocalSources *sources)
{
    if (!sources) return 0;
    return sources->direct_read && sources->firmware_report &&
           sources->memory_session;
}

static int local_direct_valid(const YudiGesDirectRead *d)
{
    if (!d) return 0;
    if (!d->mask || (d->expected & ~d->mask)) return 0;
    if (!d->read_sequence) return 0;
    return 1;
}

static int local_read_raw(YudiGmu31LocalCollector *collector,
                          const YudiGmu31LocalSources *sources,
                          YudiGmuLocalRawEvidence *raw)
{
    gate_zero_bytes(raw, sizeof(*raw));
    for (unsigned i = 0; i < YUDI_GES_DIRECT_COUNT; ++i) {
        if (sources->direct_read(sources->cookie, i, &raw->direct[i]) != 0) {
            local_poison(collector, LOCAL_POISON_DIRECT);
            gate_zero_bytes(raw, sizeof(*raw));
            return YUDI_GES_ERR_SOURCE;
        }
        if (!local_direct_valid(&raw->direct[i])) {
            local_poison(collector, LOCAL_POISON_DIRECT);
            gate_zero_bytes(raw, sizeof(*raw));
            return YUDI_GES_ERR_WILDCARD;
        }
        raw->direct_valid_mask |= 1u << i;
    }
    if (sources->firmware_report(sources->cookie, &raw->firmware) != 0) {
        local_poison(collector, LOCAL_POISON_FIRMWARE);
        gate_zero_bytes(raw, sizeof(*raw));
        return YUDI_GES_ERR_SOURCE;
    }
    if (raw->firmware.payload_blocks != YUDI_GES_FW_PAYLOAD_BLOCKS ||
        raw->firmware.payload_bytes != YUDI_GES_FW_PAYLOAD_BYTES ||
        raw->firmware.prealloc_blocks != YUDI_GES_FW_PREALLOC_BLOCKS ||
        raw->firmware.barrier_done != 1u) {
        local_poison(collector, LOCAL_POISON_FIRMWARE);
        gate_zero_bytes(raw, sizeof(*raw));
        return YUDI_GES_ERR_WILDCARD;
    }
    raw->firmware_valid = 1u;
    if (sources->memory_session(sources->cookie, &raw->memory) != 0) {
        local_poison(collector, LOCAL_POISON_MEMORY);
        gate_zero_bytes(raw, sizeof(*raw));
        return YUDI_GES_ERR_SOURCE;
    }
    if (!raw->memory.owned ||
        !gate_any_nonzero(raw->memory.boot_session, YUDI_GES_SESSION_BYTES)) {
        local_poison(collector, LOCAL_POISON_MEMORY);
        gate_zero_bytes(raw, sizeof(*raw));
        return YUDI_GES_ERR_WILDCARD;
    }
    raw->memory_valid = 1u;
    return YUDI_GES_OK;
}

int yudi_gmu31_local_collector_init(YudiGmu31LocalCollector *collector)
{
    if (!collector) return YUDI_GES_ERR_INPUT;
    if (local_collector_valid(collector) && collector->poisoned)
        return YUDI_GES_ERR_POISONED;
    gate_zero_bytes(collector, sizeof(*collector));
    collector->magic = YUDI_GMU31_LOCAL_COLLECTOR_MAGIC;
    collector->version = YUDI_GMU31_LOCAL_COLLECTOR_VERSION;
    return YUDI_GES_OK;
}

static uint64_t local_stable_digest_from_parts(uint32_t direct_valid_mask,
                                               uint32_t firmware_valid,
                                               uint32_t memory_valid,
                                               uint64_t direct_digest,
                                               uint64_t firmware_digest,
                                               uint64_t memory_digest)
{
    GateFnv f;
    fnv_init(&f);
    fnv_u32(&f, direct_valid_mask);
    fnv_u32(&f, firmware_valid);
    fnv_u32(&f, memory_valid);
    fnv_u64(&f, direct_digest);
    fnv_u64(&f, firmware_digest);
    fnv_u64(&f, memory_digest);
    return f.value;
}

/* Recompute the binding's aggregate digests without invoking a provider. */
static int local_digests_consistent(const YudiGmu31LocalBinding *binding)
{
    uint64_t expected;
    if (!binding->stable_digest || !binding->direct_digest ||
        !binding->firmware_digest || !binding->memory_digest ||
        !binding->local_receipt)
        return YUDI_GES_ERR_WILDCARD;
    if (binding->local_receipt !=
        local_receipt_value(binding->stable_digest, binding->source_mask))
        return YUDI_GES_ERR_DIGEST;
    /* A full bind always reads all four DIRECT kinds plus firmware/memory. */
    expected = local_stable_digest_from_parts(
        0xfu, 1u, 1u, binding->direct_digest, binding->firmware_digest,
        binding->memory_digest);
    if (expected != binding->stable_digest) return YUDI_GES_ERR_DIGEST;
    return YUDI_GES_OK;
}

static int local_binding_check(const YudiGmu31LocalCollector *collector,
                               const YudiGmu31LocalBinding *binding)
{
    int rc;
    if (!binding) return YUDI_GES_ERR_INPUT;
    if (binding->magic != YUDI_GMU31_LOCAL_BINDING_MAGIC ||
        binding->version != YUDI_GMU31_LOCAL_BINDING_VERSION ||
        binding->state != 1u)
        return YUDI_GES_ERR_DIGEST;
    if (binding->source_mask != YUDI_GMU31_LOCAL_SRC_ALL)
        return YUDI_GES_ERR_DIGEST;
    rc = local_digests_consistent(binding);
    if (rc != YUDI_GES_OK) return rc;
    if (!collector || !local_collector_valid(collector))
        return YUDI_GES_ERR_INPUT;
    if (collector->poisoned) return YUDI_GES_ERR_POISONED;
    return YUDI_GES_OK;
}

static int local_validate_batch_sequences(const YudiGmuLocalRawEvidence *raw,
                                          uint64_t floor)
{
    uint64_t previous = floor;
    for (unsigned i = 0; i < YUDI_GES_DIRECT_COUNT; ++i) {
        uint64_t sequence = raw->direct[i].read_sequence;
        if (sequence <= floor || sequence <= previous)
            return YUDI_GES_ERR_SEQUENCE;
        previous = sequence;
    }
    return YUDI_GES_OK;
}

int yudi_gmu31_local_bind(YudiGmu31LocalCollector *collector,
                          const YudiGmu31LocalSources *sources,
                          YudiGmu31LocalBinding *out_binding,
                          YudiGmuLocalRawEvidence *out_raw)
{
    YudiGmuLocalRawEvidence raw;
    YudiGmu31LocalBinding binding;
    uint64_t baseline = 0;
    int rc;

    if (out_binding) gate_zero_bytes(out_binding, sizeof(*out_binding));
    if (out_raw) gate_zero_bytes(out_raw, sizeof(*out_raw));
    if (!collector || !sources || !out_binding || !out_raw)
        return YUDI_GES_ERR_INPUT;
    if (!local_collector_valid(collector) || collector->poisoned)
        return collector && collector->poisoned ? YUDI_GES_ERR_POISONED
                                                : YUDI_GES_ERR_INPUT;
    if (!local_sources_valid(sources)) return YUDI_GES_ERR_INPUT;

    rc = local_read_raw(collector, sources, &raw);
    if (rc != YUDI_GES_OK) return rc;

    rc = local_validate_batch_sequences(&raw, collector->last_local_sequence);
    if (rc != YUDI_GES_OK) {
        local_poison(collector, rc);
        return rc;
    }
    baseline = raw.direct[YUDI_GES_DIRECT_COUNT - 1u].read_sequence;
    if (!baseline) {
        local_poison(collector, YUDI_GES_ERR_WILDCARD);
        return YUDI_GES_ERR_WILDCARD;
    }
    gate_zero_bytes(&binding, sizeof(binding));
    binding.magic = YUDI_GMU31_LOCAL_BINDING_MAGIC;
    binding.version = YUDI_GMU31_LOCAL_BINDING_VERSION;
    binding.state = 1u; /* BOUND */
    binding.source_mask = YUDI_GMU31_LOCAL_SRC_ALL;
    binding.direct_digest = local_direct_digest(&raw);
    binding.firmware_digest = local_firmware_digest(&raw);
    binding.memory_digest = local_memory_digest(&raw);
    binding.stable_digest = local_stable_digest(&raw);
    binding.local_baseline_sequence = baseline;
    binding.local_receipt =
        local_receipt_value(binding.stable_digest, binding.source_mask);
    if (!binding.local_receipt) {
        local_poison(collector, YUDI_GES_ERR_DIGEST);
        return YUDI_GES_ERR_DIGEST;
    }
    collector->last_local_sequence = baseline;
    collector->binds++;
    gate_copy_bytes(out_binding, &binding, sizeof(binding));
    gate_copy_bytes(out_raw, &raw, sizeof(raw));
    return YUDI_GES_OK;
}

int yudi_gmu31_local_verify(YudiGmu31LocalCollector *collector,
                            const YudiGmu31LocalSources *sources,
                            const YudiGmu31LocalBinding *binding)
{
    int rc;
    if (!sources || !local_sources_valid(sources)) return YUDI_GES_ERR_INPUT;
    rc = local_binding_check(collector, binding);
    if (rc != YUDI_GES_OK) return rc;
    /* Read-only: no callback invocation, no sequence advance, no mutation. */
    return YUDI_GES_OK;
}

static uint32_t direct_state(const YudiGesDirectRead *d)
{
    if (!local_direct_valid(d)) return YUDI_GMU_EVIDENCE_UNKNOWN;
    if ((d->observed & d->mask) == (d->expected & d->mask))
        return YUDI_GMU_EVIDENCE_VERIFIED;
    return YUDI_GMU_EVIDENCE_UNKNOWN;
}

static void local_derive_evidence(const YudiGmuLocalRawEvidence *raw,
                                  YudiGmuLocalEvidence *ev)
{
    gate_zero_bytes(ev, sizeof(*ev));
    ev->struct_version = YUDI_GMU31_LOCAL_EVIDENCE_VERSION;
    ev->struct_size = (uint32_t)sizeof(*ev);
    ev->pdc_aop_state = direct_state(&raw->direct[YUDI_GES_DIRECT_PDC_AOP]);
    ev->gbif_halt_state =
        direct_state(&raw->direct[YUDI_GES_DIRECT_GBIF_HALT]);
    ev->clock_reset_state =
        direct_state(&raw->direct[YUDI_GES_DIRECT_CLOCK_RESET]);
    ev->smmu_state = direct_state(&raw->direct[YUDI_GES_DIRECT_SMMU]);
    ev->firmware_prealloc_state =
        (raw->firmware_valid &&
         raw->firmware.payload_blocks == YUDI_GES_FW_PAYLOAD_BLOCKS &&
         raw->firmware.payload_bytes == YUDI_GES_FW_PAYLOAD_BYTES &&
         raw->firmware.prealloc_blocks == YUDI_GES_FW_PREALLOC_BLOCKS &&
         raw->firmware.barrier_done == 1u)
            ? YUDI_GMU_EVIDENCE_VERIFIED
            : YUDI_GMU_EVIDENCE_UNKNOWN;
    ev->memory_session_state =
        (raw->memory_valid && raw->memory.owned == 1u &&
         gate_any_nonzero(raw->memory.boot_session, YUDI_GES_SESSION_BYTES))
            ? YUDI_GMU_EVIDENCE_VERIFIED
            : YUDI_GMU_EVIDENCE_UNKNOWN;
    ev->memory_owned = raw->memory.owned;
    gate_copy_bytes(ev->memory_boot_session, raw->memory.boot_session,
                    YUDI_GES_SESSION_BYTES);
}

int yudi_gmu31_local_collect(YudiGmu31LocalCollector *collector,
                             const YudiGmu31LocalSources *sources,
                             const YudiGmu31LocalBinding *binding,
                             YudiGmuLocalRawEvidence *out_raw,
                             YudiGmuLocalEvidence *out_evidence)
{
    YudiGmuLocalRawEvidence raw;
    YudiGmuLocalEvidence evidence;
    uint64_t pre_baseline, floor, max_sequence = 0, previous = 0;
    int rc;

    if (out_raw) gate_zero_bytes(out_raw, sizeof(*out_raw));
    if (out_evidence) gate_zero_bytes(out_evidence, sizeof(*out_evidence));
    if (!collector || !sources || !binding || !out_raw || !out_evidence)
        return YUDI_GES_ERR_INPUT;
    if (!local_sources_valid(sources)) return YUDI_GES_ERR_INPUT;
    rc = local_binding_check(collector, binding);
    if (rc != YUDI_GES_OK) return rc;

    pre_baseline = collector->last_local_sequence;
    if (binding->local_baseline_sequence > pre_baseline)
        return YUDI_GES_ERR_GENERATION;
    floor = binding->local_baseline_sequence > pre_baseline
                ? binding->local_baseline_sequence
                : pre_baseline;

    rc = local_read_raw(collector, sources, &raw);
    if (rc != YUDI_GES_OK) return rc;

    if (local_direct_digest(&raw) != binding->direct_digest ||
        local_firmware_digest(&raw) != binding->firmware_digest ||
        local_memory_digest(&raw) != binding->memory_digest ||
        local_stable_digest(&raw) != binding->stable_digest) {
        local_poison(collector, YUDI_GES_ERR_DIGEST);
        return YUDI_GES_ERR_DIGEST;
    }

    for (unsigned i = 0; i < YUDI_GES_DIRECT_COUNT; ++i) {
        uint64_t sequence;
        if (!(raw.direct_valid_mask & (1u << i))) continue;
        sequence = raw.direct[i].read_sequence;
        if (sequence <= floor || (i && sequence <= previous)) {
            local_poison(collector, YUDI_GES_ERR_SEQUENCE);
            return YUDI_GES_ERR_SEQUENCE;
        }
        previous = sequence;
        if (sequence > max_sequence) max_sequence = sequence;
    }
    if (!max_sequence || max_sequence <= pre_baseline) {
        local_poison(collector, YUDI_GES_ERR_SEQUENCE);
        return YUDI_GES_ERR_SEQUENCE;
    }
    collector->last_local_sequence = max_sequence;
    collector->collects++;

    local_derive_evidence(&raw, &evidence);
    gate_copy_bytes(out_raw, &raw, sizeof(raw));
    gate_copy_bytes(out_evidence, &evidence, sizeof(evidence));
    return YUDI_GES_OK;
}

/* ------------------------------------------------------------------ */
/* Ticket private slot table (cookie is a lookup key, not a seal).      */
/* ------------------------------------------------------------------ */

#define GATE_TICKET_SLOTS 32u

typedef struct {
    unsigned used;
    uint64_t cookie;
    uint32_t source_slot;
    uint64_t source_cookie;
    uint64_t expected_seal;
    uint64_t binding_seal;
} GateTicketSlot;

static GateTicketSlot g_gate_tickets[GATE_TICKET_SLOTS];
static uint64_t g_gate_ticket_serial;

static int ticket_identity(const YudiGmu31GateRequest *request,
                           GateTicketSlot *out)
{
    if (!request || !request->icc_source || !request->icc_expected ||
        !request->icc_binding)
        return 0;
    gate_zero_bytes(out, sizeof(*out));
    out->source_slot = request->icc_source->slot;
    out->source_cookie = request->icc_source->cookie;
    out->expected_seal = request->icc_expected->authority_seal;
    out->binding_seal = request->icc_binding->binding_seal;
    return 1;
}

static int ticket_same_identity(const GateTicketSlot *a,
                                const GateTicketSlot *b)
{
    return a->source_slot == b->source_slot &&
           a->source_cookie == b->source_cookie &&
           a->expected_seal == b->expected_seal &&
           a->binding_seal == b->binding_seal;
}

static int ticket_slot_create(const YudiGmu31GateRequest *request,
                              uint64_t *out_cookie)
{
    GateTicketSlot identity;
    GateTicketSlot *slot = NULL;
    GateFnv f;
    uint64_t cookie;
    unsigned index;

    if (!ticket_identity(request, &identity)) return 0;
    for (index = 0; index < GATE_TICKET_SLOTS; ++index) {
        if (!g_gate_tickets[index].used) {
            slot = &g_gate_tickets[index];
            break;
        }
    }
    if (!slot) return 0;
    g_gate_ticket_serial += 0x9e3779b97f4a7c15ull;
    fnv_init(&f);
    fnv_u64(&f, g_gate_ticket_serial);
    fnv_u32(&f, identity.source_slot);
    fnv_u64(&f, identity.source_cookie);
    fnv_u64(&f, identity.expected_seal);
    fnv_u64(&f, identity.binding_seal);
    cookie = f.value;
    if (!cookie) cookie = 1u;
    *slot = identity;
    slot->used = 1;
    slot->cookie = cookie;
    *out_cookie = cookie;
    return 1;
}

static int ticket_slot_matches(uint64_t cookie,
                               const YudiGmu31GateRequest *request)
{
    GateTicketSlot identity;
    if (!cookie || !ticket_identity(request, &identity)) return 0;
    for (unsigned i = 0; i < GATE_TICKET_SLOTS; ++i) {
        if (!g_gate_tickets[i].used || g_gate_tickets[i].cookie != cookie)
            continue;
        return ticket_same_identity(&g_gate_tickets[i], &identity);
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Gate result and error mapping helpers.                              */
/* ------------------------------------------------------------------ */

static void gate_result_clear(YudiGmuResult *result)
{
    if (!result) return;
    gate_zero_bytes(result, sizeof(*result));
}

static void gate_result_fail(YudiGmuResult *result, uint32_t reason)
{
    if (!result) return;
    gate_zero_bytes(result, sizeof(*result));
    result->stage = YUDI_GMU_STAGE_PREREQUISITE;
    result->cm3_release_attempted = 0;
    result->release_blocked = 1;
    result->release_reason = reason;
}

static int map_irs_error(int rc, uint32_t *reason)
{
    switch (rc) {
    case YUDI_IRS_OK:
        *reason = YUDI_GMU_BLOCK_NONE;
        return YUDI_GMU31_GATE_OK;
    case YUDI_IRS_ERR_INPUT:
        *reason = YUDI_GMU_BLOCK_ABI;
        return YUDI_GMU31_GATE_ERR_ICC_SEAL;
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

/* S0 yudi_irs_revalidate() only returns YUDI_IRS_ERR_* codes (runtime/lease/
 * writer failures are folded into YUDI_IRS_ERR_RUNTIME/WRITERS); YUDI_IL_*
 * never comes from that path, so no IL error mapping exists here. IL lease
 * fields are still validated directly in step 5. */
static int map_local_error(int rc, int poison_reason, uint32_t *reason)
{
    switch (rc) {
    case YUDI_GES_OK:
        *reason = YUDI_GMU_BLOCK_NONE;
        return YUDI_GMU31_GATE_OK;
    case YUDI_GES_ERR_INPUT:
    case YUDI_GES_ERR_POISONED:
        *reason = YUDI_GMU_BLOCK_ABI;
        return YUDI_GMU31_GATE_ERR_LOCAL;
    case YUDI_GES_ERR_SOURCE:
    case YUDI_GES_ERR_WILDCARD:
        if (poison_reason == LOCAL_POISON_MEMORY)
            *reason = YUDI_GMU_BLOCK_SESSION;
        else if (poison_reason == LOCAL_POISON_FIRMWARE)
            *reason = YUDI_GMU_BLOCK_FIRMWARE;
        else
            *reason = YUDI_GMU_BLOCK_HARDWARE_PRECONDITIONS;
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

static uint32_t map_icc_transport_state(uint32_t state, int *ok)
{
    *ok = 1;
    switch (state) {
    case YUDI_IRS_TRANSPORT_NOT_RUN:
        return YUDI_GMU_TRANSPORT_NOT_RUN;
    case YUDI_IRS_TRANSPORT_COMPLETE:
        return YUDI_GMU_TRANSPORT_COMPLETE;
    case YUDI_IRS_TRANSPORT_PARTIAL:
        return YUDI_GMU_TRANSPORT_PARTIAL;
    case YUDI_IRS_TRANSPORT_FAILED:
        return YUDI_GMU_TRANSPORT_FAILED;
    case YUDI_IRS_TRANSPORT_RETAINED:
        return YUDI_GMU_TRANSPORT_RETAINED;
    case YUDI_IRS_TRANSPORT_UNKNOWN:
        return YUDI_GMU_TRANSPORT_UNKNOWN;
    default:
        *ok = 0;
        return YUDI_GMU_TRANSPORT_UNKNOWN;
    }
}

static uint32_t map_icc_ddr_state(uint32_t state, int *ok)
{
    *ok = 1;
    switch (state) {
    case YUDI_IRS_DDR_NOT_RUN:
        return YUDI_GMU_DDR_STATE_NOT_RUN;
    case YUDI_IRS_DDR_COMPLETE:
        return YUDI_GMU_DDR_STATE_COMPLETE;
    case YUDI_IRS_DDR_REJECTED:
        return YUDI_GMU_DDR_STATE_REJECTED;
    case YUDI_IRS_DDR_FAILED:
        return YUDI_GMU_DDR_STATE_FAILED;
    case YUDI_IRS_DDR_UNKNOWN:
        return YUDI_GMU_DDR_STATE_UNKNOWN;
    default:
        /* PENDING/TIMEOUT have no ICC raw-evidence representation. */
        *ok = 0;
        return YUDI_GMU_DDR_STATE_UNKNOWN;
    }
}

static uint32_t map_icc_cleanup_state(uint32_t state, int *ok)
{
    *ok = 1;
    switch (state) {
    case YUDI_IRS_CLEANUP_NOT_RUN:
        return YUDI_GMU_CLEANUP_NOT_RUN;
    case YUDI_IRS_CLEANUP_COMPLETE:
        return YUDI_GMU_CLEANUP_COMPLETE;
    case YUDI_IRS_CLEANUP_FAILED:
        return YUDI_GMU_CLEANUP_FAILED;
    case YUDI_IRS_CLEANUP_RETAINED:
        return YUDI_GMU_CLEANUP_RETAINED;
    case YUDI_IRS_CLEANUP_UNKNOWN:
        return YUDI_GMU_CLEANUP_UNKNOWN;
    default:
        *ok = 0;
        return YUDI_GMU_CLEANUP_UNKNOWN;
    }
}

typedef struct {
    YudiGmuReleaseExpected want;
    YudiGmuReleaseEvidence ev;
} GateDerived;

/* Recompute the real 64-bit owner epoch from private ICC runtime/lease/writer
 * state and require it to match the sealed binding. No caller-supplied epoch,
 * owner_id, lease_id or constant can substitute for the producer.
 *
 * TCS validation follows yudi's own stock FDT, not a diting slot assumption:
 * apps RSC DRV2 qcom,tcs-config=<2 3,0 2,1 2,3 0,4 1> assigns ACTIVE3 to
 * TCS0..2 (offset 0), so TCS0 is a legal active descriptor. Never reject
 * tcs==0 as an empty sentinel; require caller binding/runtime agreement and
 * the legal < YUDI_IL_TCS_COUNT range (0..2). */
static int gate_owner_epoch_available(const YudiGmu31GateRequest *request)
{
    uint64_t epoch = 0;
    int rc;
    if (!request || !request->icc_source || !request->icc_binding ||
        !request->icc_runtime || !request->icc_writers)
        return 0;
    if (!request->icc_binding->lease_id || !request->icc_binding->owner_id ||
        !request->icc_binding->owner_epoch)
        return 0;
    if (request->icc_binding->domain != YUDI_IRS_DOMAIN_APPS ||
        request->icc_binding->drv != YUDI_RSC_DRV_APPS ||
        request->icc_binding->tcs >= YUDI_IL_TCS_COUNT)
        return 0;
    if (request->icc_runtime->drv != request->icc_binding->drv ||
        request->icc_runtime->tcs != request->icc_binding->tcs)
        return 0;
    rc = yudi_irs_owner_epoch_recompute(request->icc_source,
                                        request->icc_runtime,
                                        request->icc_writers, &epoch);
    if (rc != YUDI_IRS_OK || !epoch) return 0;
    if (epoch != request->icc_binding->owner_epoch) return 0;
    /* YudiGesLease.owner_epoch is 32-bit; fail closed rather than truncate. */
    if (epoch > 0xffffffffull) return 0;
    return 1;
}

typedef struct {
    int prepare_status;
    unsigned prepared;
    uint32_t cm3_reset;
    uint32_t hfi_init;
    unsigned device_poisoned;
} GateDecisionInputs;

static void gate_decision_defaults(GateDecisionInputs *inputs)
{
    inputs->prepare_status = (int)YUDI_GES_OK;
    inputs->prepared = 1u;
    inputs->cm3_reset = 1u;
    inputs->hfi_init = 0u;
    inputs->device_poisoned = 0u;
}

/* Production keeps these fail-closed defaults behind release_ready()/backend
 * checks; Phase C validates the real owner_epoch producer without relaxing
 * this contract. */
static int gate_release_and_decision(const YudiGmu31GateRequest *request,
                                     const GateDerived *derived,
                                     const YudiGmu31LocalBinding *binding,
                                     const GateDecisionInputs *inputs,
                                     uint32_t *reason)
{
    YudiGmuStatus status = YUDI_GMU_OK;
    uint32_t check_reason = yudi_gmu_release_evidence_check(
        &derived->want, &derived->ev, &status);
    if (check_reason != YUDI_GMU_BLOCK_NONE) {
        *reason = check_reason;
        if (check_reason == YUDI_GMU_BLOCK_DDR ||
            check_reason == YUDI_GMU_BLOCK_TRANSPORT ||
            check_reason == YUDI_GMU_BLOCK_CLEANUP ||
            check_reason == YUDI_GMU_BLOCK_GENERATION ||
            check_reason == YUDI_GMU_BLOCK_WRITERS)
            return YUDI_GMU31_GATE_ERR_BLOCKED;
        return YUDI_GMU31_GATE_ERR_LOCAL;
    }
    if (yudi_gmu31_decide_release(YUDI_GES_OK, binding->state, check_reason,
                                  inputs->prepare_status, inputs->prepared,
                                  inputs->cm3_reset, inputs->hfi_init,
                                  inputs->device_poisoned,
                                  request->gmu_local_collector->poisoned) !=
        YUDI_GMU31_DECISION_CALL) {
        *reason = YUDI_GMU_BLOCK_ABI;
        return YUDI_GMU31_GATE_ERR_LOCAL;
    }
    return YUDI_GMU31_GATE_OK;
}

#if defined(YUDI_GMU31_TEST_SEAM_BUILD)
static GateDecisionInputs g_test_decision_inputs;
static unsigned g_test_decision_configured;

void yudi_gmu31_test_decision_set(unsigned prepared, uint32_t cm3_reset,
                                  unsigned device_poisoned)
{
    gate_decision_defaults(&g_test_decision_inputs);
    g_test_decision_inputs.prepared = prepared;
    g_test_decision_inputs.cm3_reset = cm3_reset;
    g_test_decision_inputs.device_poisoned = device_poisoned;
    g_test_decision_configured = 1u;
}

void yudi_gmu31_test_decision_reset(void)
{
    gate_decision_defaults(&g_test_decision_inputs);
    g_test_decision_configured = 0u;
}
#endif

static int gate_precheck(const YudiGmu31GateRequest *request,
                         GateDerived *derived, uint32_t *reason)
{
    const YudiIccReleaseSource *source;
    const YudiIccReleaseExpected *expected;
    const YudiIccReleaseBinding *binding;
    YudiGmu31LocalBinding local_binding;
    YudiGmuLocalRawEvidence fresh_raw;
    YudiGmuLocalEvidence fresh_evidence;
    YudiGmuLocalEvidence supplied_evidence;
    YudiGmuLocalRawEvidence supplied_raw;
    const YudiGmu31LocalSources *sources;
    uint64_t pre_baseline, binding_baseline, floor, max_sequence = 0;
    uint64_t previous = 0;
    int rc, ok;

    if (!request || !derived || !reason) {
        if (reason) *reason = YUDI_GMU_BLOCK_ABI;
        return YUDI_GMU31_GATE_ERR_INPUT;
    }
    if (request->struct_version != YUDI_GMU31_GATE_VERSION ||
        request->struct_size != (uint32_t)sizeof(*request)) {
        *reason = YUDI_GMU_BLOCK_ABI;
        return YUDI_GMU31_GATE_ERR_INPUT;
    }
    if (!request->poll_count || request->poll_count > 1000u ||
        !request->now) {
        *reason = YUDI_GMU_BLOCK_ABI;
        return YUDI_GMU31_GATE_ERR_INPUT;
    }
    if (!request->icc_source || !request->icc_expected ||
        !request->icc_binding || !request->icc_runtime ||
        !request->icc_writers || !request->gmu_local_collector ||
        !request->gmu_local_sources || !request->gmu_local_binding ||
        !request->gmu_local_raw || !request->gmu_local_evidence ||
        !request->icc_boot_source_id || !request->gmu_memory_source_id ||
        !request->device || !request->ops) {
        *reason = YUDI_GMU_BLOCK_ABI;
        return YUDI_GMU31_GATE_ERR_INPUT;
    }
    sources = request->gmu_local_sources;
    if (!sources->direct_read) {
        *reason = YUDI_GMU_BLOCK_HARDWARE_PRECONDITIONS;
        return YUDI_GMU31_GATE_ERR_LOCAL;
    }
    if (!sources->firmware_report) {
        *reason = YUDI_GMU_BLOCK_FIRMWARE;
        return YUDI_GMU31_GATE_ERR_LOCAL;
    }
    if (!sources->memory_session) {
        *reason = YUDI_GMU_BLOCK_SESSION;
        return YUDI_GMU31_GATE_ERR_LOCAL;
    }

    source = request->icc_source;
    expected = request->icc_expected;
    binding = request->icc_binding;

    /* Step 2: validate expected/binding seals and source/session identity. */
    rc = yudi_irs_expected_validate(source, expected);
    if (rc != YUDI_IRS_OK) return map_irs_error(rc, reason);
    rc = yudi_irs_binding_validate(source, binding);
    if (rc != YUDI_IRS_OK) return map_irs_error(rc, reason);

    /* Step 3: provider re-read, plan/topology/cmd-db hashes and live state. */
    rc = yudi_irs_revalidate(source, expected, binding, request->icc_runtime,
                             request->icc_writers, request->now);
    if (rc != YUDI_IRS_OK) return map_irs_error(rc, reason);

    /* Step 4: release_ready must be 1 (production always 0). */
    if (yudi_irs_release_ready(source, binding) != 1u) {
        *reason = YUDI_GMU_BLOCK_TRANSPORT;
        return YUDI_GMU31_GATE_ERR_ICC_NOT_READY;
    }

    /* Step 5: ICC outcome must prove transport/DDR/cleanup completion. */
    if (binding->generation_changed ||
        binding->generation_before != binding->software_ledger_generation ||
        binding->generation_after != binding->software_ledger_generation) {
        *reason = YUDI_GMU_BLOCK_GENERATION;
        return YUDI_GMU31_GATE_ERR_BLOCKED;
    }
    if (binding->submission != YUDI_IRS_SUBMISSION_SUBMITTED) {
        /* UNKNOWN(0) may have been written; NOT_SUBMITTED is not ready. */
        *reason = YUDI_GMU_BLOCK_TRANSPORT;
        return YUDI_GMU31_GATE_ERR_BLOCKED;
    }
    if (binding->transport_state != YUDI_IRS_TRANSPORT_COMPLETE) {
        *reason = YUDI_GMU_BLOCK_TRANSPORT;
        return YUDI_GMU31_GATE_ERR_BLOCKED;
    }
    if (binding->ddr_state != YUDI_IRS_DDR_COMPLETE) {
        *reason = YUDI_GMU_BLOCK_DDR;
        return YUDI_GMU31_GATE_ERR_BLOCKED;
    }
    if (binding->cleanup_state != YUDI_IRS_CLEANUP_COMPLETE) {
        *reason = YUDI_GMU_BLOCK_CLEANUP;
        return YUDI_GMU31_GATE_ERR_BLOCKED;
    }
    if (binding->retained || binding->partial_seen) {
        *reason = YUDI_GMU_BLOCK_TRANSPORT;
        return YUDI_GMU31_GATE_ERR_BLOCKED;
    }
    if (binding->writer_registry_verified != 1u ||
        binding->same_drv_unregistered_writers != 0u ||
        binding->registered_writers_lock_bound != 1u) {
        *reason = YUDI_GMU_BLOCK_WRITERS;
        return YUDI_GMU31_GATE_ERR_BLOCKED;
    }
    if (binding->lease_state != (uint32_t)YUDI_IL_LEASE_HELD ||
        !binding->lease_id || !binding->owner_id ||
        binding->domain != YUDI_IRS_DOMAIN_APPS ||
        binding->drv != YUDI_RSC_DRV_APPS ||
        binding->tcs >= YUDI_IL_TCS_COUNT) {
        *reason = YUDI_GMU_BLOCK_WRITERS;
        return YUDI_GMU31_GATE_ERR_ICC_NOT_READY;
    }
    {
        int backend_ok;
#if defined(YUDI_GMU31_TEST_SEAM_BUILD)
        backend_ok =
            binding->backend == YUDI_IRS_BACKEND_REAL_RPMH ||
            (binding->backend == YUDI_IRS_BACKEND_FAKE_HOST &&
             binding->host_only == 1u);
#else
        backend_ok = binding->backend == YUDI_IRS_BACKEND_REAL_RPMH &&
                     binding->host_only == 0u;
#endif
        if (!backend_ok) {
            *reason = YUDI_GMU_BLOCK_TRANSPORT;
            return YUDI_GMU31_GATE_ERR_BLOCKED;
        }
    }

    /* Step 6: project ICC expected/binding into the GMU read-only view. */
    if (!gate_any_nonzero(expected->boot_session, YUDI_IRS_SESSION_BYTES) ||
        !gate_any_nonzero(binding->boot_session, YUDI_IRS_SESSION_BYTES)) {
        *reason = YUDI_GMU_BLOCK_SESSION;
        return YUDI_GMU31_GATE_ERR_MAPPING;
    }
    if (!gate_same_bytes(expected->boot_session, binding->boot_session,
                         YUDI_IRS_SESSION_BYTES) ||
        !expected->boot_session_generation || !binding->boot_session_generation ||
        expected->boot_session_generation != binding->boot_session_generation) {
        *reason = YUDI_GMU_BLOCK_SESSION;
        return YUDI_GMU31_GATE_ERR_MAPPING;
    }
    if (!expected->minimum_read_sequence || !binding->read_sequence ||
        binding->read_sequence < expected->minimum_read_sequence) {
        *reason = YUDI_GMU_BLOCK_GENERATION;
        return YUDI_GMU31_GATE_ERR_MAPPING;
    }
    if (!expected->software_ledger_generation ||
        !binding->software_ledger_generation ||
        expected->software_ledger_generation !=
            binding->software_ledger_generation ||
        !binding->observed_software_generation ||
        binding->observed_software_generation !=
            binding->software_ledger_generation) {
        *reason = YUDI_GMU_BLOCK_GENERATION;
        return YUDI_GMU31_GATE_ERR_MAPPING;
    }
    if (!expected->topology_revision || !expected->cmd_db_revision ||
        expected->topology_revision != binding->topology_revision ||
        expected->cmd_db_revision != binding->cmd_db_revision ||
        !gate_any_nonzero(expected->plan_hash, sizeof(expected->plan_hash)) ||
        !gate_any_nonzero(expected->topology_hash,
                          sizeof(expected->topology_hash)) ||
        !gate_any_nonzero(expected->cmd_db_hash,
                          sizeof(expected->cmd_db_hash)) ||
        !gate_same_bytes(expected->plan_hash, binding->plan_hash,
                         sizeof(expected->plan_hash)) ||
        !gate_same_bytes(expected->topology_hash, binding->topology_hash,
                         sizeof(expected->topology_hash)) ||
        !gate_same_bytes(expected->cmd_db_hash, binding->cmd_db_hash,
                         sizeof(expected->cmd_db_hash))) {
        *reason = YUDI_GMU_BLOCK_GENERATION;
        return YUDI_GMU31_GATE_ERR_MAPPING;
    }
    {
        uint64_t session_from_expected =
            gmu31_session_id(expected->boot_session);
        uint64_t session_from_binding =
            gmu31_session_id(binding->boot_session);
        if (!session_from_expected ||
            session_from_expected != session_from_binding) {
            *reason = YUDI_GMU_BLOCK_SESSION;
            return YUDI_GMU31_GATE_ERR_MAPPING;
        }
        gate_zero_bytes(&derived->want, sizeof(derived->want));
        derived->want.session_id = session_from_expected;
        derived->want.boot_session_generation =
            binding->boot_session_generation;
        derived->want.minimum_read_sequence =
            expected->minimum_read_sequence;
        derived->want.software_ledger_generation =
            binding->software_ledger_generation;
        derived->want.topology_revision =
            (uint64_t)expected->topology_revision;

        gate_zero_bytes(&derived->ev, sizeof(derived->ev));
        derived->ev.struct_version = YUDI_GMU_RELEASE_EVIDENCE_VERSION;
        derived->ev.evidence_size = (uint32_t)sizeof(derived->ev);
        derived->ev.session_id = derived->want.session_id;
        derived->ev.boot_session_generation =
            derived->want.boot_session_generation;
        derived->ev.read_sequence = binding->read_sequence;
        derived->ev.software_ledger_generation =
            binding->software_ledger_generation;
        derived->ev.observed_software_generation =
            binding->observed_software_generation;
        derived->ev.topology_revision = derived->want.topology_revision;
        derived->ev.lease_id = binding->lease_id;
        derived->ev.writer_registry_state = YUDI_GMU_EVIDENCE_VERIFIED;
        derived->ev.tcs_lease_state =
            (binding->lease_id && binding->owner_id &&
             binding->lease_state == (uint32_t)YUDI_IL_LEASE_HELD)
                ? YUDI_GMU_EVIDENCE_LEASED
                : YUDI_GMU_EVIDENCE_UNKNOWN;
        derived->ev.transport_state =
            map_icc_transport_state(binding->transport_state, &ok);
        if (!ok) {
            *reason = YUDI_GMU_BLOCK_TRANSPORT;
            return YUDI_GMU31_GATE_ERR_MAPPING;
        }
        derived->ev.ddr_state = map_icc_ddr_state(binding->ddr_state, &ok);
        if (!ok) {
            *reason = YUDI_GMU_BLOCK_DDR;
            return YUDI_GMU31_GATE_ERR_MAPPING;
        }
        derived->ev.cleanup_state =
            map_icc_cleanup_state(binding->cleanup_state, &ok);
        if (!ok) {
            *reason = YUDI_GMU_BLOCK_CLEANUP;
            return YUDI_GMU31_GATE_ERR_MAPPING;
        }
        derived->ev.generation_before = binding->generation_before;
        derived->ev.generation_after = binding->generation_after;
    }

    /* Step 7: GMU local-only binding/collector/evidence verification. */
    if (!local_collector_valid(request->gmu_local_collector) ||
        request->gmu_local_collector->poisoned) {
        *reason = YUDI_GMU_BLOCK_ABI;
        return YUDI_GMU31_GATE_ERR_LOCAL;
    }
    gate_copy_bytes(&local_binding, request->gmu_local_binding,
                    sizeof(local_binding));
    if (local_binding.magic != YUDI_GMU31_LOCAL_BINDING_MAGIC ||
        local_binding.version != YUDI_GMU31_LOCAL_BINDING_VERSION ||
        local_binding.state != 1u) {
        *reason = YUDI_GMU_BLOCK_ABI;
        return YUDI_GMU31_GATE_ERR_LOCAL;
    }
    rc = yudi_gmu31_local_verify(request->gmu_local_collector, sources,
                                 &local_binding);
    if (rc != YUDI_GES_OK)
        return map_local_error(rc,
                               request->gmu_local_collector->poison_reason,
                               reason);

    pre_baseline = request->gmu_local_collector->last_local_sequence;
    binding_baseline = local_binding.local_baseline_sequence;
    if (!pre_baseline || !binding_baseline ||
        binding_baseline > pre_baseline) {
        *reason = YUDI_GMU_BLOCK_GENERATION;
        return YUDI_GMU31_GATE_ERR_MAPPING;
    }
    rc = yudi_gmu31_local_collect(request->gmu_local_collector, sources,
                                  &local_binding, &fresh_raw,
                                  &fresh_evidence);
    if (rc != YUDI_GES_OK)
        return map_local_error(rc,
                               request->gmu_local_collector->poison_reason,
                               reason);

    gate_copy_bytes(&supplied_raw, request->gmu_local_raw,
                    sizeof(supplied_raw));
    gate_copy_bytes(&supplied_evidence, request->gmu_local_evidence,
                    sizeof(supplied_evidence));

    /* Stable fields (excluding every read_sequence) must match exactly. */
    if (supplied_raw.direct_valid_mask != fresh_raw.direct_valid_mask ||
        supplied_raw.firmware_valid != fresh_raw.firmware_valid ||
        supplied_raw.memory_valid != fresh_raw.memory_valid ||
        !gate_same_bytes(&supplied_raw.firmware, &fresh_raw.firmware,
                         sizeof(fresh_raw.firmware)) ||
        !gate_same_bytes(&supplied_raw.memory, &fresh_raw.memory,
                         sizeof(fresh_raw.memory))) {
        *reason = YUDI_GMU_BLOCK_ABI;
        return YUDI_GMU31_GATE_ERR_LOCAL;
    }
    for (unsigned i = 0; i < YUDI_GES_DIRECT_COUNT; ++i) {
        int supplied_valid =
            (supplied_raw.direct_valid_mask & (1u << i)) != 0;
        int fresh_valid = (fresh_raw.direct_valid_mask & (1u << i)) != 0;
        if (supplied_valid != fresh_valid) {
            *reason = YUDI_GMU_BLOCK_ABI;
            return YUDI_GMU31_GATE_ERR_LOCAL;
        }
        if (!fresh_valid) continue;
        if (supplied_raw.direct[i].mask != fresh_raw.direct[i].mask ||
            supplied_raw.direct[i].expected != fresh_raw.direct[i].expected ||
            supplied_raw.direct[i].observed != fresh_raw.direct[i].observed) {
            *reason = YUDI_GMU_BLOCK_ABI;
            return YUDI_GMU31_GATE_ERR_LOCAL;
        }
    }
    if (supplied_evidence.struct_version != fresh_evidence.struct_version ||
        supplied_evidence.struct_size != fresh_evidence.struct_size ||
        supplied_evidence.pdc_aop_state != fresh_evidence.pdc_aop_state ||
        supplied_evidence.gbif_halt_state !=
            fresh_evidence.gbif_halt_state ||
        supplied_evidence.clock_reset_state !=
            fresh_evidence.clock_reset_state ||
        supplied_evidence.smmu_state != fresh_evidence.smmu_state ||
        supplied_evidence.firmware_prealloc_state !=
            fresh_evidence.firmware_prealloc_state ||
        supplied_evidence.memory_session_state !=
            fresh_evidence.memory_session_state ||
        supplied_evidence.memory_owned != fresh_evidence.memory_owned ||
        !gate_same_bytes(supplied_evidence.memory_boot_session,
                         fresh_evidence.memory_boot_session,
                         YUDI_GES_SESSION_BYTES)) {
        *reason = YUDI_GMU_BLOCK_ABI;
        return YUDI_GMU31_GATE_ERR_LOCAL;
    }
    if (local_direct_digest(&supplied_raw) != local_binding.direct_digest ||
        local_firmware_digest(&supplied_raw) !=
            local_binding.firmware_digest ||
        local_memory_digest(&supplied_raw) != local_binding.memory_digest ||
        local_stable_digest(&supplied_raw) != local_binding.stable_digest) {
        *reason = YUDI_GMU_BLOCK_ABI;
        return YUDI_GMU31_GATE_ERR_LOCAL;
    }

    /* Sequence must strictly increase over the fixed floor and old values. */
    floor = binding_baseline;
    if (pre_baseline > floor) floor = pre_baseline;
    if (binding->read_sequence > floor) floor = binding->read_sequence;
    for (unsigned i = 0; i < YUDI_GES_DIRECT_COUNT; ++i) {
        uint64_t sequence;
        if (!(fresh_raw.direct_valid_mask & (1u << i))) continue;
        sequence = fresh_raw.direct[i].read_sequence;
        if (sequence <= floor || (i && sequence <= previous) ||
            (supplied_raw.direct_valid_mask & (1u << i) &&
             sequence <= supplied_raw.direct[i].read_sequence)) {
            *reason = YUDI_GMU_BLOCK_GENERATION;
            return YUDI_GMU31_GATE_ERR_MAPPING;
        }
        previous = sequence;
        if (sequence > max_sequence) max_sequence = sequence;
    }
    if (request->gmu_local_collector->last_local_sequence != max_sequence ||
        max_sequence <= pre_baseline) {
        *reason = YUDI_GMU_BLOCK_GENERATION;
        return YUDI_GMU31_GATE_ERR_MAPPING;
    }

    for (unsigned i = 0; i < YUDI_GES_DIRECT_COUNT; ++i) {
        if (!(fresh_raw.direct_valid_mask & (1u << i)) ||
            !local_direct_valid(&fresh_raw.direct[i])) {
            *reason = YUDI_GMU_BLOCK_HARDWARE_PRECONDITIONS;
            return YUDI_GMU31_GATE_ERR_LOCAL;
        }
    }
    if (!fresh_raw.firmware_valid ||
        fresh_raw.firmware.payload_blocks != YUDI_GES_FW_PAYLOAD_BLOCKS ||
        fresh_raw.firmware.payload_bytes != YUDI_GES_FW_PAYLOAD_BYTES ||
        fresh_raw.firmware.prealloc_blocks != YUDI_GES_FW_PREALLOC_BLOCKS ||
        fresh_raw.firmware.barrier_done != 1u) {
        *reason = YUDI_GMU_BLOCK_FIRMWARE;
        return YUDI_GMU31_GATE_ERR_LOCAL;
    }
    if (!fresh_raw.memory_valid || fresh_raw.memory.owned != 1u ||
        !gate_same_bytes(fresh_raw.memory.boot_session,
                         expected->boot_session,
                         YUDI_GES_SESSION_BYTES) ||
        request->icc_boot_source_id == request->gmu_memory_source_id) {
        *reason = YUDI_GMU_BLOCK_SESSION;
        return YUDI_GMU31_GATE_ERR_LOCAL;
    }
    if (fresh_evidence.pdc_aop_state != YUDI_GMU_EVIDENCE_VERIFIED ||
        fresh_evidence.gbif_halt_state != YUDI_GMU_EVIDENCE_VERIFIED ||
        fresh_evidence.clock_reset_state != YUDI_GMU_EVIDENCE_VERIFIED ||
        fresh_evidence.smmu_state != YUDI_GMU_EVIDENCE_VERIFIED) {
        *reason = YUDI_GMU_BLOCK_HARDWARE_PRECONDITIONS;
        return YUDI_GMU31_GATE_ERR_LOCAL;
    }
    if (fresh_evidence.firmware_prealloc_state !=
        YUDI_GMU_EVIDENCE_VERIFIED) {
        *reason = YUDI_GMU_BLOCK_FIRMWARE;
        return YUDI_GMU31_GATE_ERR_LOCAL;
    }
    if (fresh_evidence.memory_session_state != YUDI_GMU_EVIDENCE_VERIFIED ||
        fresh_evidence.memory_owned != 1u) {
        *reason = YUDI_GMU_BLOCK_SESSION;
        return YUDI_GMU31_GATE_ERR_LOCAL;
    }

    derived->ev.pdc_aop_state = fresh_evidence.pdc_aop_state;
    derived->ev.gbif_halt_state = fresh_evidence.gbif_halt_state;
    derived->ev.clock_reset_state = fresh_evidence.clock_reset_state;
    derived->ev.smmu_state = fresh_evidence.smmu_state;
    derived->ev.firmware_prealloc_state =
        fresh_evidence.firmware_prealloc_state;
    derived->ev.memory_session_state =
        fresh_evidence.memory_session_state;

#if defined(YUDI_GMU31_TEST_SEAM_BUILD)
    /* Host-test-only coverage path: run release evidence + decision core with
     * injected prepared/cm3_reset/device_poisoned before §3.1 owner_epoch so
     * tests exercise both DO_NOT_CALL and CALL outcomes. CALL still falls
     * through to the owner_epoch fail-closed check below. */
    {
        GateDecisionInputs test_inputs;
        if (g_test_decision_configured)
            test_inputs = g_test_decision_inputs;
        else
            gate_decision_defaults(&test_inputs);
        rc = gate_release_and_decision(request, derived, &local_binding,
                                       &test_inputs, reason);
        if (rc != YUDI_GMU31_GATE_OK) return rc;
    }
#endif

    /* §3.1 owner_epoch fail-closed: require the private ICC producer to
     * recompute the sealed 64-bit epoch from live runtime/lease/writer state;
     * never substitute owner_id/lease_id/constants. */
    if (!gate_owner_epoch_available(request)) {
        *reason = YUDI_GMU_BLOCK_WRITERS;
        return YUDI_GMU31_GATE_ERR_MAPPING;
    }

#if !defined(YUDI_GMU31_TEST_SEAM_BUILD)
    /* Production path stays behind the fail-closed release_ready/backend
     * checks; defaults remain non-release placeholders. */
    {
        GateDecisionInputs inputs;
        gate_decision_defaults(&inputs);
        rc = gate_release_and_decision(request, derived, &local_binding,
                                       &inputs, reason);
        if (rc != YUDI_GMU31_GATE_OK) return rc;
    }
#endif
    *reason = YUDI_GMU_BLOCK_NONE;
    return YUDI_GMU31_GATE_OK;
}

/* ------------------------------------------------------------------ */
/* Ticket API.                                                         */
/* ------------------------------------------------------------------ */

static int ticket_is_fresh(const YudiGmu31ReleaseTicket *ticket)
{
    YudiGmu31ReleaseTicket zero;
    gate_zero_bytes(&zero, sizeof(zero));
    if (gate_same_bytes(ticket, &zero, sizeof(zero))) return 1;
    return ticket->magic == YUDI_GMU31_TICKET_MAGIC &&
           ticket->version == YUDI_GMU31_TICKET_VERSION &&
           ticket->state == YUDI_GMU31_TICKET_EMPTY;
}

static void ticket_fail_fresh(YudiGmu31ReleaseTicket *ticket)
{
    ticket->magic = YUDI_GMU31_TICKET_MAGIC;
    ticket->version = YUDI_GMU31_TICKET_VERSION;
    ticket->state = YUDI_GMU31_TICKET_FAILED_PRE_WRITE;
    ticket->reserved = 0;
    ticket->cookie = 0;
}

int yudi_gmu31_ticket_prepare(const YudiGmu31GateRequest *request,
                              YudiGmu31ReleaseTicket *out_ticket,
                              YudiGmuResult *out_result)
{
    GateDerived derived;
    uint32_t reason = YUDI_GMU_BLOCK_ABI;
    uint64_t cookie = 0;
    int rc;

    if (!out_result) return YUDI_GMU31_GATE_ERR_INPUT;
    if (!out_ticket) {
        gate_result_fail(out_result, YUDI_GMU_BLOCK_ABI);
        return YUDI_GMU31_GATE_ERR_INPUT;
    }
    if (!request) {
        if (ticket_is_fresh(out_ticket)) ticket_fail_fresh(out_ticket);
        gate_result_fail(out_result, YUDI_GMU_BLOCK_ABI);
        return YUDI_GMU31_GATE_ERR_INPUT;
    }
    if (!ticket_is_fresh(out_ticket)) {
        gate_result_fail(out_result, YUDI_GMU_BLOCK_ABI);
        return YUDI_GMU31_GATE_ERR_TICKET;
    }
    gate_zero_bytes(&derived, sizeof(derived));
    rc = gate_precheck(request, &derived, &reason);
    if (rc != YUDI_GMU31_GATE_OK) {
        ticket_fail_fresh(out_ticket);
        gate_result_fail(out_result, reason);
        return rc;
    }
    if (!ticket_slot_create(request, &cookie)) {
        ticket_fail_fresh(out_ticket);
        gate_result_fail(out_result, YUDI_GMU_BLOCK_ABI);
        return YUDI_GMU31_GATE_ERR_TICKET;
    }
    out_ticket->magic = YUDI_GMU31_TICKET_MAGIC;
    out_ticket->version = YUDI_GMU31_TICKET_VERSION;
    out_ticket->state = YUDI_GMU31_TICKET_CHECKED;
    out_ticket->reserved = 0;
    out_ticket->cookie = cookie;
    gate_result_clear(out_result);
    return YUDI_GMU31_GATE_OK;
}

static int ticket_checked_and_bound(YudiGmu31ReleaseTicket *ticket,
                                    const YudiGmu31GateRequest *request)
{
    if (ticket->magic != YUDI_GMU31_TICKET_MAGIC ||
        ticket->version != YUDI_GMU31_TICKET_VERSION ||
        ticket->state != YUDI_GMU31_TICKET_CHECKED)
        return 0;
    return ticket_slot_matches(ticket->cookie, request);
}

int yudi_gmu31_ticket_check(YudiGmu31ReleaseTicket *ticket,
                            const YudiGmu31GateRequest *request,
                            YudiGmuResult *out_result)
{
    GateDerived derived;
    uint32_t reason = YUDI_GMU_BLOCK_ABI;
    int rc;

    if (!out_result) return YUDI_GMU31_GATE_ERR_INPUT;
    if (!ticket || !request) {
        gate_result_fail(out_result, YUDI_GMU_BLOCK_ABI);
        return YUDI_GMU31_GATE_ERR_INPUT;
    }
    if (!ticket_checked_and_bound(ticket, request)) {
        gate_result_fail(out_result, YUDI_GMU_BLOCK_ABI);
        return YUDI_GMU31_GATE_ERR_TICKET;
    }
    gate_zero_bytes(&derived, sizeof(derived));
    rc = gate_precheck(request, &derived, &reason);
    if (rc != YUDI_GMU31_GATE_OK) {
        ticket->state = YUDI_GMU31_TICKET_FAILED_PRE_WRITE;
        gate_result_fail(out_result, reason);
        return rc;
    }
    gate_result_clear(out_result);
    return YUDI_GMU31_GATE_OK;
}

int yudi_gmu31_start_checked(YudiGmu31ReleaseTicket *ticket,
                             const YudiGmu31GateRequest *request,
                             YudiGmuResult *out_result)
{
    GateDerived derived;
    uint32_t reason = YUDI_GMU_BLOCK_ABI;
    YudiGmuStatus status;
    int rc;

    if (!out_result) return YUDI_GMU31_GATE_ERR_INPUT;
    if (!ticket || !request) {
        gate_result_fail(out_result, YUDI_GMU_BLOCK_ABI);
        return YUDI_GMU31_GATE_ERR_INPUT;
    }
    if (!ticket_checked_and_bound(ticket, request)) {
        gate_result_fail(out_result, YUDI_GMU_BLOCK_ABI);
        return YUDI_GMU31_GATE_ERR_TICKET;
    }
    gate_zero_bytes(&derived, sizeof(derived));
    rc = gate_precheck(request, &derived, &reason);
    if (rc != YUDI_GMU31_GATE_OK) {
        ticket->state = YUDI_GMU31_TICKET_FAILED_PRE_WRITE;
        gate_result_fail(out_result, reason);
        return rc;
    }
    ticket->state = YUDI_GMU31_TICKET_CONSUMED;
    gate_result_clear(out_result);
    status = yudi_gmu_start_stage31(request->device, request->ops,
                                    &derived.want, &derived.ev,
                                    request->poll_count, out_result);
    if (status == YUDI_GMU_OK) return YUDI_GMU31_GATE_OK;
    ticket->state = out_result->cm3_release_attempted
                        ? YUDI_GMU31_TICKET_FAILED_POST_WRITE
                        : YUDI_GMU31_TICKET_FAILED_PRE_WRITE;
    return (int)status;
}
