/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_gpu_ring.h"

#define YUDI_GPU_RING_FENCE_WORDS 5u
#define YUDI_GPU_RING_SLACK_WORDS 8u
#define YUDI_GPU_RING_SPIN_LIMIT 1000000u

/* Addresses of rings that still own a lifecycle, with the generation this
 * module issued.  memset() cannot reach the table, so a wiped object at a live
 * address cannot be re-initialized or reprogrammed, and the generation cannot
 * be reset to zero by the caller.  Only a reset owner that presents the issued
 * generation can retire the slot. */
#define YUDI_GPU_RING_MAX_LIVE 32u

typedef struct {
    YudiGpuRing *ring;
    uint32_t generation;
} RingLiveEntry;

static RingLiveEntry ring_live[YUDI_GPU_RING_MAX_LIVE];
static uint32_t ring_lifecycle_counter;

static void zero_bytes(void *p, size_t n)
{
    uint8_t *b = (uint8_t *)p;
    for (size_t i = 0; i < n; ++i) b[i] = 0;
}

static int ring_slot_find(const YudiGpuRing *ring)
{
    for (unsigned i = 0; i < YUDI_GPU_RING_MAX_LIVE; ++i)
        if (ring_live[i].ring == ring) return (int)i;
    return -1;
}

static int ring_slot_free(void)
{
    for (unsigned i = 0; i < YUDI_GPU_RING_MAX_LIVE; ++i)
        if (!ring_live[i].ring) return (int)i;
    return -1;
}

static uint32_t ring_next_generation(void)
{
    ++ring_lifecycle_counter;
    if (ring_lifecycle_counter == 0) ++ring_lifecycle_counter;
    return ring_lifecycle_counter;
}

/* Both BOs must still be the live backing this ring was programmed against.
 * A release/realloc of the object clears allocation.cpu, and writing through
 * that pointer would fault; the ring is retained instead. */
static int ring_bo_usable(const YudiGpuBo *bo)
{
    return bo && bo->allocated && bo->mapped && !bo->poisoned;
}

static int ring_backing_usable(const YudiGpuRing *ring)
{
    return ring_bo_usable(ring->ring_bo) && ring_bo_usable(ring->fence_bo);
}

static int is_power_of_two(uint32_t value)
{
    return value != 0 && (value & (value - 1)) == 0;
}

static uint32_t ilog2_u32(uint32_t value)
{
    uint32_t result = 0;
    while (value > 1) {
        value >>= 1;
        ++result;
    }
    return result;
}

/* Odd parity of the field's population count, exactly as the pinned msm
 * packet encoder computes it (odd_bit(0) == 1). */
static uint32_t odd_bit(uint32_t field)
{
    uint32_t parity = 1;
    while (field) {
        parity ^= 1;
        field &= field - 1;
    }
    return parity;
}

uint32_t yudi_gpu_pm4_type7(uint32_t opcode, uint32_t count)
{
    return UINT32_C(0x70000000) | (count & UINT32_C(0x3fff)) |
           (odd_bit(count) << 15) | ((opcode & UINT32_C(0x7f)) << 16) |
           (odd_bit(opcode) << 23);
}

static int config_valid(const YudiGpuRingConfig *config, const YudiGpuBo *ring,
                        const YudiGpuBo *fence)
{
    uint64_t fence_bytes;

    if (!config->rb_base || !config->rb_cntl || !config->rb_rptr_addr ||
        !config->rb_wptr)
        return 0;
    if (config->ring_bytes < YUDI_GPU_RING_MIN_BYTES ||
        config->ring_bytes > YUDI_GPU_RING_MAX_BYTES ||
        !is_power_of_two(config->ring_bytes))
        return 0;
    if (config->block_bytes < YUDI_GPU_RING_DEFAULT_BLOCK_BYTES ||
        config->block_bytes > 2048 || !is_power_of_two(config->block_bytes))
        return 0;
    if ((config->fence_word_offset & 3u) || config->fence_word_offset < 4)
        return 0;
    if (config->indirect_opcode > 0x7f || config->fence_opcode > 0x7f ||
        config->fence_enable_bit > 31 || config->fence_irq_bit > 31)
        return 0;
    if (!ring || !ring->allocated || !ring->mapped || ring->poisoned ||
        ring->allocation.bytes < config->ring_bytes ||
        (ring->iova & (config->ring_bytes - 1u)))
        return 0;
    if (!fence || !fence->allocated || !fence->mapped || fence->poisoned)
        return 0;
    fence_bytes = fence->allocation.bytes;
    if (fence_bytes < 4u || (fence->iova & 7u) ||
        config->fence_word_offset > fence_bytes - 4u)
        return 0;
    return 1;
}

/* Reject ring/fence combinations that share memory.  Both IOVAs are bounded
 * below 2^48 by yudi_gpu_bo_map, so the range ends cannot overflow. */
static int bo_memory_alias(const YudiGpuBo *a, const YudiGpuBo *b)
{
    if (a == b || a->allocation.cpu == b->allocation.cpu)
        return 1;
    if (a->allocation.physical && a->allocation.physical ==
        b->allocation.physical)
        return 1;
    if (a->allocation.device_address && a->allocation.device_address ==
        b->allocation.device_address)
        return 1;
    return a->iova < b->iova + b->mapped_bytes &&
           b->iova < a->iova + a->mapped_bytes;
}

static void ring_retain_bo(YudiGpuBo *bo)
{
    /* Keep this as a direct state update so the ring object's existing BO
     * link contract (range_valid/cache_sync) does not grow unexpectedly. */
    if (bo && bo->allocated && bo->mapped)
        bo->dma_active = 1;
}

static int ring_write_wptr_raw(YudiGpuRing *ring, uint32_t wptr)
{
    if (!ring->regs->write_reg) return YUDI_GPU_RING_STATE;
    if (ring->regs->write_reg(ring->regs->cookie, ring->config.rb_wptr,
                              wptr)) {
        ring->poisoned = 1;
        return YUDI_GPU_RING_IO;
    }
    return YUDI_GPU_RING_OK;
}

int yudi_gpu_ring_read_rptr(YudiGpuRing *ring, uint32_t *rptr)
{
    uint32_t value = 0;
    uint32_t dwords;

    if (!ring || !rptr) return YUDI_GPU_RING_INVALID;
    if (!ring->programmed || ring->poisoned || !ring->regs)
        return YUDI_GPU_RING_STATE;
    if (!ring_backing_usable(ring)) {
        ring->poisoned = 1;
        return YUDI_GPU_RING_STATE;
    }
    dwords = ring->config.ring_bytes / 4u;

    if (ring->uses_register_rptr) {
        if (!ring->regs->read_reg) return YUDI_GPU_RING_STATE;
        if (ring->regs->read_reg(ring->regs->cookie,
                                 ring->config.rb_rptr, &value)) {
            ring->poisoned = 1;
            return YUDI_GPU_RING_IO;
        }
    } else {
        volatile uint32_t *shadow;
        if (yudi_gpu_bo_cache_sync(ring->fence_bo, 0, 4,
                                   YUDI_GPU_CACHE_INVALIDATE) !=
            YUDI_GPU_BO_OK) {
            ring->poisoned = 1;
            return YUDI_GPU_RING_IO;
        }
        shadow = (volatile uint32_t *)ring->fence_bo->allocation.cpu;
        value = *shadow;
    }
    if (value >= dwords) {
        ring->poisoned = 1;
        return YUDI_GPU_RING_IO;
    }
    ring->rptr_shadow = value;
    *rptr = value;
    return YUDI_GPU_RING_OK;
}

int yudi_gpu_ring_init(YudiGpuRing *ring)
{
    int slot;

    if (!ring) return YUDI_GPU_RING_INVALID;
    /* A live lifecycle at this address survives memset, so re-initializing it
     * would silently drop the retained fault/timeout/in-flight evidence. */
    if (ring_slot_find(ring) >= 0) return YUDI_GPU_RING_STATE;
    /* A zero-initialized legacy object has initialized==0 and is accepted
     * once.  Once init/program has touched it, later init cannot erase a
     * fault, timeout, in-flight transaction or retention evidence. */
    if (ring->initialized || ring->programmed || ring->poisoned ||
        ring->inflight || ring->timeout_latched || ring->fault_count ||
        ring->submissions || ring->next || ring->last_fence ||
        ring->magic || ring->generation)
        return YUDI_GPU_RING_STATE;
    slot = ring_slot_free();
    if (slot < 0) return YUDI_GPU_RING_STATE;

    zero_bytes(ring, sizeof(*ring));
    ring->initialized = 1;
    ring->magic = YUDI_GPU_RING_MAGIC;
    ring->generation = ring_next_generation();
    ring_live[slot].ring = ring;
    ring_live[slot].generation = ring->generation;
    return YUDI_GPU_RING_OK;
}

int yudi_gpu_ring_program(YudiGpuRing *ring, const YudiGpuRegOps *regs,
                          YudiGpuBo *ring_bo, YudiGpuBo *fence_bo,
                          const YudiGpuRingConfig *config)
{
    uint32_t control;
    uint32_t writes[12];
    uint32_t rptr = 0;
    uint32_t i;
    uint32_t generation;
    int slot;

    if (!ring) return YUDI_GPU_RING_INVALID;
    /* Never erase a retained/failed/in-flight instance by reprogramming it.
     * A fresh YudiGpuRing (or an explicit platform reset path) is required. */
    if (ring->programmed || ring->poisoned || ring->inflight ||
        ring->timeout_latched || ring->fault_count)
        return YUDI_GPU_RING_STATE;
    slot = ring_slot_find(ring);
    if (slot >= 0) {
        /* Wiping a live object clears magic/generation while the module still
         * tracks the address; that is an unowned restart, not a fresh object. */
        if (ring->magic != YUDI_GPU_RING_MAGIC || ring->generation == 0)
            return YUDI_GPU_RING_STATE;
        generation = ring->generation;
    } else {
        if (ring->magic || ring->generation || ring->submissions ||
            ring->next || ring->last_fence)
            return YUDI_GPU_RING_STATE;
        slot = ring_slot_free();
        if (slot < 0) return YUDI_GPU_RING_STATE;
        generation = 0;
    }
    if (!regs || !regs->read_reg || !regs->write_reg || !config ||
        !ring_bo || !fence_bo)
        return YUDI_GPU_RING_INVALID;
    if (!config_valid(config, ring_bo, fence_bo))
        return YUDI_GPU_RING_INVALID;
    if (bo_memory_alias(ring_bo, fence_bo))
        return YUDI_GPU_RING_ALIAS;
    /* A retained BO cannot be repurposed by a replacement ring object. */
    if (ring_bo->dma_active || fence_bo->dma_active ||
        ring_bo->poisoned || fence_bo->poisoned)
        return YUDI_GPU_RING_STATE;
    zero_bytes(ring, sizeof(*ring));
    ring->initialized = 1;
    ring->magic = YUDI_GPU_RING_MAGIC;
    ring->generation = generation ? generation : ring_next_generation();
    ring_live[slot].ring = ring;
    ring_live[slot].generation = ring->generation;

    ring->regs = regs;
    ring->ring_bo = ring_bo;
    ring->fence_bo = fence_bo;
    ring->config = *config;
    ring->uses_register_rptr = config->rb_rptr != 0;
    /* A register read is a direct observation; a shadow dword is not until an
     * owner binds invalidation evidence. */
    ring->consumption_proof = ring->uses_register_rptr
                                  ? YUDI_GPU_RING_PROOF_REGISTER_RPTR
                                  : YUDI_GPU_RING_PROOF_NONE;

    /* The fence page is CPU-written before any register is touched. */
    zero_bytes(fence_bo->allocation.cpu, (size_t)fence_bo->allocation.bytes);
    if (yudi_gpu_bo_cache_sync(fence_bo, 0, fence_bo->allocation.bytes,
                               YUDI_GPU_CACHE_CLEAN) != YUDI_GPU_BO_OK)
        return YUDI_GPU_RING_IO;

    /* GEN7_CP_RB_CNTL_DEFAULT: BUFSZ GENMASK(7,0), BLKSZ GENMASK(12,8). */
    control = (ilog2_u32(config->ring_bytes / 8u) & 0xffu) |
              ((ilog2_u32(config->block_bytes / 8u) & 0x1fu) << 8);
    writes[0] = config->rb_base;
    writes[1] = (uint32_t)ring_bo->iova;
    writes[2] = config->rb_base + 1u;
    writes[3] = (uint32_t)(ring_bo->iova >> 32);
    writes[4] = config->rb_cntl;
    writes[5] = control;
    writes[6] = config->rb_rptr_addr;
    writes[7] = (uint32_t)fence_bo->iova;
    writes[8] = config->rb_rptr_addr + 1u;
    writes[9] = (uint32_t)(fence_bo->iova >> 32);

    for (i = 0; i < 10; i += 2) {
        /* From the first RB register write onward, retain both mappings even
         * if programming fails halfway. */
        ring_retain_bo(ring_bo);
        ring_retain_bo(fence_bo);
        if (regs->write_reg(regs->cookie, writes[i], writes[i + 1])) {
            ring->poisoned = 1;
            return YUDI_GPU_RING_IO;
        }
    }
    if (ring_write_wptr_raw(ring, 0) != YUDI_GPU_RING_OK)
        return YUDI_GPU_RING_IO;
    if (config->rb_scratch &&
        regs->write_reg(regs->cookie, config->rb_scratch, 0)) {
        ring->poisoned = 1;
        return YUDI_GPU_RING_IO;
    }

    ring->programmed = 1;
    if (yudi_gpu_ring_read_rptr(ring, &rptr) != YUDI_GPU_RING_OK)
        return YUDI_GPU_RING_IO;
    ring->next = rptr;
    return YUDI_GPU_RING_OK;
}

int yudi_gpu_ring_write_wptr(YudiGpuRing *ring, uint32_t wptr)
{
    uint32_t dwords;

    if (!ring) return YUDI_GPU_RING_INVALID;
    if (!ring->programmed || ring->poisoned || ring->timeout_latched ||
        !ring->regs)
        return YUDI_GPU_RING_STATE;
    if (!ring_backing_usable(ring)) {
        ring->poisoned = 1;
        return YUDI_GPU_RING_STATE;
    }
    dwords = ring->config.ring_bytes / 4u;
    if (wptr >= dwords) return YUDI_GPU_RING_INVALID;
    if (yudi_gpu_bo_cache_sync(ring->ring_bo, 0,
                               ring->ring_bo->allocation.bytes,
                               YUDI_GPU_CACHE_CLEAN) != YUDI_GPU_BO_OK) {
        ring->poisoned = 1;
        return YUDI_GPU_RING_IO;
    }
    ring_retain_bo(ring->ring_bo);
    return ring_write_wptr_raw(ring, wptr);
}

static int ring_submit(YudiGpuRing *ring, const uint32_t *words,
                       uint32_t word_count, unsigned fenced, uint32_t *fence)
{
    volatile uint32_t *ring_words;
    uint32_t dwords, mask, rptr, used, end, next_fence = 0;
    uint32_t i, extra;

    if (fence) *fence = 0;
    if (!ring || !words || !fence || word_count == 0)
        return YUDI_GPU_RING_INVALID;
    if (!ring->programmed || ring->poisoned || ring->timeout_latched ||
        !ring->regs)
        return YUDI_GPU_RING_STATE;
    /* The ring stores into BO backing; a released/reallocated BO would be a
     * NULL or aliased write.  Refuse before touching any word. */
    if (!ring_backing_usable(ring)) {
        ring->poisoned = 1;
        return YUDI_GPU_RING_STATE;
    }
    if (yudi_gpu_ring_read_rptr(ring, &rptr) != YUDI_GPU_RING_OK)
        return YUDI_GPU_RING_IO;

    dwords = ring->config.ring_bytes / 4u;
    mask = dwords - 1u;
    used = (ring->next - rptr) & mask;
    extra = fenced ? YUDI_GPU_RING_FENCE_WORDS : 0u;
    if (word_count > dwords ||
        word_count + extra + YUDI_GPU_RING_SLACK_WORDS > dwords - used)
        return YUDI_GPU_RING_CAPACITY;

    ring_words = (volatile uint32_t *)ring->ring_bo->allocation.cpu;
    for (i = 0; i < word_count; ++i)
        ring_words[(ring->next + i) & mask] = words[i];
    end = (ring->next + word_count) & mask;

    if (fenced) {
        uint32_t event;
        next_fence = ring->last_fence + 1u;
        if (next_fence == 0) next_fence = 1u;
        event = ring->config.fence_event |
                (UINT32_C(1) << ring->config.fence_enable_bit) |
                (UINT32_C(1) << ring->config.fence_irq_bit);
        {
            const uint64_t address =
                ring->fence_bo->iova + ring->config.fence_word_offset;
            uint32_t packet[YUDI_GPU_RING_FENCE_WORDS];
            packet[0] = yudi_gpu_pm4_type7(ring->config.fence_opcode, 4);
            packet[1] = event;
            packet[2] = (uint32_t)address;
            packet[3] = (uint32_t)(address >> 32);
            packet[4] = next_fence;
            for (i = 0; i < YUDI_GPU_RING_FENCE_WORDS; ++i)
                ring_words[(end + i) & mask] = packet[i];
            end = (end + YUDI_GPU_RING_FENCE_WORDS) & mask;
        }
    }

    if (yudi_gpu_bo_cache_sync(ring->ring_bo, 0,
                               ring->ring_bo->allocation.bytes,
                               YUDI_GPU_CACHE_CLEAN) != YUDI_GPU_BO_OK) {
        ring->poisoned = 1;
        return YUDI_GPU_RING_IO;
    }
    /* Ring words are now observable by the device even if WPTR publication
     * fails, so both the command stream and fence/shadow page stay retained. */
    ring_retain_bo(ring->ring_bo);
    ring_retain_bo(ring->fence_bo);
    if (ring_write_wptr_raw(ring, end) != YUDI_GPU_RING_OK)
        return YUDI_GPU_RING_IO;

    ring->next = end;
    ring->inflight = 1;
    if (fenced) ring->last_fence = next_fence;
    ++ring->submissions;
    *fence = next_fence;
    return YUDI_GPU_RING_OK;
}

int yudi_gpu_ring_submit_words(YudiGpuRing *ring, const uint32_t *words,
                               uint32_t word_count, uint32_t *fence)
{
    return ring_submit(ring, words, word_count, 1, fence);
}

int yudi_gpu_ring_submit_words_unfenced(YudiGpuRing *ring,
                                        const uint32_t *words,
                                        uint32_t word_count, uint32_t *fence)
{
    return ring_submit(ring, words, word_count, 0, fence);
}

int yudi_gpu_ring_submit_ib(YudiGpuRing *ring, uint64_t ib_iova,
                            uint32_t ib_dwords, uint32_t *fence)
{
    uint32_t words[4];

    if (!ring || !fence) return YUDI_GPU_RING_INVALID;
    if (ib_iova == 0 || (ib_iova & 3u) || ib_iova >= (UINT64_C(1) << 48) ||
        ib_dwords == 0 || ib_dwords > 0xfffffu)
        return YUDI_GPU_RING_INVALID;
    words[0] = yudi_gpu_pm4_type7(ring->config.indirect_opcode, 3);
    words[1] = (uint32_t)ib_iova;
    words[2] = (uint32_t)(ib_iova >> 32);
    words[3] = ib_dwords;
    return yudi_gpu_ring_submit_words(ring, words, 4, fence);
}

int yudi_gpu_ring_idle(YudiGpuRing *ring, const YudiFenceClock *clock,
                       uint32_t timeout_us)
{
    uint64_t start;

    if (!ring) return YUDI_GPU_RING_INVALID;
    if (!ring->programmed || ring->poisoned) return YUDI_GPU_RING_STATE;
    /* RPTR == next is only evidence of where the CP has consumed when the
     * observation itself is trustworthy.  A shadow dword read through an
     * unproven invalidate could be a stale cache line, so clearing the latch
     * would fabricate drain; refuse instead and keep every retention mark. */
    if (ring->consumption_proof == YUDI_GPU_RING_PROOF_NONE) {
        ++ring->idle_blocked;
        return YUDI_GPU_RING_BLOCKED;
    }
    if (!clock || !clock->now_us) return YUDI_GPU_RING_INVALID;
    if (!ring_backing_usable(ring)) {
        ring->poisoned = 1;
        return YUDI_GPU_RING_STATE;
    }
    start = clock->now_us(clock->cookie);

    for (unsigned spin = 0; spin < YUDI_GPU_RING_SPIN_LIMIT; ++spin) {
        uint32_t rptr = 0;
        int status = yudi_gpu_ring_read_rptr(ring, &rptr);
        if (status != YUDI_GPU_RING_OK) return status;
        if (rptr == ring->next) {
            ring->inflight = 0;
            ring->timeout_latched = 0;
            return YUDI_GPU_RING_OK;
        }
        if (clock->now_us(clock->cookie) - start >= timeout_us) {
            ring->timeout_latched = 1;
            ring->inflight = 1;
            return YUDI_GPU_RING_TIMEOUT;
        }
    }
    ring->timeout_latched = 1;
    ring->inflight = 1;
    return YUDI_GPU_RING_TIMEOUT;
}

int yudi_gpu_ring_note_timeout(YudiGpuRing *ring)
{
    if (!ring || !ring->programmed || ring->poisoned)
        return YUDI_GPU_RING_STATE;
    ring->timeout_latched = 1;
    ring->inflight = 1;
    ring_retain_bo(ring->ring_bo);
    ring_retain_bo(ring->fence_bo);
    return YUDI_GPU_RING_OK;
}

int yudi_gpu_ring_note_fault(YudiGpuRing *ring, uint32_t fault_status)
{
    if (!ring || !ring->programmed) return YUDI_GPU_RING_STATE;
    if (ring->fault_count == 0) ring->fault_status = fault_status;
    if (ring->fault_count != UINT32_MAX) ++ring->fault_count;
    ring->poisoned = 1;
    ring->inflight = 1;
    ring->timeout_latched = 1;
    if (ring->ring_bo) ring_retain_bo(ring->ring_bo);
    if (ring->fence_bo) ring_retain_bo(ring->fence_bo);
    return YUDI_GPU_RING_OK;
}

int yudi_gpu_ring_bind_invalidate(YudiGpuRing *ring, uint32_t evidence_id)
{
    if (!ring) return YUDI_GPU_RING_INVALID;
    if (ring_slot_find(ring) < 0 || ring->magic != YUDI_GPU_RING_MAGIC)
        return YUDI_GPU_RING_STATE;
    if (!ring->programmed) return YUDI_GPU_RING_STATE;
    if (evidence_id == 0) return YUDI_GPU_RING_INVALID;
    /* A register read pointer needs no cache maintenance, so there is nothing
     * to bind; the existing proof already covers idle(). */
    if (ring->uses_register_rptr) return YUDI_GPU_RING_STATE;
    if (ring->consumption_proof == YUDI_GPU_RING_PROOF_DEVICE_INVALIDATE) {
        if (ring->invalidate_evidence == evidence_id) return YUDI_GPU_RING_OK;
        return YUDI_GPU_RING_STATE;
    }
    ring->consumption_proof = YUDI_GPU_RING_PROOF_DEVICE_INVALIDATE;
    ring->invalidate_evidence = evidence_id;
    return YUDI_GPU_RING_OK;
}

uint32_t yudi_gpu_ring_generation(const YudiGpuRing *ring)
{
    if (!ring || ring->magic != YUDI_GPU_RING_MAGIC) return 0;
    return ring->generation;
}

int yudi_gpu_ring_live(const YudiGpuRing *ring)
{
    int slot;

    if (!ring) return 0;
    slot = ring_slot_find(ring);
    if (slot < 0) return 0;
    /* Ownership, not just self-description: the object must carry exactly the
     * generation this module issued for that address. */
    return ring->magic == YUDI_GPU_RING_MAGIC && ring->generation != 0 &&
           ring->generation == ring_live[slot].generation;
}

int yudi_gpu_ring_retire(YudiGpuRing *ring, uint32_t generation)
{
    int slot;

    if (!ring) return YUDI_GPU_RING_INVALID;
    slot = ring_slot_find(ring);
    if (slot < 0) return YUDI_GPU_RING_STATE;
    /* The generation is compared against the value this module issued, so a
     * wiped object can still be retired by the owner that observed it, while a
     * guessed or stale generation cannot.  A live object must additionally
     * still carry the matching magic: its bytes were not tampered with. */
    if (generation == 0 || ring_live[slot].generation != generation)
        return YUDI_GPU_RING_STATE;
    if (ring->magic == YUDI_GPU_RING_MAGIC) {
        if (ring->generation != generation) return YUDI_GPU_RING_STATE;
    } else if (ring->generation != 0) {
        return YUDI_GPU_RING_STATE;
    }
    /* The reset owner asserts quiescence; this performs no MMIO and no backend
     * call, and leaves the BO dma_active marks to their own quiesce proof. */
    zero_bytes(ring, sizeof(*ring));
    ring_live[slot].ring = 0;
    ring_live[slot].generation = 0;
    return YUDI_GPU_RING_OK;
}

int yudi_gpu_ring_irq_wait(YudiGpuRing *ring, uint32_t irq_mask,
                           uint32_t timeout_us, uint32_t *status)
{
    int rc;
    uint32_t value = 0;

    if (status) *status = 0;
    if (!ring || !ring->regs || !ring->regs->irq_wait)
        return YUDI_GPU_RING_INVALID;
    rc = ring->regs->irq_wait(ring->regs->cookie, irq_mask, timeout_us, &value);
    if (status) *status = value;
    if (rc == 0) return YUDI_GPU_RING_OK;
    return rc > 0 ? YUDI_GPU_RING_TIMEOUT : YUDI_GPU_RING_IO;
}
