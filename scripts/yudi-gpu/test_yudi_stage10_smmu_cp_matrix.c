/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stage 10 SMMU / CP microcode / ZAP error-injection matrix.
 *
 * All register, page-table, digest, upload and segment backends are host
 * fakes. The assertions are the negative invariants:
 *   - SID/SSID conflicts are rejected by the pure plan;
 *   - a fault record is read-only, the first record is sticky and a poisoned
 *     domain refuses detach without writing S2CR;
 *   - a CP image swapped, relocated or re-length'd between verify and upload
 *     is refused without calling upload;
 *   - failed upload/copy poisons and retains, and release stays refused;
 *   - a missing SCM/firmware backend reports NOT_RUN instead of success.
 * No MMIO, firmware file, SCM call or device access. */
#include "yudi_cp_microcode.h"
#include "yudi_smmu_streams.h"
#include "yudi_stage8_authority.h"
#include "yudi_zap.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static YudiGpuStage8Gate stage8_gate(uint32_t domains)
{
    YudiGpuStage8Gate gate;
    YudiGpuStage8Auth auth;

    memset(&gate, 0, sizeof(gate));
    memset(&auth, 0, sizeof(auth));
    yudi_stage8_gate_init(&gate);
    auth.magic = YUDI_STAGE8_AUTH_MAGIC;
    auth.version = YUDI_STAGE8_AUTH_VERSION;
    auth.struct_size = YUDI_STAGE8_AUTH_SIZE;
    auth.write_enable = 1u;
    auth.domains = domains;
    auth.token = YUDI_STAGE8_AUTH_TOKEN;
    CHECK(yudi_stage8_gate_authorize(&gate, &auth) == YUDI_STAGE8_OK);
    return gate;
}

/* ---------------------------------------------------------------- SMMU */

#define SMMU_FAKE_REGS 64u

typedef struct {
    uint32_t off[SMMU_FAKE_REGS];
    uint32_t val[SMMU_FAKE_REGS];
    uint32_t count;
    uint32_t writes;
    uint32_t tlb_calls;
    uint64_t tables[4];
    uint32_t table_count;
    int fail_write_at;
    int fail_alloc_at;
} SmmuFake;

static void smmu_store(SmmuFake *f, uint32_t off, uint32_t val)
{
    for (uint32_t i = 0; i < f->count; ++i) {
        if (f->off[i] == off) {
            f->val[i] = val;
            return;
        }
    }
    if (f->count < SMMU_FAKE_REGS) {
        f->off[f->count] = off;
        f->val[f->count] = val;
        ++f->count;
    }
}

static int smmu_read(void *cookie, uint32_t off, uint32_t *value)
{
    SmmuFake *f = cookie;

    for (uint32_t i = 0; i < f->count; ++i) {
        if (f->off[i] == off) {
            *value = f->val[i];
            return 0;
        }
    }
    *value = 0;
    return 0;
}

static int smmu_write(void *cookie, uint32_t off, uint32_t value)
{
    SmmuFake *f = cookie;

    ++f->writes;
    if (f->fail_write_at && (int)f->writes >= f->fail_write_at) return -1;
    smmu_store(f, off, value);
    return 0;
}

static int smmu_alloc(void *cookie, uint32_t level, uint64_t *phys)
{
    SmmuFake *f = cookie;

    if (f->table_count >= 4u) return -1;
    if (f->fail_alloc_at && (int)f->table_count + 1 >= f->fail_alloc_at)
        return -1;
    f->tables[f->table_count] =
        UINT64_C(0x80000000) + (uint64_t)level * UINT64_C(0x1000);
    *phys = f->tables[f->table_count];
    ++f->table_count;
    return 0;
}

static int smmu_free(void *cookie, uint32_t level, uint64_t phys)
{
    SmmuFake *f = cookie;

    (void)level;
    (void)phys;
    if (f->table_count) --f->table_count;
    return 0;
}

static int smmu_tlb(void *cookie, uint32_t asid)
{
    SmmuFake *f = cookie;

    (void)asid;
    ++f->tlb_calls;
    return 0;
}

static void smmu_io(YudiSmmuStreamIo *io, SmmuFake *f)
{
    memset(io, 0, sizeof(*io));
    io->cookie = f;
    io->read32 = smmu_read;
    io->write32 = smmu_write;
    io->alloc_table = smmu_alloc;
    io->free_table = smmu_free;
    io->tlb_invalidate = smmu_tlb;
}

static YudiSmmuStreamConfig smmu_config(void)
{
    YudiSmmuStreamConfig c;

    memset(&c, 0, sizeof(c));
    c.smr_count = 24u;
    c.cb_count = 21u;
    c.sid_bits = 11u;
    c.ssid_bits = 0u;
    c.cb_base = 0x1f000u;
    c.page_shift = 12u;
    c.bank = 2u;
    c.asid = 5u;
    c.actlr = 0x32bu;
    c.tcr = 0x80803500u;
    c.tcr2 = 6u;
    c.mair0 = 0x004400ffu;
    c.mair1 = 0u;
    c.ttbr0 = UINT64_C(0x80000000);
    c.ttbr1 = 0u;
    c.cbar = 0x0001f300u;
    c.cba2r = 5u;
    c.stream_count = 4u;
    c.streams[0] = (YudiSmmuStreamSpec){0u, 0x400u, 0u, 0u, 0u};
    c.streams[1] = (YudiSmmuStreamSpec){1u, 0x400u, 0u, 0u, 1u};
    c.streams[2] = (YudiSmmuStreamSpec){2u, 0x400u, 0u, 0u, 2u};
    c.streams[3] = (YudiSmmuStreamSpec){5u, 0x400u, 0u, 0u, 3u};
    return c;
}

static void stage10_smmu_matrix(void)
{
    YudiGpuStage8Gate gate = stage8_gate(YUDI_STAGE8_DOMAIN_SMMU);
    YudiSmmuStreamConfig config = smmu_config();
    YudiSmmuStreamConfig bad;
    YudiSmmuStreamPlan plan;
    YudiSmmuDomain domain;
    YudiSmmuStreamIo io;
    SmmuFake f;
    uint32_t writes_before, tables_before;

    /* Conflicts are rejected by the pure plan, before any domain exists. */
    CHECK(yudi_smmu_stream_plan(&config, &plan) == YUDI_SMMU_OK);
    bad = config;
    bad.streams[1].sid = bad.streams[0].sid;
    bad.streams[1].mask = bad.streams[0].mask;
    CHECK(yudi_smmu_stream_plan(&bad, &plan) == YUDI_SMMU_ERR_ROUTE);
    bad = config;
    bad.streams[1].slot = bad.streams[0].slot;
    CHECK(yudi_smmu_stream_plan(&bad, &plan) == YUDI_SMMU_ERR_ROUTE);
    bad = config;
    bad.streams[0].ssid = 1u;
    CHECK(yudi_smmu_stream_plan(&bad, &plan) == YUDI_SMMU_ERR_ROUTE);
    bad = config;
    bad.ssid_bits = 2u;
    bad.streams[0].ssid = 1u;
    bad.streams[0].ssid_mask = 1u;
    CHECK(yudi_smmu_stream_plan(&bad, &plan) == YUDI_SMMU_ERR_ROUTE);
    puts("PASS: stage10 SMMU SID/SSID conflicts rejected before I/O");

    /* Clean lifecycle baseline. */
    memset(&f, 0, sizeof(f));
    smmu_io(&io, &f);
    memset(&domain, 0, sizeof(domain));
    CHECK(yudi_smmu_domain_init(&domain, &gate, &config) == YUDI_SMMU_OK);
    CHECK(yudi_smmu_domain_tables(&domain, &io) == YUDI_SMMU_OK);
    CHECK(yudi_smmu_domain_program(&domain, &io) == YUDI_SMMU_OK);
    CHECK(yudi_smmu_domain_attach(&domain, &io) == YUDI_SMMU_OK);
    CHECK(yudi_smmu_domain_routes_observe(&domain, &io) == YUDI_SMMU_OK);

    /* Fault service is read-only. The first record is sticky even after a
     * second fault and the domain refuses detach with zero writes. */
    smmu_store(&f, YUDI_SMMU_GR0_SGFSR, 0x1u);
    smmu_store(&f, YUDI_SMMU_GR0_SGFSYNR0, 0x2u);
    smmu_store(&f, YUDI_SMMU_GR0_SGFSYNR1, 0x3u);
    writes_before = f.writes;
    CHECK(yudi_smmu_domain_fault(&domain, &io) == YUDI_SMMU_ERR_FAULT);
    CHECK(f.writes == writes_before);
    CHECK(domain.fault.count == 1u && domain.poisoned == 1u);
    CHECK(domain.fault.sgfsr == 0x1u && domain.fault.sgfsynr0 == 0x2u);
    CHECK(domain.fault.candidates == 0xfu);
    smmu_store(&f, YUDI_SMMU_GR0_SGFSR, 0x4u);
    CHECK(yudi_smmu_domain_fault(&domain, &io) == YUDI_SMMU_ERR_FAULT);
    CHECK(f.writes == writes_before);
    CHECK(domain.fault.count == 2u);
    CHECK(domain.fault.sgfsr == 0x1u); /* first record stays */
    {
        uint32_t generation = yudi_smmu_domain_generation(&domain);

        CHECK(yudi_smmu_domain_detach(&domain, &io, generation) ==
              YUDI_SMMU_ERR_STATE);
        CHECK(f.writes == writes_before);
    }
    {
        uint32_t retained = 0u;
        uint32_t generation = yudi_smmu_domain_generation(&domain);

        CHECK(yudi_smmu_domain_destroy(&domain, &io, generation, &retained) ==
              YUDI_SMMU_OK);
        CHECK(retained == 4u);
    }
    puts("PASS: stage10 SMMU fault read-only/sticky, poisoned detach writes 0");

    /* A partial page-table allocation poisons and retains. */
    memset(&f, 0, sizeof(f));
    smmu_io(&io, &f);
    f.fail_alloc_at = 2;
    memset(&domain, 0, sizeof(domain));
    CHECK(yudi_smmu_domain_init(&domain, &gate, &config) == YUDI_SMMU_OK);
    CHECK(yudi_smmu_domain_tables(&domain, &io) == YUDI_SMMU_ERR_IO);
    CHECK(domain.poisoned == 1u && domain.retained == 1u);
    CHECK(domain.table_count == 1u);
    tables_before = domain.table_count;
    {
        uint32_t retained = 0u;
        uint32_t generation = yudi_smmu_domain_generation(&domain);

        CHECK(yudi_smmu_domain_destroy(&domain, &io, generation, &retained) ==
              YUDI_SMMU_OK);
        CHECK(retained == tables_before);
        CHECK(f.table_count == 1u); /* never freed by this module */
    }
    puts("PASS: stage10 SMMU partial tables retained, pages not freed");
}

/* ------------------------------------------------------------ CP microcode */

typedef struct {
    unsigned digests, uploads;
    int fail_upload;
} CpFake;

static void cp_hash(const uint8_t *bytes, uint32_t len, uint8_t out[32])
{
    uint32_t h = UINT32_C(2166136261);

    for (uint32_t i = 0; i < len; ++i) {
        h ^= bytes[i];
        h *= UINT32_C(16777619);
    }
    for (uint32_t i = 0; i < 32u; ++i) {
        out[i] = (uint8_t)(h & 0xffu);
        h = h * UINT32_C(1664525) + UINT32_C(1013904223);
    }
}

static int cp_digest(void *cookie, const uint8_t *bytes, uint32_t len,
                     uint8_t out[32])
{
    CpFake *f = cookie;

    ++f->digests;
    cp_hash(bytes, len, out);
    return 0;
}

static int cp_upload(void *cookie, uint64_t iova, const uint8_t *bytes,
                     uint32_t len)
{
    CpFake *f = cookie;

    (void)iova;
    (void)bytes;
    (void)len;
    ++f->uploads;
    return f->fail_upload ? -1 : 0;
}

static YudiCpMicrocodeOps cp_ops(CpFake *f)
{
    YudiCpMicrocodeOps ops;

    memset(&ops, 0, sizeof(ops));
    ops.cookie = f;
    ops.digest = cp_digest;
    ops.upload = cp_upload;
    return ops;
}

static YudiCpSqeQueue cp_queue(void)
{
    YudiCpSqeQueue q;

    memset(&q, 0, sizeof(q));
    q.sqe_instr_base = UINT64_C(0x90000000);
    q.ring_iova = UINT64_C(0x91000000);
    q.ring_dwords = 8192u;
    q.block_dwords = 8u;
    q.shadow_iova = UINT64_C(0x92000000);
    q.shadow_bytes = 4u;
    q.fence_iova = UINT64_C(0x92000000);
    q.fence_word_offset = 8u;
    q.fence_bytes = 16u;
    q.scratch_iova = UINT64_C(0x93000000);
    q.scratch_bytes = 4u;
    q.scratch_value = 0xfeedu;
    q.me_init_mask = 0x94bu;
    q.hardware_contexts = 3u;
    return q;
}

static void cp_image(YudiCpMicrocodeImage *image, uint8_t *bytes,
                     uint8_t fill)
{
    memset(bytes, fill, 68u);
    memset(image, 0, sizeof(*image));
    image->bytes = bytes;
    image->bytes_len = 68u;
    image->header_bytes = 4u;
    image->iova = UINT64_C(0x90000000);
    cp_hash(bytes + 4u, 64u, image->digest);
}

static void stage10_cp_matrix(void)
{
    YudiGpuStage8Gate gate = stage8_gate(YUDI_STAGE8_DOMAIN_CP);
    YudiCpSqeQueue queue = cp_queue();
    YudiCpSqePlan plan;
    YudiCpMicrocode mc;
    YudiCpMicrocodeImage image, evil;
    YudiCpMicrocodeOps ops;
    CpFake f;
    uint8_t bytes[68];
    unsigned uploads_after_verify;

    cp_image(&image, bytes, 0x5au);
    CHECK(yudi_cp_microcode_plan(&image, &queue, &plan) == YUDI_CP_OK);
    memset(&f, 0, sizeof(f));
    ops = cp_ops(&f);
    memset(&mc, 0, sizeof(mc));
    CHECK(yudi_cp_microcode_init(&mc, &gate) == YUDI_CP_OK);
    CHECK(yudi_cp_microcode_verify(&mc, &image, &plan, &ops) == YUDI_CP_OK);

    /* Swapped buffer keeps the IOVA/length but changes the bytes. */
    evil = image;
    {
        uint8_t other[68];

        memset(other, 0xa5, sizeof(other));
        evil.bytes = other;
        CHECK(yudi_cp_microcode_upload(&mc, &evil, &plan, &ops) ==
              YUDI_CP_ERR_VERIFY);
        CHECK(f.uploads == 0u);
    }
    /* Relocated IOVA after verify. */
    evil = image;
    evil.iova = UINT64_C(0x90001000);
    CHECK(yudi_cp_microcode_upload(&mc, &evil, &plan, &ops) ==
          YUDI_CP_ERR_VERIFY);
    CHECK(f.uploads == 0u);
    /* Changed length after verify. */
    evil = image;
    evil.bytes_len = 64u;
    CHECK(yudi_cp_microcode_upload(&mc, &evil, &plan, &ops) ==
          YUDI_CP_ERR_VERIFY);
    CHECK(f.uploads == 0u);
    uploads_after_verify = f.uploads;
    /* The accepted image still uploads exactly once. */
    CHECK(yudi_cp_microcode_upload(&mc, &image, &plan, &ops) == YUDI_CP_OK);
    CHECK(f.uploads == uploads_after_verify + 1u);
    {
        uint32_t generation = yudi_cp_microcode_generation(&mc);

        CHECK(yudi_cp_microcode_release(&mc, generation) == YUDI_CP_OK);
    }
    puts("PASS: stage10 CP verify token rejects swap/relocate/length change "
         "without upload");

    /* Upload callback failure poisons and retains; no retry, no release. */
    memset(&f, 0, sizeof(f));
    f.fail_upload = 1;
    ops = cp_ops(&f);
    cp_image(&image, bytes, 0x33u);
    CHECK(yudi_cp_microcode_plan(&image, &queue, &plan) == YUDI_CP_OK);
    memset(&mc, 0, sizeof(mc));
    CHECK(yudi_cp_microcode_init(&mc, &gate) == YUDI_CP_OK);
    CHECK(yudi_cp_microcode_verify(&mc, &image, &plan, &ops) == YUDI_CP_OK);
    CHECK(yudi_cp_microcode_upload(&mc, &image, &plan, &ops) ==
          YUDI_CP_ERR_IO);
    CHECK(f.uploads == 1u);
    CHECK(mc.poisoned == 1u && mc.retained == 1u && mc.uploaded == 0u);
    CHECK(yudi_cp_microcode_upload(&mc, &image, &plan, &ops) ==
          YUDI_CP_ERR_RETAINED);
    CHECK(f.uploads == 1u);
    {
        uint32_t generation = yudi_cp_microcode_generation(&mc);

        CHECK(yudi_cp_microcode_release(&mc, generation) ==
              YUDI_CP_ERR_RETAINED);
    }
    puts("PASS: stage10 CP upload failure retained, no retry/release");

    /* Missing digest backend is a geometry refusal before any write. */
    {
        YudiCpMicrocodeOps broken = cp_ops(&f);
        YudiCpMicrocode mc2;

        broken.digest = NULL;
        memset(&mc2, 0, sizeof(mc2));
        CHECK(yudi_cp_microcode_init(&mc2, &gate) == YUDI_CP_OK);
        CHECK(yudi_cp_microcode_verify(&mc2, &image, &plan, &broken) ==
              YUDI_CP_ERR_GEOMETRY);
    }
}

/* ------------------------------------------------------------ ZAP firmware */

typedef struct {
    unsigned copies, zeros, verifies;
    int fail_copy, fail_zero;
} ZapFake;

static int zap_copy(void *cookie, uint64_t phys, const uint8_t *bytes,
                    uint32_t len)
{
    ZapFake *f = cookie;

    (void)phys;
    (void)bytes;
    (void)len;
    ++f->copies;
    return f->fail_copy ? -1 : 0;
}

static int zap_zero(void *cookie, uint64_t phys, uint32_t len)
{
    ZapFake *f = cookie;

    (void)phys;
    (void)len;
    ++f->zeros;
    return f->fail_zero ? -1 : 0;
}

static int zap_verify(void *cookie, const uint8_t *bytes, uint32_t len,
                      const uint8_t expected[32])
{
    ZapFake *f = cookie;
    uint8_t want[32];

    ++f->verifies;
    cp_hash(bytes, len, want);
    for (uint32_t i = 0; i < 32u; ++i)
        if (expected[i] != want[i]) return -1;
    return 0;
}

static YudiZapFwOps zap_ops(ZapFake *f)
{
    YudiZapFwOps ops;

    memset(&ops, 0, sizeof(ops));
    ops.cookie = f;
    ops.copy_segment = zap_copy;
    ops.zero_tail = zap_zero;
    ops.verify_digest = zap_verify;
    return ops;
}

static void stage10_zap_matrix(void)
{
    YudiGpuStage8Gate gate = stage8_gate(YUDI_STAGE8_DOMAIN_ZAP);
    YudiZapConfig config;
    YudiZapPlan plan;
    YudiZapFwPlan fwplan;
    YudiZapFirmware fw;
    YudiZapFwOps ops;
    ZapFake f;
    uint8_t segment[16];
    uint8_t digest[32];

    memset(&config, 0, sizeof(config));
    config.pas_id = YUDI_ZAP_PAS_GPU;
    config.platform_ready = 1u;
    config.metadata_phys = 0x00100000u;
    config.metadata_bytes = 0x1000u;
    config.reserved_phys = 0x8b91a000u;
    config.reserved_bytes = 0x2000u;
    config.image_span = 0x1000u;
    memset(&plan, 0, sizeof(plan));
    plan.load_count = 1u;
    plan.load_offset = 0x1000u;
    plan.load_filesz = 16u;
    plan.load_memsz = 0x100u;
    plan.load_vaddr = 0u;
    plan.required_span = 0x1000u;
    memset(segment, 0x5a, sizeof(segment));
    cp_hash(segment, sizeof(segment), digest);
    CHECK(yudi_zap_fw_plan(&config, &plan, sizeof(segment), &fwplan) ==
          YUDI_ZAP_FW_OK);
    CHECK(fwplan.tail == 0xf0u);

    /* No firmware backend: NOT_RUN, not a silent success. */
    memset(&f, 0, sizeof(f));
    ops = zap_ops(&f);
    ops.copy_segment = NULL;
    ops.verify_digest = NULL;
    memset(&fw, 0, sizeof(fw));
    CHECK(yudi_zap_fw_init(&fw, &gate) == YUDI_ZAP_FW_OK);
    CHECK(yudi_zap_fw_verify(&fw, &fwplan, segment, sizeof(segment), digest,
                             &ops) == YUDI_ZAP_FW_ERR_NOT_RUN);
    CHECK(yudi_zap_fw_run_state(&ops) == YUDI_ZAP_FW_NOT_RUN);
    {
        uint32_t generation = yudi_zap_fw_generation(&fw);

        CHECK(yudi_zap_fw_release(&fw, generation) == YUDI_ZAP_FW_OK);
    }

    /* Digest mismatch is a clean rejection: no copy, no poison. */
    ops = zap_ops(&f);
    memset(&fw, 0, sizeof(fw));
    CHECK(yudi_zap_fw_init(&fw, &gate) == YUDI_ZAP_FW_OK);
    digest[0] ^= 0xffu;
    CHECK(yudi_zap_fw_verify(&fw, &fwplan, segment, sizeof(segment), digest,
                             &ops) == YUDI_ZAP_FW_ERR_VERIFY);
    CHECK(f.copies == 0u && fw.poisoned == 0u && fw.retained == 0u);
    digest[0] ^= 0xffu;
    CHECK(yudi_zap_fw_verify(&fw, &fwplan, segment, sizeof(segment), digest,
                             &ops) == YUDI_ZAP_FW_OK);

    /* Copy failure after verify poisons/retains; release is refused. */
    f.fail_copy = 1;
    CHECK(yudi_zap_fw_load(&fw, &fwplan, segment, sizeof(segment), &ops) ==
          YUDI_ZAP_FW_ERR_IO);
    CHECK(f.copies == 1u && fw.poisoned == 1u && fw.retained == 1u);
    CHECK(fw.loaded == 0u);
    CHECK(yudi_zap_fw_load(&fw, &fwplan, segment, sizeof(segment), &ops) ==
          YUDI_ZAP_FW_ERR_RETAINED);
    CHECK(f.copies == 1u);
    {
        uint32_t generation = yudi_zap_fw_generation(&fw);

        CHECK(yudi_zap_fw_release(&fw, generation) == YUDI_ZAP_FW_ERR_RETAINED);
    }
    puts("PASS: stage10 ZAP NOT_RUN/verify-mismatch/copy-failure retained");
}

int main(void)
{
    stage10_smmu_matrix();
    stage10_cp_matrix();
    stage10_zap_matrix();
    puts("PASS: stage10 SMMU/CP/ZAP error-injection matrix (host-only)");
    return 0;
}
