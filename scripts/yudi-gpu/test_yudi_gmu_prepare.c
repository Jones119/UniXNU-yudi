/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stage23 stock gen7 register-config tests. No hardware access. */
#include "yudi_gmu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

#define GMU_WORDS 0x30000u
#define GPU_WORDS 0x10000u
#define CX_MISC_WORDS 0x1000u

enum { W_GMU, W_RSCC, W_PDC, W_GPU, W_CX_MISC, W_COUNT };

typedef struct {
    uint32_t gmu[GMU_WORDS];
    uint32_t gpu[GPU_WORDS];
    uint32_t cx_misc[CX_MISC_WORDS];
    struct {
        unsigned window;
        uint32_t reg;
        uint32_t value;
    } writes[64];
    unsigned write_count;
    unsigned read_count;
    unsigned fail_reg;
    uint32_t corrupt_reg;
    uint32_t corrupt_mask;
} Fake;

static uint32_t *words(Fake *f, unsigned window)
{
    if (window == W_GMU) return f->gmu;
    if (window == W_GPU) return f->gpu;
    if (window == W_CX_MISC) return f->cx_misc;
    return NULL;
}

static int read32(void *cookie, unsigned window, uint32_t reg, uint32_t *value)
{
    Fake *f = cookie;
    uint32_t *w = words(f, window);
    CHECK(w && value && reg < (window == W_GMU ? GMU_WORDS :
          window == W_GPU ? GPU_WORDS : CX_MISC_WORDS));
    *value = w[reg];
    ++f->read_count;
    if (reg == f->corrupt_reg) *value ^= f->corrupt_mask;
    return 0;
}

static int write32(void *cookie, unsigned window, uint32_t reg, uint32_t value)
{
    Fake *f = cookie;
    uint32_t *w = words(f, window);
    CHECK(w && reg < (window == W_GMU ? GMU_WORDS :
          window == W_GPU ? GPU_WORDS : CX_MISC_WORDS));
    if (reg == f->fail_reg) return -7;
    w[reg] = value;
    CHECK(f->write_count < sizeof(f->writes) / sizeof(f->writes[0]));
    f->writes[f->write_count].window = window;
    f->writes[f->write_count].reg = reg;
    f->writes[f->write_count].value = value;
    ++f->write_count;
    return 0;
}

static int barrier(void *cookie) { (void)cookie; return 0; }
static void wait_us(void *cookie, unsigned us) { (void)cookie; (void)us; }

static YudiGmuOps ops(Fake *f)
{
    YudiGmuOps o;
    memset(&o, 0, sizeof(o));
    o.cookie = f;
    o.read32 = read32;
    o.write32 = write32;
    o.barrier = barrier;
    o.wait_us = wait_us;
    return o;
}

static YudiGmuConfig config(void)
{
    YudiGmuConfig c;
    memset(&c, 0, sizeof(c));
    c.hfi_table_iova = 0x60100000u;
    c.log_iova = 0x60104000u;
    c.chipid = 0x7030002u;
    c.prerequisites_ready = 1;
    c.poll_count = 100;
    return c;
}

static void test_stock_sequence_and_readback(void)
{
    Fake f;
    memset(&f, 0, sizeof(f));
    f.fail_reg = UINT32_MAX;
    f.gmu[YUDI_GMU_CM3_SYSRESET] = 1;
    f.gmu[YUDI_GMU_GENERAL_9] = 0x12340;
    YudiGmuOps o = ops(&f);
    YudiGmuDevice d;
    YudiGmuResult r;
    YudiGmuConfig c = config();
    yudi_gmu_init(&d);
    d.firmware_loaded = 1;

    CHECK(yudi_gmu_prepare(&d, &o, &c, &r) == YUDI_GMU_OK);
    CHECK(d.prepared == 1 && d.poisoned == 0);
    CHECK(f.write_count == 16);
    CHECK(f.read_count == 18);

    static const struct {
        unsigned window;
        uint32_t reg, value;
    } expected[] = {
        {W_GMU, 0x1f8f1, 1},
        {W_GMU, 0x1f8f0, 1},
        {W_CX_MISC, 0x39, 1},
        {W_GMU, 0x1f81c, 0},
        {W_GMU, 0x1f801, 2},
        {W_GMU, 0x1f985, 0x60100000u},
        {W_GMU, 0x1f984, 1},
        {W_GMU, 0x23b11, 0x80c808a0u},
        {W_GMU, 0x1f82d, 0x4052u},
        {W_GPU, 0x3c45, 0},
        {W_GMU, 0x1f9ce, 0x12340},
        {W_GMU, 0x1f9cf, 0x07030200u},
        {W_GMU, 0x1f9cd, 0x60104003u},
        {W_GMU, 0x1f40f, 1},
        {W_GMU, 0x1f400, 1},
        {W_GMU, 0x1f401, 1},
    };
    for (unsigned i = 0; i < sizeof(expected) / sizeof(expected[0]); ++i) {
        CHECK(f.writes[i].window == expected[i].window);
        CHECK(f.writes[i].reg == expected[i].reg);
        if (f.writes[i].value != expected[i].value)
            fprintf(stderr, "write[%u] window=%u reg=%x value=%x expected=%x\n",
                    i, f.writes[i].window, f.writes[i].reg,
                    f.writes[i].value, expected[i].value);
        CHECK(f.writes[i].value == expected[i].value);
    }
    CHECK(f.gmu[YUDI_GMU_CM3_SYSRESET] == 1);
    CHECK(f.gmu[YUDI_GMU_HFI_CTRL_INIT] == 0);
}

static void test_chipid_and_log_encoding(void)
{
    CHECK(yudi_gmu_prepare_chipid(0x7030002u, 0) == 0x07030200u);
    CHECK(yudi_gmu_prepare_chipid(0x7030002u, 1) == 0x07060000u);
    CHECK(yudi_gmu_prepare_log_value(0x60104000u) == 0x60104003u);
    CHECK(yudi_gmu_prepare_log_value(0x60104001u) == UINT32_MAX);
    CHECK(yudi_gmu_prepare_log_value(0x60104000u | 0xfffu) == UINT32_MAX);
}

static void test_readback_failure_poisons(void)
{
    Fake f;
    memset(&f, 0, sizeof(f));
    f.fail_reg = UINT32_MAX;
    f.gmu[YUDI_GMU_CM3_SYSRESET] = 1;
    f.corrupt_reg = YUDI_GMU_HFI_QTBL_ADDR;
    f.corrupt_mask = 4;
    YudiGmuOps o = ops(&f);
    YudiGmuDevice d;
    YudiGmuResult r;
    YudiGmuConfig c = config();
    yudi_gmu_init(&d);
    d.firmware_loaded = 1;

    CHECK(yudi_gmu_prepare(&d, &o, &c, &r) == YUDI_GMU_VERIFY);
    CHECK(d.poisoned == 1 && d.prepared == 0);
    CHECK(r.last_register == YUDI_GMU_HFI_QTBL_ADDR);
    CHECK(f.write_count == 6);
    CHECK(f.gmu[YUDI_GMU_CM3_SYSRESET] == 1);
    CHECK(f.gmu[YUDI_GMU_HFI_CTRL_INIT] == 0);
}

static void test_reset_precondition(void)
{
    Fake f;
    memset(&f, 0, sizeof(f));
    f.fail_reg = UINT32_MAX;
    f.gmu[YUDI_GMU_CM3_SYSRESET] = 0;
    YudiGmuOps o = ops(&f);
    YudiGmuDevice d;
    YudiGmuResult r;
    YudiGmuConfig c = config();
    yudi_gmu_init(&d);
    d.firmware_loaded = 1;

    CHECK(yudi_gmu_prepare(&d, &o, &c, &r) == YUDI_GMU_PREREQUISITE);
    CHECK(f.write_count == 0 && d.poisoned == 0);
}

int main(void)
{
    test_stock_sequence_and_readback();
    test_chipid_and_log_encoding();
    test_readback_failure_poisons();
    test_reset_precondition();
    puts("PASS yudi_gmu_prepare");
    return 0;
}
