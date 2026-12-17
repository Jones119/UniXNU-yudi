/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <stdio.h>
#include <string.h>

#include "test_yudi_gpu_fake.h"
#include "yudi_a730_cp.h"

static int failures;

#define CHECK(condition) do { \
    if (!(condition)) { \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        ++failures; \
    } \
} while (0)

static FakeMem mem;
static FakeRegs regs;

static void ring_config(YudiGpuRingConfig *config)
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
 * Nothing else clears the live-table slot, so a plain memset() cannot restart
 * a lifecycle. */
static void ring_recycle(YudiGpuRing *ring)
{
    uint32_t generation = yudi_gpu_ring_generation(ring);

    if (generation)
        CHECK(yudi_gpu_ring_retire(ring, generation) == YUDI_GPU_RING_OK);
    memset(ring, 0, sizeof(*ring));
}

/* A test scenario recycle is a reset-owner teardown: retire the generation this
 * module issued, then clear the bytes.  The live table cannot be reached by
 * memset(), so this is the only way to reuse an address for a new lifecycle. */
static void cp_recycle(YudiA730Cp *cp)
{
    uint32_t generation = yudi_a730_cp_generation(cp);

    if (generation)
        CHECK(yudi_a730_cp_reset(cp, generation) == YUDI_A730_CP_OK);
    memset(cp, 0, sizeof(*cp));
}

static int setup(YudiGpuBo *ring_bo, YudiGpuBo *fence_bo, YudiGpuRing *ring)
{
    const YudiGpuMemOps *ops = fake_mem_init(&mem);
    const YudiGpuRegOps *rops = fake_regs_init(&regs);
    YudiGpuRingConfig config;

    ring_config(&config);
    ring_recycle(ring);
    CHECK(yudi_gpu_ring_init(ring) == YUDI_GPU_RING_OK);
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
    return yudi_gpu_ring_program(ring, rops, ring_bo, fence_bo, &config);
}

static void test_config_defaults(void)
{
    YudiA730CpConfig config;

    yudi_a730_cp_config_init(&config, 0x40000000u, 0x40001000u);
    CHECK(config.sqe_instr_base == 0x830);
    CHECK(config.sqe_iova == 0x40000000u);
    CHECK(config.pwrup_reglist_iova == 0x40001000u);
    CHECK(config.thread_control_opcode == 0x17);
    CHECK(config.me_init_opcode == 0x48);
    CHECK(config.me_init_mask == 0x94b);
    CHECK(config.hardware_contexts == 3);
    CHECK(config.error_detection == 0x20000000u);
    CHECK(config.operation_mode == 2);
    CHECK(config.concurrent_bin_disable == (UINT32_C(1) << 27));
    CHECK(!config.sqe_base_programmed);
    CHECK(config.fenced == 1);
}

static void test_cp_init(void)
{
    YudiGpuBo ring_bo = {0}, fence_bo = {0};
    YudiGpuRing ring = {0};
    YudiA730CpConfig config;
    YudiA730Cp cp = {0};
    YudiFence fence;
    FakeClock clock;
    uint32_t seq = 0, observed = 0;

    CHECK(setup(&ring_bo, &fence_bo, &ring) == YUDI_GPU_RING_OK);
    yudi_a730_cp_config_init(&config, 0x40000000u, 0x40001000u);
    CHECK(yudi_a730_cp_init(&cp, ring.regs, &ring, &config, &seq) ==
          YUDI_A730_CP_OK);
    CHECK(seq == 1 && cp.done && !cp.poisoned);
    CHECK(cp.me_init_mask == 0x94b);
    CHECK(cp.writes == 12);
    CHECK(regs.words[0x830] == 0x40000000u);
    CHECK(regs.words[0x831] == 0);
    CHECK(regs.words[0x807] == 15);
    CHECK(*fake_bo_word(&ring_bo, 0) == yudi_gpu_pm4_type7(0x17, 1));
    CHECK(*fake_bo_word(&ring_bo, 4) == (UINT32_C(1) << 27));
    CHECK(*fake_bo_word(&ring_bo, 8) == yudi_gpu_pm4_type7(0x48, 7));
    CHECK(*fake_bo_word(&ring_bo, 12) == 0x94b);
    CHECK(*fake_bo_word(&ring_bo, 16) == 3);
    CHECK(*fake_bo_word(&ring_bo, 20) == 0x20000000u);
    CHECK(*fake_bo_word(&ring_bo, 24) == 2);
    CHECK(*fake_bo_word(&ring_bo, 28) == 0x40001000u);
    CHECK(*fake_bo_word(&ring_bo, 32) == 0);
    CHECK(*fake_bo_word(&ring_bo, 36) == (UINT32_C(1) << 31));
    CHECK(*fake_bo_word(&ring_bo, 40) == yudi_gpu_pm4_type7(0x46, 4));
    CHECK(*fake_bo_word(&ring_bo, 56) == 1);

    CHECK(yudi_fence_init(&fence, &fence_bo, 4) == YUDI_GPU_BO_OK);
    CHECK(yudi_fence_arm(&fence, seq) == YUDI_GPU_BO_OK);
    *fake_bo_word(&fence_bo, 4) = seq;
    fake_clock_init(&clock, 1);
    CHECK(yudi_fence_wait(&fence, &clock.ops, 100, &observed) ==
          YUDI_FENCE_COMPLETE);
    CHECK(observed == seq);
    cp_recycle(&cp);
    ring_recycle(&ring);
}

static void test_stale_state_reset(void)
{
    YudiGpuBo ring_bo = {0}, fence_bo = {0};
    YudiGpuRing ring = {0};
    YudiA730CpConfig config;
    YudiA730Cp cp;
    uint32_t seq = 0;

    CHECK(setup(&ring_bo, &fence_bo, &ring) == YUDI_GPU_RING_OK);
    yudi_a730_cp_config_init(&config, 0x40000000u, 0x40001000u);
    /* A reused instance whose bytes are not zeroed is not ours to start: the
     * magic/generation guard refuses it before any register write. */
    memset(&cp, 0xa5, sizeof(cp));
    {
        unsigned writes = regs.writes;
        unsigned reads = regs.reads;
        CHECK(yudi_a730_cp_init(&cp, ring.regs, &ring, &config, &seq) ==
              YUDI_A730_CP_STATE);
        CHECK(seq == 0);
        CHECK(regs.writes == writes && regs.reads == reads);
    }
    CHECK(!ring.cp_touched);
    CHECK(yudi_a730_cp_generation(&cp) == 0);
    /* The foreign bytes stay untouched: no zeroing, no fabricated poison. */
    CHECK(cp.writes == 0xa5a5a5a5u && cp.fence == 0xa5a5a5a5u);
    ring_recycle(&ring);
}

static void test_refused_calls_preserve_evidence(void)
{
    YudiGpuBo ring_bo = {0}, fence_bo = {0};
    YudiGpuRing ring = {0};
    YudiA730CpConfig config;
    YudiA730Cp cp;
    uint32_t seq = 0;
    uint32_t generation;

    CHECK(setup(&ring_bo, &fence_bo, &ring) == YUDI_GPU_RING_OK);
    yudi_a730_cp_config_init(&config, 0x40000000u, 0x40001000u);

    /* A first attempt fails after writing the SQE base, which poisons the
     * object and leaves writes/fence evidence behind. */
    config.sqe_iova = 0x40000001u;
    cp_recycle(&cp);
    CHECK(yudi_a730_cp_init(&cp, ring.regs, &ring, &config, &seq) ==
          YUDI_A730_CP_INVALID);
    CHECK(!cp.poisoned && cp.writes == 0);

    /* Produce a real poison: a write failure mid-programming. */
    CHECK(setup(&ring_bo, &fence_bo, &ring) == YUDI_GPU_RING_OK);
    cp_recycle(&cp);
    yudi_a730_cp_config_init(&config, 0x40000000u, 0x40001000u);
    regs.fail_write_at = regs.writes + 1;
    CHECK(yudi_a730_cp_init(&cp, ring.regs, &ring, &config, &seq) ==
          YUDI_A730_CP_IO);
    regs.fail_write_at = 0;
    CHECK(cp.poisoned && cp.writes == 0);
    generation = yudi_a730_cp_generation(&cp);
    CHECK(generation != 0);

    /* A rejected call (fence == NULL) must not clear the poison, the generation
     * or the write count: that would destroy the only failure evidence. */
    CHECK(yudi_a730_cp_init(&cp, ring.regs, &ring, &config, 0) ==
          YUDI_A730_CP_INVALID);
    CHECK(cp.poisoned && cp.writes == 0);
    CHECK(yudi_a730_cp_generation(&cp) == generation);
    /* Nor may a state refusal or a bad config clear it. */
    CHECK(yudi_a730_cp_init(&cp, ring.regs, &ring, &config, &seq) ==
          YUDI_A730_CP_STATE);
    CHECK(cp.poisoned && yudi_a730_cp_generation(&cp) == generation);
    yudi_a730_cp_config_init(&config, 0x40000001u, 0x40001000u);
    CHECK(yudi_a730_cp_init(&cp, ring.regs, &ring, &config, &seq) ==
          YUDI_A730_CP_INVALID);
    CHECK(cp.poisoned && cp.writes == 0);
    CHECK(yudi_a730_cp_generation(&cp) == generation);

    /* Only the reset owner clears it, and only with the observed generation. */
    CHECK(yudi_a730_cp_reset(&cp, 0) == YUDI_A730_CP_STATE);
    CHECK(yudi_a730_cp_reset(&cp, generation + 1u) == YUDI_A730_CP_STATE);
    CHECK(cp.poisoned);
    CHECK(yudi_a730_cp_reset(&cp, generation) == YUDI_A730_CP_OK);
    CHECK(!cp.poisoned && !cp.done && cp.writes == 0 && cp.fence == 0);
    CHECK(yudi_a730_cp_generation(&cp) == 0);
    CHECK(yudi_a730_cp_reset(&cp, generation) == YUDI_A730_CP_STATE);

    /* The ring still records that a CP start happened, so the object reset
     * alone does not authorize a second start on the same ring. */
    yudi_a730_cp_config_init(&config, 0x40000000u, 0x40001000u);
    CHECK(yudi_a730_cp_init(&cp, ring.regs, &ring, &config, &seq) ==
          YUDI_A730_CP_STATE);
    CHECK(!cp.done && !cp.poisoned);
    cp_recycle(&cp);
    ring_recycle(&ring);
}

static void test_installed_sqe_and_cntl(void)
{
    YudiGpuBo ring_bo = {0}, fence_bo = {0};
    YudiGpuRing ring = {0};
    YudiA730CpConfig config;
    YudiA730Cp cp = {0};
    uint32_t seq = 0;

    CHECK(setup(&ring_bo, &fence_bo, &ring) == YUDI_GPU_RING_OK);
    yudi_a730_cp_config_init(&config, 0x40000000u, 0x40001000u);
    config.sqe_base_programmed = 1;
    regs.words[0x830] = 0x40000000u;
    regs.words[0x831] = 0;
    CHECK(yudi_a730_cp_init(&cp, ring.regs, &ring, &config, &seq) ==
          YUDI_A730_CP_OK);
    CHECK(cp.writes == 10);
    CHECK(seq == 1);

    CHECK(setup(&ring_bo, &fence_bo, &ring) == YUDI_GPU_RING_OK);
    cp_recycle(&cp);
    yudi_a730_cp_config_init(&config, 0x40000000u, 0x40001000u);
    config.sqe_base_programmed = 1;
    regs.words[0x830] = 0x40002000u;
    regs.words[0x831] = 0;
    CHECK(yudi_a730_cp_init(&cp, ring.regs, &ring, &config, &seq) ==
          YUDI_A730_CP_STATE);
    CHECK(cp.poisoned);
    CHECK(regs.words[0x807] == 0);

    /* A poisoned object is retained: correcting the register and retrying on
     * the same instance is refused until the reset owner reclaims it.  The
     * ring also refuses a second CP start in the same lifecycle. */
    regs.words[0x830] = 0x40000000u;
    CHECK(yudi_a730_cp_init(&cp, ring.regs, &ring, &config, &seq) ==
          YUDI_A730_CP_STATE);
    CHECK(cp.poisoned && !cp.done && regs.words[0x807] == 0);
    CHECK(ring.cp_touched);

    CHECK(setup(&ring_bo, &fence_bo, &ring) == YUDI_GPU_RING_OK);
    cp_recycle(&cp);
    yudi_a730_cp_config_init(&config, 0x40000000u, 0x40001000u);
    config.sqe_cntl = 0x808;
    config.sqe_cntl_value = 1;
    CHECK(yudi_a730_cp_init(&cp, ring.regs, &ring, &config, &seq) ==
          YUDI_A730_CP_OK);
    CHECK(regs.words[0x808] == 1);
    CHECK(cp.writes == 13);
    cp_recycle(&cp);
    ring_recycle(&ring);
}

static void test_dms_mask(void)
{
    YudiGpuBo ring_bo = {0}, fence_bo = {0};
    YudiGpuRing ring = {0};
    YudiA730CpConfig config;
    YudiA730Cp cp = {0};
    uint32_t seq = 0;

    CHECK(setup(&ring_bo, &fence_bo, &ring) == YUDI_GPU_RING_OK);
    yudi_a730_cp_config_init(&config, 0x40000000u, 0x40001000u);
    CHECK(!config.dms_enabled);
    CHECK(yudi_a730_cp_init(&cp, ring.regs, &ring, &config, &seq) ==
          YUDI_A730_CP_OK);
    CHECK(*fake_bo_word(&ring_bo, 12) == 0x94b);
    CHECK(cp.me_init_mask == 0x94b);

    CHECK(setup(&ring_bo, &fence_bo, &ring) == YUDI_GPU_RING_OK);
    cp_recycle(&cp);
    yudi_a730_cp_config_init(&config, 0x40000000u, 0x40001000u);
    config.dms_enabled = 1;
    CHECK(yudi_a730_cp_init(&cp, ring.regs, &ring, &config, &seq) ==
          YUDI_A730_CP_OK);
    CHECK(*fake_bo_word(&ring_bo, 12) == 0x14b);
    CHECK(cp.me_init_mask == 0x14b);
    cp_recycle(&cp);
    ring_recycle(&ring);
}

static void test_unfenced_init(void)
{
    YudiGpuBo ring_bo = {0}, fence_bo = {0};
    YudiGpuRing ring = {0};
    YudiA730CpConfig config;
    YudiA730Cp cp = {0};
    FakeClock clock;
    uint32_t seq = 0xff;

    CHECK(setup(&ring_bo, &fence_bo, &ring) == YUDI_GPU_RING_OK);
    yudi_a730_cp_config_init(&config, 0x40000000u, 0x40001000u);
    config.fenced = 0;
    CHECK(yudi_a730_cp_init(&cp, ring.regs, &ring, &config, &seq) ==
          YUDI_A730_CP_OK);
    CHECK(seq == 0 && cp.done && cp.fence == 0);
    CHECK(regs.words[0x807] == 10);
    CHECK(*fake_bo_word(&ring_bo, 36) == (UINT32_C(1) << 31));
    CHECK(*fake_bo_word(&ring_bo, 40) == 0);
    regs.words[0x806] = 10;
    fake_clock_init(&clock, 1);
    CHECK(yudi_gpu_ring_idle(&ring, &clock.ops, 100) == YUDI_GPU_RING_OK);
    cp_recycle(&cp);
    ring_recycle(&ring);
}

static void test_failures(void)
{
    YudiGpuBo ring_bo = {0}, fence_bo = {0};
    YudiGpuRing ring = {0};
    YudiA730CpConfig config;
    YudiA730Cp cp = {0};
    YudiGpuRing unprogrammed = {0};
    uint32_t seq = 0;

    CHECK(setup(&ring_bo, &fence_bo, &ring) == YUDI_GPU_RING_OK);
    yudi_a730_cp_config_init(&config, 0x40000000u, 0x40001000u);
    config.sqe_iova = 0x40000001u;
    CHECK(yudi_a730_cp_init(&cp, ring.regs, &ring, &config, &seq) ==
          YUDI_A730_CP_INVALID);
    CHECK(!cp.poisoned);

    memset(&unprogrammed, 0, sizeof(unprogrammed));
    yudi_a730_cp_config_init(&config, 0x40000000u, 0x40001000u);
    CHECK(yudi_a730_cp_init(&cp, ring.regs, &unprogrammed, &config, &seq) ==
          YUDI_A730_CP_STATE);

    CHECK(setup(&ring_bo, &fence_bo, &ring) == YUDI_GPU_RING_OK);
    cp_recycle(&cp);
    yudi_a730_cp_config_init(&config, 0x40000000u, 0x40001000u);
    regs.fail_write_at = regs.writes + 1;
    CHECK(yudi_a730_cp_init(&cp, ring.regs, &ring, &config, &seq) ==
          YUDI_A730_CP_IO);
    CHECK(cp.poisoned);
    CHECK(ring.submissions == 0);
    CHECK(regs.words[0x807] == 0);
    regs.fail_write_at = 0;

    CHECK(setup(&ring_bo, &fence_bo, &ring) == YUDI_GPU_RING_OK);
    cp_recycle(&cp);
    yudi_a730_cp_config_init(&config, 0x40000000u, 0x40001000u);
    regs.fail_write_at = regs.writes + 3;
    CHECK(yudi_a730_cp_init(&cp, ring.regs, &ring, &config, &seq) ==
          YUDI_A730_CP_IO);
    CHECK(cp.poisoned);
    CHECK(ring.poisoned);
    CHECK(ring.submissions == 0);
    regs.fail_write_at = 0;
    cp_recycle(&cp);
    ring_recycle(&unprogrammed);
    ring_recycle(&ring);
}

/* M-1: memset(cp) plus a brand-new ring and new BOs must not buy a second
 * start.  The live table keeps the issued generation for the address, so the
 * wiped object is a lost owner, not a fresh one, and SQE_INSTR_BASE is not
 * rewritten.  Only the reset owner, presenting the issued generation, releases
 * the address. */
static void test_memset_cannot_restart(void)
{
    YudiGpuBo ring_bo = {0}, fence_bo = {0};
    YudiGpuBo new_ring_bo = {0}, new_fence_bo = {0};
    YudiGpuRing ring = {0};
    YudiGpuRing fresh_ring = {0};
    YudiA730CpConfig config;
    YudiA730Cp cp = {0};
    uint32_t seq = 0;
    uint32_t generation;
    unsigned writes, reads;

    CHECK(setup(&ring_bo, &fence_bo, &ring) == YUDI_GPU_RING_OK);
    yudi_a730_cp_config_init(&config, 0x40000000u, 0x40001000u);
    CHECK(yudi_a730_cp_init(&cp, ring.regs, &ring, &config, &seq) ==
          YUDI_A730_CP_OK);
    CHECK(cp.done && cp.writes == 12);
    generation = yudi_a730_cp_generation(&cp);
    CHECK(generation != 0);
    CHECK(regs.words[0x830] == 0x40000000u);

    /* Wipe the object and prepare a different ring with different BOs. */
    memset(&cp, 0, sizeof(cp));
    CHECK(yudi_a730_cp_generation(&cp) == 0);
    CHECK(setup(&new_ring_bo, &new_fence_bo, &fresh_ring) ==
          YUDI_GPU_RING_OK);
    regs.words[0x830] = 0xdeadbeefu;
    writes = regs.writes;
    reads = regs.reads;
    seq = 0xdeadbeefu;

    CHECK(yudi_a730_cp_init(&cp, fresh_ring.regs, &fresh_ring, &config,
                            &seq) == YUDI_A730_CP_STATE);
    CHECK(seq == 0);
    CHECK(regs.writes == writes && regs.reads == reads);
    CHECK(regs.words[0x830] == 0xdeadbeefu);
    CHECK(!cp.done && !cp.poisoned && cp.writes == 0);
    /* The new ring was not dragged into a start it cannot own either. */
    CHECK(!fresh_ring.cp_touched && fresh_ring.submissions == 0);

    /* A guessed or stale generation cannot release the address. */
    CHECK(yudi_a730_cp_reset(&cp, 0) == YUDI_A730_CP_STATE);
    CHECK(yudi_a730_cp_reset(&cp, generation + 1u) == YUDI_A730_CP_STATE);
    CHECK(yudi_a730_cp_init(&cp, fresh_ring.regs, &fresh_ring, &config,
                            &seq) == YUDI_A730_CP_STATE);

    /* The owner that observed the generation can retire the wiped object. */
    CHECK(yudi_a730_cp_reset(&cp, generation) == YUDI_A730_CP_OK);
    CHECK(yudi_a730_cp_generation(&cp) == 0);
    CHECK(yudi_a730_cp_init(&cp, fresh_ring.regs, &fresh_ring, &config,
                            &seq) == YUDI_A730_CP_OK);
    CHECK(cp.done && seq == 1 && fresh_ring.cp_touched);
    CHECK(yudi_a730_cp_generation(&cp) != generation);

    cp_recycle(&cp);
    ring_recycle(&fresh_ring);
    ring_recycle(&ring);
}

/* The live table is fixed at 32 slots and never evicts.  Each CP lifecycle
 * needs its own ring, so the ring is quiesced (reset-owner retire) after every
 * start while the CP object stays live; that reaches 32 CP lifecycles without
 * exhausting the 32-slot ring table.  The 33rd is STATE, and retiring exactly
 * one generation admits exactly one new lifecycle. */
static void test_cp_live_table_capacity(void)
{
    YudiGpuBo ring_bo = {0}, fence_bo = {0};
    YudiGpuRing ring = {0};
    YudiA730CpConfig config;
    YudiA730Cp cps[32];
    YudiA730Cp extra = {0};
    YudiA730Cp another = {0};
    uint32_t seq = 0;
    uint32_t generation;

    memset(cps, 0, sizeof(cps));
    memset(&extra, 0, sizeof(extra));
    memset(&another, 0, sizeof(another));
    yudi_a730_cp_config_init(&config, 0x40000000u, 0x40001000u);

    for (unsigned i = 0; i < 32; ++i) {
        CHECK(setup(&ring_bo, &fence_bo, &ring) == YUDI_GPU_RING_OK);
        CHECK(yudi_a730_cp_init(&cps[i], ring.regs, &ring, &config, &seq) ==
              YUDI_A730_CP_OK);
        CHECK(cps[i].done && yudi_a730_cp_generation(&cps[i]) != 0);
        /* The ring is retired as a reset-owner quiesce so its slot can be
         * reused; ring retire leaves cp_touched and BO dma_active alone. */
        ring_recycle(&ring);
    }

    /* The 33rd lifecycle is refused before the object or a register is touched. */
    CHECK(setup(&ring_bo, &fence_bo, &ring) == YUDI_GPU_RING_OK);
    {
        unsigned writes = regs.writes;
        CHECK(yudi_a730_cp_init(&extra, ring.regs, &ring, &config, &seq) ==
              YUDI_A730_CP_STATE);
        CHECK(regs.writes == writes);
        CHECK(!extra.done && !extra.poisoned && extra.writes == 0);
        CHECK(yudi_a730_cp_generation(&extra) == 0);
        CHECK(!ring.cp_touched && ring.submissions == 0);
    }
    /* Nothing was evicted to make room. */
    for (unsigned i = 0; i < 32; ++i)
        CHECK(yudi_a730_cp_generation(&cps[i]) != 0);

    /* Retiring one generation admits exactly one new lifecycle. */
    generation = yudi_a730_cp_generation(&cps[0]);
    CHECK(yudi_a730_cp_reset(&cps[0], generation) == YUDI_A730_CP_OK);
    CHECK(yudi_a730_cp_init(&extra, ring.regs, &ring, &config, &seq) ==
          YUDI_A730_CP_OK);
    CHECK(extra.done && yudi_a730_cp_generation(&extra) != 0);

    /* Full again: a different object on a fresh ring is refused. */
    CHECK(setup(&ring_bo, &fence_bo, &ring) == YUDI_GPU_RING_OK);
    CHECK(yudi_a730_cp_init(&another, ring.regs, &ring, &config, &seq) ==
          YUDI_A730_CP_STATE);
    CHECK(yudi_a730_cp_generation(&another) == 0);
    CHECK(!ring.cp_touched);

    cp_recycle(&extra);
    for (unsigned i = 0; i < 32; ++i) cp_recycle(&cps[i]);
    ring_recycle(&ring);
}

/* Contract note: yudi_a730_cp_reset(generation) is the only supported cleanup
 * path.  Directly clearing done/poisoned does not retire the generation this
 * module issued, so the object is still owned by the old lifecycle and the
 * ring still records the start.  The reset owner path also clears only CP
 * state: ring cp_touched and BO dma_active survive it. */
static void test_manual_field_edit_is_out_of_contract(void)
{
    YudiGpuBo ring_bo = {0}, fence_bo = {0};
    YudiGpuRing ring = {0};
    YudiA730CpConfig config;
    YudiA730Cp cp = {0};
    uint32_t seq = 0;
    uint32_t generation;

    CHECK(setup(&ring_bo, &fence_bo, &ring) == YUDI_GPU_RING_OK);
    yudi_a730_cp_config_init(&config, 0x40000000u, 0x40001000u);
    CHECK(yudi_a730_cp_init(&cp, ring.regs, &ring, &config, &seq) ==
          YUDI_A730_CP_OK);
    generation = yudi_a730_cp_generation(&cp);
    CHECK(generation != 0 && cp.done && ring.cp_touched);
    CHECK(ring_bo.dma_active && fence_bo.dma_active);

    /* An out-of-contract edit: the caller erases the visible evidence by hand. */
    cp.done = 0;
    cp.poisoned = 0;
    cp.writes = 0;

    /* The lifecycle is still owned: the issued generation survives, a guessed
     * generation cannot release it, and the ring still records the start. */
    CHECK(yudi_a730_cp_generation(&cp) == generation);
    CHECK(yudi_a730_cp_reset(&cp, generation + 1u) == YUDI_A730_CP_STATE);
    CHECK(yudi_a730_cp_init(&cp, ring.regs, &ring, &config, &seq) ==
          YUDI_A730_CP_STATE);
    CHECK(yudi_a730_cp_generation(&cp) == generation);

    /* Only the documented path retires the address. */
    CHECK(yudi_a730_cp_reset(&cp, generation) == YUDI_A730_CP_OK);
    CHECK(yudi_a730_cp_generation(&cp) == 0);
    CHECK(!cp.done && !cp.poisoned && cp.writes == 0);
    /* Reset scope: CP-side state only.  The ring and the BOs keep their own
     * retention evidence until their legal owners clear it. */
    CHECK(ring.cp_touched);
    CHECK(ring_bo.dma_active && fence_bo.dma_active);

    cp_recycle(&cp);
    ring_recycle(&ring);
}

static const YudiA730A740Diff *find_diff(const char *item)
{
    unsigned count = 0;
    const YudiA730A740Diff *table = yudi_a730_a740_diff(&count);
    for (unsigned i = 0; i < count; ++i)
        if (strcmp(table[i].item, item) == 0) return &table[i];
    return 0;
}

static void test_difference_table(void)
{
    unsigned count = 0;
    const YudiA730A740Diff *table = yudi_a730_a740_diff(&count);
    const YudiA730A740Diff *entry;

    CHECK(table != 0 && count >= 14);
    for (unsigned i = 0; i < count; ++i) {
        CHECK(table[i].item && table[i].item[0]);
        CHECK(table[i].a730 && table[i].a730[0]);
        CHECK(table[i].a740 && table[i].a740[0]);
        CHECK(table[i].policy <= YUDI_A730_DIFF_UNVERIFIED);
    }

    entry = find_diff("SQE microcode");
    CHECK(entry && entry->policy == YUDI_A730_DIFF_MUST_NOT_SUBSTITUTE);
    entry = find_diff("GMU/HFI precondition");
    CHECK(entry && entry->policy == YUDI_A730_DIFF_MUST_NOT_SUBSTITUTE);
    entry = find_diff("CP preemption and BV thread");
    CHECK(entry && entry->policy == YUDI_A730_DIFF_MUST_NOT_SUBSTITUTE);
    entry = find_diff("Power-up register list");
    CHECK(entry && entry->policy == YUDI_A730_DIFF_MUST_NOT_SUBSTITUTE);
    entry = find_diff("HWCG table");
    CHECK(entry && entry->policy == YUDI_A730_DIFF_MUST_NOT_SUBSTITUTE);
    entry = find_diff("CP register offsets");
    CHECK(entry && entry->policy == YUDI_A730_DIFF_CONFIGURABLE);
    entry = find_diff("CP_ME_INIT payload");
    CHECK(entry && entry->policy == YUDI_A730_DIFF_MUST_NOT_SUBSTITUTE);
    entry = find_diff("SQE start");
    CHECK(entry && entry->policy == YUDI_A730_DIFF_MUST_NOT_SUBSTITUTE);
    entry = find_diff("CP scratch and RPTR shadow");
    CHECK(entry && entry->policy == YUDI_A730_DIFF_UNVERIFIED);
    entry = find_diff("SMMU geometry");
    CHECK(entry && entry->policy == YUDI_A730_DIFF_CONFIGURABLE);
    entry = find_diff("Ring control word");
    CHECK(entry && entry->policy == YUDI_A730_DIFF_CONFIGURABLE);
    CHECK(find_diff("not present") == 0);
}

int main(void)
{
    test_config_defaults();
    test_cp_init();
    test_stale_state_reset();
    test_refused_calls_preserve_evidence();
    test_installed_sqe_and_cntl();
    test_dms_mask();
    test_unfenced_init();
    test_failures();
    test_memset_cannot_restart();
    test_cp_live_table_capacity();
    test_manual_field_edit_is_out_of_contract();
    test_difference_table();

    if (failures) {
        printf("test-yudi-a730-cp: %d failure(s)\n", failures);
        return 1;
    }
    printf("test-yudi-a730-cp: PASS\n");
    return 0;
}
