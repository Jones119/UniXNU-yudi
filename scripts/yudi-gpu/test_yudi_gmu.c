/* Host tests for the yudi/gen7 GMU slice. No hardware or IOKit access. */
#include "yudi_gmu.h"
#include "AdrenoFirmware.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define GMU_WORDS 0x30000
#define PDC_WORDS 0x2000
#define WRITE_TRACE_CAP 128u

enum { W_GMU, W_RSCC, W_PDC, W_GPU, W_CX_MISC, W_COUNT };
typedef struct {
    unsigned window;
    uint32_t reg, value;
} WriteTrace;

typedef struct {
    uint32_t regs[W_COUNT][GMU_WORDS];
    size_t bytes[W_COUNT];
    unsigned writes, loads, preallocs, waits, fences;
    unsigned last_wait_us, bad_wait_us, release_after_ddr_commit;
    unsigned fail_window, fail_reg;
    int fail_io, fail_write_only;
    int fw_ready, hfi_ready;
    int reject_load, reject_prealloc, ddr_commit_rc, barrier_rc;
    unsigned ddr_commit_calls;
    uint32_t ddr_commit_ib_kbps;
    uint32_t last_write_reg, last_write_value;
    uint32_t log_wptr_retention;
    unsigned prepare_writes;
    WriteTrace trace[WRITE_TRACE_CAP];
    unsigned trace_dropped;
    struct { unsigned region; uint32_t address; size_t bytes; } loaded[32];
    struct { unsigned region, persistent; uint32_t address, bytes; } prealloc[32];
} Fake;

static int fake_write(void *cookie, unsigned window, uint32_t reg, uint32_t value)
{
    Fake *f = cookie;
    CHECK(window < W_COUNT);
    if (f->fail_io && window == f->fail_window && reg == f->fail_reg)
        return -1;
    if ((size_t)reg * 4 + 4 > f->bytes[window])
        return -2;
    f->regs[window][reg] = value;
    f->writes++;
    if (f->writes <= WRITE_TRACE_CAP) {
        f->trace[f->writes - 1].window = window;
        f->trace[f->writes - 1].reg = reg;
        f->trace[f->writes - 1].value = value;
    } else {
        f->trace_dropped++;
    }
    f->last_write_reg = reg;
    f->last_write_value = value;
    if (window == W_GMU && reg == YUDI_GMU_CM3_SYSRESET && value == 0) {
        if (f->ddr_commit_calls) ++f->release_after_ddr_commit;
        if (f->fw_ready)
            f->regs[W_GMU][YUDI_GMU_CM3_FW_INIT_RESULT] = 0x100;
    }
    if (window == W_GMU && reg == YUDI_GMU_HFI_CTRL_INIT && value == 1 && f->hfi_ready)
        f->regs[W_GMU][YUDI_GMU_HFI_CTRL_STATUS] = 1;
    return 0;
}

static int fake_read(void *cookie, unsigned window, uint32_t reg, uint32_t *value)
{
    Fake *f = cookie;
    CHECK(window < W_COUNT && value);
    if (f->fail_io && !f->fail_write_only &&
        window == f->fail_window && reg == f->fail_reg)
        return -1;
    if ((size_t)reg * 4 + 4 > f->bytes[window])
        return -2;
    *value = f->regs[window][reg];
    return 0;
}

static int fake_barrier(void *cookie) { Fake *f = cookie; return f->barrier_rc; }
static int fake_ddr_commit(void *cookie, uint32_t ib_kbps)
{
    Fake *f = cookie;
    ++f->ddr_commit_calls;
    f->ddr_commit_ib_kbps = ib_kbps;
    return f->ddr_commit_rc;
}
static void fake_wait(void *cookie, unsigned us)
{
    Fake *f = cookie;
    f->waits++;
    f->last_wait_us = us;
    if (us != 100) ++f->bad_wait_us;
}
static int fake_load(void *cookie, unsigned region, uint32_t address,
                     const void *data, size_t bytes)
{
    Fake *f = cookie;
    CHECK(data && bytes);
    if (f->reject_load) return -3;
    CHECK(f->loads < 32);
    f->loaded[f->loads].region = region;
    f->loaded[f->loads].address = address;
    f->loaded[f->loads].bytes = bytes;
    f->loads++;
    return 0;
}

static int fake_prealloc(void *cookie, unsigned region, uint32_t address,
                         uint32_t bytes, unsigned persistent)
{
    Fake *f = cookie;
    if (f->reject_prealloc) return -4;
    CHECK(f->preallocs < 32);
    f->prealloc[f->preallocs].region = region;
    f->prealloc[f->preallocs].address = address;
    f->prealloc[f->preallocs].bytes = bytes;
    f->prealloc[f->preallocs].persistent = persistent;
    f->preallocs++;
    return 0;
}

static void init(Fake *f)
{
    memset(f, 0, sizeof(*f));
    for (unsigned i = 0; i < W_COUNT; ++i) f->bytes[i] = sizeof(f->regs[i]);
    f->bytes[W_PDC] = PDC_WORDS * 4;
    f->fw_ready = f->hfi_ready = 1;
    f->log_wptr_retention = 0x12340;
    f->regs[W_GMU][YUDI_GMU_CM3_SYSRESET] = 1;
    f->regs[W_GMU][YUDI_GMU_GENERAL_9] = f->log_wptr_retention;
}

static YudiGmuOps ops(Fake *f)
{
    YudiGmuOps o;
    memset(&o, 0, sizeof(o));
    o.cookie = f;
    o.read32 = fake_read;
    o.write32 = fake_write;
    o.barrier = fake_barrier;
    o.ddr_commit = fake_ddr_commit;
    o.wait_us = fake_wait;
    o.load_block = fake_load;
    o.prealloc_block = fake_prealloc;
    return o;
}

static YudiGmuConfig config(const uint8_t *fw, size_t bytes)
{
    YudiGmuConfig c;
    memset(&c, 0, sizeof(c));
    c.firmware = fw;
    c.firmware_bytes = bytes;
    c.hfi_table_iova = 0x60100000;
    c.log_iova = 0x60104000;
    c.chipid = 0x7030002;
    c.prerequisites_ready = 1;
    c.poll_count = 100;
    return c;
}

typedef struct {
    unsigned window;
    uint32_t reg, value;
    unsigned check_value;
} PrepareStep;

/* Ordered prepare contract. The count comes from this table, not a hardcoded
 * total: every actual write must match the next step, so an extra or missing
 * write is detected at its position. GENERAL_9 is the retained log write
 * pointer and is checked by test_yudi_gmu_prepare.c with a nonzero sentinel. */
static const PrepareStep kPrepareSteps[] = {
    {W_GMU, YUDI_GMU_CM3_FALNEXT_INTF, 1, 1},
    {W_GMU, YUDI_GMU_CM3_FAL_INTF, 1, 1},
    {W_CX_MISC, YUDI_GPU_CX_MISC_TCM_RET_CNTL, 1, 1},
    {W_GMU, YUDI_GMU_CM3_FW_INIT_RESULT, 0, 1},
    {W_GMU, YUDI_GMU_CM3_BOOT_CONFIG, 0x2, 1},
    {W_GMU, YUDI_GMU_HFI_QTBL_ADDR, 0, 0},
    {W_GMU, YUDI_GMU_HFI_QTBL_INFO, 1, 1},
    {W_GMU, YUDI_GMU_AHB_FENCE_RANGE_0, 0x80c808a0u, 1},
    {W_GMU, YUDI_GMU_CM3_CFG, 0x4052, 1},
    {W_GPU, YUDI_GPU_GBIF_HALT, 0, 1},
    {W_GMU, YUDI_GMU_GENERAL_9, 0, 0},
    {W_GMU, YUDI_GMU_GENERAL_10, 0, 0},
    {W_GMU, YUDI_GMU_GENERAL_8, 0, 0},
    {W_GMU, YUDI_GMU_SYS_BUS_CONFIG, 0x1, 1},
    {W_GMU, YUDI_GMU_ICACHE_CONFIG, 0x1, 1},
    {W_GMU, YUDI_GMU_DCACHE_CONFIG, 0x1, 1},
};

static void check_prepare_trace(const Fake *f, const YudiGmuConfig *c)
{
    const unsigned count = sizeof(kPrepareSteps) / sizeof(kPrepareSteps[0]);
    CHECK(f->trace_dropped == 0);
    CHECK(f->writes == count);
    for (unsigned i = 0; i < count; ++i) {
        const PrepareStep *expected = &kPrepareSteps[i];
        const WriteTrace *actual = &f->trace[i];
        CHECK(actual->window == expected->window);
        CHECK(actual->reg == expected->reg);
        if (expected->check_value)
            CHECK(actual->value == expected->value);
    }
    CHECK(f->trace[5].value == (uint32_t)c->hfi_table_iova);
    CHECK(f->trace[11].value ==
          yudi_gmu_prepare_chipid(c->chipid, c->gen7_6_0));
    CHECK(f->trace[12].value == yudi_gmu_prepare_log_value(c->log_iova));
    CHECK(f->trace[10].value == f->log_wptr_retention);
}

static void prepare_checked(Fake *f, YudiGmuDevice *d,
                            const YudiGmuConfig *c, YudiGmuResult *r)
{
    YudiGmuOps o = ops(f);
    CHECK(yudi_gmu_prepare(d, &o, c, r) == YUDI_GMU_OK);
    check_prepare_trace(f, c);
    f->prepare_writes = f->writes;
}

static void check_no_write_since(const Fake *f, unsigned since)
{
    CHECK(f->trace_dropped == 0);
    CHECK(f->writes == since);
}

static void check_only_cm3_release_since(const Fake *f, unsigned since)
{
    CHECK(f->trace_dropped == 0);
    CHECK(f->writes == since + 1);
    CHECK(f->trace[since].window == W_GMU);
    CHECK(f->trace[since].reg == YUDI_GMU_CM3_SYSRESET);
    CHECK(f->trace[since].value == 0);
}

static void test_success(void)
{
    Fake f; init(&f);
    YudiGmuOps o = ops(&f);
    YudiGmuDevice d; YudiGmuResult r;
    YudiGmuConfig c = config((const uint8_t *)"not-used", 8);
    yudi_gmu_init(&d);
    d.firmware_loaded = 1; /* real payload loading is tested below */
    prepare_checked(&f, &d, &c, &r);
    CHECK(yudi_gmu_start(&d, &o, 781250, 100, &r) == YUDI_GMU_OK);
    check_only_cm3_release_since(&f, f.prepare_writes);
    unsigned after_release = f.writes;
    CHECK(yudi_gmu_start_hfi(&d, &o, 100, &r) == YUDI_GMU_OK);
    CHECK(f.writes == after_release + 1);
    CHECK(f.trace[after_release].window == W_GMU);
    CHECK(f.trace[after_release].reg == YUDI_GMU_HFI_CTRL_INIT);
    CHECK(f.trace[after_release].value == 1);
    CHECK(f.regs[W_GMU][YUDI_GMU_CM3_BOOT_CONFIG] == 2);
    CHECK(f.regs[W_GMU][YUDI_GMU_HFI_QTBL_ADDR] == c.hfi_table_iova);
    CHECK(f.regs[W_GMU][YUDI_GMU_HFI_QTBL_INFO] == 1);
    CHECK(f.regs[W_GMU][YUDI_GMU_CM3_CFG] == 0x4052);
    CHECK(f.regs[W_GMU][YUDI_GMU_AHB_FENCE_RANGE_0] == 0x80c808a0u);
    CHECK(f.regs[W_GMU][YUDI_GMU_SYS_BUS_CONFIG] == 1);
    CHECK(r.fw_init_result == 0x100 && r.hfi_status == 1);
    CHECK(d.poisoned == 0 && r.stage == YUDI_GMU_STAGE_HFI);
    unsigned writes = f.writes;
    CHECK(yudi_gmu_start(&d, &o, 781250, 1, &r) == YUDI_GMU_OK);
    CHECK(yudi_gmu_start_hfi(&d, &o, 1, &r) == YUDI_GMU_OK);
    CHECK(f.writes == writes);
}

static void test_prepare_requires_loaded_firmware(void)
{
    Fake f; init(&f);
    YudiGmuOps o = ops(&f);
    YudiGmuDevice d; YudiGmuResult r;
    YudiGmuConfig c = config(NULL, 0);
    yudi_gmu_init(&d);
    CHECK(yudi_gmu_prepare(&d, &o, &c, &r) == YUDI_GMU_INVALID);
    CHECK(f.writes == 0 && r.stage == YUDI_GMU_STAGE_FW_LOAD);
    CHECK(yudi_gmu_start(&d, &o, 781250, 1, &r) == YUDI_GMU_INVALID);
}

static void test_prerequisite_and_validation(void)
{
    Fake f; init(&f);
    YudiGmuOps o = ops(&f);
    YudiGmuDevice d; YudiGmuResult r;
    YudiGmuConfig c = config(NULL, 0);
    yudi_gmu_init(&d);
    c.prerequisites_ready = 0;
    CHECK(yudi_gmu_prepare(&d, &o, &c, &r) == YUDI_GMU_PREREQUISITE);
    CHECK(f.writes == 0 && r.stage == YUDI_GMU_STAGE_PREREQUISITE);
    c.prerequisites_ready = 1; d.firmware_loaded = 1; c.hfi_table_iova = 0x1001;
    CHECK(yudi_gmu_prepare(&d, &o, &c, &r) == YUDI_GMU_INVALID);
    c.hfi_table_iova = 0x60100000; c.poll_count = 100000;
    CHECK(yudi_gmu_prepare(&d, &o, &c, &r) == YUDI_GMU_INVALID);
    c.poll_count = 100; c.hfi_table_iova = UINT64_C(0x100000000) + 0x60100000;
    CHECK(yudi_gmu_prepare(&d, &o, &c, &r) == YUDI_GMU_INVALID);
}

static void test_timeouts_and_poison(void)
{
    Fake f; init(&f); f.fw_ready = 0;
    YudiGmuOps o = ops(&f); YudiGmuDevice d; YudiGmuResult r;
    YudiGmuConfig c = config(NULL, 0);
    yudi_gmu_init(&d); d.firmware_loaded = 1;
    prepare_checked(&f, &d, &c, &r);
    CHECK(yudi_gmu_start(&d, &o, 781250, 3, &r) == YUDI_GMU_TIMEOUT);
    check_only_cm3_release_since(&f, f.prepare_writes);
    CHECK(d.poisoned == 1 && r.stage == YUDI_GMU_STAGE_FW_INIT);
    CHECK(r.last_register == YUDI_GMU_CM3_FW_INIT_RESULT && r.polls == 3);
    CHECK(yudi_gmu_start_hfi(&d, &o, 1, &r) == YUDI_GMU_POISONED);
    CHECK(yudi_gmu_prepare(&d, &o, &c, &r) == YUDI_GMU_POISONED);
    CHECK(d.poisoned == 1 && d.prepared == 1);
    CHECK(yudi_gmu_load_firmware(&d, &o, NULL, 0, &r) == YUDI_GMU_POISONED);

    init(&f); f.hfi_ready = 0;
    o = ops(&f); yudi_gmu_init(&d); memset(&r, 0, sizeof(r));
    d.firmware_loaded = 1;
    prepare_checked(&f, &d, &c, &r);
    CHECK(yudi_gmu_start(&d, &o, 781250, 2, &r) == YUDI_GMU_OK);
    check_only_cm3_release_since(&f, f.prepare_writes);
    unsigned after_release = f.writes;
    CHECK(yudi_gmu_start_hfi(&d, &o, 4, &r) == YUDI_GMU_TIMEOUT);
    CHECK(f.writes == after_release + 1);
    CHECK(f.trace[after_release].window == W_GMU);
    CHECK(f.trace[after_release].reg == YUDI_GMU_HFI_CTRL_INIT);
    CHECK(f.trace[after_release].value == 1);
    CHECK(d.poisoned == 1 && r.stage == YUDI_GMU_STAGE_HFI_STATUS && r.polls == 4);
}

static void test_io_failure_and_bounds(void)
{
    Fake f; init(&f); f.fail_io = 1; f.fail_window = W_GMU; f.fail_reg = YUDI_GMU_CM3_CFG;
    YudiGmuOps o = ops(&f); YudiGmuDevice d; YudiGmuResult r;
    YudiGmuConfig c = config(NULL, 0);
    yudi_gmu_init(&d); d.firmware_loaded = 1;
    CHECK(yudi_gmu_prepare(&d, &o, &c, &r) == YUDI_GMU_IO);
    CHECK(d.poisoned == 1 && r.last_register == YUDI_GMU_CM3_CFG);
    init(&f); f.bytes[W_GMU] = 0x1000;
    o = ops(&f); yudi_gmu_init(&d); d.firmware_loaded = 1;
    CHECK(yudi_gmu_prepare(&d, &o, &c, &r) == YUDI_GMU_IO);
}

static void synthetic_prealloc_image(uint8_t image[32], uint32_t bytes2)
{
    uint32_t values[8] = {0x60000000, 0, 7, 0x1000,
                          0x60000000, 0, 7, bytes2};
    for (unsigned i = 0; i < 8; ++i)
        for (unsigned k = 0; k < 4; ++k) image[i * 4 + k] = (uint8_t)(values[i] >> (8 * k));
}

static void test_prealloc_dedup_and_conflict(void)
{
    uint8_t image[32];
    synthetic_prealloc_image(image, 0x1000);
    Fake f; init(&f);
    YudiGmuOps o = ops(&f); YudiGmuDevice d; YudiGmuResult r;
    yudi_gmu_init(&d); memset(&r, 0, sizeof(r));
    CHECK(yudi_gmu_load_firmware(&d, &o, image, sizeof(image), &r) == YUDI_GMU_OK);
    CHECK(f.preallocs == 1 && d.prealloc_count == 1 && r.prealloc_requests == 1);

    synthetic_prealloc_image(image, 0x2000);
    init(&f); o = ops(&f); yudi_gmu_init(&d); memset(&r, 0, sizeof(r));
    CHECK(yudi_gmu_load_firmware(&d, &o, image, sizeof(image), &r) == YUDI_GMU_FIRMWARE);
    CHECK(d.poisoned == 1 && f.preallocs == 1);

    uint32_t values[4] = {0x80000000, 0, 1, 0x1000};
    for (unsigned i = 0; i < 4; ++i)
        for (unsigned k = 0; k < 4; ++k) image[i * 4 + k] = (uint8_t)(values[i] >> (8 * k));
    init(&f); o = ops(&f); yudi_gmu_init(&d); memset(&r, 0, sizeof(r));
    CHECK(yudi_gmu_load_firmware(&d, &o, image, 16, &r) == YUDI_GMU_FIRMWARE);
    CHECK(d.poisoned == 1 && f.preallocs == 0);
}

static void test_metadata_order_and_explicit_init(const char *path)
{
    if (!path) return;
    FILE *file = fopen(path, "rb"); CHECK(file);
    CHECK(!fseek(file, 0, SEEK_END));
    long size = ftell(file); rewind(file);
    uint8_t *data = malloc((size_t)size); CHECK(data);
    CHECK(fread(data, 1, (size_t)size, file) == (size_t)size);
    fclose(file);

    /* Block 11 is the first payload: 16-byte header + 476 bytes. */
    const size_t first = 0xc0;
    const size_t first_len = 16 + 0x1dc;
    CHECK(first + first_len <= (size_t)size);
    uint8_t *reordered = malloc((size_t)size); CHECK(reordered);
    memcpy(reordered, data + first, first_len);
    memcpy(reordered + first_len, data, first);
    memcpy(reordered + first_len + first, data + first + first_len,
           (size_t)size - first - first_len);
    Fake f; init(&f); f.reject_prealloc = 1;
    YudiGmuOps o = ops(&f); YudiGmuDevice d; YudiGmuResult r;
    yudi_gmu_init(&d);
    CHECK(yudi_gmu_load_firmware(&d, &o, reordered, (size_t)size, &r)
          == YUDI_GMU_FIRMWARE);
    CHECK(d.poisoned == 1 && f.loads == 0 && f.preallocs == 0 && f.writes == 0);

    YudiGmuDevice zero; memset(&zero, 0, sizeof(zero));
    CHECK(yudi_gmu_load_firmware(&zero, &o, data, (size_t)size, &r)
          == YUDI_GMU_INVALID);
    CHECK(zero.poisoned == 0 && f.loads == 0);
    free(reordered); free(data);
}

static void test_required_payloads(const char *path)
{
    if (!path) return;
    FILE *file = fopen(path, "rb"); CHECK(file);
    CHECK(!fseek(file, 0, SEEK_END));
    long size = ftell(file); rewind(file);
    uint8_t *data = malloc((size_t)size); CHECK(data);
    CHECK(fread(data, 1, (size_t)size, file) == (size_t)size);
    fclose(file);
    Fake f; init(&f); YudiGmuOps o = ops(&f); YudiGmuDevice d; YudiGmuResult r;
    yudi_gmu_init(&d);
    /* Remove exactly the final 16-byte header + 24-byte DTCM payload. */
    CHECK(yudi_gmu_load_firmware(&d, &o, data, (size_t)size - 40, &r)
          == YUDI_GMU_FIRMWARE);
    CHECK(d.poisoned == 1 && d.firmware_loaded == 0 && f.loads == 0);
    YudiGmuConfig c = config(NULL, 0);
    CHECK(yudi_gmu_prepare(&d, &o, &c, &r) == YUDI_GMU_POISONED);
    free(data);
}

static void test_prealloc_overlap_and_result_reset(const char *path)
{
    if (!path) return;
    FILE *file = fopen(path, "rb"); CHECK(file);
    CHECK(!fseek(file, 0, SEEK_END));
    long size = ftell(file); rewind(file);
    uint8_t *data = malloc((size_t)size); CHECK(data);
    CHECK(fread(data, 1, (size_t)size, file) == (size_t)size);
    fclose(file);
    Fake f; init(&f); YudiGmuOps o = ops(&f); YudiGmuDevice d; YudiGmuResult r;
    yudi_gmu_init(&d);
    CHECK(yudi_gmu_load_firmware(&d, &o, data, (size_t)size, &r) == YUDI_GMU_OK);
    CHECK(f.preallocs == 6 && d.prealloc_count == 6);
    /* Re-parsing the same complete image exercises exact/contained reuse. */
    CHECK(yudi_gmu_load_firmware(&d, &o, data, (size_t)size, &r) == YUDI_GMU_INVALID);

    /* A metadata-only ignored request must reset all result counters. */
    uint8_t image[16];
    uint32_t values[4] = {0, 0, 1, 0x100};
    for (unsigned i = 0; i < 4; ++i)
        for (unsigned k = 0; k < 4; ++k) image[i * 4 + k] = (uint8_t)(values[i] >> (8 * k));
    init(&f); o = ops(&f); yudi_gmu_init(&d); memset(&r, 0xa5, sizeof(r));
    CHECK(yudi_gmu_load_firmware(&d, &o, image, sizeof(image), &r) == YUDI_GMU_OK);
    CHECK(r.metadata_blocks == 1 && r.prealloc_requests == 0 && r.prealloc_ignored == 1);
    CHECK(r.loaded_blocks == 0 && r.loaded_bytes == 0 && d.firmware_loaded == 0);
    YudiGmuConfig c = config(NULL, 0);
    CHECK(yudi_gmu_prepare(&d, &o, &c, &r) == YUDI_GMU_INVALID);
    free(data);
}

static void test_missing_required_prealloc(const char *path)
{
    if (!path) return;
    FILE *file = fopen(path, "rb"); CHECK(file);
    CHECK(!fseek(file, 0, SEEK_END));
    long size = ftell(file); rewind(file);
    uint8_t *data = malloc((size_t)size); CHECK(data);
    CHECK(fread(data, 1, (size_t)size, file) == (size_t)size);
    fclose(file);
    /* The cache 0x4000/0xdcac metadata is the second 16-byte block. */
    memmove(data + 16, data + 32, (size_t)size - 32);
    size_t shortened = (size_t)size - 16;
    Fake f; init(&f); YudiGmuOps o = ops(&f); YudiGmuDevice d; YudiGmuResult r;
    yudi_gmu_init(&d);
    CHECK(yudi_gmu_load_firmware(&d, &o, data, shortened, &r) == YUDI_GMU_FIRMWARE);
    CHECK(d.poisoned == 1 && d.firmware_loaded == 0);
    free(data);
}

static void test_prealloc_table_preserved(const char *path)
{
    if (!path) return;
    FILE *file = fopen(path, "rb"); CHECK(file);
    CHECK(!fseek(file, 0, SEEK_END));
    long size = ftell(file); rewind(file);
    uint8_t *data = malloc((size_t)size); CHECK(data);
    CHECK(fread(data, 1, (size_t)size, file) == (size_t)size);
    fclose(file);
    Fake f; init(&f); YudiGmuOps o = ops(&f); YudiGmuDevice d; YudiGmuResult r;
    yudi_gmu_init(&d);
    CHECK(yudi_gmu_load_firmware(&d, &o, data, (size_t)size, &r) == YUDI_GMU_OK);
    CHECK(d.prealloc_count == 6);
    YudiGmuConfig c = config(NULL, 0); c.prerequisites_ready = 0;
    CHECK(yudi_gmu_prepare(&d, &o, &c, &r) == YUDI_GMU_PREREQUISITE);
    CHECK(d.prealloc_count == 6 && d.firmware_loaded == 1 && d.poisoned == 0);
    c.prerequisites_ready = 1;
    prepare_checked(&f, &d, &c, &r);
    CHECK(d.prealloc_count == 6);
    free(data);
}

static void test_zero_poll_and_active_reload(const char *path)
{
    if (!path) return;
    FILE *file = fopen(path, "rb"); CHECK(file);
    CHECK(!fseek(file, 0, SEEK_END));
    long size = ftell(file); rewind(file);
    uint8_t *data = malloc((size_t)size); CHECK(data);
    CHECK(fread(data, 1, (size_t)size, file) == (size_t)size);
    fclose(file);

    Fake f; init(&f);
    YudiGmuOps o = ops(&f); YudiGmuDevice d; YudiGmuResult r;
    yudi_gmu_init(&d);
    CHECK(yudi_gmu_load_firmware(&d, &o, data, (size_t)size, &r) == YUDI_GMU_OK);
    uint32_t writes_before = f.writes;
    CHECK(yudi_gmu_start(&d, &o, 781250, 0, &r) == YUDI_GMU_INVALID);
    CHECK(f.writes == writes_before && d.poisoned == 0 && d.fw_ready == 0);
    d.firmware_loaded = 1;
    YudiGmuConfig c = config(NULL, 0);
    prepare_checked(&f, &d, &c, &r);
    unsigned loads_before = f.loads;
    CHECK(yudi_gmu_load_firmware(&d, &o, data, (size_t)size, &r) == YUDI_GMU_INVALID);
    CHECK(f.loads == loads_before && d.poisoned == 0 && d.prepared == 1);
    CHECK(yudi_gmu_start(&d, &o, 781250, 1, &r) == YUDI_GMU_OK);
    check_only_cm3_release_since(&f, f.prepare_writes);
    CHECK(yudi_gmu_start_hfi(&d, &o, 0, &r) == YUDI_GMU_INVALID);
    CHECK(d.poisoned == 0 && d.hfi_ready == 0);
    free(data);
}

static void test_firmware_load_callbacks(const char *path)
{
    if (!path) return;
    FILE *file = fopen(path, "rb"); CHECK(file);
    CHECK(!fseek(file, 0, SEEK_END));
    long size = ftell(file); CHECK(size == 57272);
    rewind(file);
    uint8_t *data = malloc((size_t)size); CHECK(data);
    CHECK(fread(data, 1, (size_t)size, file) == (size_t)size);
    fclose(file);

    Fake f; init(&f);
    YudiGmuOps o = ops(&f);
    YudiGmuDevice d; YudiGmuResult r;
    yudi_gmu_init(&d); memset(&r, 0, sizeof(r));
    CHECK(yudi_gmu_load_firmware(&d, &o, data, (size_t)size, &r) == YUDI_GMU_OK);
    CHECK(f.loads == 4 && r.loaded_blocks == 4 && r.loaded_bytes == 57032);
    CHECK(r.metadata_blocks == 11 && r.prealloc_requests == 6 && r.prealloc_ignored == 5);
    CHECK(f.preallocs == 6 && d.prealloc_count == 6);
    CHECK(f.prealloc[0].region == YUDI_GMU_REGION_CACHE);
    CHECK(f.prealloc[0].address == 0x4000 && f.prealloc[0].bytes == 0xdcac);
    CHECK(f.prealloc[3].address == 0x300000 && f.prealloc[3].bytes == 0x6e28);
    CHECK(f.prealloc[4].region == YUDI_GMU_REGION_NONCACHED_KERNEL);
    CHECK(f.prealloc[4].address == 0x60000000 && f.prealloc[4].bytes == 0x1000);
    CHECK(f.prealloc[5].address == 0x60001000 && f.prealloc[5].bytes == 0x1000);
    CHECK(f.prealloc[4].persistent == 1 && f.prealloc[5].persistent == 1);
    CHECK(f.loaded[0].region == YUDI_GMU_REGION_ITCM && f.loaded[0].address == 0);
    CHECK(f.loaded[1].region == YUDI_GMU_REGION_CACHE && f.loaded[1].address == 0x4000);
    CHECK(f.loaded[2].region == YUDI_GMU_REGION_DTCM && f.loaded[2].address == 0x10007f98);
    CHECK(f.loaded[3].address == 0x10007fdc);

    init(&f); f.reject_load = 1;
    o = ops(&f); yudi_gmu_init(&d); memset(&r, 0, sizeof(r));
    CHECK(yudi_gmu_load_firmware(&d, &o, data, (size_t)size, &r) == YUDI_GMU_IO);
    CHECK(d.poisoned == 1 && f.loads == 0);
    CHECK(yudi_gmu_load_firmware(&d, &o, data, (size_t)size, &r) == YUDI_GMU_POISONED);

    init(&f); f.reject_prealloc = 1;
    o = ops(&f); yudi_gmu_init(&d); memset(&r, 0, sizeof(r));
    CHECK(yudi_gmu_load_firmware(&d, &o, data, (size_t)size, &r) == YUDI_GMU_IO);
    CHECK(d.poisoned == 1 && f.preallocs == 0 && f.loads == 0 && f.writes == 0);
    YudiGmuConfig c = config(NULL, 0);
    CHECK(yudi_gmu_prepare(&d, &o, &c, &r) == YUDI_GMU_POISONED);

    init(&f); o = ops(&f); yudi_gmu_init(&d); memset(&r, 0, sizeof(r));
    CHECK(yudi_gmu_load_firmware(&d, &o, data, 100, &r) == YUDI_GMU_FIRMWARE);
    CHECK(d.poisoned == 1 && f.loads == 0);
    free(data);
}

static void test_start_requires_ddr_commit_and_fresh_reset_state(void)
{
    Fake f;
    YudiGmuOps o;
    YudiGmuDevice d;
    YudiGmuResult r;
    YudiGmuConfig c = config(NULL, 0);

    init(&f); o = ops(&f); yudi_gmu_init(&d); d.firmware_loaded = 1;
    prepare_checked(&f, &d, &c, &r);
    CHECK(yudi_gmu_start(&d, &o, 0, 1, &r) == YUDI_GMU_INVALID);
    CHECK(f.ddr_commit_calls == 0 && d.fw_ready == 0);
    check_no_write_since(&f, f.prepare_writes);

    init(&f); f.ddr_commit_rc = -1; o = ops(&f);
    yudi_gmu_init(&d); d.firmware_loaded = 1;
    prepare_checked(&f, &d, &c, &r);
    CHECK(yudi_gmu_start(&d, &o, 781250, 1, &r) == YUDI_GMU_IO);
    CHECK(f.ddr_commit_calls == 1 && d.poisoned == 1);
    check_no_write_since(&f, f.prepare_writes);

    init(&f); o = ops(&f); yudi_gmu_init(&d); d.firmware_loaded = 1;
    prepare_checked(&f, &d, &c, &r);
    f.regs[W_GMU][YUDI_GMU_CM3_FW_INIT_RESULT] = 0x100;
    CHECK(yudi_gmu_start(&d, &o, 781250, 1, &r) == YUDI_GMU_PREREQUISITE);
    CHECK(f.ddr_commit_calls == 0 && d.fw_ready == 0);
    check_no_write_since(&f, f.prepare_writes);

    init(&f); o = ops(&f); yudi_gmu_init(&d); d.firmware_loaded = 1;
    prepare_checked(&f, &d, &c, &r);
    f.regs[W_GMU][YUDI_GMU_HFI_CTRL_INIT] = 1;
    CHECK(yudi_gmu_start(&d, &o, 781250, 1, &r) == YUDI_GMU_PREREQUISITE);
    CHECK(f.ddr_commit_calls == 0);
    check_no_write_since(&f, f.prepare_writes);

    init(&f); o = ops(&f); yudi_gmu_init(&d); d.firmware_loaded = 1;
    prepare_checked(&f, &d, &c, &r);
    f.regs[W_GMU][YUDI_GMU_CM3_SYSRESET] = 0;
    CHECK(yudi_gmu_start(&d, &o, 781250, 1, &r) == YUDI_GMU_PREREQUISITE);
    CHECK(f.ddr_commit_calls == 0 && d.fw_ready == 0);
    check_no_write_since(&f, f.prepare_writes);
}

static void test_start_uses_100us_poll_and_never_reasserts_reset(void)
{
    Fake f;
    YudiGmuOps o;
    YudiGmuDevice d;
    YudiGmuResult r;
    YudiGmuConfig c = config(NULL, 0);

    init(&f); f.fw_ready = 0; o = ops(&f);
    yudi_gmu_init(&d); d.firmware_loaded = 1;
    prepare_checked(&f, &d, &c, &r);
    CHECK(yudi_gmu_start(&d, &o, 781250, 1000, &r) == YUDI_GMU_TIMEOUT);
    CHECK(f.ddr_commit_calls == 1 && f.ddr_commit_ib_kbps == 781250);
    CHECK(f.release_after_ddr_commit == 1);
    check_only_cm3_release_since(&f, f.prepare_writes);
    CHECK(r.polls == 1000 && f.waits == 1000 && f.bad_wait_us == 0);
    CHECK(d.poisoned == 1 && d.fw_ready == 0 && d.hfi_ready == 0);
    CHECK(f.regs[W_GMU][YUDI_GMU_HFI_CTRL_INIT] == 0);

    init(&f); o = ops(&f); yudi_gmu_init(&d); d.firmware_loaded = 1;
    prepare_checked(&f, &d, &c, &r);
    CHECK(yudi_gmu_start(&d, &o, 781250, 1001, &r) == YUDI_GMU_INVALID);
    CHECK(f.ddr_commit_calls == 0);
    check_no_write_since(&f, f.prepare_writes);
}

static void test_start_fault_attribution_and_no_partial_release(void)
{
    const uint32_t pread_regs[] = {
        YUDI_GMU_CM3_SYSRESET, YUDI_GMU_CM3_FW_INIT_RESULT,
        YUDI_GMU_HFI_CTRL_INIT
    };
    Fake f;
    YudiGmuOps o;
    YudiGmuDevice d;
    YudiGmuResult r;
    YudiGmuConfig c = config(NULL, 0);

    for (unsigned i = 0; i < sizeof(pread_regs) / sizeof(pread_regs[0]); ++i) {
        init(&f); o = ops(&f); yudi_gmu_init(&d); d.firmware_loaded = 1;
        prepare_checked(&f, &d, &c, &r);
        f.fail_io = 1; f.fail_window = W_GMU; f.fail_reg = pread_regs[i];
        CHECK(yudi_gmu_start(&d, &o, 781250, 1, &r) == YUDI_GMU_IO);
        CHECK(r.last_register == pread_regs[i] && r.last_value == 0 &&
              r.stage == YUDI_GMU_STAGE_PREREQUISITE);
        CHECK(f.ddr_commit_calls == 0 && d.poisoned == 1);
        check_no_write_since(&f, f.prepare_writes);
    }

    init(&f); o = ops(&f); yudi_gmu_init(&d); d.firmware_loaded = 1;
    prepare_checked(&f, &d, &c, &r);
    o.ddr_commit = NULL;
    CHECK(yudi_gmu_start(&d, &o, 781250, 1, &r) == YUDI_GMU_INVALID);
    CHECK(d.poisoned == 0);
    check_no_write_since(&f, f.prepare_writes);

    init(&f); o = ops(&f); yudi_gmu_init(&d); d.firmware_loaded = 1;
    prepare_checked(&f, &d, &c, &r);
    CHECK(yudi_gmu_start(&d, &o, 123456, 1, &r) == YUDI_GMU_OK);
    CHECK(f.ddr_commit_calls == 1 && f.ddr_commit_ib_kbps == 123456);

    init(&f); o = ops(&f); yudi_gmu_init(&d); d.firmware_loaded = 1;
    prepare_checked(&f, &d, &c, &r);
    f.fail_io = 1; f.fail_write_only = 1;
    f.fail_window = W_GMU; f.fail_reg = YUDI_GMU_CM3_SYSRESET;
    CHECK(yudi_gmu_start(&d, &o, 781250, 1, &r) == YUDI_GMU_IO);
    CHECK(f.ddr_commit_calls == 1 && d.poisoned == 1);
    /* The injected write fails before the fake commits the register/trace. */
    check_no_write_since(&f, f.prepare_writes);
    CHECK(f.regs[W_GMU][YUDI_GMU_CM3_SYSRESET] == 1);

    init(&f); o = ops(&f); yudi_gmu_init(&d); d.firmware_loaded = 1;
    prepare_checked(&f, &d, &c, &r);
    f.barrier_rc = -7;
    CHECK(yudi_gmu_start(&d, &o, 781250, 1, &r) == YUDI_GMU_IO);
    CHECK(f.ddr_commit_calls == 1 && d.poisoned == 1);
    check_only_cm3_release_since(&f, f.prepare_writes);
}

static void test_ddr_commit_result_paths(void)
{
    static const struct {
        int rc;
        YudiGmuStatus expected;
    } cases[] = {
        {YUDI_GMU_DDR_COMMITTED, YUDI_GMU_OK},
        {-1, YUDI_GMU_IO},
        {YUDI_GMU_DDR_PENDING, YUDI_GMU_TIMEOUT},
        {YUDI_GMU_DDR_TIMEOUT, YUDI_GMU_TIMEOUT},
        {7, YUDI_GMU_IO},
    };
    YudiGmuConfig c = config(NULL, 0);
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        Fake f; init(&f);
        YudiGmuOps o = ops(&f);
        YudiGmuDevice d; YudiGmuResult r;
        yudi_gmu_init(&d); d.firmware_loaded = 1;
        prepare_checked(&f, &d, &c, &r);
        f.ddr_commit_rc = cases[i].rc;
        CHECK(yudi_gmu_start(&d, &o, 781250, 1, &r) == cases[i].expected);
        CHECK(r.ddr_commit_called == 1 && r.ddr_commit_result == cases[i].rc);
        if (cases[i].rc == YUDI_GMU_DDR_COMMITTED) {
            CHECK(d.poisoned == 0 && d.fw_ready == 1);
            CHECK(f.release_after_ddr_commit == 1);
            check_only_cm3_release_since(&f, f.prepare_writes);
            continue;
        }
        /* Unproven commits keep CM3 in reset, poison the session and never
         * write HFI_CTRL_INIT. */
        CHECK(d.poisoned == 1 && d.fw_ready == 0);
        CHECK(f.release_after_ddr_commit == 0);
        check_no_write_since(&f, f.prepare_writes);
        CHECK(f.regs[W_GMU][YUDI_GMU_CM3_SYSRESET] == 1);
        CHECK(f.regs[W_GMU][YUDI_GMU_HFI_CTRL_INIT] == 0);
        CHECK(r.stage == YUDI_GMU_STAGE_PREREQUISITE);
        CHECK(r.last_value == (uint32_t)cases[i].rc);
        CHECK(yudi_gmu_start_hfi(&d, &o, 1, &r) == YUDI_GMU_POISONED);
    }
}

static void test_ddr_commit_rejected_is_retryable(void)
{
    Fake f; init(&f);
    YudiGmuOps o = ops(&f);
    YudiGmuDevice d; YudiGmuResult r;
    YudiGmuConfig c = config(NULL, 0);
    yudi_gmu_init(&d); d.firmware_loaded = 1;
    prepare_checked(&f, &d, &c, &r);

    f.ddr_commit_rc = YUDI_GMU_DDR_REJECTED;
    CHECK(yudi_gmu_start(&d, &o, 781250, 1, &r) == YUDI_GMU_PREREQUISITE);
    CHECK(r.ddr_commit_called == 1 &&
          r.ddr_commit_result == YUDI_GMU_DDR_REJECTED);
    CHECK(r.stage == YUDI_GMU_STAGE_PREREQUISITE &&
          r.last_value == YUDI_GMU_DDR_REJECTED);
    CHECK(d.poisoned == 0 && d.fw_ready == 0 && d.prepared == 1);
    CHECK(f.ddr_commit_calls == 1 && f.release_after_ddr_commit == 0);
    check_no_write_since(&f, f.prepare_writes);
    CHECK(f.regs[W_GMU][YUDI_GMU_CM3_SYSRESET] == 1);
    CHECK(f.regs[W_GMU][YUDI_GMU_CM3_FW_INIT_RESULT] == 0);
    CHECK(f.regs[W_GMU][YUDI_GMU_HFI_CTRL_INIT] == 0);

    /* The caller fixes the ICC prerequisite and retries the same session. */
    f.ddr_commit_rc = YUDI_GMU_DDR_COMMITTED;
    CHECK(yudi_gmu_start(&d, &o, 781250, 1, &r) == YUDI_GMU_OK);
    CHECK(r.ddr_commit_called == 1 &&
          r.ddr_commit_result == YUDI_GMU_DDR_COMMITTED);
    CHECK(f.ddr_commit_calls == 2 && f.ddr_commit_ib_kbps == 781250);
    CHECK(d.poisoned == 0 && d.fw_ready == 1);
    CHECK(f.release_after_ddr_commit == 1);
    check_only_cm3_release_since(&f, f.prepare_writes);
    CHECK(r.fw_init_result == 0x100);
}

static void test_stage31_release_evidence_gate(void)
{
    YudiGmuReleaseEvidence ev;
    YudiGmuReleaseExpected want;
    YudiGmuResult r;
    YudiGmuDevice d;
    YudiGmuOps o;
    Fake f;

    init(&f);
    o = ops(&f);
    yudi_gmu_init(&d);
    memset(&r, 0, sizeof(r));
    memset(&ev, 0, sizeof(ev));
    memset(&want, 0, sizeof(want));

    /* Missing evidence is a retryable prerequisite, never a release. */
    CHECK(yudi_gmu_start_stage31(&d, &o, &want, &ev, 1, &r) == YUDI_GMU_PREREQUISITE);
    CHECK(f.writes == 0 && d.poisoned == 0);
    CHECK(r.release_blocked == 1 && r.release_reason == YUDI_GMU_BLOCK_ABI);

    ev.struct_version = YUDI_GMU_RELEASE_EVIDENCE_VERSION;
    ev.evidence_size = sizeof(ev);
    ev.session_id = 0x1234;
    ev.boot_session_generation = 7;
    ev.read_sequence = 42;
    ev.software_ledger_generation = 9;
    ev.observed_software_generation = 9;
    ev.topology_revision = 0xabc;
    ev.lease_id = 0x55;
    want.session_id = ev.session_id;
    want.boot_session_generation = ev.boot_session_generation;
    want.minimum_read_sequence = 42;
    want.software_ledger_generation = 9;
    want.topology_revision = 0xabc;
    ev.writer_registry_state = YUDI_GMU_EVIDENCE_VERIFIED;
    ev.tcs_lease_state = YUDI_GMU_EVIDENCE_LEASED;
    ev.ddr_state = YUDI_GMU_DDR_STATE_COMPLETE;
    ev.transport_state = YUDI_GMU_TRANSPORT_COMPLETE;
    ev.cleanup_state = YUDI_GMU_CLEANUP_COMPLETE;
    ev.generation_before = 9;
    ev.generation_after = 9;
    ev.pdc_aop_state = YUDI_GMU_EVIDENCE_STATIC_ONLY;
    ev.gbif_halt_state = YUDI_GMU_EVIDENCE_STATIC_ONLY;
    ev.clock_reset_state = YUDI_GMU_EVIDENCE_STATIC_ONLY;
    ev.smmu_state = YUDI_GMU_EVIDENCE_STATIC_ONLY;
    ev.firmware_prealloc_state = YUDI_GMU_EVIDENCE_HOST_ONLY;
    ev.memory_session_state = YUDI_GMU_EVIDENCE_VERIFIED;

    /* The model above is explicitly not hardware-complete. */
    CHECK(yudi_gmu_release_evidence_check(&want, &ev, NULL) ==
          YUDI_GMU_BLOCK_HARDWARE_PRECONDITIONS);
    CHECK(yudi_gmu_start_stage31(&d, &o, &want, &ev, 1, &r) ==
          YUDI_GMU_PREREQUISITE);
    CHECK(f.writes == 0 && d.poisoned == 0 && r.cm3_release_attempted == 0);

    ev.pdc_aop_state = YUDI_GMU_EVIDENCE_VERIFIED;
    ev.gbif_halt_state = YUDI_GMU_EVIDENCE_VERIFIED;
    ev.clock_reset_state = YUDI_GMU_EVIDENCE_VERIFIED;
    ev.smmu_state = YUDI_GMU_EVIDENCE_VERIFIED;
    ev.firmware_prealloc_state = YUDI_GMU_EVIDENCE_VERIFIED;
    CHECK(yudi_gmu_release_evidence_check(&want, &ev, NULL) == YUDI_GMU_BLOCK_NONE);

    /* The pure gate does not touch MMIO. Missing prepared/loaded state remains
     * an ordinary ordering error even with complete platform evidence. */
    CHECK(yudi_gmu_start_stage31(&d, &o, &want, &ev, 1, &r) == YUDI_GMU_INVALID);
    CHECK(f.writes == 0 && r.cm3_release_attempted == 0);
}

static void test_stage31_evidence_faults_block_release(void)
{
    /* Each mutation below records whether the blocked start must poison. */
    enum {
        C_DDR_PENDING, C_DDR_TIMEOUT, C_DDR_UNKNOWN, C_PARTIAL,
        C_RETAINED, C_CLEANUP_FAIL, C_GEN_CHANGE, C_SESSION_OLD,
        C_SEQ_OLD, C_REGISTRY_UNKNOWN, C_TCS_UNKNOWN, C_TRANSPORT_FAIL,
        C_PDC_UNKNOWN, C_GBIF_UNKNOWN, C_CLOCK_UNKNOWN, C_SMMU_UNKNOWN,
        C_FW_HOST_ONLY, C_MEMORY_OLD, C_COUNT
    };
    YudiGmuReleaseEvidence base;
    YudiGmuReleaseExpected want = {
        .session_id = 1,
        .boot_session_generation = 1,
        .minimum_read_sequence = 10,
        .software_ledger_generation = 4,
        .topology_revision = 8,
    };
    memset(&base, 0, sizeof(base));
    base.struct_version = YUDI_GMU_RELEASE_EVIDENCE_VERSION;
    base.evidence_size = sizeof(base);
    base.session_id = 1;
    base.boot_session_generation = 1;
    base.read_sequence = 10;
    base.software_ledger_generation = 4;
    base.observed_software_generation = 4;
    base.topology_revision = 8;
    base.lease_id = 2;
    base.writer_registry_state = YUDI_GMU_EVIDENCE_VERIFIED;
    base.tcs_lease_state = YUDI_GMU_EVIDENCE_LEASED;
    base.ddr_state = YUDI_GMU_DDR_STATE_COMPLETE;
    base.transport_state = YUDI_GMU_TRANSPORT_COMPLETE;
    base.cleanup_state = YUDI_GMU_CLEANUP_COMPLETE;
    base.generation_before = 4;
    base.generation_after = 4;
    base.pdc_aop_state = YUDI_GMU_EVIDENCE_VERIFIED;
    base.gbif_halt_state = YUDI_GMU_EVIDENCE_VERIFIED;
    base.clock_reset_state = YUDI_GMU_EVIDENCE_VERIFIED;
    base.smmu_state = YUDI_GMU_EVIDENCE_VERIFIED;
    base.firmware_prealloc_state = YUDI_GMU_EVIDENCE_VERIFIED;
    base.memory_session_state = YUDI_GMU_EVIDENCE_VERIFIED;

    for (int c = 0; c < C_COUNT; ++c) {
        YudiGmuReleaseEvidence ev = base;
        uint32_t reason = YUDI_GMU_BLOCK_NONE;
        unsigned poison = 0;
        YudiGmuStatus expected_status = YUDI_GMU_PREREQUISITE;
        switch (c) {
        case C_DDR_PENDING:
            ev.ddr_state = YUDI_GMU_DDR_STATE_PENDING;
            reason = YUDI_GMU_BLOCK_DDR; poison = 1; break;
        case C_DDR_TIMEOUT:
            ev.ddr_state = YUDI_GMU_DDR_STATE_TIMEOUT;
            reason = YUDI_GMU_BLOCK_DDR; poison = 1; break;
        case C_DDR_UNKNOWN:
            ev.ddr_state = YUDI_GMU_DDR_STATE_UNKNOWN;
            reason = YUDI_GMU_BLOCK_DDR; poison = 1; break;
        case C_PARTIAL:
            ev.transport_state = YUDI_GMU_TRANSPORT_PARTIAL;
            reason = YUDI_GMU_BLOCK_TRANSPORT; poison = 1; break;
        case C_RETAINED:
            ev.transport_state = YUDI_GMU_TRANSPORT_RETAINED;
            reason = YUDI_GMU_BLOCK_TRANSPORT; poison = 1; break;
        case C_CLEANUP_FAIL:
            ev.cleanup_state = YUDI_GMU_CLEANUP_FAILED;
            reason = YUDI_GMU_BLOCK_CLEANUP; poison = 1; break;
        case C_GEN_CHANGE:
            ev.generation_after++;
            reason = YUDI_GMU_BLOCK_GENERATION; poison = 1; break;
        case C_SESSION_OLD:
            ev.memory_session_state = YUDI_GMU_EVIDENCE_STALE;
            reason = YUDI_GMU_BLOCK_SESSION; poison = 0; break;
        case C_SEQ_OLD:
            ev.read_sequence = 9;
            want.minimum_read_sequence = 10;
            reason = YUDI_GMU_BLOCK_SESSION; poison = 0; break;
        case C_REGISTRY_UNKNOWN:
            ev.writer_registry_state = YUDI_GMU_EVIDENCE_UNKNOWN;
            reason = YUDI_GMU_BLOCK_WRITERS; poison = 0; break;
        case C_TCS_UNKNOWN:
            ev.tcs_lease_state = YUDI_GMU_EVIDENCE_UNKNOWN;
            reason = YUDI_GMU_BLOCK_WRITERS; poison = 1; break;
        case C_TRANSPORT_FAIL:
            ev.transport_state = YUDI_GMU_TRANSPORT_FAILED;
            reason = YUDI_GMU_BLOCK_TRANSPORT; poison = 1; break;
        case C_PDC_UNKNOWN:
            ev.pdc_aop_state = YUDI_GMU_EVIDENCE_UNKNOWN;
            reason = YUDI_GMU_BLOCK_HARDWARE_PRECONDITIONS; break;
        case C_GBIF_UNKNOWN:
            ev.gbif_halt_state = YUDI_GMU_EVIDENCE_STATIC_ONLY;
            reason = YUDI_GMU_BLOCK_HARDWARE_PRECONDITIONS; break;
        case C_CLOCK_UNKNOWN:
            ev.clock_reset_state = YUDI_GMU_EVIDENCE_HOST_ONLY;
            reason = YUDI_GMU_BLOCK_HARDWARE_PRECONDITIONS; break;
        case C_SMMU_UNKNOWN:
            ev.smmu_state = YUDI_GMU_EVIDENCE_UNKNOWN;
            reason = YUDI_GMU_BLOCK_HARDWARE_PRECONDITIONS; break;
        case C_FW_HOST_ONLY:
            ev.firmware_prealloc_state = YUDI_GMU_EVIDENCE_HOST_ONLY;
            reason = YUDI_GMU_BLOCK_FIRMWARE; break;
        case C_MEMORY_OLD:
            ev.memory_session_state = YUDI_GMU_EVIDENCE_STALE;
            reason = YUDI_GMU_BLOCK_SESSION; break;
        default: CHECK(0);
        }
        if (c == C_DDR_PENDING || c == C_DDR_TIMEOUT || c == C_DDR_UNKNOWN)
            expected_status = YUDI_GMU_TIMEOUT;
        else if (poison)
            expected_status = YUDI_GMU_IO;
        YudiGmuStatus recommended = YUDI_GMU_OK;
        CHECK(yudi_gmu_release_evidence_check(&want, &ev, &recommended) == reason);
        CHECK(recommended == expected_status);

        Fake f;
        init(&f);
        YudiGmuOps o = ops(&f);
        YudiGmuDevice d;
        YudiGmuResult r;
        yudi_gmu_init(&d);
        memset(&r, 0, sizeof(r));
        CHECK(yudi_gmu_start_stage31(&d, &o, &want, &ev, 1, &r) == expected_status);
        CHECK(d.poisoned == poison);
        CHECK(f.writes == 0 && r.cm3_release_attempted == 0);
        CHECK(r.release_blocked == 1 && r.release_reason == reason);
    }

    /* Invalid ABI/session fields are rejected without dereferencing MMIO. */
    YudiGmuReleaseEvidence bad = base;
    bad.struct_version++;
    CHECK(yudi_gmu_release_evidence_check(&want, &bad, NULL) == YUDI_GMU_BLOCK_ABI);
    bad = base; bad.evidence_size--;
    CHECK(yudi_gmu_release_evidence_check(&want, &bad, NULL) == YUDI_GMU_BLOCK_ABI);
    bad = base; bad.session_id = 0;
    CHECK(yudi_gmu_release_evidence_check(&want, &bad, NULL) == YUDI_GMU_BLOCK_SESSION);
    bad = base; bad.topology_revision++;
    CHECK(yudi_gmu_release_evidence_check(&want, &bad, NULL) ==
          YUDI_GMU_BLOCK_GENERATION);
    bad = base; bad.lease_id = 0;
    CHECK(yudi_gmu_release_evidence_check(&want, &bad, NULL) == YUDI_GMU_BLOCK_WRITERS);
    CHECK(yudi_gmu_release_evidence_check(&want, NULL, NULL) == YUDI_GMU_BLOCK_ABI);
}

static YudiGmuReleaseEvidence complete_release_evidence(void);

static void test_stage31_zero_and_current_evidence_rejected(void)
{
    YudiGmuReleaseEvidence ev;
    YudiGmuReleaseExpected want = {
        .session_id = 9,
        .boot_session_generation = 4,
        .minimum_read_sequence = 7,
        .software_ledger_generation = 3,
        .topology_revision = 12,
    };
    YudiGmuReleaseEvidence base = complete_release_evidence();

    /* Start from the fully valid release model and vary one field at a time. */
    base.session_id = 9;
    base.boot_session_generation = 4;
    base.read_sequence = 7;
    base.software_ledger_generation = base.observed_software_generation = 3;
    base.generation_before = base.generation_after = 3;
    base.topology_revision = 12;

    struct Case { const char *name; uint32_t reason; int generation; } cases[] = {
        {"zero_read_sequence", YUDI_GMU_BLOCK_SESSION, 0},
        {"zero_ledger", YUDI_GMU_BLOCK_GENERATION, 1},
        {"zero_observed", YUDI_GMU_BLOCK_GENERATION, 2},
        {"zero_before", YUDI_GMU_BLOCK_GENERATION, 3},
        {"zero_after", YUDI_GMU_BLOCK_GENERATION, 4},
        {"zero_topology", YUDI_GMU_BLOCK_GENERATION, 5},
        {"current_registry", YUDI_GMU_BLOCK_WRITERS, 6},
        {"current_memory", YUDI_GMU_BLOCK_SESSION, 7},
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        ev = base;
        switch (i) {
        case 0: ev.read_sequence = 0; break;
        case 1: ev.software_ledger_generation = 0; break;
        case 2: ev.observed_software_generation = 0; break;
        case 3: ev.generation_before = 0; break;
        case 4: ev.generation_after = 0; break;
        case 5: ev.topology_revision = 0; break;
        case 6: ev.writer_registry_state = YUDI_GMU_EVIDENCE_CURRENT; break;
        case 7: ev.memory_session_state = YUDI_GMU_EVIDENCE_CURRENT; break;
        }
        CHECK(yudi_gmu_release_evidence_check(&want, &ev, NULL) == cases[i].reason);
    }
    CHECK(yudi_gmu_release_evidence_check(NULL, &base, NULL) ==
          YUDI_GMU_BLOCK_SESSION);
    want.minimum_read_sequence = 0;
    CHECK(yudi_gmu_release_evidence_check(&want, &base, NULL) ==
          YUDI_GMU_BLOCK_SESSION);
    want.minimum_read_sequence = 7;

    /* A manually prepared but not firmware-loaded device cannot release. */
    Fake f;
    init(&f);
    YudiGmuOps o = ops(&f);
    YudiGmuDevice d;
    YudiGmuResult r;
    yudi_gmu_init(&d);
    d.prepared = 1;
    d.firmware_loaded = 0;
    CHECK(yudi_gmu_start_stage31(&d, &o, &want, &base, 1, &r) ==
          YUDI_GMU_INVALID);
    CHECK(f.writes == 0 && r.cm3_release_attempted == 0);
}

static YudiGmuReleaseEvidence complete_release_evidence(void)
{
    YudiGmuReleaseEvidence ev;
    memset(&ev, 0, sizeof(ev));
    ev.struct_version = YUDI_GMU_RELEASE_EVIDENCE_VERSION;
    ev.evidence_size = sizeof(ev);
    ev.session_id = 0x5151;
    ev.boot_session_generation = 3;
    ev.read_sequence = 20;
    ev.software_ledger_generation = ev.observed_software_generation = 11;
    ev.generation_before = ev.generation_after = 11;
    ev.topology_revision = 0x20261216;
    ev.lease_id = 0x77;
    ev.writer_registry_state = YUDI_GMU_EVIDENCE_VERIFIED;
    ev.tcs_lease_state = YUDI_GMU_EVIDENCE_LEASED;
    ev.ddr_state = YUDI_GMU_DDR_STATE_COMPLETE;
    ev.transport_state = YUDI_GMU_TRANSPORT_COMPLETE;
    ev.cleanup_state = YUDI_GMU_CLEANUP_COMPLETE;
    ev.pdc_aop_state = YUDI_GMU_EVIDENCE_VERIFIED;
    ev.gbif_halt_state = YUDI_GMU_EVIDENCE_VERIFIED;
    ev.clock_reset_state = YUDI_GMU_EVIDENCE_VERIFIED;
    ev.smmu_state = YUDI_GMU_EVIDENCE_VERIFIED;
    ev.firmware_prealloc_state = YUDI_GMU_EVIDENCE_VERIFIED;
    ev.memory_session_state = YUDI_GMU_EVIDENCE_VERIFIED;
    return ev;
}

static void test_stage31_release_success_and_poison_retry(void)
{
    YudiGmuReleaseEvidence ev = complete_release_evidence();
    YudiGmuReleaseExpected want = {
        .session_id = 0x5151,
        .boot_session_generation = 3,
        .minimum_read_sequence = 20,
        .software_ledger_generation = 11,
        .topology_revision = 0x20261216,
    };
    Fake f;
    init(&f);
    YudiGmuOps o = ops(&f);
    YudiGmuDevice d;
    YudiGmuResult r;
    YudiGmuConfig c = config((const uint8_t *)"not-used", 8);
    yudi_gmu_init(&d);
    d.firmware_loaded = 1;
    prepare_checked(&f, &d, &c, &r);
    unsigned before = f.writes;

    CHECK(yudi_gmu_start_stage31(&d, &o, &want, &ev, 1, &r) == YUDI_GMU_OK);
    check_only_cm3_release_since(&f, before);
    CHECK(r.cm3_release_attempted == 1 && r.release_blocked == 0);
    CHECK(r.fw_init_result == 0x100 && d.fw_ready == 1 && d.hfi_ready == 0);
    CHECK(f.regs[W_GMU][YUDI_GMU_HFI_CTRL_INIT] == 0);
    unsigned after = f.writes;
    CHECK(yudi_gmu_start_stage31(&d, &o, &want, &ev, 1, &r) == YUDI_GMU_OK);
    CHECK(f.writes == after);

    /* A fresh session with no FW_INIT completion times out, poisons and cannot
     * be retried into a second CM3 release. */
    init(&f);
    f.fw_ready = 0;
    yudi_gmu_init(&d);
    d.firmware_loaded = 1;
    prepare_checked(&f, &d, &c, &r);
    before = f.writes;
    CHECK(yudi_gmu_start_stage31(&d, &o, &want, &ev, 2, &r) == YUDI_GMU_TIMEOUT);
    CHECK(d.poisoned == 1 && d.fw_ready == 0 && r.polls == 2);
    CHECK(r.cm3_release_attempted == 1 && r.release_blocked == 0);
    after = f.writes;
    CHECK(yudi_gmu_start_stage31(&d, &o, &want, &ev, 1, &r) == YUDI_GMU_POISONED);
    CHECK(f.writes == after && r.cm3_release_attempted == 0);
    CHECK(f.regs[W_GMU][YUDI_GMU_HFI_CTRL_INIT] == 0);
}

static void test_firmware(const char *path)
{
    if (!path) return;
    FILE *file = fopen(path, "rb"); CHECK(file);
    CHECK(!fseek(file, 0, SEEK_END));
    long size = ftell(file); CHECK(size == 57272);
    rewind(file);
    uint8_t *data = malloc((size_t)size); CHECK(data);
    CHECK(fread(data, 1, (size_t)size, file) == (size_t)size);
    fclose(file);
    AdrenoFirmwareRegion regions[] = {
        {0x00000000, 0x00004000, YUDI_GMU_REGION_ITCM},
        {0x00004000, 0x00ffc000, YUDI_GMU_REGION_CACHE},
        {0x10004000, 0x00004000, YUDI_GMU_REGION_DTCM},
    };
    AdrenoFirmwareBlock blocks[32]; size_t count = 0;
    CHECK(AdrenoFirmwarePlanGmu(data, (size_t)size, regions, 3, blocks, 32, &count)
          == AdrenoFirmwareSuccess);
    CHECK(count == 15);
    unsigned payloads = 0; size_t payload_bytes = 0;
    for (size_t i = 0; i < count; ++i) if (blocks[i].bytes) {
        payloads++; payload_bytes += blocks[i].bytes;
    }
    CHECK(payloads == 4 && payload_bytes == 57032);
    free(data);
}

int main(int argc, char **argv)
{
    test_success();
    test_prepare_requires_loaded_firmware();
    test_prerequisite_and_validation();
    test_timeouts_and_poison();
    test_start_requires_ddr_commit_and_fresh_reset_state();
    test_start_uses_100us_poll_and_never_reasserts_reset();
    test_start_fault_attribution_and_no_partial_release();
    test_ddr_commit_result_paths();
    test_ddr_commit_rejected_is_retryable();
    test_stage31_release_evidence_gate();
    test_stage31_evidence_faults_block_release();
    test_stage31_zero_and_current_evidence_rejected();
    test_stage31_release_success_and_poison_retry();
    test_io_failure_and_bounds();
    test_firmware(argc == 2 ? argv[1] : NULL);
    test_firmware_load_callbacks(argc == 2 ? argv[1] : NULL);
    test_prealloc_dedup_and_conflict();
    test_metadata_order_and_explicit_init(argc == 2 ? argv[1] : NULL);
    test_required_payloads(argc == 2 ? argv[1] : NULL);
    test_missing_required_prealloc(argc == 2 ? argv[1] : NULL);
    test_prealloc_overlap_and_result_reset(argc == 2 ? argv[1] : NULL);
    test_prealloc_table_preserved(argc == 2 ? argv[1] : NULL);
    test_zero_poll_and_active_reload(argc == 2 ? argv[1] : NULL);
    puts("PASS: yudi GMU FW load/prepare/start/HFI, prerequisites, timeout poison, IO bounds and real FW");
    return 0;
}
