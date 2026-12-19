/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_cp_microcode.h"

#include <stddef.h>

#define YUDI_CP_LIVE_MAX 8u
#define YUDI_CP_PAGE 0x1000u

typedef struct {
    YudiCpMicrocode *mc;
    uint32_t generation;
} YudiCpLive;

static YudiCpLive cp_mc_live[YUDI_CP_LIVE_MAX];
static uint32_t cp_mc_counter;

static void cp_zero(void *destination, size_t bytes)
{
    uint8_t *p = (uint8_t *)destination;
    for (size_t i = 0; i < bytes; ++i) p[i] = 0;
}

static int cp_pow2(uint32_t value)
{
    return value && (value & (value - 1u)) == 0u;
}

static int cp_range(uint64_t address, uint64_t bytes)
{
    return bytes && address < YUDI_CP_LIMIT && bytes <= YUDI_CP_LIMIT - address;
}

static int cp_overlap(uint64_t a, uint64_t an, uint64_t b, uint64_t bn)
{
    return a < b + bn && b < a + an;
}

static int cp_inside(uint64_t inner, uint64_t inner_bytes, uint64_t outer,
                     uint64_t outer_bytes)
{
    return inner >= outer && inner + inner_bytes <= outer + outer_bytes;
}

static int cp_mc_slot_find(const YudiCpMicrocode *mc)
{
    for (unsigned i = 0; i < YUDI_CP_LIVE_MAX; ++i)
        if (cp_mc_live[i].mc == mc) return (int)i;
    return -1;
}

static int cp_mc_slot_free(void)
{
    for (unsigned i = 0; i < YUDI_CP_LIVE_MAX; ++i)
        if (!cp_mc_live[i].mc) return (int)i;
    return -1;
}

static uint32_t cp_mc_next_generation(void)
{
    ++cp_mc_counter;
    if (cp_mc_counter == 0) ++cp_mc_counter;
    return cp_mc_counter;
}

static int cp_mc_is_fresh(const YudiCpMicrocode *mc)
{
    return !mc->magic && !mc->generation && !mc->state && !mc->poisoned &&
           !mc->retained && !mc->verified && !mc->uploaded && !mc->failures &&
           !mc->gate && !mc->plan.payload_bytes && !mc->verified_iova &&
           !mc->verified_payload;
}

int yudi_cp_microcode_plan(const YudiCpMicrocodeImage *image,
                           const YudiCpSqeQueue *queue, YudiCpSqePlan *plan)
{
    uint64_t payload;
    uint64_t ring_bytes;

    if (!image || !queue || !plan) return YUDI_CP_ERR_INPUT;
    if (!image->bytes || !image->bytes_len) return YUDI_CP_ERR_INPUT;
    if (image->header_bytes != 0u && image->header_bytes != 4u)
        return YUDI_CP_ERR_INPUT;
    if (image->bytes_len <= image->header_bytes) return YUDI_CP_ERR_INPUT;
    payload = image->bytes_len - image->header_bytes;
    if ((payload & 3u) != 0u) return YUDI_CP_ERR_INPUT;
    if (!image->iova || (image->iova & (YUDI_CP_PAGE - 1u)) != 0u ||
        !cp_range(image->iova, payload))
        return YUDI_CP_ERR_INPUT;

    if (!queue->ring_dwords || !cp_pow2(queue->ring_dwords) ||
        queue->ring_dwords < YUDI_CP_MIN_RING_DWORDS ||
        queue->ring_dwords > YUDI_CP_MAX_RING_DWORDS)
        return YUDI_CP_ERR_INPUT;
    if (!queue->block_dwords || !cp_pow2(queue->block_dwords) ||
        queue->block_dwords < YUDI_CP_MIN_BLOCK_DWORDS ||
        queue->block_dwords > YUDI_CP_MAX_BLOCK_DWORDS)
        return YUDI_CP_ERR_INPUT;
    if (!queue->me_init_mask || !queue->hardware_contexts)
        return YUDI_CP_ERR_INPUT;

    /* CP_SQE_INSTR_BASE must name the image this module verified. */
    if (!queue->sqe_instr_base ||
        (queue->sqe_instr_base & (YUDI_CP_PAGE - 1u)) != 0u)
        return YUDI_CP_ERR_QUEUE;
    if (queue->sqe_instr_base != image->iova) return YUDI_CP_ERR_QUEUE;

    ring_bytes = (uint64_t)queue->ring_dwords * 4u;
    if (!queue->ring_iova || (queue->ring_iova & (YUDI_CP_PAGE - 1u)) != 0u ||
        !cp_range(queue->ring_iova, ring_bytes))
        return YUDI_CP_ERR_QUEUE;
    if (!queue->shadow_iova || (queue->shadow_iova & 3u) != 0u ||
        queue->shadow_bytes < 4u || !cp_range(queue->shadow_iova,
                                              queue->shadow_bytes))
        return YUDI_CP_ERR_QUEUE;
    if (!queue->fence_iova || (queue->fence_iova & (YUDI_CP_PAGE - 1u)) != 0u ||
        queue->fence_bytes < 4u || (queue->fence_bytes & 3u) != 0u ||
        !cp_range(queue->fence_iova, queue->fence_bytes))
        return YUDI_CP_ERR_QUEUE;
    if ((queue->fence_word_offset & 3u) != 0u ||
        queue->fence_word_offset < 4u ||
        queue->fence_word_offset > queue->fence_bytes - 4u)
        return YUDI_CP_ERR_QUEUE;
    if (!queue->scratch_iova || (queue->scratch_iova & 3u) != 0u ||
        queue->scratch_bytes < 4u ||
        !cp_range(queue->scratch_iova, queue->scratch_bytes))
        return YUDI_CP_ERR_QUEUE;
    /* The fence proof is "CP wrote the configured value". A zero value cannot
     * distinguish a CP write from untouched memory, so it is refused here
     * rather than accepted as an unprovable pass. */
    if (!queue->scratch_value) return YUDI_CP_ERR_INPUT;

    if (cp_overlap(image->iova, payload, queue->ring_iova, ring_bytes) ||
        cp_overlap(image->iova, payload, queue->fence_iova,
                   queue->fence_bytes) ||
        cp_overlap(image->iova, payload, queue->scratch_iova,
                   queue->scratch_bytes) ||
        cp_overlap(queue->ring_iova, ring_bytes, queue->fence_iova,
                   queue->fence_bytes) ||
        cp_overlap(queue->ring_iova, ring_bytes, queue->scratch_iova,
                   queue->scratch_bytes) ||
        cp_overlap(queue->fence_iova, queue->fence_bytes, queue->scratch_iova,
                   queue->scratch_bytes))
        return YUDI_CP_ERR_QUEUE;

    /* The read-pointer shadow may live inside the fence page (the ring module's
     * default layout); anywhere else it must own its region. */
    if (!cp_inside(queue->shadow_iova, queue->shadow_bytes, queue->fence_iova,
                   queue->fence_bytes)) {
        if (cp_overlap(queue->shadow_iova, queue->shadow_bytes, image->iova,
                       payload) ||
            cp_overlap(queue->shadow_iova, queue->shadow_bytes,
                       queue->ring_iova, ring_bytes) ||
            cp_overlap(queue->shadow_iova, queue->shadow_bytes,
                       queue->scratch_iova, queue->scratch_bytes) ||
            cp_overlap(queue->shadow_iova, queue->shadow_bytes,
                       queue->fence_iova, queue->fence_bytes))
            return YUDI_CP_ERR_QUEUE;
    }

    cp_zero(plan, sizeof(*plan));
    plan->payload_bytes = payload;
    plan->payload_dwords = payload / 4u;
    plan->ring_bytes = (uint32_t)ring_bytes;
    /* Five described regions: image, ring, fence and scratch never alias;
     * shadow either owns its own extent or is contained in the fence page. */
    plan->regions = 5u;
    return YUDI_CP_OK;
}

int yudi_cp_queue_check(const YudiCpSqeQueue *queue, const YudiGpuRing *ring)
{
    uint64_t ring_bytes;

    if (!queue || !ring) return YUDI_CP_ERR_INPUT;
    if (!ring->programmed || ring->poisoned || !ring->initialized)
        return YUDI_CP_ERR_STATE;
    ring_bytes = (uint64_t)queue->ring_dwords * 4u;
    if (ring->config.ring_bytes != ring_bytes ||
        ring->config.block_bytes != queue->block_dwords * 4u ||
        ring->config.fence_word_offset != queue->fence_word_offset)
        return YUDI_CP_ERR_QUEUE;
    if (!ring->ring_bo || !ring->ring_bo->mapped ||
        ring->ring_bo->iova != queue->ring_iova ||
        ring->ring_bo->mapped_bytes < ring_bytes)
        return YUDI_CP_ERR_QUEUE;
    if (!ring->fence_bo || !ring->fence_bo->mapped ||
        ring->fence_bo->iova != queue->fence_iova)
        return YUDI_CP_ERR_QUEUE;
    return YUDI_CP_OK;
}

int yudi_cp_microcode_init(YudiCpMicrocode *mc, YudiGpuStage8Gate *gate)
{
    int slot;

    if (!mc || !gate) return YUDI_CP_ERR_INPUT;
    if (mc->magic == YUDI_CP_MICROCODE_MAGIC) return YUDI_CP_ERR_STATE;
    if (!cp_mc_is_fresh(mc)) return YUDI_CP_ERR_STATE;
    slot = cp_mc_slot_free();
    if (slot < 0) return YUDI_CP_ERR_STATE;
    cp_zero(mc, sizeof(*mc));
    mc->magic = YUDI_CP_MICROCODE_MAGIC;
    mc->generation = cp_mc_next_generation();
    mc->gate = gate;
    mc->state = YUDI_CP_STATE_FRESH;
    cp_mc_live[slot].mc = mc;
    cp_mc_live[slot].generation = mc->generation;
    return YUDI_CP_OK;
}

static int cp_mc_live_ok(const YudiCpMicrocode *mc, int *slot)
{
    int found;

    if (!mc || mc->magic != YUDI_CP_MICROCODE_MAGIC) return 0;
    found = cp_mc_slot_find(mc);
    if (found < 0) return 0;
    if (mc->generation != cp_mc_live[found].generation) return 0;
    if (slot) *slot = found;
    return 1;
}

int yudi_cp_microcode_verify(YudiCpMicrocode *mc,
                             const YudiCpMicrocodeImage *image,
                             const YudiCpSqePlan *plan,
                             const YudiCpMicrocodeOps *ops)
{
    uint8_t digest[YUDI_CP_DIGEST_BYTES];
    uint64_t payload;

    if (!mc || !image || !plan || !ops || !image->bytes)
        return YUDI_CP_ERR_INPUT;
    if (!cp_mc_live_ok(mc, NULL)) return YUDI_CP_ERR_STATE;
    if (mc->poisoned || mc->retained) return YUDI_CP_ERR_RETAINED;
    if (mc->uploaded || mc->state == YUDI_CP_STATE_UPLOADED)
        return YUDI_CP_ERR_STATE;
    if (mc->state != YUDI_CP_STATE_FRESH && mc->state != YUDI_CP_STATE_PLANNED)
        return YUDI_CP_ERR_STATE;
    if (image->bytes_len <= image->header_bytes) return YUDI_CP_ERR_INPUT;
    payload = image->bytes_len - image->header_bytes;
    if (payload != plan->payload_bytes) return YUDI_CP_ERR_INPUT;
    if (!plan->payload_dwords || plan->payload_dwords != payload / 4u)
        return YUDI_CP_ERR_GEOMETRY;
    if (!ops->digest) return YUDI_CP_ERR_GEOMETRY;
    cp_zero(digest, sizeof(digest));
    if (ops->digest(ops->cookie, image->bytes + image->header_bytes,
                    (uint32_t)payload, digest))
        return YUDI_CP_ERR_VERIFY;
    for (uint32_t i = 0; i < YUDI_CP_DIGEST_BYTES; ++i) {
        if (digest[i] != image->digest[i]) {
            /* Nothing was written: a mismatch is a clean rejection. */
            return YUDI_CP_ERR_VERIFY;
        }
    }
    mc->plan = *plan;
    for (uint32_t i = 0; i < YUDI_CP_DIGEST_BYTES; ++i)
        mc->digest[i] = digest[i];
    mc->verified_iova = image->iova;
    mc->verified_payload = payload;
    mc->verified = 1u;
    mc->state = YUDI_CP_STATE_VERIFIED;
    return YUDI_CP_OK;
}

int yudi_cp_microcode_upload(YudiCpMicrocode *mc,
                             const YudiCpMicrocodeImage *image,
                             const YudiCpSqePlan *plan,
                             const YudiCpMicrocodeOps *ops)
{
    uint8_t digest[YUDI_CP_DIGEST_BYTES];
    uint64_t payload;

    if (!mc || !image || !plan || !ops || !image->bytes)
        return YUDI_CP_ERR_INPUT;
    if (!cp_mc_live_ok(mc, NULL)) return YUDI_CP_ERR_STATE;
    if (mc->poisoned || mc->retained) return YUDI_CP_ERR_RETAINED;
    if (!mc->verified || mc->state != YUDI_CP_STATE_VERIFIED)
        return YUDI_CP_ERR_STATE;
    if (plan->payload_bytes != mc->plan.payload_bytes ||
        plan->payload_dwords != mc->plan.payload_dwords)
        return YUDI_CP_ERR_STATE;
    if (!yudi_stage8_gate_domain(mc->gate, YUDI_STAGE8_DOMAIN_CP))
        return YUDI_CP_ERR_AUTHORITY;
    if (!ops->digest || !ops->upload) return YUDI_CP_ERR_GEOMETRY;
    payload = plan->payload_bytes;

    /* The verified token names one payload at one IOVA. Re-deriving it here
     * keeps a swapped buffer or a relocated upload from reusing it: nothing is
     * written and the token is not consumed on a mismatch. */
    if (image->iova != mc->verified_iova ||
        payload != mc->verified_payload ||
        image->bytes_len <= image->header_bytes ||
        (uint64_t)(image->bytes_len - image->header_bytes) != payload)
        return YUDI_CP_ERR_VERIFY;
    cp_zero(digest, sizeof(digest));
    if (ops->digest(ops->cookie, image->bytes + image->header_bytes,
                    (uint32_t)payload, digest))
        return YUDI_CP_ERR_VERIFY;
    for (uint32_t i = 0; i < YUDI_CP_DIGEST_BYTES; ++i)
        if (digest[i] != mc->digest[i]) return YUDI_CP_ERR_VERIFY;

    if (ops->upload(ops->cookie, image->iova,
                    image->bytes + image->header_bytes, (uint32_t)payload)) {
        mc->poisoned = 1u;
        mc->retained = 1u;
        ++mc->failures;
        return YUDI_CP_ERR_IO;
    }
    mc->uploaded = 1u;
    mc->state = YUDI_CP_STATE_UPLOADED;
    return YUDI_CP_OK;
}

int yudi_cp_microcode_release(YudiCpMicrocode *mc, uint32_t generation)
{
    int slot = -1;

    if (!mc) return YUDI_CP_ERR_INPUT;
    if (!cp_mc_live_ok(mc, &slot) || generation == 0u ||
        generation != cp_mc_live[slot].generation)
        return YUDI_CP_ERR_STATE;
    if (mc->poisoned || mc->retained) return YUDI_CP_ERR_RETAINED;
    cp_zero(mc, sizeof(*mc));
    cp_mc_live[slot].mc = 0;
    cp_mc_live[slot].generation = 0;
    return YUDI_CP_OK;
}

int yudi_cp_fence_confirm(const YudiCpFenceEvidence *evidence,
                          const YudiCpSqeQueue *queue, YudiCpFenceResult *out)
{
    if (!evidence || !queue || !out) return YUDI_CP_ERR_INPUT;
    if (evidence->fence_faulted) return YUDI_CP_ERR_FAULT;
    if (evidence->idle_only) return YUDI_CP_ERR_FENCE;
    if (!evidence->fence_target ||
        evidence->fence_observed != evidence->fence_target)
        return YUDI_CP_ERR_FENCE;
    if (evidence->scratch_expected != queue->scratch_value ||
        evidence->scratch_observed != evidence->scratch_expected)
        return YUDI_CP_ERR_FENCE;
    if (evidence->fence_iova_seen != queue->fence_iova ||
        evidence->fence_word_offset_seen != queue->fence_word_offset ||
        evidence->fence_bytes_seen != queue->fence_bytes ||
        evidence->scratch_iova_seen != queue->scratch_iova)
        return YUDI_CP_ERR_FENCE;
    cp_zero(out, sizeof(*out));
    out->target = evidence->fence_target;
    out->observed = evidence->fence_observed;
    out->scratch = evidence->scratch_observed;
    out->fence_iova = evidence->fence_iova_seen;
    return YUDI_CP_OK;
}

uint32_t yudi_cp_microcode_generation(const YudiCpMicrocode *mc)
{
    if (!mc || mc->magic != YUDI_CP_MICROCODE_MAGIC) return 0u;
    return mc->generation;
}
