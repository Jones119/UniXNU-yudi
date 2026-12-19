/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host tests for the ZAP firmware load/verify/release contract. Fake SCM and
 * fake copy backend only; no firmware bytes, no device access. */
#include "yudi_zap.h"

#include <stdio.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)

typedef struct {
    unsigned copies, zeros, verifies;
    int fail_copy, fail_zero;
    uint64_t copy_phys;
    uint32_t copy_len;
    uint64_t zero_phys;
    uint32_t zero_len;
} Fake;

static int fw_copy(void *cookie, uint64_t phys, const uint8_t *bytes,
                   uint32_t len)
{
    Fake *fake = (Fake *)cookie;

    (void)bytes;
    ++fake->copies;
    fake->copy_phys = phys;
    fake->copy_len = len;
    return fake->fail_copy ? -1 : 0;
}

static int fw_zero(void *cookie, uint64_t phys, uint32_t len)
{
    Fake *fake = (Fake *)cookie;

    ++fake->zeros;
    fake->zero_phys = phys;
    fake->zero_len = len;
    return fake->fail_zero ? -1 : 0;
}

/* Content-derived digest: a swapped segment changes the expected bytes, so
 * the verify -> load binding is exercised with real byte differences. */
static void fw_hash(const uint8_t *bytes, uint32_t len, uint8_t out[32])
{
    uint32_t h = UINT32_C(2166136261);
    uint32_t i;

    for (i = 0; i < len; ++i) {
        h ^= bytes[i];
        h *= UINT32_C(16777619);
    }
    for (i = 0; i < 32u; ++i) {
        out[i] = (uint8_t)(h & 0xffu);
        h = h * UINT32_C(1664525) + UINT32_C(1013904223);
    }
}

static int fw_verify(void *cookie, const uint8_t *bytes, uint32_t len,
                     const uint8_t expected[32])
{
    Fake *fake = (Fake *)cookie;
    uint8_t want[32];

    ++fake->verifies;
    fw_hash(bytes, len, want);
    for (uint32_t i = 0; i < 32u; ++i)
        if (expected[i] != want[i]) return -1;
    return 0;
}

static void make_digest(const uint8_t *bytes, uint32_t len, uint8_t out[32])
{
    fw_hash(bytes, len, out);
}

static void make_fw_ops(YudiZapFwOps *ops, Fake *fake)
{
    memset(ops, 0, sizeof(*ops));
    ops->cookie = fake;
    ops->copy_segment = fw_copy;
    ops->zero_tail = fw_zero;
    ops->verify_digest = fw_verify;
}

static void make_config(YudiZapConfig *config)
{
    memset(config, 0, sizeof(*config));
    config->pas_id = YUDI_ZAP_PAS_GPU;
    config->platform_ready = 1u;
    config->metadata_phys = 0x00100000u;
    config->metadata_bytes = 0x1000u;
    config->reserved_phys = 0x8b91a000u;
    config->reserved_bytes = 0x2000u;
    config->image_span = 0x1000u;
}

static void make_plan(YudiZapPlan *plan)
{
    memset(plan, 0, sizeof(*plan));
    plan->load_count = 1u;
    plan->load_offset = 0x1000u;
    plan->load_filesz = 16u;
    plan->load_memsz = 0x100u;
    plan->load_vaddr = 0u;
    plan->required_span = 0x1000u;
}

static int authorize(YudiGpuStage8Gate *gate)
{
    YudiGpuStage8Auth auth;

    memset(&auth, 0, sizeof(auth));
    auth.magic = YUDI_STAGE8_AUTH_MAGIC;
    auth.version = YUDI_STAGE8_AUTH_VERSION;
    auth.struct_size = YUDI_STAGE8_AUTH_SIZE;
    auth.write_enable = 1u;
    auth.domains = YUDI_STAGE8_DOMAIN_ZAP;
    auth.token = YUDI_STAGE8_AUTH_TOKEN;
    return yudi_stage8_gate_authorize(gate, &auth);
}

static int test_plan(void)
{
    YudiZapConfig config;
    YudiZapPlan elf;
    YudiZapFwPlan fw;
    YudiZapConfig bad;

    make_config(&config);
    make_plan(&elf);
    CHECK(yudi_zap_fw_plan(&config, &elf, 16u, &fw) == YUDI_ZAP_FW_OK);
    CHECK(fw.phys == 0x8b91a000u);
    CHECK(fw.filesz == 16u && fw.memsz == 0x100u && fw.tail == 0xf0u);

    CHECK(yudi_zap_fw_plan(NULL, &elf, 16u, &fw) == YUDI_ZAP_FW_ERR_INPUT);
    CHECK(yudi_zap_fw_plan(&config, NULL, 16u, &fw) == YUDI_ZAP_FW_ERR_INPUT);
    CHECK(yudi_zap_fw_plan(&config, &elf, 16u, NULL) == YUDI_ZAP_FW_ERR_INPUT);
    CHECK(yudi_zap_fw_plan(&config, &elf, 0u, &fw) == YUDI_ZAP_FW_ERR_INPUT);
    CHECK(yudi_zap_fw_plan(&config, &elf, 15u, &fw) == YUDI_ZAP_FW_ERR_INPUT);

    bad = config;
    bad.image_span = 0x80u;
    CHECK(yudi_zap_fw_plan(&bad, &elf, 16u, &fw) == YUDI_ZAP_FW_ERR_LAYOUT);
    bad = config;
    bad.reserved_phys = 0x8b91a100u;
    CHECK(yudi_zap_fw_plan(&bad, &elf, 16u, &fw) == YUDI_ZAP_FW_ERR_LAYOUT);
    {
        YudiZapPlan shifted = elf;
        shifted.load_vaddr = 0x1000u;
        CHECK(yudi_zap_fw_plan(&config, &shifted, 16u, &fw) ==
              YUDI_ZAP_FW_ERR_LAYOUT);
        shifted.load_vaddr = 0x800u;
        CHECK(yudi_zap_fw_plan(&config, &shifted, 16u, &fw) ==
              YUDI_ZAP_FW_ERR_LAYOUT);
    }
    return 0;
}

static int test_run_state(void)
{
    YudiZapFwOps ops;
    YudiZapFwOps partial;
    Fake fake;
    YudiZapOps scm;

    memset(&fake, 0, sizeof(fake));
    make_fw_ops(&ops, &fake);
    CHECK(yudi_zap_fw_run_state(&ops) == YUDI_ZAP_FW_INSTALLED);
    CHECK(yudi_zap_fw_run_state(NULL) == YUDI_ZAP_FW_NOT_RUN);
    partial = ops;
    partial.zero_tail = NULL;
    CHECK(yudi_zap_fw_run_state(&partial) == YUDI_ZAP_FW_NOT_RUN);

    memset(&scm, 0, sizeof(scm));
    CHECK(yudi_zap_scm_state(&scm) == YUDI_ZAP_SCM_NOT_RUN);
    CHECK(yudi_zap_scm_state(NULL) == YUDI_ZAP_SCM_NOT_RUN);
    return 0;
}

static int test_load(void)
{
    YudiZapConfig config;
    YudiZapPlan elf;
    YudiZapFwPlan plan;
    YudiZapFirmware fw;
    YudiZapFwOps ops;
    YudiGpuStage8Gate gate;
    Fake fake;
    uint8_t segment[16];
    uint8_t digest[32];
    uint32_t generation;

    memset(&fake, 0, sizeof(fake));
    memset(&fw, 0, sizeof(fw));
    memset(segment, 0x11, sizeof(segment));
    make_digest(segment, (uint32_t)sizeof(segment), digest);
    make_config(&config);
    make_plan(&elf);
    make_fw_ops(&ops, &fake);
    memset(&gate, 0, sizeof(gate));
    yudi_stage8_gate_init(&gate);
    CHECK(yudi_zap_fw_plan(&config, &elf, (uint32_t)sizeof(segment), &plan) ==
          YUDI_ZAP_FW_OK);

    CHECK(yudi_zap_fw_init(NULL, &gate) == YUDI_ZAP_FW_ERR_INPUT);
    CHECK(yudi_zap_fw_init(&fw, NULL) == YUDI_ZAP_FW_ERR_INPUT);
    CHECK(yudi_zap_fw_init(&fw, &gate) == YUDI_ZAP_FW_OK);
    generation = yudi_zap_fw_generation(&fw);
    CHECK(generation != 0u);
    CHECK(yudi_zap_fw_init(&fw, &gate) == YUDI_ZAP_FW_ERR_STATE);

    /* Missing digest backend is NOT_RUN, not a silent pass. */
    {
        YudiZapFwOps partial = ops;
        partial.verify_digest = NULL;
        CHECK(yudi_zap_fw_verify(&fw, &plan, segment,
                                 (uint32_t)sizeof(segment), digest, &partial) ==
              YUDI_ZAP_FW_ERR_NOT_RUN);
    }
    /* Digest mismatch is a clean rejection. */
    digest[0] ^= 0xffu;
    CHECK(yudi_zap_fw_verify(&fw, &plan, segment, (uint32_t)sizeof(segment),
                             digest, &ops) == YUDI_ZAP_FW_ERR_VERIFY);
    CHECK(fw.verified == 0u && fw.poisoned == 0u && fw.state ==
          YUDI_ZAP_FW_STATE_FRESH);
    digest[0] ^= 0xffu;
    CHECK(yudi_zap_fw_verify(&fw, &plan, segment, (uint32_t)sizeof(segment),
                             digest, &ops) == YUDI_ZAP_FW_OK);
    CHECK(fw.verified == 1u && fw.state == YUDI_ZAP_FW_STATE_VERIFIED);

    /* Default gate: no copy before an explicit ZAP grant. */
    CHECK(yudi_zap_fw_load(&fw, &plan, segment, (uint32_t)sizeof(segment),
                           &ops) == YUDI_ZAP_FW_ERR_AUTH);
    CHECK(fake.copies == 0u && fake.zeros == 0u);

    CHECK(authorize(&gate) == YUDI_STAGE8_OK);
    /* verify(A) does not authorize load(B): the copied bytes must be the ones
     * whose digest verify() accepted. A swap writes nothing. */
    {
        uint8_t other[16];

        memset(other, 0x55, sizeof(other));
        CHECK(yudi_zap_fw_load(&fw, &plan, other, (uint32_t)sizeof(other),
                               &ops) == YUDI_ZAP_FW_ERR_VERIFY);
        CHECK(fake.copies == 0u && fake.zeros == 0u);
    }
    CHECK(yudi_zap_fw_load(&fw, &plan, segment, (uint32_t)sizeof(segment),
                           &ops) == YUDI_ZAP_FW_OK);
    CHECK(fake.copies == 1u && fake.zeros == 1u);
    CHECK(fake.copy_phys == plan.phys && fake.copy_len == plan.filesz);
    CHECK(fake.zero_phys == plan.phys + plan.filesz);
    CHECK(fake.zero_len == plan.tail);
    CHECK(fw.loaded == 1u && fw.state == YUDI_ZAP_FW_STATE_LOADED);
    CHECK(yudi_zap_fw_load(&fw, &plan, segment, (uint32_t)sizeof(segment),
                           &ops) == YUDI_ZAP_FW_ERR_STATE);

    CHECK(yudi_zap_fw_release(&fw, generation + 1u) == YUDI_ZAP_FW_ERR_STATE);
    CHECK(yudi_zap_fw_release(&fw, 0u) == YUDI_ZAP_FW_ERR_STATE);
    CHECK(yudi_zap_fw_release(&fw, generation) == YUDI_ZAP_FW_OK);
    CHECK(yudi_zap_fw_generation(&fw) == 0u && fw.magic == 0u);
    CHECK(yudi_zap_fw_release(&fw, generation) == YUDI_ZAP_FW_ERR_STATE);
    return 0;
}

static int test_retained(void)
{
    YudiZapConfig config;
    YudiZapPlan elf;
    YudiZapFwPlan plan;
    YudiZapFirmware fw;
    YudiZapFwOps ops;
    YudiGpuStage8Gate gate;
    Fake fake;
    uint8_t segment[16];
    uint8_t digest[32];
    uint32_t generation;

    memset(&fake, 0, sizeof(fake));
    fake.fail_copy = 1;
    memset(&fw, 0, sizeof(fw));
    memset(segment, 0x22, sizeof(segment));
    make_digest(segment, (uint32_t)sizeof(segment), digest);
    make_config(&config);
    make_plan(&elf);
    make_fw_ops(&ops, &fake);
    memset(&gate, 0, sizeof(gate));
    yudi_stage8_gate_init(&gate);
    CHECK(authorize(&gate) == YUDI_STAGE8_OK);
    CHECK(yudi_zap_fw_plan(&config, &elf, (uint32_t)sizeof(segment), &plan) ==
          YUDI_ZAP_FW_OK);
    CHECK(yudi_zap_fw_init(&fw, &gate) == YUDI_ZAP_FW_OK);
    generation = yudi_zap_fw_generation(&fw);
    CHECK(yudi_zap_fw_verify(&fw, &plan, segment, (uint32_t)sizeof(segment),
                             digest, &ops) == YUDI_ZAP_FW_OK);
    CHECK(yudi_zap_fw_load(&fw, &plan, segment, (uint32_t)sizeof(segment),
                           &ops) == YUDI_ZAP_FW_ERR_IO);
    CHECK(fw.poisoned == 1u && fw.retained == 1u && fw.failures == 1u);
    CHECK(yudi_zap_fw_load(&fw, &plan, segment, (uint32_t)sizeof(segment),
                           &ops) == YUDI_ZAP_FW_ERR_RETAINED);
    CHECK(yudi_zap_fw_verify(&fw, &plan, segment, (uint32_t)sizeof(segment),
                             digest, &ops) == YUDI_ZAP_FW_ERR_RETAINED);
    CHECK(yudi_zap_fw_release(&fw, generation) == YUDI_ZAP_FW_ERR_RETAINED);
    CHECK(yudi_zap_fw_init(&fw, &gate) == YUDI_ZAP_FW_ERR_STATE);
    return 0;
}

int main(void)
{
    if (test_plan()) return 1;
    if (test_run_state()) return 1;
    if (test_load()) return 1;
    if (test_retained()) return 1;
    printf("PASS: ZAP firmware load/verify/release contract\n");
    return 0;
}
