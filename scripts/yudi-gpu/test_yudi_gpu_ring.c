/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <stdio.h>

#include "test_yudi_gpu_fake.h"
#include "yudi_gpu_ring.h"

static int failures;

#define CHECK(condition) do { \
    if (!(condition)) { \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        ++failures; \
    } \
} while (0)

static FakeMem mem;
static FakeRegs regs;

static void default_config(YudiGpuRingConfig *config)
{
    memset(config, 0, sizeof(*config));
    config->rb_base = 0x800;
    config->rb_cntl = 0x802;
    config->rb_rptr_addr = 0x804;
    config->rb_rptr = 0x806;
    config->rb_wptr = 0x807;
    config->rb_scratch = 0;
    config->ring_bytes = 8192;
    config->block_bytes = 32;
    config->fence_word_offset = 4;
    config->indirect_opcode = 0x3f;
    config->fence_opcode = 0x46;
    config->fence_event = 0x31;
    config->fence_enable_bit = 27;
    config->fence_irq_bit = 31;
}

/* A test scenario recycle is a reset-owner teardown: the CP is assumed idle
 * and the ring is retired before the object is reused at the same address.
 * Nothing else clears the live-table slot, so this also proves that a plain
 * memset() cannot restart a lifecycle. */
static void ring_recycle(YudiGpuRing *ring)
{
    uint32_t generation = yudi_gpu_ring_generation(ring);

    if (generation)
        CHECK(yudi_gpu_ring_retire(ring, generation) == YUDI_GPU_RING_OK);
    memset(ring, 0, sizeof(*ring));
}

static int setup(YudiGpuBo *ring_bo, YudiGpuBo *fence_bo, YudiGpuRing *ring,
                 YudiGpuRingConfig *config, uint32_t rb_rptr)
{
    const YudiGpuMemOps *ops = fake_mem_init(&mem);
    const YudiGpuRegOps *rops = fake_regs_init(&regs);

    default_config(config);
    config->rb_rptr = rb_rptr;
    /* Test setup starts a fresh object/scenario; it is not fault recovery. */
    ring_recycle(ring);
    CHECK(yudi_gpu_ring_init(ring) == YUDI_GPU_RING_OK);
    /* A fresh BO object is required before its first alloc: alloc refuses to
     * zero a live lease, so a recycled stack slot must be cleared explicitly. */
    memset(ring_bo, 0, sizeof(*ring_bo));
    memset(fence_bo, 0, sizeof(*fence_bo));
    if (yudi_gpu_bo_alloc(ring_bo, ops, 8192, 8192,
                          YUDI_GPU_BO_READ | YUDI_GPU_BO_WRITE) !=
        YUDI_GPU_BO_OK)
        return -1;
    if (yudi_gpu_bo_map(ring_bo, 0x10000000u) != YUDI_GPU_BO_OK)
        return -1;
    if (yudi_gpu_bo_alloc(fence_bo, ops, 4096, 0,
                          YUDI_GPU_BO_READ | YUDI_GPU_BO_WRITE) !=
        YUDI_GPU_BO_OK)
        return -1;
    if (yudi_gpu_bo_map(fence_bo, 0x20000000u) != YUDI_GPU_BO_OK)
        return -1;
    return yudi_gpu_ring_program(ring, rops, ring_bo, fence_bo, config);
}

static void test_program_and_submit(void)
{
    YudiGpuBo ring_bo = {0}, fence_bo = {0};
    YudiGpuRing ring = {0};
    YudiGpuRingConfig config;
    YudiFence fence;
    FakeClock clock;
    uint32_t fence_value = 0, observed = 0;

    CHECK(setup(&ring_bo, &fence_bo, &ring, &config, 0x806) == YUDI_GPU_RING_OK);
    CHECK(ring.programmed && !ring.poisoned && ring.uses_register_rptr);
    CHECK(regs.words[0x800] == 0x10000000u);
    CHECK(regs.words[0x801] == 0);
    CHECK(regs.words[0x802] == 0x20au);
    CHECK(regs.words[0x804] == 0x20000000u);
    CHECK(regs.words[0x805] == 0);
    CHECK(regs.words[0x807] == 0);
    CHECK(regs.words[0x885] == 0); /* rb_scratch disabled: no unverified write */
    CHECK(*fake_bo_word(&fence_bo, 0) == 0);
    CHECK(mem.cache_clean == 1);
    CHECK(regs.words[0x806] == 0);

    CHECK(yudi_gpu_ring_submit_ib(&ring, 0x30000000u, 16, &fence_value) ==
          YUDI_GPU_RING_OK);
    CHECK(fence_value == 1 && ring.last_fence == 1);
    CHECK(ring.submissions == 1);
    CHECK(regs.words[0x807] == 9);
    CHECK(*fake_bo_word(&ring_bo, 0) == yudi_gpu_pm4_type7(0x3f, 3));
    CHECK(*fake_bo_word(&ring_bo, 4) == 0x30000000u);
    CHECK(*fake_bo_word(&ring_bo, 8) == 0);
    CHECK(*fake_bo_word(&ring_bo, 12) == 16);
    CHECK(*fake_bo_word(&ring_bo, 16) == yudi_gpu_pm4_type7(0x46, 4));
    CHECK(*fake_bo_word(&ring_bo, 20) ==
          (0x31u | (UINT32_C(1) << 27) | (UINT32_C(1) << 31)));
    CHECK(*fake_bo_word(&ring_bo, 24) == 0x20000004u);
    CHECK(*fake_bo_word(&ring_bo, 28) == 0);
    CHECK(*fake_bo_word(&ring_bo, 32) == 1);

    CHECK(yudi_fence_init(&fence, &fence_bo, 4) == YUDI_GPU_BO_OK);
    CHECK(yudi_fence_arm(&fence, fence_value) == YUDI_GPU_BO_OK);
    *fake_bo_word(&fence_bo, 4) = fence_value;
    fake_clock_init(&clock, 1);
    CHECK(yudi_fence_wait(&fence, &clock.ops, 100, &observed) ==
          YUDI_FENCE_COMPLETE);

    CHECK(yudi_gpu_ring_submit_ib(&ring, 0x30001000u, 8, &fence_value) ==
          YUDI_GPU_RING_OK);
    CHECK(fence_value == 2);
    CHECK(regs.words[0x807] == 18);
    CHECK(*fake_bo_word(&ring_bo, 36) == yudi_gpu_pm4_type7(0x3f, 3));
    CHECK(*fake_bo_word(&ring_bo, 52) == yudi_gpu_pm4_type7(0x46, 4));
    CHECK(*fake_bo_word(&ring_bo, 68) == 2);
    ring_recycle(&ring);
}

static void test_wrap_and_capacity(void)
{
    YudiGpuBo ring_bo = {0}, fence_bo = {0};
    YudiGpuRing ring = {0};
    YudiGpuRingConfig config;
    uint32_t fence_value = 0;
    uint32_t words[3000];

    CHECK(setup(&ring_bo, &fence_bo, &ring, &config, 0x806) == YUDI_GPU_RING_OK);
    regs.words[0x806] = 2040;
    ring.next = 2044;
    CHECK(yudi_gpu_ring_submit_ib(&ring, 0x30002000u, 4, &fence_value) ==
          YUDI_GPU_RING_OK);
    CHECK(fence_value == 1);
    CHECK(regs.words[0x807] == 5);
    CHECK(*fake_bo_word(&ring_bo, 2044u * 4u) ==
          yudi_gpu_pm4_type7(0x3f, 3));
    CHECK(*fake_bo_word(&ring_bo, 2045u * 4u) == 0x30002000u);
    CHECK(*fake_bo_word(&ring_bo, 2047u * 4u) == 4);
    CHECK(*fake_bo_word(&ring_bo, 0) == yudi_gpu_pm4_type7(0x46, 4));
    CHECK(*fake_bo_word(&ring_bo, 8) == 0x20000004u);
    CHECK(*fake_bo_word(&ring_bo, 16) == 1);

    CHECK(setup(&ring_bo, &fence_bo, &ring, &config, 0x806) == YUDI_GPU_RING_OK);
    for (unsigned i = 0; i < 3000; ++i) words[i] = i;
    CHECK(yudi_gpu_ring_submit_words(&ring, words, 3000, &fence_value) ==
          YUDI_GPU_RING_CAPACITY);
    CHECK(!ring.poisoned);
    CHECK(regs.words[0x807] == 0);
    ring_recycle(&ring);
}

static void test_rptr_sources_and_errors(void)
{
    YudiGpuBo ring_bo = {0}, fence_bo = {0};
    YudiGpuRing ring = {0};
    YudiGpuRingConfig config;
    uint32_t rptr = 0, fence_value = 0;

    CHECK(setup(&ring_bo, &fence_bo, &ring, &config, 0x806) == YUDI_GPU_RING_OK);
    regs.words[0x806] = 7;
    CHECK(yudi_gpu_ring_read_rptr(&ring, &rptr) == YUDI_GPU_RING_OK);
    CHECK(rptr == 7 && ring.rptr_shadow == 7);
    regs.words[0x806] = 2048;
    CHECK(yudi_gpu_ring_read_rptr(&ring, &rptr) == YUDI_GPU_RING_IO);
    CHECK(ring.poisoned);

    CHECK(setup(&ring_bo, &fence_bo, &ring, &config, 0) == YUDI_GPU_RING_OK);
    CHECK(!ring.uses_register_rptr);
    CHECK(yudi_gpu_ring_read_rptr(&ring, &rptr) == YUDI_GPU_RING_OK);
    CHECK(rptr == 0);
    *fake_bo_word(&fence_bo, 0) = 7;
    CHECK(yudi_gpu_ring_read_rptr(&ring, &rptr) == YUDI_GPU_RING_OK);
    CHECK(rptr == 7);
    CHECK(mem.cache_invalidate >= 2);

    CHECK(yudi_gpu_ring_write_wptr(&ring, 2048) == YUDI_GPU_RING_INVALID);
    regs.fail_write_at = regs.writes + 1;
    CHECK(yudi_gpu_ring_write_wptr(&ring, 8) == YUDI_GPU_RING_IO);
    CHECK(ring.poisoned);
    regs.fail_write_at = 0;
    CHECK(yudi_gpu_ring_submit_ib(&ring, 0x30000000u, 4, &fence_value) ==
          YUDI_GPU_RING_STATE);
    ring_recycle(&ring);
}

static void test_idle_and_irq(void)
{
    YudiGpuBo ring_bo = {0}, fence_bo = {0};
    YudiGpuRing ring = {0};
    YudiGpuRingConfig config;
    FakeClock clock;
    uint32_t fence_value = 0, status = 0;

    CHECK(setup(&ring_bo, &fence_bo, &ring, &config, 0x806) == YUDI_GPU_RING_OK);
    CHECK(yudi_gpu_ring_submit_ib(&ring, 0x30000000u, 4, &fence_value) ==
          YUDI_GPU_RING_OK);
    fake_clock_init(&clock, 10);
    CHECK(yudi_gpu_ring_idle(&ring, &clock.ops, 25) == YUDI_GPU_RING_TIMEOUT);
    regs.words[0x806] = ring.next;
    fake_clock_init(&clock, 10);
    CHECK(yudi_gpu_ring_idle(&ring, &clock.ops, 25) == YUDI_GPU_RING_OK);

    regs.irq_rc = 0;
    regs.irq_status = 5;
    CHECK(yudi_gpu_ring_irq_wait(&ring, 0x10, 100, &status) ==
          YUDI_GPU_RING_OK);
    CHECK(regs.irq_waits == 1 && status == 5);
    regs.irq_rc = 1;
    CHECK(yudi_gpu_ring_irq_wait(&ring, 0x10, 100, &status) ==
          YUDI_GPU_RING_TIMEOUT);
    regs.irq_rc = -1;
    CHECK(yudi_gpu_ring_irq_wait(&ring, 0x10, 100, &status) ==
          YUDI_GPU_RING_IO);
    CHECK(!ring.poisoned);
    ring_recycle(&ring);
}

static void test_invalid_program(void)
{
    YudiGpuBo ring_bo = {0}, fence_bo = {0};
    YudiGpuRing ring = {0};
    YudiGpuRingConfig config;
    const YudiGpuMemOps *ops = fake_mem_init(&mem);
    const YudiGpuRegOps *rops = fake_regs_init(&regs);

    default_config(&config);
    /* program() accepts a zero-initialized object that never held a lifecycle;
     * an uninitialized local would make the rejection depend on stack garbage.
     * ring_recycle() retires any previous lifecycle at this address. */
    ring_recycle(&ring);
    memset(&ring_bo, 0, sizeof(ring_bo));
    memset(&fence_bo, 0, sizeof(fence_bo));
    CHECK(yudi_gpu_bo_alloc(&ring_bo, ops, 8192, 8192,
                            YUDI_GPU_BO_READ | YUDI_GPU_BO_WRITE) ==
          YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_bo_map(&ring_bo, 0x10000000u) == YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_bo_alloc(&fence_bo, ops, 4096, 0,
                            YUDI_GPU_BO_READ | YUDI_GPU_BO_WRITE) ==
          YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_bo_map(&fence_bo, 0x20000000u) == YUDI_GPU_BO_OK);

    config.fence_word_offset = 2;
    CHECK(yudi_gpu_ring_program(&ring, rops, &ring_bo, &fence_bo, &config) ==
          YUDI_GPU_RING_INVALID);
    default_config(&config);
    config.ring_bytes = 4096;
    CHECK(yudi_gpu_ring_program(&ring, rops, &ring_bo, &fence_bo, &config) ==
          YUDI_GPU_RING_INVALID);
    default_config(&config);
    config.block_bytes = 24;
    CHECK(yudi_gpu_ring_program(&ring, rops, &ring_bo, &fence_bo, &config) ==
          YUDI_GPU_RING_INVALID);
    default_config(&config);
    CHECK(regs.writes == 0);
    CHECK(yudi_gpu_ring_program(&ring, rops, &ring_bo, &fence_bo, &config) ==
          YUDI_GPU_RING_OK);
    CHECK(regs.writes > 0);
    ring_recycle(&ring);
}

static void test_alias_rejection(void)
{
    YudiGpuBo ring_bo = {0}, fence_bo = {0}, alias_bo = {0};
    YudiGpuRing ring = {0}, probe = {0};
    YudiGpuRingConfig config;
    const YudiGpuRegOps *rops;

    CHECK(setup(&ring_bo, &fence_bo, &ring, &config, 0x806) ==
          YUDI_GPU_RING_OK);
    /* Programming retains both BOs until an explicit quiesce owner clears
     * DMA ownership.  The alias classifications therefore run on a separate
     * fresh object that is never registered, leaving the live ring intact. */
    rops = ring.regs;
    ring_recycle(&probe);
    CHECK(yudi_gpu_ring_init(&probe) == YUDI_GPU_RING_OK);
    *fake_bo_word(&ring_bo, 0) = 0xdeadbeefu;

    /* Same BO must be rejected before the fence page is zeroed. */
    CHECK(yudi_gpu_ring_program(&probe, rops, &ring_bo, &ring_bo, &config) ==
          YUDI_GPU_RING_ALIAS);
    CHECK(*fake_bo_word(&ring_bo, 0) == 0xdeadbeefu);

    /* A distinct BO mapped at the ring IOVA aliases the same memory. */
    CHECK(yudi_gpu_bo_alloc(&alias_bo, ring_bo.ops, 4096, 0,
                            YUDI_GPU_BO_READ | YUDI_GPU_BO_WRITE) ==
          YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_bo_map(&alias_bo, ring_bo.iova) == YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_ring_program(&probe, rops, &ring_bo, &alias_bo, &config) ==
          YUDI_GPU_RING_ALIAS);
    CHECK(*fake_bo_word(&ring_bo, 0) == 0xdeadbeefu);
    CHECK(yudi_gpu_bo_unmap(&alias_bo) == YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_bo_release(&alias_bo) == YUDI_GPU_BO_OK);

    /* A partially overlapping fence range is also an alias. */
    memset(&alias_bo, 0, sizeof(alias_bo));
    CHECK(yudi_gpu_bo_alloc(&alias_bo, ring_bo.ops, 4096, 0,
                            YUDI_GPU_BO_READ | YUDI_GPU_BO_WRITE) ==
          YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_bo_map(&alias_bo, ring_bo.iova + 0x1000u) ==
          YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_ring_program(&probe, rops, &ring_bo, &alias_bo, &config) ==
          YUDI_GPU_RING_ALIAS);
    CHECK(*fake_bo_word(&ring_bo, 0) == 0xdeadbeefu);
    CHECK(yudi_gpu_bo_unmap(&alias_bo) == YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_bo_release(&alias_bo) == YUDI_GPU_BO_OK);
    ring_recycle(&probe);
    ring_recycle(&ring);
}

static void test_pm4_vectors(void)
{
    CHECK(yudi_gpu_pm4_type7(0x26, 0) == 0x70268000u);
    CHECK(yudi_gpu_pm4_type7(0x10, 1) == 0x70100001u);
    CHECK(yudi_gpu_pm4_type7(0x3d, 3) == 0x703d8003u);
    CHECK(yudi_gpu_pm4_type7(0x17, 1) == 0x70970001u);
    CHECK(yudi_gpu_pm4_type7(0x48, 7) == 0x70c80007u);
}

static void test_unfenced_submit(void)
{
    YudiGpuBo ring_bo = {0}, fence_bo = {0};
    YudiGpuRing ring = {0};
    YudiGpuRingConfig config;
    FakeClock clock;
    uint32_t fence_value = 0xff;
    const uint32_t words[] = { 0x70100001u, 0xdeadbeefu };

    CHECK(setup(&ring_bo, &fence_bo, &ring, &config, 0x806) ==
          YUDI_GPU_RING_OK);
    CHECK(yudi_gpu_ring_submit_words_unfenced(&ring, words, 2,
                                              &fence_value) ==
          YUDI_GPU_RING_OK);
    CHECK(fence_value == 0 && ring.last_fence == 0);
    CHECK(ring.submissions == 1 && ring.next == 2);
    CHECK(regs.words[0x807] == 2);
    CHECK(*fake_bo_word(&ring_bo, 0) == 0x70100001u);
    CHECK(*fake_bo_word(&ring_bo, 4) == 0xdeadbeefu);
    CHECK(*fake_bo_word(&ring_bo, 8) == 0);
    regs.words[0x806] = 2;
    fake_clock_init(&clock, 1);
    CHECK(yudi_gpu_ring_idle(&ring, &clock.ops, 100) == YUDI_GPU_RING_OK);
    ring_recycle(&ring);
}

static void test_known_ib_chain(void)
{
    YudiGpuBo ring_bo = {0}, fence_bo = {0}, ib_bo = {0};
    YudiGpuRing ring = {0};
    YudiGpuRingConfig config;
    YudiFence fence;
    YudiGpuBoQuiesce proof;
    FakeClock clock;
    uint32_t seq = 0, observed = 0;
    const uint32_t known[] = { 0x70100001u, 0xdeadbeefu };

    /* A known, self-contained IB.  This is the submission shape only: it is
     * not a rendered image and proves no firmware or GPU execution. */
    CHECK(setup(&ring_bo, &fence_bo, &ring, &config, 0x806) ==
          YUDI_GPU_RING_OK);
    CHECK(yudi_gpu_bo_alloc(&ib_bo, ring.ring_bo->ops, 4096, 0,
                            YUDI_GPU_BO_READ | YUDI_GPU_BO_WRITE) ==
          YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_bo_map(&ib_bo, 0x30000000u) == YUDI_GPU_BO_OK);
    memcpy(ib_bo.allocation.cpu, known, sizeof(known));
    CHECK(yudi_gpu_bo_cache_sync(&ib_bo, 0, sizeof(known),
                                 YUDI_GPU_CACHE_CLEAN) == YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_bo_set_dma_active(&ib_bo, 1) == YUDI_GPU_BO_OK);

    CHECK(yudi_gpu_ring_submit_ib(&ring, ib_bo.iova, 2, &seq) ==
          YUDI_GPU_RING_OK);
    CHECK(seq == 1);
    CHECK(*fake_bo_word(&ring_bo, 0) == yudi_gpu_pm4_type7(0x3f, 3));
    CHECK(*fake_bo_word(&ring_bo, 4) == 0x30000000u);
    CHECK(*fake_bo_word(&ring_bo, 12) == 2);
    CHECK(*fake_bo_word(&ring_bo, 16) == yudi_gpu_pm4_type7(0x46, 4));

    CHECK(yudi_fence_init(&fence, &fence_bo, 4) == YUDI_GPU_BO_OK);
    CHECK(yudi_fence_arm(&fence, seq) == YUDI_GPU_BO_OK);
    /* The device writes the timestamp; the fake does it on its behalf. */
    *fake_bo_word(&fence_bo, 4) = seq;
    fake_clock_init(&clock, 1);
    CHECK(yudi_fence_wait(&fence, &clock.ops, 100, &observed) ==
          YUDI_FENCE_COMPLETE);
    CHECK(observed == seq);

    /* The ring only receives the IB IOVA, so the caller owns IB BO retention
     * explicitly.  Fence completion alone does not clear it. */
    CHECK(ib_bo.dma_active);
    CHECK(yudi_gpu_bo_release(&ib_bo) == YUDI_GPU_BO_STATE);

    regs.words[0x806] = ring.next;
    fake_clock_init(&clock, 1);
    CHECK(yudi_gpu_ring_idle(&ring, &clock.ops, 100) == YUDI_GPU_RING_OK);
    /* Only a reset-owner quiesce proof may clear device-DMA ownership. */
    CHECK(yudi_gpu_bo_set_dma_active(&ib_bo, 0) == YUDI_GPU_BO_STATE);
    memset(&proof, 0, sizeof(proof));
    proof.owner_kind = YUDI_GPU_BO_QUIESCE_RESET_OWNER;
    proof.evidence_id = 0x33;
    proof.lease_tag = ib_bo.lease_tag;
    CHECK(yudi_gpu_bo_clear_dma_active(&ib_bo, &proof) == YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_bo_unmap(&ib_bo) == YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_bo_release(&ib_bo) == YUDI_GPU_BO_OK);
    ring_recycle(&ring);
}

static void test_failure_retention_and_duplicate_submit(void)
{
    YudiGpuBo ring_bo = {0}, fence_bo = {0};
    YudiGpuRing ring = {0};
    YudiGpuRingConfig config;
    uint32_t seq = 0, rptr = 0;
    uint32_t words[2] = { 0x70100001u, 0xdeadbeefu };
    unsigned writes_after_failure;

    CHECK(setup(&ring_bo, &fence_bo, &ring, &config, 0x806) ==
          YUDI_GPU_RING_OK);
    CHECK(yudi_gpu_bo_set_dma_active(&ring_bo, 1) == YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_bo_set_dma_active(&fence_bo, 1) == YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_bo_unmap(&ring_bo) == YUDI_GPU_BO_STATE);
    CHECK(yudi_gpu_bo_release(&ring_bo) == YUDI_GPU_BO_STATE);
    CHECK(yudi_gpu_bo_release(&fence_bo) == YUDI_GPU_BO_STATE);
    CHECK(mem.free_calls == 0 && mem.unmap_calls == 0);

    /* First submission advances WPTR and marks the stream active. */
    CHECK(yudi_gpu_ring_submit_words(&ring, words, 2, &seq) ==
          YUDI_GPU_RING_OK);
    CHECK(seq == 1 && ring.submissions == 1 && ring.next == 7);
    CHECK(regs.words[0x807] == 7);

    /* A WPTR I/O failure is sticky: no duplicate packet may be appended and
     * no second WPTR write may be attempted after the failure. */
    CHECK(setup(&ring_bo, &fence_bo, &ring, &config, 0x806) ==
          YUDI_GPU_RING_OK);
    regs.fail_write_at = regs.writes + 1;
    CHECK(yudi_gpu_ring_submit_words(&ring, words, 2, &seq) ==
          YUDI_GPU_RING_IO);
    CHECK(ring.poisoned && seq == 0 && ring.submissions == 0);
    writes_after_failure = regs.writes;
    CHECK(yudi_gpu_ring_submit_words(&ring, words, 2, &seq) ==
          YUDI_GPU_RING_STATE);
    CHECK(yudi_gpu_ring_submit_ib(&ring, 0x30000000u, 4, &seq) ==
          YUDI_GPU_RING_STATE);
    CHECK(yudi_gpu_ring_write_wptr(&ring, ring.next) ==
          YUDI_GPU_RING_STATE);
    CHECK(regs.writes == writes_after_failure);

    /* Reprogramming the same poisoned instance cannot erase the retained
     * diagnostics or silently issue another RPTR/WPTR initialization. */
    CHECK(yudi_gpu_ring_program(&ring, &regs.ops, &ring_bo, &fence_bo,
                                 &config) == YUDI_GPU_RING_STATE);
    CHECK(ring.poisoned && ring.programmed);
    CHECK(ring_bo.mapped && fence_bo.mapped);
    CHECK(yudi_gpu_bo_unmap(&ring_bo) == YUDI_GPU_BO_STATE);
    CHECK(yudi_gpu_bo_release(&ring_bo) == YUDI_GPU_BO_STATE);
    CHECK(yudi_gpu_bo_release(&fence_bo) == YUDI_GPU_BO_STATE);
    CHECK(mem.free_calls == 0);

    /* Invalid RPTR is also sticky and leaves the last WPTR untouched. */
    CHECK(setup(&ring_bo, &fence_bo, &ring, &config, 0x806) ==
          YUDI_GPU_RING_OK);
    CHECK(yudi_gpu_ring_submit_words(&ring, words, 2, &seq) ==
          YUDI_GPU_RING_OK);
    regs.words[0x806] = 2048;
    writes_after_failure = regs.writes;
    CHECK(yudi_gpu_ring_read_rptr(&ring, &rptr) == YUDI_GPU_RING_IO);
    CHECK(ring.poisoned);
    CHECK(yudi_gpu_ring_submit_words(&ring, words, 2, &seq) ==
          YUDI_GPU_RING_STATE);
    CHECK(yudi_gpu_ring_program(&ring, &regs.ops, &ring_bo, &fence_bo,
                                 &config) == YUDI_GPU_RING_STATE);
    CHECK(regs.writes == writes_after_failure);
    CHECK(regs.words[0x807] == 7);
    CHECK(ring.rptr_shadow == 0);
    ring_recycle(&ring);
}

static void test_idle_timeout_latches_inflight(void)
{
    YudiGpuBo ring_bo = {0}, fence_bo = {0};
    YudiGpuRing ring = {0};
    YudiGpuRingConfig config;
    FakeClock clock;
    uint32_t seq = 0;
    unsigned writes;

    CHECK(setup(&ring_bo, &fence_bo, &ring, &config, 0x806) ==
          YUDI_GPU_RING_OK);
    CHECK(yudi_gpu_ring_submit_ib(&ring, 0x30000000u, 4, &seq) ==
          YUDI_GPU_RING_OK);
    fake_clock_init(&clock, 10);
    CHECK(yudi_gpu_ring_idle(&ring, &clock.ops, 25) ==
          YUDI_GPU_RING_TIMEOUT);
    CHECK(!ring.poisoned && ring.inflight);
    CHECK(yudi_gpu_bo_release(&ring_bo) == YUDI_GPU_BO_STATE);
    CHECK(yudi_gpu_bo_release(&fence_bo) == YUDI_GPU_BO_STATE);

    /* Timeout must not permit a second submission while consumption is
     * unknown, nor clear/reprogram WPTR. */
    writes = regs.writes;
    CHECK(yudi_gpu_ring_submit_ib(&ring, 0x30001000u, 4, &seq) ==
          YUDI_GPU_RING_STATE);
    CHECK(yudi_gpu_ring_program(&ring, &regs.ops, &ring_bo, &fence_bo,
                                 &config) == YUDI_GPU_RING_STATE);
    CHECK(regs.writes == writes);

    /* RPTR reaching WPTR proves consumption and clears inflight only at the
     * ring layer.  BO DMA-active ownership still requires explicit quiesce. */
    regs.words[0x806] = ring.next;
    fake_clock_init(&clock, 1);
    CHECK(yudi_gpu_ring_idle(&ring, &clock.ops, 100) == YUDI_GPU_RING_OK);
    CHECK(!ring.inflight);
    ring_recycle(&ring);
}

static void test_fence_timeout_latches_ring(void)
{
    YudiGpuBo ring_bo = {0}, fence_bo = {0};
    YudiGpuRing ring = {0};
    YudiGpuRingConfig config;
    YudiFence fence;
    FakeClock clock;
    uint32_t seq = 0, observed = 0;
    unsigned writes;

    CHECK(setup(&ring_bo, &fence_bo, &ring, &config, 0x806) ==
          YUDI_GPU_RING_OK);
    CHECK(yudi_gpu_ring_submit_ib(&ring, 0x30000000u, 4, &seq) ==
          YUDI_GPU_RING_OK);
    CHECK(yudi_fence_init(&fence, &fence_bo, 4) == YUDI_GPU_BO_OK);
    CHECK(yudi_fence_arm(&fence, seq) == YUDI_GPU_BO_OK);
    fake_clock_init(&clock, 10);
    CHECK(yudi_fence_wait(&fence, &clock.ops, 25, &observed) ==
          YUDI_FENCE_TIMEOUT);

    /* Fence has no ring back-pointer; the probe must forward completion
     * timeout before attempting any retry. */
    CHECK(yudi_gpu_ring_note_timeout(&ring) == YUDI_GPU_RING_OK);
    CHECK(ring.timeout_latched && ring.inflight && !ring.poisoned);
    writes = regs.writes;
    CHECK(yudi_gpu_ring_submit_ib(&ring, 0x30001000u, 4, &seq) ==
          YUDI_GPU_RING_STATE);
    CHECK(yudi_gpu_ring_program(&ring, &regs.ops, &ring_bo, &fence_bo,
                                 &config) == YUDI_GPU_RING_STATE);
    CHECK(regs.writes == writes);
    CHECK(yudi_gpu_bo_release(&ring_bo) == YUDI_GPU_BO_STATE);
    CHECK(yudi_gpu_bo_release(&fence_bo) == YUDI_GPU_BO_STATE);

    regs.words[0x806] = ring.next;
    fake_clock_init(&clock, 1);
    CHECK(yudi_gpu_ring_idle(&ring, &clock.ops, 100) == YUDI_GPU_RING_OK);
    CHECK(!ring.timeout_latched && !ring.inflight);
    ring_recycle(&ring);
}

static void test_smmu_fault_latches_retention(void)
{
    YudiGpuBo ring_bo = {0}, fence_bo = {0};
    YudiGpuRing ring = {0};
    YudiGpuRingConfig config;
    uint32_t seq = 0;
    unsigned writes;

    CHECK(setup(&ring_bo, &fence_bo, &ring, &config, 0x806) ==
          YUDI_GPU_RING_OK);
    CHECK(yudi_gpu_ring_submit_ib(&ring, 0x30000000u, 4, &seq) ==
          YUDI_GPU_RING_OK);
    writes = regs.writes;

    /* Platform SMMU fault evidence is reported without performing any MMIO
     * write, unmap or page-table teardown. */
    CHECK(yudi_gpu_ring_note_fault(&ring, 0xdeadbeefu) ==
          YUDI_GPU_RING_OK);
    CHECK(ring.poisoned && ring.inflight && ring.timeout_latched);
    CHECK(ring.fault_status == 0xdeadbeefu && ring.fault_count == 1);
    CHECK(ring_bo.dma_active && fence_bo.dma_active);

    CHECK(yudi_gpu_ring_note_fault(&ring, 0x12345678u) ==
          YUDI_GPU_RING_OK);
    CHECK(ring.fault_status == 0xdeadbeefu && ring.fault_count == 2);
    CHECK(yudi_gpu_ring_submit_ib(&ring, 0x30001000u, 4, &seq) ==
          YUDI_GPU_RING_STATE);
    CHECK(yudi_gpu_ring_idle(&ring, 0, 0) == YUDI_GPU_RING_STATE);
    CHECK(yudi_gpu_ring_program(&ring, &regs.ops, &ring_bo, &fence_bo,
                                 &config) == YUDI_GPU_RING_STATE);
    CHECK(regs.writes == writes);
    CHECK(yudi_gpu_bo_unmap(&ring_bo) == YUDI_GPU_BO_STATE);
    CHECK(yudi_gpu_bo_release(&ring_bo) == YUDI_GPU_BO_STATE);
    CHECK(yudi_gpu_bo_release(&fence_bo) == YUDI_GPU_BO_STATE);
    CHECK(mem.unmap_calls == 0 && mem.free_calls == 0);
    ring_recycle(&ring);
}

static void test_reinit_and_active_bo_cannot_bypass_retention(void)
{
    YudiGpuBo ring_bo = {0}, fence_bo = {0};
    YudiGpuRing ring = {0}, replacement = {0};
    YudiGpuRingConfig config;
    uint32_t seq = 0;
    unsigned writes;

    /* Faulted instance: init and replacement-ring programming are blocked. */
    CHECK(setup(&ring_bo, &fence_bo, &ring, &config, 0x806) ==
          YUDI_GPU_RING_OK);
    CHECK(yudi_gpu_ring_submit_words(&ring, (const uint32_t[]){1, 2}, 2,
                                     &seq) == YUDI_GPU_RING_OK);
    CHECK(yudi_gpu_ring_note_fault(&ring, 0xabcdef01u) == YUDI_GPU_RING_OK);
    writes = regs.writes;
    CHECK(yudi_gpu_ring_init(&ring) == YUDI_GPU_RING_STATE);
    CHECK(ring.poisoned && ring.fault_status == 0xabcdef01u &&
          ring.fault_count == 1 && ring.programmed);
    ring_recycle(&replacement);
    CHECK(yudi_gpu_ring_init(&replacement) == YUDI_GPU_RING_OK);
    CHECK(yudi_gpu_ring_program(&replacement, &regs.ops, &ring_bo, &fence_bo,
                                &config) == YUDI_GPU_RING_STATE);
    CHECK(regs.writes == writes && !replacement.programmed);

    /* Timeout latch likewise survives an attempted reinit. */
    CHECK(setup(&ring_bo, &fence_bo, &ring, &config, 0x806) ==
          YUDI_GPU_RING_OK);
    CHECK(yudi_gpu_ring_submit_words(&ring, (const uint32_t[]){1, 2}, 2,
                                     &seq) == YUDI_GPU_RING_OK);
    CHECK(yudi_gpu_ring_note_timeout(&ring) == YUDI_GPU_RING_OK);
    CHECK(yudi_gpu_ring_init(&ring) == YUDI_GPU_RING_STATE);
    CHECK(ring.timeout_latched && ring.inflight && ring.programmed);

    /* WPTR failure poisons the ring and cannot be cleared by init. */
    CHECK(setup(&ring_bo, &fence_bo, &ring, &config, 0x806) ==
          YUDI_GPU_RING_OK);
    regs.fail_write_at = regs.writes + 1;
    CHECK(yudi_gpu_ring_submit_words(&ring, (const uint32_t[]){1, 2}, 2,
                                     &seq) == YUDI_GPU_RING_IO);
    CHECK(yudi_gpu_ring_init(&ring) == YUDI_GPU_RING_STATE);
    CHECK(ring.poisoned && ring.programmed);

    /* A fresh ring also cannot reuse an actively retained BO. */
    CHECK(setup(&ring_bo, &fence_bo, &ring, &config, 0x806) ==
          YUDI_GPU_RING_OK);
    CHECK(yudi_gpu_bo_set_dma_active(&ring_bo, 1) == YUDI_GPU_BO_OK);
    ring_recycle(&replacement);
    CHECK(yudi_gpu_ring_init(&replacement) == YUDI_GPU_RING_OK);
    writes = regs.writes;
    CHECK(yudi_gpu_ring_program(&replacement, &regs.ops, &ring_bo, &fence_bo,
                                &config) == YUDI_GPU_RING_STATE);
    CHECK(regs.writes == writes && !replacement.programmed);

    /* Saturating the fault count preserves the first status. */
    CHECK(yudi_gpu_ring_note_fault(&ring, 0xdeadbeefu) == YUDI_GPU_RING_OK);
    ring.fault_count = UINT32_MAX;
    CHECK(yudi_gpu_ring_note_fault(&ring, 0x12345678u) == YUDI_GPU_RING_OK);
    CHECK(ring.fault_count == UINT32_MAX &&
          ring.fault_status == 0xdeadbeefu);
    ring_recycle(&replacement);
    ring_recycle(&ring);
}

static void test_shadow_idle_needs_consumption_proof(void)
{
    YudiGpuBo ring_bo = {0}, fence_bo = {0};
    YudiGpuRing ring = {0};
    YudiGpuRingConfig config;
    FakeClock clock;
    uint32_t seq = 0;
    unsigned invalidates;

    /* A shadow read pointer is only evidence of CP consumption when the
     * platform has a proven device-to-CPU invalidate. */
    CHECK(setup(&ring_bo, &fence_bo, &ring, &config, 0) == YUDI_GPU_RING_OK);
    CHECK(ring.consumption_proof == YUDI_GPU_RING_PROOF_NONE);
    CHECK(yudi_gpu_ring_submit_ib(&ring, 0x30000000u, 4, &seq) ==
          YUDI_GPU_RING_OK);
    CHECK(ring.inflight);

    /* RPTR already equals next, but the observation is untrustworthy: idle is
     * BLOCKED, performs no cache maintenance and keeps every latch. */
    *fake_bo_word(&fence_bo, 0) = ring.next;
    invalidates = mem.cache_invalidate;
    fake_clock_init(&clock, 1);
    CHECK(yudi_gpu_ring_idle(&ring, &clock.ops, 100) ==
          YUDI_GPU_RING_BLOCKED);
    CHECK(clock.calls == 0);
    CHECK(mem.cache_invalidate == invalidates);
    CHECK(ring.inflight && !ring.poisoned);
    CHECK(ring.idle_blocked == 1);
    CHECK(ring.submissions == 1);

    /* Binding requires a nonzero evidence id and a programmed shadow ring. */
    CHECK(yudi_gpu_ring_bind_invalidate(&ring, 0) == YUDI_GPU_RING_INVALID);
    CHECK(ring.consumption_proof == YUDI_GPU_RING_PROOF_NONE);
    CHECK(yudi_gpu_ring_bind_invalidate(&ring, 0x51) == YUDI_GPU_RING_OK);
    CHECK(ring.consumption_proof == YUDI_GPU_RING_PROOF_DEVICE_INVALIDATE);
    CHECK(ring.invalidate_evidence == 0x51);
    /* Re-binding a different id would rewrite evidence; only the same id is
     * accepted again. */
    CHECK(yudi_gpu_ring_bind_invalidate(&ring, 0x52) == YUDI_GPU_RING_STATE);
    CHECK(yudi_gpu_ring_bind_invalidate(&ring, 0x51) == YUDI_GPU_RING_OK);

    fake_clock_init(&clock, 1);
    CHECK(yudi_gpu_ring_idle(&ring, &clock.ops, 100) == YUDI_GPU_RING_OK);
    CHECK(!ring.inflight && !ring.timeout_latched);
    CHECK(mem.cache_invalidate > invalidates);

    /* A register-read ring carries its proof without any binding, and binding
     * is refused there because there is nothing to invalidate. */
    CHECK(setup(&ring_bo, &fence_bo, &ring, &config, 0x806) ==
          YUDI_GPU_RING_OK);
    CHECK(ring.consumption_proof == YUDI_GPU_RING_PROOF_REGISTER_RPTR);
    CHECK(yudi_gpu_ring_bind_invalidate(&ring, 0x53) == YUDI_GPU_RING_STATE);
    ring_recycle(&ring);
}

static void test_lifecycle_generation_guard(void)
{
    YudiGpuBo ring_bo = {0}, fence_bo = {0};
    YudiGpuRing ring = {0};
    YudiGpuRingConfig config;
    uint32_t generation;
    uint32_t seq = 0;
    unsigned writes;

    CHECK(setup(&ring_bo, &fence_bo, &ring, &config, 0x806) ==
          YUDI_GPU_RING_OK);
    CHECK(yudi_gpu_ring_submit_ib(&ring, 0x30000000u, 4, &seq) ==
          YUDI_GPU_RING_OK);
    CHECK(yudi_gpu_ring_note_fault(&ring, 0x11u) == YUDI_GPU_RING_OK);
    generation = yudi_gpu_ring_generation(&ring);
    CHECK(generation != 0);
    writes = regs.writes;

    /* memset() zeroes the struct but not the live slot: the address cannot be
     * re-initialized, so the retained fault cannot be discarded by wiping. */
    memset(&ring, 0, sizeof(ring));
    CHECK(yudi_gpu_ring_generation(&ring) == 0);
    CHECK(yudi_gpu_ring_init(&ring) == YUDI_GPU_RING_STATE);
    CHECK(yudi_gpu_ring_program(&ring, &regs.ops, &ring_bo, &fence_bo,
                                &config) == YUDI_GPU_RING_STATE);
    CHECK(regs.writes == writes);
    CHECK(!ring.programmed);

    /* A retire with the wrong or a zero generation is refused. */
    CHECK(yudi_gpu_ring_retire(&ring, 0) == YUDI_GPU_RING_STATE);
    CHECK(yudi_gpu_ring_retire(&ring, generation + 1u) ==
          YUDI_GPU_RING_STATE);
    /* Nothing was retired, so the slot is still occupied. */
    CHECK(yudi_gpu_ring_init(&ring) == YUDI_GPU_RING_STATE);

    /* Only the generation this module issued lets the reset owner reclaim the
     * wiped address; the caller cannot restart it on its own. */
    CHECK(yudi_gpu_ring_retire(&ring, generation) == YUDI_GPU_RING_OK);
    CHECK(yudi_gpu_ring_init(&ring) == YUDI_GPU_RING_OK);
    CHECK(yudi_gpu_ring_generation(&ring) != generation);
    ring_recycle(&ring);
}

static void test_retire_starts_a_new_lifecycle(void)
{
    YudiGpuBo ring_bo = {0}, fence_bo = {0};
    YudiGpuRing ring = {0};
    YudiGpuRingConfig config;
    uint32_t generation;

    CHECK(setup(&ring_bo, &fence_bo, &ring, &config, 0x806) ==
          YUDI_GPU_RING_OK);
    generation = yudi_gpu_ring_generation(&ring);
    CHECK(generation != 0);

    /* The reset owner retires, then starts a fresh lifecycle with fresh BOs;
     * the generation must not repeat. */
    CHECK(yudi_gpu_ring_retire(&ring, generation) == YUDI_GPU_RING_OK);
    CHECK(!ring.programmed && ring.magic == 0 && ring.generation == 0);
    CHECK(yudi_gpu_ring_generation(&ring) == 0);
    CHECK(yudi_gpu_ring_retire(&ring, generation) == YUDI_GPU_RING_STATE);

    CHECK(setup(&ring_bo, &fence_bo, &ring, &config, 0x806) ==
          YUDI_GPU_RING_OK);
    CHECK(yudi_gpu_ring_generation(&ring) != 0);
    CHECK(yudi_gpu_ring_generation(&ring) != generation);
    CHECK(yudi_gpu_ring_retire(&ring, generation) == YUDI_GPU_RING_STATE);
    ring_recycle(&ring);
}

static void test_released_backing_is_refused(void)
{
    YudiGpuBo ring_bo = {0}, fence_bo = {0};
    YudiGpuRing ring = {0};
    YudiGpuRingConfig config;
    uint32_t seq = 0;
    unsigned writes;

    CHECK(setup(&ring_bo, &fence_bo, &ring, &config, 0x806) ==
          YUDI_GPU_RING_OK);
    writes = regs.writes;

    /* Out-of-contract field tampering: clearing dma_active directly and
     * releasing the BO leaves the ring pointing at zeroed backing.  The next
     * submit must refuse instead of writing through allocation.cpu == NULL.
     * ASan/UBSan would abort if the guard were missing. */
    ring_bo.dma_active = 0;
    CHECK(yudi_gpu_bo_unmap(&ring_bo) == YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_bo_release(&ring_bo) == YUDI_GPU_BO_OK);
    CHECK(ring_bo.allocation.cpu == 0);
    CHECK(yudi_gpu_ring_submit_ib(&ring, 0x30000000u, 4, &seq) ==
          YUDI_GPU_RING_STATE);
    CHECK(seq == 0 && ring.poisoned && ring.submissions == 0);
    CHECK(yudi_gpu_ring_write_wptr(&ring, 0) == YUDI_GPU_RING_STATE);
    CHECK(yudi_gpu_ring_idle(&ring, 0, 0) == YUDI_GPU_RING_STATE);
    CHECK(regs.writes == writes);

    /* The same holds when only the fence page is gone. */
    CHECK(setup(&ring_bo, &fence_bo, &ring, &config, 0x806) ==
          YUDI_GPU_RING_OK);
    fence_bo.dma_active = 0;
    CHECK(yudi_gpu_bo_unmap(&fence_bo) == YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_bo_release(&fence_bo) == YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_ring_submit_ib(&ring, 0x30000000u, 4, &seq) ==
          YUDI_GPU_RING_STATE);
    CHECK(ring.poisoned && seq == 0);
    ring_recycle(&ring);
}

/* The live table is fixed at 32 slots and never evicts: init on a 33rd address
 * is refused, every issued slot stays live, and freeing one admits exactly one
 * more.  init alone needs no BO, so this does not depend on the fake arena. */
static void test_live_table_capacity(void)
{
    YudiGpuRing rings[32];
    YudiGpuRing extra;
    uint32_t generation;

    memset(rings, 0, sizeof(rings));
    memset(&extra, 0, sizeof(extra));
    for (unsigned i = 0; i < 32; ++i)
        CHECK(yudi_gpu_ring_init(&rings[i]) == YUDI_GPU_RING_OK);
    CHECK(yudi_gpu_ring_init(&extra) == YUDI_GPU_RING_STATE);
    for (unsigned i = 0; i < 32; ++i) CHECK(yudi_gpu_ring_live(&rings[i]));
    CHECK(!yudi_gpu_ring_live(&extra));

    generation = yudi_gpu_ring_generation(&rings[0]);
    CHECK(generation != 0);
    CHECK(yudi_gpu_ring_retire(&rings[0], generation + 1u) ==
          YUDI_GPU_RING_STATE);
    CHECK(yudi_gpu_ring_init(&extra) == YUDI_GPU_RING_STATE);
    CHECK(yudi_gpu_ring_retire(&rings[0], generation) == YUDI_GPU_RING_OK);
    CHECK(!yudi_gpu_ring_live(&rings[0]));
    CHECK(yudi_gpu_ring_init(&extra) == YUDI_GPU_RING_OK);
    CHECK(yudi_gpu_ring_live(&extra));

    for (unsigned i = 1; i < 32; ++i) ring_recycle(&rings[i]);
    ring_recycle(&extra);
}

int main(void)
{
    test_program_and_submit();
    test_wrap_and_capacity();
    test_rptr_sources_and_errors();
    test_idle_and_irq();
    test_failure_retention_and_duplicate_submit();
    test_idle_timeout_latches_inflight();
    test_fence_timeout_latches_ring();
    test_smmu_fault_latches_retention();
    test_reinit_and_active_bo_cannot_bypass_retention();
    test_invalid_program();
    test_alias_rejection();
    test_pm4_vectors();
    test_unfenced_submit();
    test_known_ib_chain();
    test_shadow_idle_needs_consumption_proof();
    test_lifecycle_generation_guard();
    test_retire_starts_a_new_lifecycle();
    test_released_backing_is_refused();
    test_live_table_capacity();

    if (failures) {
        printf("test-yudi-gpu-ring: %d failure(s)\n", failures);
        return 1;
    }
    printf("test-yudi-gpu-ring: PASS\n");
    return 0;
}
