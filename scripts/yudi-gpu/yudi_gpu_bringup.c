/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_gpu_bringup.h"

#include <stddef.h>

#define YUDI_GPU_BRINGUP_MAX_LIVE 32u
#define YUDI_GPU_BRINGUP_FSR_FAULT UINT32_C(0xc00001fe)
#define YUDI_GPU_BRINGUP_LIMIT (UINT64_C(1) << 48)

typedef struct {
    YudiGpuBringup *bringup;
    uint32_t generation;
} BringupLiveEntry;

static BringupLiveEntry bringup_live[YUDI_GPU_BRINGUP_MAX_LIVE];
static uint32_t bringup_lifecycle_counter;

static void zero_bytes(void *p, size_t n)
{
    uint8_t *b = (uint8_t *)p;
    for (size_t i = 0; i < n; ++i) b[i] = 0;
}

static int bringup_slot_find(const YudiGpuBringup *bringup)
{
    for (unsigned i = 0; i < YUDI_GPU_BRINGUP_MAX_LIVE; ++i)
        if (bringup_live[i].bringup == bringup) return (int)i;
    return -1;
}

static int bringup_slot_free(void)
{
    for (unsigned i = 0; i < YUDI_GPU_BRINGUP_MAX_LIVE; ++i)
        if (!bringup_live[i].bringup) return (int)i;
    return -1;
}

static uint32_t bringup_next_generation(void)
{
    ++bringup_lifecycle_counter;
    if (bringup_lifecycle_counter == 0) ++bringup_lifecycle_counter;
    return bringup_lifecycle_counter;
}

static int bringup_is_fresh(const YudiGpuBringup *bringup)
{
    return !bringup->magic && !bringup->generation &&
           !bringup->initialized && !bringup->poisoned &&
           !bringup->retained && !bringup->done &&
           !bringup->completed_mask && !bringup->next_step &&
           !bringup->failed_step && !bringup->failures &&
           !bringup->zap_attempts && !bringup->fence_attempts;
}

static int region_below_limit(uint64_t addr, uint64_t bytes)
{
    return addr != 0 && bytes != 0 && addr < YUDI_GPU_BRINGUP_LIMIT &&
           bytes <= YUDI_GPU_BRINGUP_LIMIT &&
           addr <= YUDI_GPU_BRINGUP_LIMIT - bytes;
}

static int aligned_region_below_limit(uint64_t addr, uint64_t bytes,
                                      uint64_t align)
{
    return region_below_limit(addr, bytes) && (addr & (align - 1u)) == 0;
}

static int ranges_overlap(uint64_t a, uint64_t an, uint64_t b, uint64_t bn)
{
    uint64_t a_end = a + an;
    uint64_t b_end = b + bn;

    return !(a_end <= b || b_end <= a);
}

static int stream_overlaps(const YudiGpuBringupStream *a,
                           const YudiGpuBringupStream *b)
{
    return ((a->sid ^ b->sid) & ~(a->mask | b->mask)) == 0;
}

static int config_valid(const YudiGpuBringupConfig *config)
{
    uint32_t sid_mask;

    if (!config->stream_count ||
        config->stream_count > YUDI_GPU_BRINGUP_MAX_STREAMS)
        return 0;
    if (config->sid_bits < 10 || config->sid_bits > 16)
        return 0;
    if (!config->smr_count || config->smr_count > YUDI_GPU_BRINGUP_MAX_SMR ||
        !config->cb_count || config->cb_count > YUDI_GPU_BRINGUP_MAX_CB)
        return 0;
    if (config->bank >= config->cb_count || config->asid > 0xffffu ||
        !config->actlr)
        return 0;
    sid_mask = (UINT32_C(1) << config->sid_bits) - 1u;
    for (unsigned i = 0; i < config->stream_count; ++i) {
        const YudiGpuBringupStream *s = &config->streams[i];
        if ((s->sid & ~sid_mask) || (s->mask & ~sid_mask) ||
            (s->sid & s->mask) || s->slot >= config->smr_count)
            return 0;
        for (unsigned j = 0; j < i; ++j) {
            if (config->streams[j].slot == s->slot ||
                stream_overlaps(&config->streams[j], s))
                return 0;
        }
    }
    if (!config->fence_bytes || (config->fence_bytes & 3u) ||
        config->fence_word_offset < 4u ||
        (config->fence_word_offset & 3u) ||
        config->fence_word_offset > config->fence_bytes - 4u)
        return 0;
    {
        /* SQE and ring are page-backed; power-up, fence and scratch regions
         * carry their configured span or one dword minimum.  Every region must
         * stay inside the 48-bit aperture, keep its alignment and not overlap
         * any other region. */
        const uint64_t addrs[5] = {
            config->sqe_iova, config->pwrup_iova, config->ring_iova,
            config->fence_iova, config->scratch_iova
        };
        const uint64_t bytes[5] = {
            4096u, 4u, 4096u, config->fence_bytes, 4u
        };
        const uint64_t aligns[5] = {4096u, 4u, 4096u, 4096u, 4u};

        for (unsigned i = 0; i < 5; ++i)
            if (!aligned_region_below_limit(addrs[i], bytes[i], aligns[i]))
                return 0;
        for (unsigned i = 0; i < 5; ++i)
            for (unsigned j = i + 1u; j < 5; ++j)
                if (ranges_overlap(addrs[i], bytes[i], addrs[j], bytes[j]))
                    return 0;
    }
    if (!config->scratch_value || !config->me_init_mask ||
        !config->hardware_contexts || !config->rbbm_busy_mask)
        return 0;
    if (!config->secure_mode_opcode || config->secure_mode_opcode > 0x7fu)
        return 0;
    if (!config->zap_pas_id || !config->zap_image_span ||
        (config->zap_image_span & 4095u))
        return 0;
    if (!config->zap_metadata_bytes ||
        (config->zap_metadata_bytes & 4095u) ||
        !config->zap_reserved_bytes ||
        (config->zap_reserved_bytes & 4095u))
        return 0;
    if (!aligned_region_below_limit(config->zap_metadata_phys,
                                    config->zap_metadata_bytes, 4096u) ||
        !aligned_region_below_limit(config->zap_reserved_phys,
                                    config->zap_reserved_bytes, 4096u))
        return 0;
    if (ranges_overlap(config->zap_metadata_phys, config->zap_metadata_bytes,
                       config->zap_reserved_phys,
                       config->zap_reserved_bytes))
        return 0;
    if (config->zap_image_span > config->zap_reserved_bytes)
        return 0;
    return 1;
}

static int check_smmu(const YudiGpuBringupConfig *config,
                      const YudiGpuBringupEvidence *evidence)
{
    if (evidence->sctlr != 0) return 0;
    if (evidence->actlr_readback != config->actlr ||
        evidence->actlr_delayed != config->actlr)
        return 0;
    if (evidence->fsr & YUDI_GPU_BRINGUP_FSR_FAULT) return 0;
    if (evidence->smr_count_seen != config->smr_count ||
        evidence->cb_count_seen != config->cb_count ||
        evidence->bank_seen != config->bank ||
        evidence->asid_seen != config->asid)
        return 0;
    if (evidence->attached_streams != config->stream_count ||
        evidence->binding_count != config->stream_count)
        return 0;
    for (unsigned i = 0; i < config->stream_count; ++i) {
        const YudiGpuBringupStreamBinding *bound = &evidence->bindings[i];
        const YudiGpuBringupStream *stream = &config->streams[i];

        if (!bound->bound || bound->sid != stream->sid ||
            bound->mask != stream->mask || bound->slot != stream->slot)
            return 0;
    }
    return 1;
}

static int check_gbif(const YudiGpuBringupEvidence *evidence)
{
    /* ACK is informational only; both halt words must read released. */
    return evidence->gbif_halt == 0 && evidence->rbbm_gbif_halt == 0;
}

static int check_cp_me_init(const YudiGpuBringupConfig *config,
                            const YudiGpuBringupEvidence *evidence)
{
    if (evidence->faulted) return 0;
    if (evidence->sqe_iova_seen != config->sqe_iova ||
        evidence->pwrup_iova_seen != config->pwrup_iova ||
        evidence->ring_iova_seen != config->ring_iova ||
        evidence->me_init_mask_seen != config->me_init_mask ||
        evidence->hardware_contexts_seen != config->hardware_contexts)
        return 0;
    if (evidence->rptr != evidence->wptr) return 0;
    return (evidence->rbbm_status & config->rbbm_busy_mask) == 0;
}

static int check_zap(const YudiGpuBringupConfig *config,
                     const YudiGpuBringupEvidence *evidence)
{
    if (evidence->zap_result != 0 || evidence->zap_transport != 0 ||
        evidence->zap_secure_result != 0)
        return 0;
    if (evidence->zap_pas_id_seen != config->zap_pas_id ||
        evidence->zap_metadata_phys_seen != config->zap_metadata_phys ||
        evidence->zap_reserved_phys_seen != config->zap_reserved_phys ||
        evidence->zap_image_span_seen != config->zap_image_span)
        return 0;
    return 1;
}

static int check_secure_mode(const YudiGpuBringupConfig *config,
                             const YudiGpuBringupEvidence *evidence)
{
    if (evidence->secure_faulted) return 0;
    if (evidence->secure_mode_opcode_seen != config->secure_mode_opcode)
        return 0;
    if (evidence->secure_rptr != evidence->secure_wptr) return 0;
    return (evidence->secure_rbbm_status & config->rbbm_busy_mask) == 0;
}

static int check_fence(const YudiGpuBringupConfig *config,
                       const YudiGpuBringupEvidence *evidence)
{
    if (evidence->fence_faulted || evidence->fence_used_idle_only)
        return 0;
    if (!evidence->fence_target ||
        evidence->fence_observed != evidence->fence_target)
        return 0;
    if (evidence->fence_iova_seen != config->fence_iova ||
        evidence->scratch_iova_seen != config->scratch_iova)
        return 0;
    if (evidence->fence_word_offset_seen != config->fence_word_offset ||
        evidence->fence_bytes_seen != config->fence_bytes)
        return 0;
    if (evidence->scratch_expected != config->scratch_value ||
        evidence->scratch_observed != evidence->scratch_expected)
        return 0;
    return 1;
}

int yudi_gpu_bringup_init(YudiGpuBringup *bringup,
                          const YudiGpuBringupConfig *config)
{
    int slot;

    if (!bringup) return YUDI_GPU_BRINGUP_INVALID;
    /* A live lifecycle survives memset; re-initializing would erase its
     * retained/poisoned evidence. */
    if (bringup_slot_find(bringup) >= 0) return YUDI_GPU_BRINGUP_STATE;
    if (!bringup_is_fresh(bringup)) return YUDI_GPU_BRINGUP_STATE;
    if (!config || !config_valid(config)) return YUDI_GPU_BRINGUP_INVALID;
    slot = bringup_slot_free();
    if (slot < 0) return YUDI_GPU_BRINGUP_STATE;

    zero_bytes(bringup, sizeof(*bringup));
    bringup->config = *config;
    bringup->magic = YUDI_GPU_BRINGUP_MAGIC;
    bringup->generation = bringup_next_generation();
    bringup->initialized = 1;
    bringup_live[slot].bringup = bringup;
    bringup_live[slot].generation = bringup->generation;
    return YUDI_GPU_BRINGUP_OK;
}

int yudi_gpu_bringup_step(YudiGpuBringup *bringup, YudiGpuBringupStep step,
                          const YudiGpuBringupEvidence *evidence)
{
    int ok;
    int slot;

    if (!bringup || !evidence) return YUDI_GPU_BRINGUP_INVALID;
    if ((unsigned)step >= YUDI_GPU_BRINGUP_STEP_COUNT)
        return YUDI_GPU_BRINGUP_INVALID;
    slot = bringup_slot_find(bringup);
    if (slot < 0 || bringup->magic != YUDI_GPU_BRINGUP_MAGIC ||
        bringup->generation == 0 ||
        bringup->generation != bringup_live[slot].generation ||
        !bringup->initialized)
        return YUDI_GPU_BRINGUP_STATE;
    if (bringup->poisoned || bringup->done)
        return YUDI_GPU_BRINGUP_STATE;
    if ((unsigned)step != bringup->next_step)
        return YUDI_GPU_BRINGUP_STATE;
    /* Match diting: platform_ready is a prerequisite checked before the ZAP
     * attempt starts.  Missing readiness leaves state untouched and does not
     * consume the one-shot attempt, so the caller can retry when ready. */
    if (step == YUDI_GPU_BRINGUP_STEP_ZAP && !evidence->zap_platform_ready)
        return YUDI_GPU_BRINGUP_PREREQ;

    /* From the first accepted step the lifecycle owns resources until the
     * reset owner releases it, whether the step succeeds or fails. */
    bringup->retained = 1;
    switch (step) {
    case YUDI_GPU_BRINGUP_STEP_SMMU:
        ok = check_smmu(&bringup->config, evidence);
        break;
    case YUDI_GPU_BRINGUP_STEP_GBIF:
        ok = check_gbif(evidence);
        break;
    case YUDI_GPU_BRINGUP_STEP_CP_ME_INIT:
        ok = check_cp_me_init(&bringup->config, evidence);
        break;
    case YUDI_GPU_BRINGUP_STEP_ZAP:
        ++bringup->zap_attempts;
        ok = check_zap(&bringup->config, evidence);
        break;
    case YUDI_GPU_BRINGUP_STEP_SECURE_MODE:
        ok = check_secure_mode(&bringup->config, evidence);
        break;
    case YUDI_GPU_BRINGUP_STEP_FENCE:
        ++bringup->fence_attempts;
        ok = check_fence(&bringup->config, evidence);
        break;
    default:
        return YUDI_GPU_BRINGUP_INVALID;
    }
    if (!ok) {
        bringup->poisoned = 1;
        bringup->retained = 1;
        bringup->failed_step = (unsigned)step;
        ++bringup->failures;
        return YUDI_GPU_BRINGUP_FAILED;
    }
    bringup->completed_mask |= UINT32_C(1) << (unsigned)step;
    ++bringup->next_step;
    if (bringup->next_step == YUDI_GPU_BRINGUP_STEP_COUNT)
        bringup->done = 1;
    return YUDI_GPU_BRINGUP_OK;
}

uint32_t yudi_gpu_bringup_generation(const YudiGpuBringup *bringup)
{
    if (!bringup || bringup->magic != YUDI_GPU_BRINGUP_MAGIC) return 0;
    return bringup->generation;
}

int yudi_gpu_bringup_live(const YudiGpuBringup *bringup)
{
    int slot;

    if (!bringup) return 0;
    slot = bringup_slot_find(bringup);
    if (slot < 0) return 0;
    return bringup->magic == YUDI_GPU_BRINGUP_MAGIC &&
           bringup->generation != 0 &&
           bringup->generation == bringup_live[slot].generation;
}

int yudi_gpu_bringup_ready(const YudiGpuBringup *bringup)
{
    return yudi_gpu_bringup_live(bringup) && bringup->initialized &&
           bringup->done && !bringup->poisoned;
}

int yudi_gpu_bringup_reset(YudiGpuBringup *bringup, uint32_t generation)
{
    int slot;

    if (!bringup) return YUDI_GPU_BRINGUP_INVALID;
    slot = bringup_slot_find(bringup);
    if (slot < 0) return YUDI_GPU_BRINGUP_STATE;
    if (generation == 0 || bringup_live[slot].generation != generation)
        return YUDI_GPU_BRINGUP_STATE;
    if (bringup->magic == YUDI_GPU_BRINGUP_MAGIC) {
        if (bringup->generation != generation) return YUDI_GPU_BRINGUP_STATE;
    } else if (bringup->generation != 0) {
        return YUDI_GPU_BRINGUP_STATE;
    }
    zero_bytes(bringup, sizeof(*bringup));
    bringup_live[slot].bringup = 0;
    bringup_live[slot].generation = 0;
    return YUDI_GPU_BRINGUP_OK;
}
