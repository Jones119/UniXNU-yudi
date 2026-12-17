/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <stdio.h>
#include <string.h>

#include "yudi_gpu_bringup.h"

#define YUDI_TEST_LIMIT (UINT64_C(1) << 48)

static int failures;

#define CHECK(condition) do { \
    if (!(condition)) { \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        ++failures; \
    } \
} while (0)

static void config_init(YudiGpuBringupConfig *c)
{
    memset(c, 0, sizeof(*c));
    c->streams[0].sid = 0;
    c->streams[0].mask = 0x400;
    c->streams[0].slot = 0;
    c->streams[1].sid = 1;
    c->streams[1].mask = 0x400;
    c->streams[1].slot = 1;
    c->stream_count = 2;
    c->sid_bits = 16;
    c->smr_count = 24;
    c->cb_count = 21;
    c->bank = 0;
    c->asid = 3;
    c->actlr = 0x32b;
    c->sqe_iova = 0x40000000ull;
    c->pwrup_iova = 0x40001000ull;
    c->ring_iova = 0x41000000ull;
    c->fence_iova = 0x42000000ull;
    c->fence_word_offset = 4;
    c->fence_bytes = 4096;
    c->scratch_iova = 0x43000000ull;
    c->scratch_value = 0x5a5a1234u;
    c->me_init_mask = 0x94b;
    c->hardware_contexts = 3;
    c->rbbm_busy_mask = UINT32_C(1) << 23;
    c->secure_mode_opcode = 0x5a;
    c->zap_pas_id = 13;
    c->zap_metadata_phys = 0x90000000ull;
    c->zap_metadata_bytes = 4096;
    c->zap_reserved_phys = 0x8b91a000ull;
    c->zap_reserved_bytes = 0x2000;
    c->zap_image_span = 0x1000;
}

static void evidence_init(YudiGpuBringupStep step,
                          const YudiGpuBringupConfig *c,
                          YudiGpuBringupEvidence *e)
{
    memset(e, 0, sizeof(*e));
    switch (step) {
    case YUDI_GPU_BRINGUP_STEP_SMMU:
        e->sctlr = 0;
        e->actlr_readback = c->actlr;
        e->actlr_delayed = c->actlr;
        e->fsr = 0;
        e->smr_count_seen = c->smr_count;
        e->cb_count_seen = c->cb_count;
        e->bank_seen = c->bank;
        e->asid_seen = c->asid;
        e->attached_streams = c->stream_count;
        e->binding_count = c->stream_count;
        for (unsigned i = 0; i < c->stream_count; ++i) {
            e->bindings[i].sid = c->streams[i].sid;
            e->bindings[i].mask = c->streams[i].mask;
            e->bindings[i].slot = c->streams[i].slot;
            e->bindings[i].bound = 1;
        }
        break;
    case YUDI_GPU_BRINGUP_STEP_GBIF:
        e->gbif_halt = 0;
        e->rbbm_gbif_halt = 0;
        /* ACK is not a release prerequisite; keep it nonzero to prove that. */
        e->gbif_halt_ack = 0xffffffffu;
        e->rbbm_gbif_halt_ack = 0xffffffffu;
        break;
    case YUDI_GPU_BRINGUP_STEP_CP_ME_INIT:
        e->sqe_iova_seen = c->sqe_iova;
        e->pwrup_iova_seen = c->pwrup_iova;
        e->ring_iova_seen = c->ring_iova;
        e->me_init_mask_seen = c->me_init_mask;
        e->hardware_contexts_seen = c->hardware_contexts;
        e->rptr = 12;
        e->wptr = 12;
        e->rbbm_status = 0;
        e->faulted = 0;
        break;
    case YUDI_GPU_BRINGUP_STEP_ZAP:
        e->zap_platform_ready = 1;
        e->zap_result = 0;
        e->zap_transport = 0;
        e->zap_secure_result = 0;
        e->zap_pas_id_seen = c->zap_pas_id;
        e->zap_metadata_phys_seen = c->zap_metadata_phys;
        e->zap_reserved_phys_seen = c->zap_reserved_phys;
        e->zap_image_span_seen = c->zap_image_span;
        break;
    case YUDI_GPU_BRINGUP_STEP_SECURE_MODE:
        e->secure_mode_opcode_seen = c->secure_mode_opcode;
        e->secure_rptr = 14;
        e->secure_wptr = 14;
        e->secure_rbbm_status = 0;
        e->secure_faulted = 0;
        break;
    case YUDI_GPU_BRINGUP_STEP_FENCE:
        e->fence_iova_seen = c->fence_iova;
        e->scratch_iova_seen = c->scratch_iova;
        e->fence_word_offset_seen = c->fence_word_offset;
        e->fence_bytes_seen = c->fence_bytes;
        e->fence_target = 7;
        e->fence_observed = 7;
        e->scratch_expected = c->scratch_value;
        e->scratch_observed = c->scratch_value;
        e->fence_faulted = 0;
        e->fence_used_idle_only = 0;
        break;
    default:
        break;
    }
}

static int run_step(YudiGpuBringup *b, const YudiGpuBringupConfig *c,
                    YudiGpuBringupStep step)
{
    YudiGpuBringupEvidence e;

    evidence_init(step, c, &e);
    return yudi_gpu_bringup_step(b, step, &e);
}

static void advance(YudiGpuBringup *b, const YudiGpuBringupConfig *c,
                    unsigned count)
{
    for (unsigned i = 0; i < count; ++i)
        CHECK(run_step(b, c, (YudiGpuBringupStep)i) == YUDI_GPU_BRINGUP_OK);
}

static void recycle(YudiGpuBringup *b)
{
    uint32_t generation = yudi_gpu_bringup_generation(b);

    if (generation)
        CHECK(yudi_gpu_bringup_reset(b, generation) == YUDI_GPU_BRINGUP_OK);
    memset(b, 0, sizeof(*b));
}

static void expect_init_invalid(const YudiGpuBringupConfig *bad)
{
    YudiGpuBringup b;
    int rc;

    memset(&b, 0, sizeof(b));
    rc = yudi_gpu_bringup_init(&b, bad);
    CHECK(rc == YUDI_GPU_BRINGUP_INVALID);
    if (rc == YUDI_GPU_BRINGUP_OK) {
        recycle(&b);
        return;
    }
    CHECK(!b.initialized && !b.magic && !b.generation);
    CHECK(!yudi_gpu_bringup_live(&b));
}

static void expect_init_ok(const YudiGpuBringupConfig *good)
{
    YudiGpuBringup b;

    memset(&b, 0, sizeof(b));
    CHECK(yudi_gpu_bringup_init(&b, good) == YUDI_GPU_BRINGUP_OK);
    if (yudi_gpu_bringup_live(&b))
        recycle(&b);
}

static void test_config_and_init(void)
{
    YudiGpuBringupConfig config;
    YudiGpuBringup b;
    uint32_t generation;

    config_init(&config);
    memset(&b, 0, sizeof(b));
    CHECK(yudi_gpu_bringup_init(&b, &config) == YUDI_GPU_BRINGUP_OK);
    CHECK(b.initialized && !b.poisoned && !b.retained && !b.done);
    CHECK(b.next_step == 0 && b.completed_mask == 0);
    CHECK(b.magic == YUDI_GPU_BRINGUP_MAGIC);
    generation = yudi_gpu_bringup_generation(&b);
    CHECK(generation != 0);
    CHECK(yudi_gpu_bringup_live(&b));
    CHECK(!yudi_gpu_bringup_ready(&b));

    /* Duplicate init on a live lifecycle is refused without mutation. */
    CHECK(yudi_gpu_bringup_init(&b, &config) == YUDI_GPU_BRINGUP_STATE);
    CHECK(yudi_gpu_bringup_generation(&b) == generation);
    CHECK(b.initialized && !b.poisoned && !b.done);
    recycle(&b);

    /* A fresh object with an invalid config is refused before any mutation. */
    for (unsigned i = 0; i < 32; ++i) {
        YudiGpuBringupConfig bad = config;

        switch (i) {
        case 0: bad.streams[0].sid = 0x10000u; break;
        case 1: bad.streams[0].mask = 0x10000u; break;
        case 2: bad.streams[0].sid = 0x400u; bad.streams[0].mask = 0x400u; break;
        case 3: bad.streams[1].sid = 0; bad.streams[1].slot = 2; break;
        case 4: bad.streams[1].slot = 0; break;
        case 5: bad.streams[1].slot = 24; break;
        case 6: bad.stream_count = 0; break;
        case 7: bad.stream_count = YUDI_GPU_BRINGUP_MAX_STREAMS + 1; break;
        case 8: bad.sid_bits = 9; break;
        case 9: bad.sid_bits = 17; break;
        case 10: bad.cb_count = 0; break;
        case 11: bad.bank = 21; break;
        case 12: bad.asid = 0x10000u; break;
        case 13: bad.actlr = 0; break;
        case 14: bad.sqe_iova = 0x40000001ull; break;
        case 15: bad.pwrup_iova = 0x40001001ull; break;
        case 16: bad.ring_iova = 0x41000001ull; break;
        case 17: bad.fence_iova = 0x42000001ull; break;
        case 18: bad.scratch_iova = 0x43000001ull; break;
        case 19: bad.fence_word_offset = 2; break;
        case 20: bad.fence_word_offset = 0; break;
        case 21: bad.fence_word_offset = 4096; break;
        case 22: bad.scratch_value = 0; break;
        case 23: bad.me_init_mask = 0; break;
        case 24: bad.hardware_contexts = 0; break;
        case 25: bad.rbbm_busy_mask = 0; break;
        case 26: bad.secure_mode_opcode = 0; break;
        case 27: bad.secure_mode_opcode = 0x80; break;
        case 28: bad.zap_pas_id = 0; break;
        case 29: bad.zap_metadata_phys = 0x90000001ull; break;
        case 30: bad.zap_image_span = 0x3000; break;
        default:
            bad.zap_reserved_phys = bad.zap_metadata_phys;
            bad.zap_reserved_bytes = bad.zap_metadata_bytes;
            break;
        }
        memset(&b, 0, sizeof(b));
        CHECK(yudi_gpu_bringup_init(&b, &bad) == YUDI_GPU_BRINGUP_INVALID);
        CHECK(!b.initialized && !b.magic && !b.generation);
        CHECK(!yudi_gpu_bringup_live(&b));
    }

    /* Invalid arguments are rejected. */
    CHECK(yudi_gpu_bringup_init(0, &config) == YUDI_GPU_BRINGUP_INVALID);
    memset(&b, 0, sizeof(b));
    CHECK(yudi_gpu_bringup_init(&b, 0) == YUDI_GPU_BRINGUP_INVALID);
    CHECK(!yudi_gpu_bringup_live(&b));
    CHECK(yudi_gpu_bringup_generation(0) == 0);
    CHECK(!yudi_gpu_bringup_live(0));
    CHECK(!yudi_gpu_bringup_ready(0));
    CHECK(yudi_gpu_bringup_step(0, YUDI_GPU_BRINGUP_STEP_SMMU, 0) ==
          YUDI_GPU_BRINGUP_INVALID);
    CHECK(yudi_gpu_bringup_reset(0, 1) == YUDI_GPU_BRINGUP_INVALID);
    CHECK(yudi_gpu_bringup_reset(&b, 1) == YUDI_GPU_BRINGUP_STATE);

    /* A non-fresh non-live object cannot be adopted as a new lifecycle. */
    memset(&b, 0, sizeof(b));
    b.retained = 1;
    CHECK(yudi_gpu_bringup_init(&b, &config) == YUDI_GPU_BRINGUP_STATE);
    memset(&b, 0, sizeof(b));
    b.magic = YUDI_GPU_BRINGUP_MAGIC;
    CHECK(yudi_gpu_bringup_init(&b, &config) == YUDI_GPU_BRINGUP_STATE);
}

static void test_positive_sequence(void)
{
    YudiGpuBringupConfig config;
    YudiGpuBringup b;

    config_init(&config);
    memset(&b, 0, sizeof(b));
    CHECK(yudi_gpu_bringup_init(&b, &config) == YUDI_GPU_BRINGUP_OK);
    for (unsigned i = 0; i < YUDI_GPU_BRINGUP_STEP_COUNT; ++i) {
        CHECK(run_step(&b, &config, (YudiGpuBringupStep)i) ==
              YUDI_GPU_BRINGUP_OK);
        CHECK(b.completed_mask == ((UINT32_C(1) << (i + 1u)) - 1u));
        CHECK(b.next_step == i + 1u);
        CHECK(b.retained && !b.poisoned);
        CHECK(b.done == (i + 1u == YUDI_GPU_BRINGUP_STEP_COUNT));
        CHECK(yudi_gpu_bringup_ready(&b) ==
              (i + 1u == YUDI_GPU_BRINGUP_STEP_COUNT));
        CHECK(b.zap_attempts == (i >= YUDI_GPU_BRINGUP_STEP_ZAP ? 1u : 0u));
        CHECK(b.fence_attempts ==
              (i >= YUDI_GPU_BRINGUP_STEP_FENCE ? 1u : 0u));
    }
    CHECK(b.done && yudi_gpu_bringup_live(&b));
    CHECK(run_step(&b, &config, YUDI_GPU_BRINGUP_STEP_FENCE) ==
          YUDI_GPU_BRINGUP_STATE);
    CHECK(yudi_gpu_bringup_init(&b, &config) == YUDI_GPU_BRINGUP_STATE);
    recycle(&b);
}

static void test_skip_and_duplicate(void)
{
    YudiGpuBringupConfig config;
    YudiGpuBringup b;
    YudiGpuBringupEvidence e;

    config_init(&config);
    memset(&b, 0, sizeof(b));
    CHECK(yudi_gpu_bringup_init(&b, &config) == YUDI_GPU_BRINGUP_OK);

    /* Skipping SMMU is refused and changes nothing. */
    CHECK(run_step(&b, &config, YUDI_GPU_BRINGUP_STEP_GBIF) ==
          YUDI_GPU_BRINGUP_STATE);
    CHECK(b.next_step == 0 && b.completed_mask == 0);
    CHECK(!b.retained && !b.poisoned && !b.done && b.failures == 0);

    CHECK(run_step(&b, &config, YUDI_GPU_BRINGUP_STEP_SMMU) ==
          YUDI_GPU_BRINGUP_OK);
    /* Repeating a completed step is refused without erasing evidence. */
    CHECK(run_step(&b, &config, YUDI_GPU_BRINGUP_STEP_SMMU) ==
          YUDI_GPU_BRINGUP_STATE);
    CHECK(b.next_step == 1 && b.completed_mask == 1u && b.retained);
    CHECK(!b.poisoned && b.failures == 0);

    /* Jumping ahead to ZAP is refused. */
    CHECK(run_step(&b, &config, YUDI_GPU_BRINGUP_STEP_ZAP) ==
          YUDI_GPU_BRINGUP_STATE);
    CHECK(b.next_step == 1 && !b.poisoned && b.failures == 0);

    /* An out-of-range step is INVALID, not a poison. */
    memset(&e, 0, sizeof(e));
    CHECK(yudi_gpu_bringup_step(&b, YUDI_GPU_BRINGUP_STEP_COUNT, &e) ==
          YUDI_GPU_BRINGUP_INVALID);
    CHECK(b.next_step == 1 && !b.poisoned);
    CHECK(yudi_gpu_bringup_step(&b, YUDI_GPU_BRINGUP_STEP_GBIF, 0) ==
          YUDI_GPU_BRINGUP_INVALID);

    for (unsigned i = 1; i < YUDI_GPU_BRINGUP_STEP_COUNT; ++i)
        CHECK(run_step(&b, &config, (YudiGpuBringupStep)i) ==
              YUDI_GPU_BRINGUP_OK);
    CHECK(b.done);
    CHECK(run_step(&b, &config, YUDI_GPU_BRINGUP_STEP_FENCE) ==
          YUDI_GPU_BRINGUP_STATE);
    recycle(&b);
}

static void test_smmu_evidence_failures(void)
{
    YudiGpuBringupConfig config;
    YudiGpuBringup b;

    config_init(&config);
    for (unsigned i = 0; i < 21; ++i) {
        YudiGpuBringupEvidence e;

        memset(&b, 0, sizeof(b));
        CHECK(yudi_gpu_bringup_init(&b, &config) == YUDI_GPU_BRINGUP_OK);
        evidence_init(YUDI_GPU_BRINGUP_STEP_SMMU, &config, &e);
        switch (i) {
        case 0: e.actlr_readback = config.actlr ^ 1u; break;
        case 1: e.actlr_delayed = config.actlr ^ 1u; break;
        case 2: e.fsr = 0x2u; break;
        case 3: e.attached_streams = config.stream_count - 1u; break;
        case 4: e.attached_streams = config.stream_count + 1u; break;
        case 5: e.sctlr = 1u; break;
        case 6: e.smr_count_seen ^= 1u; break;
        case 7: e.cb_count_seen ^= 1u; break;
        case 8: e.bank_seen ^= 1u; break;
        case 9: e.asid_seen ^= 1u; break;
        case 10: e.binding_count = config.stream_count - 1u; break;
        case 11: e.binding_count = config.stream_count + 1u; break;
        case 12: e.bindings[0].bound = 0; break;
        case 13: e.bindings[0].sid ^= 1u; break;
        case 14: e.bindings[0].mask ^= 0x100u; break;
        case 15: e.bindings[0].slot ^= 1u; break;
        case 16: e.bindings[1].bound = 0; break;
        case 17: e.bindings[1].sid ^= 1u; break;
        case 18: e.bindings[1].mask ^= 0x100u; break;
        case 19: e.bindings[1].slot ^= 1u; break;
        default: e.attached_streams = 0; break;
        }
        CHECK(yudi_gpu_bringup_step(&b, YUDI_GPU_BRINGUP_STEP_SMMU, &e) ==
              YUDI_GPU_BRINGUP_FAILED);
        CHECK(b.poisoned && b.retained && !b.done);
        CHECK(b.failed_step == YUDI_GPU_BRINGUP_STEP_SMMU);
        CHECK(b.next_step == 0 && b.failures == 1);
        CHECK(!yudi_gpu_bringup_ready(&b));
        recycle(&b);
    }

    /* FSR format bit is not a fault, matching the yudi/diting fault mask. */
    memset(&b, 0, sizeof(b));
    CHECK(yudi_gpu_bringup_init(&b, &config) == YUDI_GPU_BRINGUP_OK);
    {
        YudiGpuBringupEvidence e;

        evidence_init(YUDI_GPU_BRINGUP_STEP_SMMU, &config, &e);
        e.fsr = 0x400u;
        CHECK(yudi_gpu_bringup_step(&b, YUDI_GPU_BRINGUP_STEP_SMMU, &e) ==
              YUDI_GPU_BRINGUP_OK);
        CHECK(!b.poisoned && b.next_step == 1);
    }
    recycle(&b);
}

static void test_gbif_and_cp_evidence_failures(void)
{
    YudiGpuBringupConfig config;
    YudiGpuBringup b;

    config_init(&config);

    /* GBIF requires both halt words released; ACK is not required. */
    for (unsigned i = 0; i < 2; ++i) {
        YudiGpuBringupEvidence e;

        memset(&b, 0, sizeof(b));
        CHECK(yudi_gpu_bringup_init(&b, &config) == YUDI_GPU_BRINGUP_OK);
        advance(&b, &config, 1);
        evidence_init(YUDI_GPU_BRINGUP_STEP_GBIF, &config, &e);
        if (i == 0) e.gbif_halt = 1;
        else e.rbbm_gbif_halt = 0x80000000u;
        CHECK(yudi_gpu_bringup_step(&b, YUDI_GPU_BRINGUP_STEP_GBIF, &e) ==
              YUDI_GPU_BRINGUP_FAILED);
        CHECK(b.poisoned && b.retained &&
              b.failed_step == YUDI_GPU_BRINGUP_STEP_GBIF);
        CHECK(b.next_step == 1 && !b.done);
        recycle(&b);
    }

    /* CP bootstrap requires matching inputs, fault-free drain and idle busy. */
    for (unsigned i = 0; i < 8; ++i) {
        YudiGpuBringupEvidence e;

        memset(&b, 0, sizeof(b));
        CHECK(yudi_gpu_bringup_init(&b, &config) == YUDI_GPU_BRINGUP_OK);
        advance(&b, &config, 2);
        evidence_init(YUDI_GPU_BRINGUP_STEP_CP_ME_INIT, &config, &e);
        switch (i) {
        case 0: e.faulted = 1; break;
        case 1: e.rptr = 11; e.wptr = 12; break;
        case 2: e.rbbm_status = config.rbbm_busy_mask; break;
        case 3: e.sqe_iova_seen ^= 0x1000u; break;
        case 4: e.pwrup_iova_seen ^= 0x4u; break;
        case 5: e.ring_iova_seen ^= 0x1000u; break;
        case 6: e.me_init_mask_seen ^= 1u; break;
        default: e.hardware_contexts_seen ^= 1u; break;
        }
        CHECK(yudi_gpu_bringup_step(&b, YUDI_GPU_BRINGUP_STEP_CP_ME_INIT,
                                    &e) == YUDI_GPU_BRINGUP_FAILED);
        CHECK(b.poisoned && b.retained &&
              b.failed_step == YUDI_GPU_BRINGUP_STEP_CP_ME_INIT);
        CHECK(b.next_step == 2 && !b.done);
        recycle(&b);
    }
}

static void test_zap_failure_poisons_and_requires_reset(void)
{
    YudiGpuBringupConfig config;
    YudiGpuBringup b;
    uint32_t generation;

    config_init(&config);
    for (unsigned i = 0; i < 7; ++i) {
        YudiGpuBringupEvidence e;

        memset(&b, 0, sizeof(b));
        CHECK(yudi_gpu_bringup_init(&b, &config) == YUDI_GPU_BRINGUP_OK);
        advance(&b, &config, 3);
        evidence_init(YUDI_GPU_BRINGUP_STEP_ZAP, &config, &e);
        switch (i) {
        case 0: e.zap_result = 1; break;
        case 1: e.zap_transport = -1; break;
        case 2: e.zap_secure_result = -5; break;
        case 3: e.zap_pas_id_seen = config.zap_pas_id + 1u; break;
        case 4: e.zap_metadata_phys_seen ^= 0x1000u; break;
        case 5: e.zap_reserved_phys_seen ^= 0x1000u; break;
        default: e.zap_image_span_seen ^= 0x1000u; break;
        }
        CHECK(yudi_gpu_bringup_step(&b, YUDI_GPU_BRINGUP_STEP_ZAP, &e) ==
              YUDI_GPU_BRINGUP_FAILED);
        CHECK(b.poisoned && b.retained && !b.done);
        CHECK(b.failed_step == YUDI_GPU_BRINGUP_STEP_ZAP);
        CHECK(b.next_step == 3 && b.failures == 1 && b.zap_attempts == 1);
        CHECK(!yudi_gpu_bringup_ready(&b));
        generation = yudi_gpu_bringup_generation(&b);
        CHECK(generation != 0);

        /* Poison refuses every later step, even with corrected evidence. */
        {
            YudiGpuBringupEvidence good;

            evidence_init(YUDI_GPU_BRINGUP_STEP_ZAP, &config, &good);
            CHECK(yudi_gpu_bringup_step(&b, YUDI_GPU_BRINGUP_STEP_ZAP,
                                        &good) == YUDI_GPU_BRINGUP_STATE);
            CHECK(b.poisoned && b.zap_attempts == 1);
        }
        CHECK(run_step(&b, &config, YUDI_GPU_BRINGUP_STEP_SECURE_MODE) ==
              YUDI_GPU_BRINGUP_STATE);

        /* Guessed/zero generations cannot release the retained lifecycle. */
        CHECK(yudi_gpu_bringup_reset(&b, 0) == YUDI_GPU_BRINGUP_STATE);
        CHECK(yudi_gpu_bringup_reset(&b, generation + 1u) ==
              YUDI_GPU_BRINGUP_STATE);
        CHECK(b.poisoned && b.retained && yudi_gpu_bringup_live(&b));

        CHECK(yudi_gpu_bringup_reset(&b, generation) ==
              YUDI_GPU_BRINGUP_OK);
        CHECK(!yudi_gpu_bringup_live(&b) &&
              yudi_gpu_bringup_generation(&b) == 0);
        CHECK(!b.initialized && !b.poisoned && !b.retained && !b.done);
        CHECK(b.next_step == 0 && b.completed_mask == 0);

        /* After reset no step may resume without a fresh lifecycle. */
        CHECK(run_step(&b, &config, YUDI_GPU_BRINGUP_STEP_SMMU) ==
              YUDI_GPU_BRINGUP_STATE);
        memset(&b, 0, sizeof(b));
    }
}

static void test_fence_unconfirmed_poisons(void)
{
    YudiGpuBringupConfig config;
    YudiGpuBringup b;

    config_init(&config);
    for (unsigned i = 0; i < 12; ++i) {
        YudiGpuBringupEvidence e;

        memset(&b, 0, sizeof(b));
        CHECK(yudi_gpu_bringup_init(&b, &config) == YUDI_GPU_BRINGUP_OK);
        advance(&b, &config, 5);
        evidence_init(YUDI_GPU_BRINGUP_STEP_FENCE, &config, &e);
        switch (i) {
        case 0: e.fence_observed = e.fence_target - 1u; break;
        case 1: e.fence_observed = 0; break;
        case 2: e.scratch_observed ^= 1u; break;
        case 3: e.scratch_expected ^= 1u; break;
        case 4: e.fence_used_idle_only = 1; break;
        case 5: e.fence_faulted = 1; break;
        case 6: e.fence_target = 0; e.fence_observed = 0; break;
        case 7: e.fence_iova_seen ^= 0x1000u; break;
        case 8: e.scratch_iova_seen ^= 0x4u; break;
        case 9: e.fence_word_offset_seen ^= 4u; break;
        case 10: e.fence_bytes_seen ^= 4u; break;
        default: e.scratch_observed = 0; e.fence_observed = e.fence_target; break;
        }
        CHECK(yudi_gpu_bringup_step(&b, YUDI_GPU_BRINGUP_STEP_FENCE, &e) ==
              YUDI_GPU_BRINGUP_FAILED);
        CHECK(b.poisoned && b.retained && !b.done);
        CHECK(b.failed_step == YUDI_GPU_BRINGUP_STEP_FENCE);
        CHECK(b.next_step == 5 && b.failures == 1 &&
              b.fence_attempts == 1);
        CHECK(!yudi_gpu_bringup_ready(&b));
        CHECK(run_step(&b, &config, YUDI_GPU_BRINGUP_STEP_FENCE) ==
              YUDI_GPU_BRINGUP_STATE);
        recycle(&b);
    }
}

static void test_secure_mode_failure(void)
{
    YudiGpuBringupConfig config;
    YudiGpuBringup b;

    config_init(&config);
    for (unsigned i = 0; i < 4; ++i) {
        YudiGpuBringupEvidence e;

        memset(&b, 0, sizeof(b));
        CHECK(yudi_gpu_bringup_init(&b, &config) == YUDI_GPU_BRINGUP_OK);
        advance(&b, &config, 4);
        evidence_init(YUDI_GPU_BRINGUP_STEP_SECURE_MODE, &config, &e);
        switch (i) {
        case 0: e.secure_mode_opcode_seen ^= 1u; break;
        case 1: e.secure_rptr = 13; e.secure_wptr = 14; break;
        case 2: e.secure_rbbm_status = config.rbbm_busy_mask; break;
        default: e.secure_faulted = 1; break;
        }
        CHECK(yudi_gpu_bringup_step(&b, YUDI_GPU_BRINGUP_STEP_SECURE_MODE,
                                    &e) == YUDI_GPU_BRINGUP_FAILED);
        CHECK(b.poisoned && b.retained && !b.done);
        CHECK(b.failed_step == YUDI_GPU_BRINGUP_STEP_SECURE_MODE);
        CHECK(b.next_step == 4 && !yudi_gpu_bringup_ready(&b));
        recycle(&b);
    }
}

static void test_wiped_object_and_unproven_restart(void)
{
    YudiGpuBringupConfig config;
    YudiGpuBringup b;
    uint32_t generation;

    config_init(&config);
    memset(&b, 0, sizeof(b));
    CHECK(yudi_gpu_bringup_init(&b, &config) == YUDI_GPU_BRINGUP_OK);
    advance(&b, &config, 3);
    {
        YudiGpuBringupEvidence e;

        evidence_init(YUDI_GPU_BRINGUP_STEP_ZAP, &config, &e);
        e.zap_result = 1;
        CHECK(yudi_gpu_bringup_step(&b, YUDI_GPU_BRINGUP_STEP_ZAP, &e) ==
              YUDI_GPU_BRINGUP_FAILED);
    }
    generation = yudi_gpu_bringup_generation(&b);
    CHECK(generation != 0 && b.poisoned && b.retained);

    /* Wiping the object does not retire the module's live slot. */
    memset(&b, 0, sizeof(b));
    CHECK(yudi_gpu_bringup_generation(&b) == 0);
    CHECK(!yudi_gpu_bringup_live(&b));
    CHECK(yudi_gpu_bringup_init(&b, &config) == YUDI_GPU_BRINGUP_STATE);
    CHECK(run_step(&b, &config, YUDI_GPU_BRINGUP_STEP_SMMU) ==
          YUDI_GPU_BRINGUP_STATE);
    CHECK(yudi_gpu_bringup_reset(&b, generation + 1u) ==
          YUDI_GPU_BRINGUP_STATE);
    /* The owner that observed the issued generation can retire the wiped
     * object even though its magic/generation bytes are gone. */
    CHECK(yudi_gpu_bringup_reset(&b, generation) == YUDI_GPU_BRINGUP_OK);
    CHECK(!yudi_gpu_bringup_live(&b));

    /* Restart after reset requires a fresh init and the full sequence; there
     * is no proof that lets a later step resume on its own. */
    CHECK(run_step(&b, &config, YUDI_GPU_BRINGUP_STEP_ZAP) ==
          YUDI_GPU_BRINGUP_STATE);
    CHECK(yudi_gpu_bringup_init(&b, &config) == YUDI_GPU_BRINGUP_OK);
    CHECK(yudi_gpu_bringup_generation(&b) != generation);
    CHECK(run_step(&b, &config, YUDI_GPU_BRINGUP_STEP_ZAP) ==
          YUDI_GPU_BRINGUP_STATE);
    CHECK(run_step(&b, &config, YUDI_GPU_BRINGUP_STEP_GBIF) ==
          YUDI_GPU_BRINGUP_STATE);
    advance(&b, &config, YUDI_GPU_BRINGUP_STEP_COUNT);
    CHECK(yudi_gpu_bringup_ready(&b));
    recycle(&b);

    /* Manual field editing is out of contract and does not release the slot. */
    memset(&b, 0, sizeof(b));
    CHECK(yudi_gpu_bringup_init(&b, &config) == YUDI_GPU_BRINGUP_OK);
    generation = yudi_gpu_bringup_generation(&b);
    {
        YudiGpuBringupEvidence e;

        evidence_init(YUDI_GPU_BRINGUP_STEP_SMMU, &config, &e);
        e.fsr = 0x2u;
        CHECK(yudi_gpu_bringup_step(&b, YUDI_GPU_BRINGUP_STEP_SMMU, &e) ==
              YUDI_GPU_BRINGUP_FAILED);
    }
    b.poisoned = 0;
    b.retained = 0;
    b.failures = 0;
    b.failed_step = 0;
    CHECK(yudi_gpu_bringup_init(&b, &config) == YUDI_GPU_BRINGUP_STATE);
    CHECK(yudi_gpu_bringup_reset(&b, generation + 1u) ==
          YUDI_GPU_BRINGUP_STATE);
    CHECK(yudi_gpu_bringup_reset(&b, generation) == YUDI_GPU_BRINGUP_OK);
    memset(&b, 0, sizeof(b));
}

static void test_config_limits(void)
{
    YudiGpuBringupConfig config;
    YudiGpuBringupConfig c;

    config_init(&config);

    /* SMR/CB counts must be nonzero and within the audited array bounds. */
    c = config; c.smr_count = 0; expect_init_invalid(&c);
    c = config; c.smr_count = 1; expect_init_invalid(&c);
    c = config; c.smr_count = 2; expect_init_ok(&c);
    c = config; c.smr_count = YUDI_GPU_BRINGUP_MAX_SMR; expect_init_ok(&c);
    c = config; c.smr_count = YUDI_GPU_BRINGUP_MAX_SMR + 1u;
    expect_init_invalid(&c);
    c = config; c.cb_count = 0; expect_init_invalid(&c);
    c = config; c.cb_count = 1; expect_init_ok(&c);
    c = config; c.cb_count = YUDI_GPU_BRINGUP_MAX_CB; expect_init_ok(&c);
    c = config; c.cb_count = YUDI_GPU_BRINGUP_MAX_CB + 1u;
    expect_init_invalid(&c);
    c = config; c.bank = c.cb_count - 1u; expect_init_ok(&c);
    c = config; c.bank = c.cb_count; expect_init_invalid(&c);
}

static void test_fence_bytes_and_iova_geometry(void)
{
    YudiGpuBringupConfig config;
    YudiGpuBringupConfig c;

    config_init(&config);

    /* fence_bytes and fence_word_offset boundaries. */
    c = config; c.fence_bytes = 0; expect_init_invalid(&c);
    c = config; c.fence_bytes = 1; expect_init_invalid(&c);
    c = config; c.fence_bytes = 2; expect_init_invalid(&c);
    c = config; c.fence_bytes = 3; expect_init_invalid(&c);
    c = config; c.fence_bytes = 4; expect_init_invalid(&c);
    c = config; c.fence_bytes = 8; c.fence_word_offset = 4; expect_init_ok(&c);
    c = config; c.fence_bytes = 4095; expect_init_invalid(&c);
    c = config; c.fence_bytes = 4097; expect_init_invalid(&c);
    c = config; c.fence_word_offset = 0; expect_init_invalid(&c);
    c = config; c.fence_word_offset = 2; expect_init_invalid(&c);
    c = config; c.fence_word_offset = 4096; expect_init_invalid(&c);
    c = config; c.fence_word_offset = 4092; expect_init_ok(&c);

    /* IOVA alignment, interval overlap and 48-bit aperture. */
    c = config; c.scratch_iova = 0x43000001ull; expect_init_invalid(&c);
    c = config; c.ring_iova = c.sqe_iova; expect_init_invalid(&c);
    c = config; c.sqe_iova = 0x40fff000ull; expect_init_ok(&c);
    c = config; c.pwrup_iova = c.fence_iova; expect_init_invalid(&c);
    c = config; c.pwrup_iova = c.fence_iova + c.fence_bytes - 4u;
    expect_init_invalid(&c);
    c = config; c.pwrup_iova = c.fence_iova + c.fence_bytes; expect_init_ok(&c);
    c = config; c.scratch_iova = c.fence_iova; expect_init_invalid(&c);
    c = config; c.scratch_iova = c.fence_iova + c.fence_bytes - 4u;
    expect_init_invalid(&c);
    c = config; c.scratch_iova = c.fence_iova + c.fence_bytes;
    expect_init_ok(&c);
    c = config; c.sqe_iova = c.ring_iova; expect_init_invalid(&c);
    c = config; c.sqe_iova = c.fence_iova; expect_init_invalid(&c);

    c = config; c.sqe_iova = YUDI_TEST_LIMIT - 4096u; expect_init_ok(&c);
    c = config; c.sqe_iova = YUDI_TEST_LIMIT; expect_init_invalid(&c);
    c = config; c.pwrup_iova = YUDI_TEST_LIMIT - 4u; expect_init_ok(&c);
    c = config; c.pwrup_iova = YUDI_TEST_LIMIT; expect_init_invalid(&c);
    c = config; c.ring_iova = YUDI_TEST_LIMIT - 4096u; expect_init_ok(&c);
    c = config; c.ring_iova = YUDI_TEST_LIMIT; expect_init_invalid(&c);
    c = config; c.fence_iova = YUDI_TEST_LIMIT - 4096u; expect_init_ok(&c);
    c = config; c.fence_iova = YUDI_TEST_LIMIT; expect_init_invalid(&c);
    c = config; c.fence_iova = YUDI_TEST_LIMIT - 4096u;
    c.fence_bytes = 8192u; expect_init_invalid(&c);
    c = config; c.scratch_iova = YUDI_TEST_LIMIT - 4u; expect_init_ok(&c);
    c = config; c.scratch_iova = YUDI_TEST_LIMIT; expect_init_invalid(&c);
}

static void test_zap_geometry_limits(void)
{
    YudiGpuBringupConfig config;
    YudiGpuBringupConfig c;

    config_init(&config);

    c = config; c.zap_metadata_bytes = 0; expect_init_invalid(&c);
    c = config; c.zap_metadata_bytes = 1; expect_init_invalid(&c);
    c = config; c.zap_metadata_bytes = 4095; expect_init_invalid(&c);
    c = config; c.zap_metadata_bytes = 4096; expect_init_ok(&c);
    c = config; c.zap_metadata_bytes = 8192; expect_init_ok(&c);
    c = config; c.zap_reserved_bytes = 0; expect_init_invalid(&c);
    c = config; c.zap_reserved_bytes = 1; expect_init_invalid(&c);
    c = config; c.zap_reserved_bytes = 4095; expect_init_invalid(&c);
    c = config; c.zap_reserved_bytes = 4096; expect_init_ok(&c);
    c = config; c.zap_reserved_bytes = 8192; expect_init_ok(&c);
    c = config; c.zap_image_span = 0; expect_init_invalid(&c);
    c = config; c.zap_image_span = 1; expect_init_invalid(&c);
    c = config; c.zap_image_span = 0x1001; expect_init_invalid(&c);
    c = config; c.zap_image_span = 0x2000; expect_init_ok(&c);
    c = config; c.zap_image_span = 0x2001; expect_init_invalid(&c);
    c = config; c.zap_image_span = 0x3000; expect_init_invalid(&c);

    c = config; c.zap_reserved_phys = c.zap_metadata_phys;
    c.zap_reserved_bytes = c.zap_metadata_bytes; expect_init_invalid(&c);
    c = config;
    c.zap_reserved_phys = c.zap_metadata_phys + c.zap_metadata_bytes;
    expect_init_ok(&c);
    c = config;
    c.zap_metadata_phys = c.zap_reserved_phys + c.zap_reserved_bytes;
    expect_init_ok(&c);

    c = config; c.zap_metadata_phys = YUDI_TEST_LIMIT - 4096u;
    expect_init_ok(&c);
    c = config; c.zap_metadata_phys = YUDI_TEST_LIMIT - 4096u;
    c.zap_metadata_bytes = 8192u; expect_init_invalid(&c);
    c = config; c.zap_metadata_phys = YUDI_TEST_LIMIT;
    expect_init_invalid(&c);
    c = config; c.zap_reserved_phys = YUDI_TEST_LIMIT - 8192u;
    expect_init_ok(&c);
    c = config; c.zap_reserved_phys = YUDI_TEST_LIMIT - 4096u;
    expect_init_invalid(&c);
    c = config; c.zap_reserved_phys = YUDI_TEST_LIMIT;
    expect_init_invalid(&c);
}

static void test_zap_platform_ready_prerequisite(void)
{
    YudiGpuBringupConfig config;
    YudiGpuBringup b;
    YudiGpuBringupEvidence e;

    config_init(&config);
    memset(&b, 0, sizeof(b));
    CHECK(yudi_gpu_bringup_init(&b, &config) == YUDI_GPU_BRINGUP_OK);
    advance(&b, &config, 3);
    CHECK(b.retained && !b.poisoned && b.next_step == 3 &&
          b.completed_mask == 7u && b.failures == 0 && b.zap_attempts == 0);

    /* platform_ready == 0 is a prerequisite refusal, not a poison: no attempt,
     * no failed_step, no state transition, and ZAP can be retried. */
    evidence_init(YUDI_GPU_BRINGUP_STEP_ZAP, &config, &e);
    e.zap_platform_ready = 0;
    CHECK(yudi_gpu_bringup_step(&b, YUDI_GPU_BRINGUP_STEP_ZAP, &e) ==
          YUDI_GPU_BRINGUP_PREREQ);
    CHECK(!b.poisoned && b.failures == 0 && b.failed_step == 0);
    CHECK(b.next_step == 3 && b.completed_mask == 7u && !b.done);
    CHECK(b.zap_attempts == 0 && !yudi_gpu_bringup_ready(&b));
    CHECK(yudi_gpu_bringup_live(&b) &&
          yudi_gpu_bringup_generation(&b) != 0);

    e.zap_result = 1;
    e.zap_transport = -1;
    e.zap_secure_result = -1;
    CHECK(yudi_gpu_bringup_step(&b, YUDI_GPU_BRINGUP_STEP_ZAP, &e) ==
          YUDI_GPU_BRINGUP_PREREQ);
    CHECK(!b.poisoned && b.failures == 0 && b.failed_step == 0);
    CHECK(b.next_step == 3 && b.completed_mask == 7u && b.zap_attempts == 0);

    evidence_init(YUDI_GPU_BRINGUP_STEP_ZAP, &config, &e);
    CHECK(yudi_gpu_bringup_step(&b, YUDI_GPU_BRINGUP_STEP_ZAP, &e) ==
          YUDI_GPU_BRINGUP_OK);
    CHECK(b.zap_attempts == 1 && !b.poisoned && b.next_step == 4);
    CHECK(run_step(&b, &config, YUDI_GPU_BRINGUP_STEP_SECURE_MODE) ==
          YUDI_GPU_BRINGUP_OK);
    CHECK(run_step(&b, &config, YUDI_GPU_BRINGUP_STEP_FENCE) ==
          YUDI_GPU_BRINGUP_OK);
    CHECK(yudi_gpu_bringup_ready(&b));
    recycle(&b);

    /* Poison still dominates the prerequisite on an already-poisoned object. */
    memset(&b, 0, sizeof(b));
    CHECK(yudi_gpu_bringup_init(&b, &config) == YUDI_GPU_BRINGUP_OK);
    advance(&b, &config, 3);
    evidence_init(YUDI_GPU_BRINGUP_STEP_ZAP, &config, &e);
    e.zap_result = 1;
    CHECK(yudi_gpu_bringup_step(&b, YUDI_GPU_BRINGUP_STEP_ZAP, &e) ==
          YUDI_GPU_BRINGUP_FAILED);
    CHECK(b.poisoned && b.zap_attempts == 1 && b.failures == 1);
    e.zap_result = 0;
    e.zap_platform_ready = 0;
    CHECK(yudi_gpu_bringup_step(&b, YUDI_GPU_BRINGUP_STEP_ZAP, &e) ==
          YUDI_GPU_BRINGUP_STATE);
    CHECK(b.poisoned && b.zap_attempts == 1 && b.failures == 1);
    recycle(&b);
}

static void test_live_table_capacity(void)
{
    YudiGpuBringupConfig config;
    YudiGpuBringup objects[32];
    YudiGpuBringup extra;
    uint32_t generation;

    config_init(&config);
    memset(objects, 0, sizeof(objects));
    memset(&extra, 0, sizeof(extra));
    for (unsigned i = 0; i < 32; ++i)
        CHECK(yudi_gpu_bringup_init(&objects[i], &config) ==
              YUDI_GPU_BRINGUP_OK);
    CHECK(yudi_gpu_bringup_init(&extra, &config) == YUDI_GPU_BRINGUP_STATE);
    CHECK(!yudi_gpu_bringup_live(&extra));

    generation = yudi_gpu_bringup_generation(&objects[0]);
    CHECK(yudi_gpu_bringup_reset(&objects[0], generation) ==
          YUDI_GPU_BRINGUP_OK);
    CHECK(yudi_gpu_bringup_init(&extra, &config) == YUDI_GPU_BRINGUP_OK);
    CHECK(yudi_gpu_bringup_init(&objects[0], &config) ==
          YUDI_GPU_BRINGUP_STATE);

    for (unsigned i = 0; i < 32; ++i) recycle(&objects[i]);
    recycle(&extra);
}

int main(void)
{
    test_config_and_init();
    test_positive_sequence();
    test_skip_and_duplicate();
    test_smmu_evidence_failures();
    test_gbif_and_cp_evidence_failures();
    test_zap_failure_poisons_and_requires_reset();
    test_fence_unconfirmed_poisons();
    test_secure_mode_failure();
    test_wiped_object_and_unproven_restart();
    test_config_limits();
    test_fence_bytes_and_iova_geometry();
    test_zap_geometry_limits();
    test_zap_platform_ready_prerequisite();
    test_live_table_capacity();

    if (failures) {
        printf("test-yudi-gpu-bringup: %d failure(s)\n", failures);
        return 1;
    }
    printf("test-yudi-gpu-bringup: PASS\n");
    return 0;
}
