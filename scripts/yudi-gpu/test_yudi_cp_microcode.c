/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host tests for the CP microcode / SQE queue / real-fence contract. Fake
 * digest and upload backends only; no firmware file, no device access. */
#include "yudi_cp_microcode.h"

#include <stdio.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)

typedef struct {
    unsigned digests, uploads;
    int fail_upload;
    uint64_t upload_iova;
    uint32_t upload_len;
} FakeMc;

/* Content-derived digest: swapping the payload changes the expected bytes, so
 * the verify -> upload binding is exercised with real byte differences. */
static void mc_hash(const uint8_t *bytes, uint32_t len,
                    uint8_t out[YUDI_CP_DIGEST_BYTES])
{
    uint32_t h = UINT32_C(2166136261);
    uint32_t i;

    for (i = 0; i < len; ++i) {
        h ^= bytes[i];
        h *= UINT32_C(16777619);
    }
    for (i = 0; i < YUDI_CP_DIGEST_BYTES; ++i) {
        out[i] = (uint8_t)(h & 0xffu);
        h = h * UINT32_C(1664525) + UINT32_C(1013904223);
    }
}

static int mc_digest(void *cookie, const uint8_t *bytes, uint32_t len,
                     uint8_t out[YUDI_CP_DIGEST_BYTES])
{
    FakeMc *fake = (FakeMc *)cookie;

    ++fake->digests;
    mc_hash(bytes, len, out);
    return 0;
}

static int mc_upload(void *cookie, uint64_t iova, const uint8_t *bytes,
                     uint32_t len)
{
    FakeMc *fake = (FakeMc *)cookie;

    (void)bytes;
    ++fake->uploads;
    fake->upload_iova = iova;
    fake->upload_len = len;
    return fake->fail_upload ? -1 : 0;
}

static void make_ops(YudiCpMicrocodeOps *ops, FakeMc *fake)
{
    memset(ops, 0, sizeof(*ops));
    ops->cookie = fake;
    ops->digest = mc_digest;
    ops->upload = mc_upload;
}

static void make_queue(YudiCpSqeQueue *queue)
{
    memset(queue, 0, sizeof(*queue));
    queue->sqe_instr_base = UINT64_C(0x90000000);
    queue->ring_iova = UINT64_C(0x91000000);
    queue->ring_dwords = 8192u;
    queue->block_dwords = 8u;
    queue->shadow_iova = UINT64_C(0x92000000);
    queue->shadow_bytes = 4u;
    queue->fence_iova = UINT64_C(0x92000000);
    queue->fence_word_offset = 8u;
    queue->fence_bytes = 16u;
    queue->scratch_iova = UINT64_C(0x93000000);
    queue->scratch_bytes = 4u;
    queue->scratch_value = 0xfeedu;
    queue->me_init_mask = 0x94bu;
    queue->hardware_contexts = 3u;
}

static void make_image(YudiCpMicrocodeImage *image, uint8_t *bytes,
                       uint8_t fill)
{
    memset(bytes, fill, 68u);
    memset(image, 0, sizeof(*image));
    image->bytes = bytes;
    image->bytes_len = 68u;
    image->header_bytes = 4u;
    image->iova = UINT64_C(0x90000000);
    /* The expected digest covers the payload only (header skipped). */
    mc_hash(bytes + 4u, 64u, image->digest);
}

static int authorize(YudiGpuStage8Gate *gate)
{
    YudiGpuStage8Auth auth;

    memset(&auth, 0, sizeof(auth));
    auth.magic = YUDI_STAGE8_AUTH_MAGIC;
    auth.version = YUDI_STAGE8_AUTH_VERSION;
    auth.struct_size = YUDI_STAGE8_AUTH_SIZE;
    auth.write_enable = 1u;
    auth.domains = YUDI_STAGE8_DOMAIN_CP;
    auth.token = YUDI_STAGE8_AUTH_TOKEN;
    return yudi_stage8_gate_authorize(gate, &auth);
}

static int test_plan(void)
{
    YudiCpSqeQueue queue;
    YudiCpSqePlan plan;
    YudiCpMicrocodeImage image;
    YudiCpSqeQueue bad;
    uint8_t bytes[68];

    make_queue(&queue);
    make_image(&image, bytes, 0x5au);
    CHECK(yudi_cp_microcode_plan(&image, &queue, &plan) == YUDI_CP_OK);
    CHECK(plan.payload_bytes == 64u && plan.payload_dwords == 16u);
    CHECK(plan.ring_bytes == 32768u && plan.regions == 5u);

    CHECK(yudi_cp_microcode_plan(NULL, &queue, &plan) == YUDI_CP_ERR_INPUT);
    CHECK(yudi_cp_microcode_plan(&image, NULL, &plan) == YUDI_CP_ERR_INPUT);
    CHECK(yudi_cp_microcode_plan(&image, &queue, NULL) == YUDI_CP_ERR_INPUT);

    image.header_bytes = 5u;
    CHECK(yudi_cp_microcode_plan(&image, &queue, &plan) == YUDI_CP_ERR_INPUT);
    image.header_bytes = 4u;
    image.bytes_len = 67u;
    CHECK(yudi_cp_microcode_plan(&image, &queue, &plan) == YUDI_CP_ERR_INPUT);
    image.bytes_len = 68u;
    image.iova = UINT64_C(0x90000001);
    CHECK(yudi_cp_microcode_plan(&image, &queue, &plan) == YUDI_CP_ERR_INPUT);
    image.iova = UINT64_C(0x90000000);
    CHECK(yudi_cp_microcode_plan(&image, &queue, &plan) == YUDI_CP_OK);

    bad = queue;
    bad.sqe_instr_base = UINT64_C(0x90001000);
    CHECK(yudi_cp_microcode_plan(&image, &bad, &plan) == YUDI_CP_ERR_QUEUE);
    bad = queue;
    bad.ring_dwords = 4097u;
    CHECK(yudi_cp_microcode_plan(&image, &bad, &plan) == YUDI_CP_ERR_INPUT);
    bad = queue;
    bad.ring_dwords = 1024u;
    CHECK(yudi_cp_microcode_plan(&image, &bad, &plan) == YUDI_CP_ERR_INPUT);
    bad = queue;
    bad.ring_dwords = 524288u;
    CHECK(yudi_cp_microcode_plan(&image, &bad, &plan) == YUDI_CP_ERR_INPUT);
    bad = queue;
    bad.block_dwords = 4u;
    CHECK(yudi_cp_microcode_plan(&image, &bad, &plan) == YUDI_CP_ERR_INPUT);
    bad = queue;
    bad.block_dwords = 1024u;
    CHECK(yudi_cp_microcode_plan(&image, &bad, &plan) == YUDI_CP_ERR_INPUT);
    bad = queue;
    bad.ring_iova = UINT64_C(0x90000000);
    CHECK(yudi_cp_microcode_plan(&image, &bad, &plan) == YUDI_CP_ERR_QUEUE);
    bad = queue;
    bad.scratch_iova = UINT64_C(0x91000000);
    CHECK(yudi_cp_microcode_plan(&image, &bad, &plan) == YUDI_CP_ERR_QUEUE);
    bad = queue;
    bad.shadow_iova = UINT64_C(0x91000000);
    bad.shadow_bytes = 4u;
    CHECK(yudi_cp_microcode_plan(&image, &bad, &plan) == YUDI_CP_ERR_QUEUE);
    bad = queue;
    bad.fence_word_offset = 0u;
    CHECK(yudi_cp_microcode_plan(&image, &bad, &plan) == YUDI_CP_ERR_QUEUE);
    bad = queue;
    bad.fence_word_offset = 16u;
    CHECK(yudi_cp_microcode_plan(&image, &bad, &plan) == YUDI_CP_ERR_QUEUE);
    bad = queue;
    bad.fence_bytes = 2u;
    CHECK(yudi_cp_microcode_plan(&image, &bad, &plan) == YUDI_CP_ERR_QUEUE);
    bad = queue;
    bad.me_init_mask = 0u;
    CHECK(yudi_cp_microcode_plan(&image, &bad, &plan) == YUDI_CP_ERR_INPUT);
    bad = queue;
    bad.hardware_contexts = 0u;
    CHECK(yudi_cp_microcode_plan(&image, &bad, &plan) == YUDI_CP_ERR_INPUT);
    /* A zero fence value cannot prove a CP write, so it is refused up front. */
    bad = queue;
    bad.scratch_value = 0u;
    CHECK(yudi_cp_microcode_plan(&image, &bad, &plan) == YUDI_CP_ERR_INPUT);
    return 0;
}

static int test_queue_check(void)
{
    YudiCpSqeQueue queue;
    YudiGpuRing ring;
    YudiGpuBo ring_bo;
    YudiGpuBo fence_bo;

    make_queue(&queue);
    memset(&ring, 0, sizeof(ring));
    memset(&ring_bo, 0, sizeof(ring_bo));
    memset(&fence_bo, 0, sizeof(fence_bo));
    CHECK(yudi_cp_queue_check(&queue, NULL) == YUDI_CP_ERR_INPUT);
    CHECK(yudi_cp_queue_check(NULL, &ring) == YUDI_CP_ERR_INPUT);
    CHECK(yudi_cp_queue_check(&queue, &ring) == YUDI_CP_ERR_STATE);

    ring.initialized = 1u;
    ring.programmed = 1u;
    ring.config.ring_bytes = 32768u;
    ring.config.block_bytes = 32u;
    ring.config.fence_word_offset = 8u;
    ring_bo.mapped = 1u;
    ring_bo.iova = queue.ring_iova;
    ring_bo.mapped_bytes = 32768u;
    fence_bo.mapped = 1u;
    fence_bo.iova = queue.fence_iova;
    ring.ring_bo = &ring_bo;
    ring.fence_bo = &fence_bo;
    CHECK(yudi_cp_queue_check(&queue, &ring) == YUDI_CP_OK);

    ring.config.ring_bytes = 16384u;
    CHECK(yudi_cp_queue_check(&queue, &ring) == YUDI_CP_ERR_QUEUE);
    ring.config.ring_bytes = 32768u;
    ring_bo.mapped = 0u;
    CHECK(yudi_cp_queue_check(&queue, &ring) == YUDI_CP_ERR_QUEUE);
    ring_bo.mapped = 1u;
    fence_bo.iova = UINT64_C(0x94000000);
    CHECK(yudi_cp_queue_check(&queue, &ring) == YUDI_CP_ERR_QUEUE);
    fence_bo.iova = queue.fence_iova;
    ring.poisoned = 1u;
    CHECK(yudi_cp_queue_check(&queue, &ring) == YUDI_CP_ERR_STATE);
    return 0;
}

static int test_microcode(void)
{
    YudiCpSqeQueue queue;
    YudiCpSqePlan plan;
    YudiCpMicrocodeImage image;
    YudiCpMicrocode mc;
    YudiCpMicrocodeOps ops;
    YudiGpuStage8Gate gate;
    FakeMc fake;
    uint8_t bytes[68];
    uint32_t generation;

    make_queue(&queue);
    make_image(&image, bytes, 0x5au);
    memset(&fake, 0, sizeof(fake));
    make_ops(&ops, &fake);
    memset(&mc, 0, sizeof(mc));
    memset(&gate, 0, sizeof(gate));
    yudi_stage8_gate_init(&gate);
    CHECK(yudi_cp_microcode_plan(&image, &queue, &plan) == YUDI_CP_OK);

    CHECK(yudi_cp_microcode_init(NULL, &gate) == YUDI_CP_ERR_INPUT);
    CHECK(yudi_cp_microcode_init(&mc, NULL) == YUDI_CP_ERR_INPUT);
    CHECK(yudi_cp_microcode_init(&mc, &gate) == YUDI_CP_OK);
    generation = yudi_cp_microcode_generation(&mc);
    CHECK(generation != 0u);
    CHECK(yudi_cp_microcode_init(&mc, &gate) == YUDI_CP_ERR_STATE);

    /* Missing digest backend is a geometry error, not a pass. */
    {
        YudiCpMicrocodeOps partial = ops;
        partial.digest = NULL;
        CHECK(yudi_cp_microcode_verify(&mc, &image, &plan, &partial) ==
              YUDI_CP_ERR_GEOMETRY);
    }
    /* Digest mismatch is a clean rejection with no state change. */
    image.digest[0] ^= 0xffu;
    CHECK(yudi_cp_microcode_verify(&mc, &image, &plan, &ops) ==
          YUDI_CP_ERR_VERIFY);
    CHECK(mc.verified == 0u && mc.poisoned == 0u &&
          mc.state == YUDI_CP_STATE_FRESH);
    image.digest[0] ^= 0xffu;
    CHECK(yudi_cp_microcode_verify(&mc, &image, &plan, &ops) == YUDI_CP_OK);
    CHECK(mc.verified == 1u && mc.state == YUDI_CP_STATE_VERIFIED);
    CHECK(yudi_cp_microcode_verify(&mc, &image, &plan, &ops) ==
          YUDI_CP_ERR_STATE);

    /* Default gate: upload refuses before any backend call. */
    CHECK(yudi_cp_microcode_upload(&mc, &image, &plan, &ops) ==
          YUDI_CP_ERR_AUTHORITY);
    CHECK(fake.uploads == 0u);

    CHECK(authorize(&gate) == YUDI_STAGE8_OK);

    /* verify(A) does not authorize upload(B): the payload, its length and its
     * IOVA must all match what verify() accepted, and a rejection writes
     * nothing and does not consume the token. */
    {
        uint8_t other[68];
        YudiCpMicrocodeImage swapped;

        make_image(&swapped, other, 0x77u);
        CHECK(yudi_cp_microcode_upload(&mc, &swapped, &plan, &ops) ==
              YUDI_CP_ERR_VERIFY);
        CHECK(fake.uploads == 0u);
        swapped = image;
        swapped.iova = UINT64_C(0x90001000);
        CHECK(yudi_cp_microcode_upload(&mc, &swapped, &plan, &ops) ==
              YUDI_CP_ERR_VERIFY);
        CHECK(fake.uploads == 0u);
        swapped = image;
        swapped.bytes_len = 72u;
        CHECK(yudi_cp_microcode_upload(&mc, &swapped, &plan, &ops) ==
              YUDI_CP_ERR_VERIFY);
        CHECK(fake.uploads == 0u);
    }
    CHECK(yudi_cp_microcode_upload(&mc, &image, &plan, &ops) == YUDI_CP_OK);
    CHECK(fake.uploads == 1u);
    CHECK(fake.upload_iova == image.iova);
    CHECK(fake.upload_len == 64u);
    CHECK(mc.uploaded == 1u && mc.state == YUDI_CP_STATE_UPLOADED);
    CHECK(yudi_cp_microcode_upload(&mc, &image, &plan, &ops) ==
          YUDI_CP_ERR_STATE);

    CHECK(yudi_cp_microcode_release(&mc, generation + 1u) ==
          YUDI_CP_ERR_STATE);
    CHECK(yudi_cp_microcode_release(&mc, 0u) == YUDI_CP_ERR_STATE);
    CHECK(yudi_cp_microcode_release(&mc, generation) == YUDI_CP_OK);
    CHECK(mc.magic == 0u && yudi_cp_microcode_generation(&mc) == 0u);
    return 0;
}

static int test_retained(void)
{
    YudiCpSqeQueue queue;
    YudiCpSqePlan plan;
    YudiCpMicrocodeImage image;
    YudiCpMicrocode mc;
    YudiCpMicrocodeOps ops;
    YudiGpuStage8Gate gate;
    FakeMc fake;
    uint8_t bytes[68];
    uint32_t generation;

    make_queue(&queue);
    make_image(&image, bytes, 0x5au);
    memset(&fake, 0, sizeof(fake));
    fake.fail_upload = 1;
    make_ops(&ops, &fake);
    memset(&mc, 0, sizeof(mc));
    memset(&gate, 0, sizeof(gate));
    yudi_stage8_gate_init(&gate);
    CHECK(authorize(&gate) == YUDI_STAGE8_OK);
    CHECK(yudi_cp_microcode_plan(&image, &queue, &plan) == YUDI_CP_OK);
    CHECK(yudi_cp_microcode_init(&mc, &gate) == YUDI_CP_OK);
    generation = yudi_cp_microcode_generation(&mc);
    CHECK(yudi_cp_microcode_verify(&mc, &image, &plan, &ops) == YUDI_CP_OK);
    CHECK(yudi_cp_microcode_upload(&mc, &image, &plan, &ops) ==
          YUDI_CP_ERR_IO);
    CHECK(mc.poisoned == 1u && mc.retained == 1u && mc.failures == 1u);
    CHECK(yudi_cp_microcode_upload(&mc, &image, &plan, &ops) ==
          YUDI_CP_ERR_RETAINED);
    CHECK(yudi_cp_microcode_verify(&mc, &image, &plan, &ops) ==
          YUDI_CP_ERR_RETAINED);
    CHECK(yudi_cp_microcode_release(&mc, generation) == YUDI_CP_ERR_RETAINED);
    return 0;
}

static int test_fence(void)
{
    YudiCpSqeQueue queue;
    YudiCpFenceEvidence ev;
    YudiCpFenceResult result;

    make_queue(&queue);
    memset(&ev, 0, sizeof(ev));
    ev.fence_iova_seen = queue.fence_iova;
    ev.scratch_iova_seen = queue.scratch_iova;
    ev.fence_word_offset_seen = queue.fence_word_offset;
    ev.fence_bytes_seen = queue.fence_bytes;
    ev.fence_target = 7u;
    ev.fence_observed = 7u;
    ev.scratch_expected = queue.scratch_value;
    ev.scratch_observed = queue.scratch_value;
    memset(&result, 0, sizeof(result));
    CHECK(yudi_cp_fence_confirm(&ev, &queue, &result) == YUDI_CP_OK);
    CHECK(result.target == 7u && result.observed == 7u);
    CHECK(result.scratch == queue.scratch_value);
    CHECK(result.fence_iova == queue.fence_iova);

    CHECK(yudi_cp_fence_confirm(NULL, &queue, &result) == YUDI_CP_ERR_INPUT);
    CHECK(yudi_cp_fence_confirm(&ev, NULL, &result) == YUDI_CP_ERR_INPUT);
    CHECK(yudi_cp_fence_confirm(&ev, &queue, NULL) == YUDI_CP_ERR_INPUT);

    {
        YudiCpFenceEvidence bad = ev;
        bad.idle_only = 1u;
        CHECK(yudi_cp_fence_confirm(&bad, &queue, &result) ==
              YUDI_CP_ERR_FENCE);
        bad = ev;
        bad.fence_faulted = 1u;
        CHECK(yudi_cp_fence_confirm(&bad, &queue, &result) ==
              YUDI_CP_ERR_FAULT);
        bad = ev;
        bad.fence_target = 0u;
        CHECK(yudi_cp_fence_confirm(&bad, &queue, &result) ==
              YUDI_CP_ERR_FENCE);
        bad = ev;
        bad.fence_observed = 6u;
        CHECK(yudi_cp_fence_confirm(&bad, &queue, &result) ==
              YUDI_CP_ERR_FENCE);
        bad = ev;
        bad.scratch_expected = queue.scratch_value + 1u;
        CHECK(yudi_cp_fence_confirm(&bad, &queue, &result) ==
              YUDI_CP_ERR_FENCE);
        bad = ev;
        bad.scratch_observed = 0u;
        CHECK(yudi_cp_fence_confirm(&bad, &queue, &result) ==
              YUDI_CP_ERR_FENCE);
        bad = ev;
        bad.fence_iova_seen = UINT64_C(0x94000000);
        CHECK(yudi_cp_fence_confirm(&bad, &queue, &result) ==
              YUDI_CP_ERR_FENCE);
        bad = ev;
        bad.fence_word_offset_seen = 0u;
        CHECK(yudi_cp_fence_confirm(&bad, &queue, &result) ==
              YUDI_CP_ERR_FENCE);
        bad = ev;
        bad.fence_bytes_seen = 8u;
        CHECK(yudi_cp_fence_confirm(&bad, &queue, &result) ==
              YUDI_CP_ERR_FENCE);
        bad = ev;
        bad.scratch_iova_seen = UINT64_C(0x94000004);
        CHECK(yudi_cp_fence_confirm(&bad, &queue, &result) ==
              YUDI_CP_ERR_FENCE);
    }
    return 0;
}

int main(void)
{
    if (test_plan()) return 1;
    if (test_queue_check()) return 1;
    if (test_microcode()) return 1;
    if (test_retained()) return 1;
    if (test_fence()) return 1;
    printf("PASS: CP microcode/SQE/real-fence contract\n");
    return 0;
}
