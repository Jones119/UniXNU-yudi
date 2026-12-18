/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host tests for the read-only platform MMIO contract. No hardware or mapping. */
#include "yudi_rpmh_platform.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define REG_WORDS 0x4000u / 4u
#define DB_SIZE 512u

typedef struct {
    uint32_t regs[REG_WORDS];
    unsigned reads, writes;
    uint32_t fail_offset;
    int fail_rc;
    uint32_t fail_value;
} FakePlatform;

static int fake_read(void *ctx, uint32_t offset, uint32_t *value)
{
    FakePlatform *f = ctx;
    ++f->reads;
    if (!value || (offset & 3u) || offset > 0x4000u - 4u) return -1;
    if (offset == f->fail_offset) {
        if (value) *value = f->fail_value;
        return f->fail_rc;
    }
    *value = f->regs[offset / 4u];
    return YUDI_RPMH_PLATFORM_READ_OK;
}

static int fake_write(void *ctx, uint32_t offset, uint32_t value)
{
    FakePlatform *f = ctx;
    (void)offset;
    (void)value;
    ++f->writes;
    return 0;
}

static void make_desc(YudiRpmhPlatformDesc *d, const uint8_t *db)
{
    memset(d, 0, sizeof(*d));
    d->struct_version = YUDI_RPMH_PLATFORM_ABI_VERSION;
    d->struct_size = (uint32_t)sizeof(*d);
    d->controller_base = 0x110000u;
    d->drv_window_base = 0x120000u;
    d->window_size = 0x4000u;
    d->drv_base = 0x40u;
    d->tcs_offset = 0x80u;
    d->tcs_stride = 0x200u;
    d->tcs_count = 8u;
    for (unsigned i = 0; i < 8; ++i) d->tcs_ids[i] = i;
    d->hw_config_offset = 0x0cu;
    d->wait_mask = 3u;
    d->cells_count = 10u;
    d->rsc_domain = 0u;
    d->voter_index = 0u;
    d->drv_id = 2u;
    d->cmd_db_bytes = db;
    d->cmd_db_len = DB_SIZE;
}

static void make_ops(YudiRpmhPlatformOps *ops, FakePlatform *f)
{
    memset(ops, 0, sizeof(*ops));
    ops->struct_version = YUDI_RPMH_PLATFORM_ABI_VERSION;
    ops->struct_size = (uint32_t)sizeof(*ops);
    ops->ctx = f;
    ops->read32 = fake_read;
    ops->write32 = fake_write;
}

static void put16(uint8_t *p, unsigned v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void make_cmd_db(uint8_t db[DB_SIZE], unsigned kind)
{
    memset(db, 0, DB_SIZE);
    put32(db + 0, 0x00010000u);
    db[4] = 0xdb; db[5] = 0x30; db[6] = 0x03; db[7] = 0x0c;
    if (kind == 1u) db[4] = 0u;
    put16(db + 8 + 0, 5u); /* BCM slave */
    put16(db + 8 + 2, 0u);
    put16(db + 8 + 4, 240u);
    put16(db + 8 + 6, 2u);
    put16(db + 8 + 8, 0x0100u);
    uint8_t *e0 = db + 144;
    memcpy(e0, "SH0", 3);
    put32(e0 + 16, 0x00050010u);
    put16(e0 + 20, 8u);
    put16(e0 + 22, 0u);
    uint8_t *e1 = db + 168;
    memcpy(e1, "MC0", 3);
    put32(e1 + 16, 0x00050020u);
    put16(e1 + 20, 8u);
    put16(e1 + 22, 8u);
    put32(db + 384 + 0, 12345u);
    put16(db + 384 + 4, 16u);
    put16(db + 384 + 6, 2u);
    put32(db + 384 + 8, 12345u);
    put16(db + 384 + 12, 16u);
    put16(db + 384 + 14, 1u);
    if (kind == 2u) put16(e0 + 22, 0xfff8u); /* malformed aux range */
    if (kind == 3u) put16(db + 8 + 6, 0xffffu); /* huge table */
}

static void test_validate_ops_and_desc(void)
{
    uint8_t db[DB_SIZE];
    YudiRpmhPlatformDesc d;
    YudiRpmhPlatformOps ops;
    FakePlatform f;
    uint32_t base = 0;

    memset(&f, 0, sizeof(f));
    make_cmd_db(db, 0u);
    make_desc(&d, db);
    make_ops(&ops, &f);
    assert(yudi_rpmh_platform_validate_ops(&ops) == YUDI_RPMH_PLATFORM_OK);
    assert(yudi_rpmh_platform_validate_desc(&d) == YUDI_RPMH_PLATFORM_OK);
    assert(yudi_rpmh_platform_tcs_base(&d, 0u, &base) ==
           YUDI_RPMH_PLATFORM_OK && base == 0xc0u);
    assert(yudi_rpmh_platform_tcs_base(&d, 3u, &base) ==
           YUDI_RPMH_PLATFORM_OK && base == 0x6c0u);
    assert(yudi_rpmh_platform_tcs_base(&d, 32u, &base) ==
           YUDI_RPMH_PLATFORM_ERR_TCS);

    assert(yudi_rpmh_platform_validate_ops(NULL) ==
           YUDI_RPMH_PLATFORM_ERR_OPS);
    ops.read32 = NULL;
    assert(yudi_rpmh_platform_validate_ops(&ops) ==
           YUDI_RPMH_PLATFORM_ERR_OPS);
    make_ops(&ops, &f);
    ops.struct_version = 0u;
    assert(yudi_rpmh_platform_validate_ops(&ops) ==
           YUDI_RPMH_PLATFORM_ERR_OPS);
    make_ops(&ops, &f);
    ops.struct_size = (uint32_t)sizeof(ops) - 1u;
    assert(yudi_rpmh_platform_validate_ops(&ops) ==
           YUDI_RPMH_PLATFORM_ERR_OPS);

    assert(yudi_rpmh_platform_validate_desc(NULL) ==
           YUDI_RPMH_PLATFORM_ERR_INPUT);
    make_desc(&d, db);
    d.struct_version = 9u;
    assert(yudi_rpmh_platform_validate_desc(&d) ==
           YUDI_RPMH_PLATFORM_ERR_INPUT);
    make_desc(&d, db);
    d.struct_size = 4u;
    assert(yudi_rpmh_platform_validate_desc(&d) ==
           YUDI_RPMH_PLATFORM_ERR_INPUT);
    make_desc(&d, db);
    d.window_size = 0u;
    assert(yudi_rpmh_platform_validate_desc(&d) ==
           YUDI_RPMH_PLATFORM_ERR_GEOMETRY);
    make_desc(&d, db);
    d.tcs_count = 0u;
    assert(yudi_rpmh_platform_validate_desc(&d) ==
           YUDI_RPMH_PLATFORM_ERR_GEOMETRY);
    make_desc(&d, db);
    d.tcs_count = 17u;
    assert(yudi_rpmh_platform_validate_desc(&d) ==
           YUDI_RPMH_PLATFORM_ERR_GEOMETRY);
    make_desc(&d, db);
    d.tcs_stride = 0u;
    assert(yudi_rpmh_platform_validate_desc(&d) ==
           YUDI_RPMH_PLATFORM_ERR_GEOMETRY);
    make_desc(&d, db);
    d.tcs_stride = 6u;
    assert(yudi_rpmh_platform_validate_desc(&d) ==
           YUDI_RPMH_PLATFORM_ERR_GEOMETRY);
    /* Unaligned stride that is otherwise long enough must be rejected by
     * the alignment check, even with a single selected TCS. */
    make_desc(&d, db);
    d.tcs_count = 1u;
    d.tcs_stride = 0x16eu;
    assert(yudi_rpmh_platform_validate_desc(&d) ==
           YUDI_RPMH_PLATFORM_ERR_GEOMETRY);
    /* Full TCS block including slot 15 CMD_STATUS is 0x16c bytes; shorter
     * aligned strides would overlap the next TCS block. */
    make_desc(&d, db);
    d.tcs_stride = 0x168u;
    assert(yudi_rpmh_platform_validate_desc(&d) ==
           YUDI_RPMH_PLATFORM_ERR_GEOMETRY);
    make_desc(&d, db);
    d.tcs_stride = 0x160u;
    assert(yudi_rpmh_platform_validate_desc(&d) ==
           YUDI_RPMH_PLATFORM_ERR_GEOMETRY);
    make_desc(&d, db);
    d.tcs_stride = 0x16cu; /* exact minimum block coverage, adjacent no overlap */
    assert(yudi_rpmh_platform_validate_desc(&d) == YUDI_RPMH_PLATFORM_OK);
    assert(yudi_rpmh_platform_tcs_base(&d, 0u, &base) ==
           YUDI_RPMH_PLATFORM_OK && base == 0xc0u);
    assert(yudi_rpmh_platform_tcs_base(&d, 1u, &base) ==
           YUDI_RPMH_PLATFORM_OK && base == 0xc0u + 0x16cu);
    make_desc(&d, db);
    d.drv_base = 2u;
    assert(yudi_rpmh_platform_validate_desc(&d) ==
           YUDI_RPMH_PLATFORM_ERR_GEOMETRY);
    make_desc(&d, db);
    d.tcs_ids[1] = 0u;
    assert(yudi_rpmh_platform_validate_desc(&d) ==
           YUDI_RPMH_PLATFORM_ERR_TCS);
    make_desc(&d, db);
    d.tcs_ids[1] = 32u;
    assert(yudi_rpmh_platform_validate_desc(&d) ==
           YUDI_RPMH_PLATFORM_ERR_TCS);
    make_desc(&d, db);
    d.cells_count = 9u;
    assert(yudi_rpmh_platform_validate_desc(&d) ==
           YUDI_RPMH_PLATFORM_ERR_GEOMETRY);
    make_desc(&d, db);
    d.wait_mask = 8u;
    assert(yudi_rpmh_platform_validate_desc(&d) ==
           YUDI_RPMH_PLATFORM_ERR_GEOMETRY);
    make_desc(&d, db);
    d.rsc_domain = 2u;
    assert(yudi_rpmh_platform_validate_desc(&d) ==
           YUDI_RPMH_PLATFORM_ERR_GEOMETRY);
    make_desc(&d, db);
    d.hw_config_offset = 0x4000u;
    assert(yudi_rpmh_platform_validate_desc(&d) ==
           YUDI_RPMH_PLATFORM_ERR_BOUNDS);
    make_desc(&d, db);
    d.tcs_ids[7] = 31u;
    assert(yudi_rpmh_platform_validate_desc(&d) ==
           YUDI_RPMH_PLATFORM_ERR_BOUNDS);
    make_desc(&d, db);
    d.tcs_offset = 0xfffff000u;
    d.tcs_stride = 672u;
    assert(yudi_rpmh_platform_validate_desc(&d) ==
           YUDI_RPMH_PLATFORM_ERR_BOUNDS);
}

static void test_stock_yudi_shape_descriptor(void)
{
    uint8_t db[DB_SIZE];
    YudiRpmhPlatformDesc d;
    YudiRpmhPlatformOps ops;
    FakePlatform f;
    uint32_t base = 0;
    uint32_t value = 0;

    make_cmd_db(db, 0u);
    make_desc(&d, db);
    /* yudi stock apps shape: DRV window base 0x17a20000, window from that
     * base, drv_base=0, tcs_offset=0xd00, stride=672. */
    d.controller_base = 0x17a00000u;
    d.drv_window_base = 0x17a20000u;
    d.window_size = 0x10000u;
    d.drv_base = 0u;
    d.tcs_offset = 0xd00u;
    d.tcs_stride = 672u;
    d.tcs_count = 8u;
    for (unsigned i = 0; i < 8; ++i) d.tcs_ids[i] = i;
    d.hw_config_offset = 0x0cu;
    assert(yudi_rpmh_platform_validate_desc(&d) == YUDI_RPMH_PLATFORM_OK);
    assert(yudi_rpmh_platform_tcs_base(&d, 0u, &base) ==
           YUDI_RPMH_PLATFORM_OK && base == 0xd00u);
    assert(yudi_rpmh_platform_tcs_base(&d, 7u, &base) ==
           YUDI_RPMH_PLATFORM_OK && base == 0xd00u + 7u * 672u);
    assert(base == 0x1f60u);
    memset(&f, 0, sizeof(f));
    make_ops(&ops, &f);
    f.regs[0x0c / 4u] = 0x12345678u;
    assert(yudi_rpmh_platform_read32(&ops, &d, 0x0cu, &value) ==
           YUDI_RPMH_PLATFORM_OK);
    assert(value == 0x12345678u && f.writes == 0u);
}

static void test_read32_success_bounds_and_failures(void)
{
    uint8_t db[DB_SIZE];
    YudiRpmhPlatformDesc d;
    YudiRpmhPlatformOps ops;
    FakePlatform f;
    uint32_t value = 0xdeadbeefu;

    memset(&f, 0, sizeof(f));
    make_cmd_db(db, 0u);
    make_desc(&d, db);
    make_ops(&ops, &f);
    f.regs[0x0c / 4u] = 0x12345678u;
    assert(yudi_rpmh_platform_read32(&ops, &d, 0x0cu, &value) ==
           YUDI_RPMH_PLATFORM_OK);
    assert(value == 0x12345678u && f.reads == 1 && f.writes == 0u);

    value = 0x11111111u;
    assert(yudi_rpmh_platform_read32(&ops, &d, 0x0eu, &value) ==
           YUDI_RPMH_PLATFORM_ERR_BOUNDS);
    assert(value == 0x11111111u && f.reads == 1u);
    assert(yudi_rpmh_platform_read32(&ops, &d, 0x4000u, &value) ==
           YUDI_RPMH_PLATFORM_ERR_BOUNDS);
    assert(yudi_rpmh_platform_read32(&ops, &d, 0x0cu, NULL) ==
           YUDI_RPMH_PLATFORM_ERR_INPUT);

    f.fail_offset = 0x10u;
    f.fail_value = 0x55555555u;
    f.fail_rc = YUDI_RPMH_PLATFORM_READ_ERR_IO;
    value = 0x22222222u;
    assert(yudi_rpmh_platform_read32(&ops, &d, 0x10u, &value) ==
           YUDI_RPMH_PLATFORM_ERR_IO);
    assert(value == 0x22222222u);
    f.fail_rc = YUDI_RPMH_PLATFORM_READ_ERR_TIMEOUT;
    assert(yudi_rpmh_platform_read32(&ops, &d, 0x10u, &value) ==
           YUDI_RPMH_PLATFORM_ERR_TIMEOUT);
    assert(value == 0x22222222u);
    f.fail_rc = YUDI_RPMH_PLATFORM_READ_ERR_PARTIAL;
    assert(yudi_rpmh_platform_read32(&ops, &d, 0x10u, &value) ==
           YUDI_RPMH_PLATFORM_ERR_PARTIAL);
    assert(value == 0x22222222u);
    f.fail_rc = 7;
    assert(yudi_rpmh_platform_read32(&ops, &d, 0x10u, &value) ==
           YUDI_RPMH_PLATFORM_ERR_IO);
    assert(value == 0x22222222u);
    assert(f.writes == 0u);
}

static void test_write_blocked_never_calls_write32(void)
{
    uint8_t db[DB_SIZE];
    YudiRpmhPlatformDesc d;
    YudiRpmhPlatformOps ops;
    FakePlatform f;

    memset(&f, 0, sizeof(f));
    make_cmd_db(db, 0u);
    make_desc(&d, db);
    make_ops(&ops, &f);
    assert(yudi_rpmh_platform_write32_blocked(&ops, &d, 0x0cu, 1u) ==
           YUDI_RPMH_PLATFORM_ERR_BLOCKED);
    assert(f.writes == 0u && f.reads == 0u);
    ops.write32 = NULL;
    assert(yudi_rpmh_platform_write32_blocked(&ops, &d, 0x0cu, 1u) ==
           YUDI_RPMH_PLATFORM_ERR_BLOCKED);
    assert(f.writes == 0u);
}

static void test_cmd_db_summary(void)
{
    uint8_t db[DB_SIZE];
    uint32_t slaves = 0, entries = 0, bcm = 0;

    make_cmd_db(db, 0u);
    assert(yudi_rpmh_platform_cmd_db_summary(db, DB_SIZE, &slaves, &entries,
                                             &bcm) == YUDI_RPMH_PLATFORM_OK);
    assert(slaves == 1u && entries == 2u && bcm == 2u);
    make_cmd_db(db, 1u);
    assert(yudi_rpmh_platform_cmd_db_summary(db, DB_SIZE, &slaves, &entries,
                                             &bcm) ==
           YUDI_RPMH_PLATFORM_ERR_CMDB);
    make_cmd_db(db, 2u);
    assert(yudi_rpmh_platform_cmd_db_summary(db, DB_SIZE, &slaves, &entries,
                                             &bcm) ==
           YUDI_RPMH_PLATFORM_ERR_CMDB);
    make_cmd_db(db, 3u);
    assert(yudi_rpmh_platform_cmd_db_summary(db, DB_SIZE, &slaves, &entries,
                                             &bcm) ==
           YUDI_RPMH_PLATFORM_ERR_CMDB);
    make_cmd_db(db, 0u);
    assert(yudi_rpmh_platform_cmd_db_summary(NULL, DB_SIZE, &slaves, &entries,
                                             &bcm) ==
           YUDI_RPMH_PLATFORM_ERR_CMDB);
    assert(yudi_rpmh_platform_cmd_db_summary(db, 0u, &slaves, &entries,
                                             &bcm) ==
           YUDI_RPMH_PLATFORM_ERR_CMDB);
}

int main(void)
{
    test_validate_ops_and_desc();
    test_stock_yudi_shape_descriptor();
    test_read32_success_bounds_and_failures();
    test_write_blocked_never_calls_write32();
    test_cmd_db_summary();
    puts("PASS: read-only platform MMIO contract (fake window, no ioremap)");
    return 0;
}
