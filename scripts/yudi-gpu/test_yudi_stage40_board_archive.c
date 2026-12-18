/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host tests for stage40 board archive registration, platform geometry from
 * synthetic FDT/platform data, read-only MMIO binding and write refusal.
 * No device access, no real MMIO and no kernel build. */
#define _POSIX_C_SOURCE 200809L
#include "yudi_stage40_board_archive.h"
#include "yudi_icc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

_Static_assert(sizeof(YudiStage40ReadOps) == sizeof(void *) * 2,
               "census ops must contain only read32 callback and ctx");

static const uint32_t kWaitMask = 5u;
static const uint32_t kTcsConfig[YUDI_STAGE40_TCS_CONFIG_CELLS] = {
    2, 2, 0, 1, 1, 1, 3, 0, 4, 0
};

/* ---- synthetic standard DTB blob builder ---- */
typedef struct {
    uint8_t structure[2048];
    size_t structure_len;
    char strings[512];
    size_t strings_len;
} FdtBuilder;

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void fdt_align(FdtBuilder *b)
{
    while (b->structure_len & 3u) b->structure[b->structure_len++] = 0;
}

static void fdt_token(FdtBuilder *b, uint32_t token)
{
    put_be32(b->structure + b->structure_len, token);
    b->structure_len += 4u;
}

static void fdt_begin(FdtBuilder *b, const char *name)
{
    size_t len = strlen(name) + 1u;

    fdt_token(b, 1u);
    memcpy(b->structure + b->structure_len, name, len);
    b->structure_len += len;
    fdt_align(b);
}

static void fdt_end(FdtBuilder *b)
{
    fdt_token(b, 2u);
}

static uint32_t fdt_string(FdtBuilder *b, const char *name)
{
    size_t len = strlen(name) + 1u;
    for (size_t i = 0; i + len <= b->strings_len; ++i) {
        if (memcmp(b->strings + i, name, len) == 0) return (uint32_t)i;
    }
    uint32_t offset = (uint32_t)b->strings_len;
    memcpy(b->strings + b->strings_len, name, len);
    b->strings_len += len;
    return offset;
}

static void fdt_prop(FdtBuilder *b, const char *name, const void *value,
                     uint32_t len)
{
    uint32_t nameoff = fdt_string(b, name);

    fdt_token(b, 3u);
    put_be32(b->structure + b->structure_len, len);
    put_be32(b->structure + b->structure_len + 4u, nameoff);
    b->structure_len += 8u;
    if (len) memcpy(b->structure + b->structure_len, value, len);
    b->structure_len += len;
    fdt_align(b);
}

static void fdt_prop_u32(FdtBuilder *b, const char *name, uint32_t value)
{
    uint8_t bytes[4];
    put_be32(bytes, value);
    fdt_prop(b, name, bytes, 4u);
}

static void fdt_prop_cells(FdtBuilder *b, const char *name,
                           const uint32_t *cells, unsigned count)
{
    uint8_t bytes[64];
    CHECK(count * 4u <= sizeof(bytes));
    for (unsigned i = 0; i < count; ++i)
        put_be32(bytes + i * 4u, cells[i]);
    fdt_prop(b, name, bytes, count * 4u);
}

static uint8_t *fdt_finish(FdtBuilder *b, size_t *out_size)
{
    size_t structure_padded = (b->structure_len + 3u) & ~3u;
    size_t total = 56u + structure_padded + b->strings_len;
    uint8_t *blob = (uint8_t *)calloc(1, total);

    CHECK(blob != NULL);
    put_be32(blob + 0, 0xd00dfeedu);
    put_be32(blob + 4, (uint32_t)total);
    put_be32(blob + 8, 56u);
    put_be32(blob + 12, (uint32_t)(56u + structure_padded));
    put_be32(blob + 16, 40u);
    put_be32(blob + 20, 17u);
    put_be32(blob + 24, 16u);
    put_be32(blob + 28, 0u);
    put_be32(blob + 32, (uint32_t)b->strings_len);
    put_be32(blob + 36, (uint32_t)b->structure_len);
    memcpy(blob + 56u, b->structure, b->structure_len);
    memcpy(blob + 56u + structure_padded, b->strings, b->strings_len);
    *out_size = total;
    return blob;
}

static uint8_t *build_fixture_fdt(size_t *out_size)
{
    static const uint32_t reg[8] = {
        0x12340000u, 0x10000u, 0x12350000u, 0x10000u,
        0x12360000u, 0x10000u, 0x12370000u, 0x10000u
    };
    static const uint32_t cmd_reg[2] = {0x23450000u, 0x20000u};
    FdtBuilder builder;

    memset(&builder, 0, sizeof(builder));
    fdt_begin(&builder, "");
    fdt_prop(&builder, "compatible", "test,board", 11u);
    fdt_prop_u32(&builder, "#address-cells", 1u);
    fdt_prop_u32(&builder, "#size-cells", 1u);

    fdt_begin(&builder, "rpmh-rsc@12340000");
    fdt_prop(&builder, "compatible", "qcom,rpmh-rsc", 14u);
    fdt_prop_cells(&builder, "reg", reg, 8u);
    fdt_prop_u32(&builder, "qcom,drv-id", 2u);
    fdt_prop_u32(&builder, "qcom,tcs-offset", 0xe00u);
    fdt_prop_cells(&builder, "qcom,tcs-config", kTcsConfig,
                   YUDI_STAGE40_TCS_CONFIG_CELLS);
    fdt_begin(&builder, "bcm_voter");
    fdt_prop_u32(&builder, "qcom,tcs-wait", kWaitMask);
    fdt_end(&builder);
    fdt_end(&builder);

    fdt_begin(&builder, "reserved-memory");
    fdt_prop_u32(&builder, "#address-cells", 1u);
    fdt_prop_u32(&builder, "#size-cells", 1u);
    fdt_begin(&builder, "cmd-db@23450000");
    fdt_prop(&builder, "compatible", "qcom,cmd-db", 12u);
    fdt_prop_cells(&builder, "reg", cmd_reg, 2u);
    fdt_end(&builder);
    fdt_end(&builder);

    fdt_end(&builder);
    fdt_token(&builder, 9u);
    return fdt_finish(&builder, out_size);
}

static YudiStage40PlatformProperties fixture_properties(void)
{
    YudiStage40PlatformProperties props;

    memset(&props, 0, sizeof(props));
    props.struct_version = YUDI_STAGE40_PLATFORM_VERSION;
    props.struct_size = (uint32_t)sizeof(props);
    props.source = YUDI_STAGE40_SOURCE_PLATFORM_DATA;
    props.voter_index = 0u;
    props.controller_base = 0x12340000u;
    props.controller_size = 0x40000u;
    props.drv_window_base = 0x12360000u;
    props.drv_window_size = 0x10000u;
    props.cmd_db_base = 0x23450000u;
    props.cmd_db_size = 0x20000u;
    props.drv_id = 2u;
    props.tcs_offset = 0xe00u;
    props.wait_mask = kWaitMask;
    memcpy(props.tcs_config, kTcsConfig, sizeof(props.tcs_config));
    return props;
}

static YudiStage40Geometry fixture_geometry(void)
{
    YudiStage40PlatformProperties props = fixture_properties();
    YudiStage40Geometry geometry;

    CHECK(yudi_stage40_geometry_from_properties(&props, &geometry) ==
          YUDI_STAGE40_OK);
    return geometry;
}

/* ---- fake platform map ---- */
typedef struct {
    int fail_map_window;
    int fail_read;
    uint32_t fail_read_offset;
    unsigned map_calls;
    unsigned unmap_calls;
    unsigned read_calls;
    unsigned open_mask;
    uint32_t rsc_word;
    uint32_t cmd_word;
    YudiStage40PlatformMap ops;
} FakeMap;

static int fake_map_read_only(void *ctx, unsigned window, uint32_t base,
                              uint32_t size)
{
    FakeMap *fake = (FakeMap *)ctx;

    ++fake->map_calls;
    if (base == 0u || size == 0u) return -1;
    if ((int)window == fake->fail_map_window) return -1;
    fake->open_mask |= 1u << window;
    return 0;
}

static void fake_unmap(void *ctx, unsigned window)
{
    FakeMap *fake = (FakeMap *)ctx;

    ++fake->unmap_calls;
    fake->open_mask &= ~(1u << window);
}

static int fake_read32(void *ctx, unsigned window, uint32_t offset,
                       uint32_t *value)
{
    FakeMap *fake = (FakeMap *)ctx;

    ++fake->read_calls;
    if (fake->fail_read || offset == fake->fail_read_offset) {
        *value = 0xdeadbeefu;
        return -1;
    }
    *value = window == YUDI_STAGE40_RSC_WINDOW ? fake->rsc_word
                                                : fake->cmd_word;
    return 0;
}

static void fake_map_init(FakeMap *fake)
{
    memset(fake, 0, sizeof(*fake));
    fake->fail_map_window = -1;
    fake->rsc_word = 0x31415926u;
    fake->cmd_word = 0x27182818u;
    fake->ops.struct_version = YUDI_STAGE40_PLATFORM_VERSION;
    fake->ops.struct_size = (uint32_t)sizeof(fake->ops);
    fake->ops.ctx = fake;
    fake->ops.map_read_only = fake_map_read_only;
    fake->ops.unmap = fake_unmap;
    fake->ops.read32 = fake_read32;
}

/* ---- geometry/FDT/tcs tests ---- */
static void test_fdt_geometry(void)
{
    size_t size = 0;
    uint8_t *blob = build_fixture_fdt(&size);
    YudiStage40FdtSelector selector = {
        "qcom,rpmh-rsc", "qcom,cmd-db", 0u, YUDI_STAGE40_SOURCE_FDT
    };
    YudiStage40PlatformProperties props;
    YudiStage40Geometry geometry;
    uint32_t offset = 0;

    CHECK(yudi_stage40_platform_fdt_extract(blob, size, &selector, &props) ==
          YUDI_STAGE40_OK);
    CHECK(props.controller_base == 0x12340000u);
    CHECK(props.controller_size == 0x40000u);
    CHECK(props.drv_window_base == 0x12360000u);
    CHECK(props.drv_window_size == 0x10000u);
    CHECK(props.cmd_db_base == 0x23450000u);
    CHECK(props.cmd_db_size == 0x20000u);
    CHECK(props.drv_id == 2u);
    CHECK(props.tcs_offset == 0xe00u);
    CHECK(props.wait_mask == kWaitMask);
    CHECK(yudi_stage40_geometry_from_properties(&props, &geometry) ==
          YUDI_STAGE40_OK);
    CHECK(geometry.total_tcs == 4u);
    CHECK(yudi_stage40_geometry_validate(&geometry) == YUDI_STAGE40_OK);
    CHECK(yudi_stage40_tcs_offset(&geometry, 0u, YUDI_ICC_MAX_CMDS,
                                  YUDI_RSC_CONTROL, &offset) ==
          YUDI_STAGE40_OK);
    CHECK(offset == 0xe00u + YUDI_RSC_CONTROL);
    CHECK(yudi_stage40_tcs_offset(&geometry, 3u, YUDI_ICC_MAX_CMDS,
                                  YUDI_RSC_WAIT_COMPLETE, &offset) ==
          YUDI_STAGE40_OK);
    /* Illegal TCS index and unaligned register are rejected. */
    CHECK(yudi_stage40_tcs_offset(&geometry, 4u, 0u, YUDI_RSC_CONTROL,
                                  &offset) == YUDI_STAGE40_ERR_TCS);
    CHECK(yudi_stage40_tcs_offset(&geometry, 0u, 0u, 0x15u, &offset) ==
          YUDI_STAGE40_ERR_INPUT);

    selector.rsc_match_index = 1u;
    CHECK(yudi_stage40_platform_fdt_extract(blob, size, &selector, &props) ==
          YUDI_STAGE40_ERR_FDT);
    selector.rsc_match_index = 0u;
    blob[0] = 0;
    CHECK(yudi_stage40_platform_fdt_extract(blob, size, &selector, &props) ==
          YUDI_STAGE40_ERR_FDT);
    free(blob);
}

static void test_illegal_geometry(void)
{
    YudiStage40PlatformProperties props;
    YudiStage40Geometry geometry;

    props = fixture_properties();
    props.tcs_config[0] = 2u;
    props.tcs_config[1] = 2u;
    props.tcs_config[2] = 2u; /* duplicate TCS type */
    props.tcs_config[3] = 1u;
    CHECK(yudi_stage40_geometry_from_properties(&props, &geometry) ==
          YUDI_STAGE40_ERR_GEOMETRY);

    props = fixture_properties();
    props.tcs_offset = 0xfff0u; /* last TCS outside DRV window */
    CHECK(yudi_stage40_geometry_from_properties(&props, &geometry) ==
          YUDI_STAGE40_ERR_GEOMETRY);

    props = fixture_properties();
    props.drv_window_base = 0x12330000u; /* drv window outside controller */
    CHECK(yudi_stage40_geometry_from_properties(&props, &geometry) ==
          YUDI_STAGE40_ERR_GEOMETRY);

    props = fixture_properties();
    props.cmd_db_base = 0x12340000u; /* overlaps controller */
    CHECK(yudi_stage40_geometry_from_properties(&props, &geometry) ==
          YUDI_STAGE40_ERR_GEOMETRY);

    props = fixture_properties();
    props.cmd_db_base = 0x23450100u; /* unaligned command-db window */
    CHECK(yudi_stage40_geometry_from_properties(&props, &geometry) ==
          YUDI_STAGE40_ERR_GEOMETRY);

    props = fixture_properties();
    props.cmd_db_size = YUDI_STAGE40_MAX_CMD_DB_SIZE + 0x1000u;
    CHECK(yudi_stage40_geometry_from_properties(&props, &geometry) ==
          YUDI_STAGE40_ERR_GEOMETRY);

    props = fixture_properties();
    props.cmd_db_base = 0xfffff000u; /* window crosses the 4GiB address bound */
    CHECK(yudi_stage40_geometry_from_properties(&props, &geometry) ==
          YUDI_STAGE40_ERR_GEOMETRY);

    props = fixture_properties();
    props.tcs_offset = 0xe01u; /* unaligned TCS base */
    CHECK(yudi_stage40_geometry_from_properties(&props, &geometry) ==
          YUDI_STAGE40_ERR_GEOMETRY);

    props = fixture_properties();
    CHECK(yudi_stage40_geometry_from_properties(&props, &geometry) ==
          YUDI_STAGE40_OK);
    geometry.total_tcs = 3u; /* mismatched derived total */
    CHECK(yudi_stage40_geometry_validate(&geometry) ==
          YUDI_STAGE40_ERR_GEOMETRY);

    props = fixture_properties();
    props.drv_id = 4u;
    CHECK(yudi_stage40_geometry_from_properties(&props, &geometry) ==
          YUDI_STAGE40_ERR_GEOMETRY);

    props = fixture_properties();
    for (unsigned i = 0; i < YUDI_STAGE40_TCS_CONFIG_CELLS; ++i)
        props.tcs_config[i] = 0u;
    props.tcs_config[0] = 2u;
    props.tcs_config[1] = 0u;
    CHECK(yudi_stage40_geometry_from_properties(&props, &geometry) !=
          YUDI_STAGE40_OK);

    props = fixture_properties();
    for (unsigned i = 0; i < YUDI_STAGE40_TCS_CONFIG_CELLS; ++i)
        props.tcs_config[i] = 0u;
    props.tcs_config[0] = 2u;
    props.tcs_config[1] = 16u;
    props.tcs_config[2] = 0u;
    props.tcs_config[3] = 1u; /* total 17 exceeds hardware TCS bound */
    CHECK(yudi_stage40_geometry_from_properties(&props, &geometry) ==
          YUDI_STAGE40_ERR_GEOMETRY);
}

/* ---- MMIO binding tests ---- */
static void test_mmio_binding(void)
{
    YudiStage40Geometry geometry = fixture_geometry();
    FakeMap fake;
    YudiStage40Mmio mmio = {0};
    YudiStage40ReadOps ops = {0};
    uint32_t value = 0;

    fake_map_init(&fake);
    CHECK(yudi_stage40_mmio_read_ops(&mmio, &ops) == YUDI_STAGE40_ERR_STATE);
    CHECK(yudi_stage40_mmio_write32(NULL, 0u, 0u, 0u) ==
          YUDI_STAGE40_ERR_WRITE_BLOCKED);

    /* Fail mapping second window: first mapped window must be unmapped. */
    fake.fail_map_window = YUDI_STAGE40_CMD_DB_WINDOW;
    CHECK(yudi_stage40_mmio_open(&mmio, &geometry, &fake.ops) ==
          YUDI_STAGE40_ERR_MMIO);
    CHECK(fake.map_calls == 2u && fake.unmap_calls == 1u);
    CHECK(yudi_stage40_mmio_read_ops(&mmio, &ops) == YUDI_STAGE40_ERR_STATE);

    fake_map_init(&fake);
    CHECK(yudi_stage40_mmio_open(&mmio, &geometry, &fake.ops) ==
          YUDI_STAGE40_OK);
    CHECK(fake.map_calls == 2u && fake.open_mask == 3u);
    CHECK(yudi_stage40_mmio_read_ops(&mmio, &ops) == YUDI_STAGE40_OK);
    CHECK(ops.read32 != NULL && ops.ctx == &mmio);
    CHECK(ops.read32(ops.ctx, YUDI_STAGE40_RSC_WINDOW, 0x0cu, &value) ==
          YUDI_STAGE40_OK);
    CHECK(value == fake.rsc_word);
    CHECK(ops.read32(ops.ctx, YUDI_STAGE40_CMD_DB_WINDOW, 0x10u, &value) ==
          YUDI_STAGE40_OK);
    CHECK(value == fake.cmd_word);
    CHECK(ops.read32(ops.ctx, YUDI_STAGE40_RSC_WINDOW, 0x02u, &value) ==
          YUDI_STAGE40_ERR_MMIO);
    CHECK(ops.read32(ops.ctx, YUDI_STAGE40_RSC_WINDOW, 0x10000u, &value) ==
          YUDI_STAGE40_ERR_MMIO);
    CHECK(ops.read32(ops.ctx, YUDI_STAGE40_WINDOW_COUNT, 0u, &value) ==
          YUDI_STAGE40_ERR_INPUT);

    /* Read failure must return an error and leave *value untouched, never
     * publishing callback garbage or fabricating a zero/sentinel value. */
    fake.fail_read_offset = 0x0cu;
    value = 0x12345678u;
    CHECK(ops.read32(ops.ctx, YUDI_STAGE40_RSC_WINDOW, 0x0cu, &value) ==
          YUDI_STAGE40_ERR_MMIO);
    CHECK(value == 0x12345678u);

    /* Write attempts are refused with BLOCKED and touch nothing. */
    unsigned read_calls = fake.read_calls;
    unsigned map_calls = fake.map_calls;
    CHECK(yudi_stage40_mmio_write32(&mmio, YUDI_STAGE40_RSC_WINDOW, 0x0cu,
                                    0xffffffffu) ==
          YUDI_STAGE40_ERR_WRITE_BLOCKED);
    CHECK(fake.read_calls == read_calls && fake.map_calls == map_calls);
    yudi_stage40_mmio_close(&mmio);
    CHECK(fake.unmap_calls == 2u && fake.open_mask == 0u);
    CHECK(ops.read32(ops.ctx, YUDI_STAGE40_RSC_WINDOW, 0x0cu, &value) ==
          YUDI_STAGE40_ERR_STATE);
}

/* ---- fake board backend ---- */
typedef struct {
    int boot_arg;
    int acquire_rc;
    int geometry_mode; /* 0 valid, 1 illegal */
    int census_rc;
    int census_read_offset;
    int census_read_window;
    int census_read_rc;
    uint32_t census_read_value;
    unsigned boot_arg_calls;
    unsigned acquire_calls;
    unsigned release_calls;
    unsigned census_calls;
    unsigned reenter_calls;
    int reenter_rc;
    YudiStage40Geometry geometry;
    FakeMap map;
    YudiStage40BoardBackend backend;
} FakeBoard;

static FakeBoard *g_fake_board;

static int fake_boot_arg(void *cookie)
{
    FakeBoard *fake = (FakeBoard *)cookie;

    ++fake->boot_arg_calls;
    if (fake->reenter_calls) {
        fake->reenter_rc = yudi_stage40_xnu_census();
        --fake->reenter_calls;
    }
    return fake->boot_arg;
}

static int fake_acquire(void *cookie, YudiStage40Geometry *geometry,
                        YudiStage40PlatformMap *map)
{
    FakeBoard *fake = (FakeBoard *)cookie;

    ++fake->acquire_calls;
    if (fake->acquire_rc) return fake->acquire_rc;
    fake->geometry = fixture_geometry();
    if (fake->geometry_mode == 1) fake->geometry.tcs_offset = 0xfff0u;
    *geometry = fake->geometry;
    *map = fake->map.ops;
    return 0;
}

static void fake_release(void *cookie)
{
    FakeBoard *fake = (FakeBoard *)cookie;

    ++fake->release_calls;
}

static int fake_census(void *cookie, const YudiStage40Geometry *geometry,
                       const YudiStage40ReadOps *read_ops)
{
    FakeBoard *fake = (FakeBoard *)cookie;
    uint32_t value = 0;
    int rc;

    ++fake->census_calls;
    CHECK(geometry != NULL && read_ops != NULL && read_ops->read32 != NULL);
    CHECK(geometry->drv_id == 2u && geometry->tcs_offset == 0xe00u);
    rc = read_ops->read32(read_ops->ctx, fake->census_read_window,
                          (uint32_t)fake->census_read_offset, &value);
    fake->census_read_rc = rc;
    fake->census_read_value = value;
    if (fake->census_rc) return fake->census_rc;
    return rc;
}

static void fake_board_init(FakeBoard *fake)
{
    memset(fake, 0, sizeof(*fake));
    fake->boot_arg = 1;
    fake->census_read_window = YUDI_STAGE40_RSC_WINDOW;
    fake->census_read_offset = 0x0c;
    fake_map_init(&fake->map);
    fake->backend.struct_version = YUDI_STAGE40_BOARD_BACKEND_VERSION;
    fake->backend.struct_size = (uint32_t)sizeof(fake->backend);
    fake->backend.cookie = fake;
    fake->backend.boot_arg_enabled = fake_boot_arg;
    fake->backend.platform_acquire = fake_acquire;
    fake->backend.platform_release = fake_release;
    fake->backend.census_run = fake_census;
}

static void install_fake(FakeBoard *fake)
{
    fake_board_init(fake);
    g_fake_board = fake;
    yudi_stage40_board_test_reset();
    CHECK(yudi_stage40_board_test_register(&fake->backend) ==
          YUDI_STAGE40_BOARD_OK);
}

static void test_registration_order(void)
{
    FakeBoard fake;
    YudiStage40BoardBackend malformed;

    yudi_stage40_board_test_reset();
    /* Entry before platform registration must fail closed without callbacks. */
    CHECK(yudi_stage40_xnu_census() == YUDI_STAGE40_BOARD_ERR_UNSUPPORTED);
    CHECK(yudi_stage40_xnu_census() == YUDI_STAGE40_BOARD_ERR_UNSUPPORTED);

    memset(&malformed, 0, sizeof(malformed));
    malformed.struct_version = YUDI_STAGE40_BOARD_BACKEND_VERSION;
    malformed.struct_size = (uint32_t)sizeof(malformed);
    CHECK(yudi_stage40_board_test_register(&malformed) ==
          YUDI_STAGE40_BOARD_ERR_BACKEND);
    CHECK(yudi_stage40_xnu_census() == YUDI_STAGE40_BOARD_ERR_UNSUPPORTED);

    fake_board_init(&fake);
    g_fake_board = &fake;
    CHECK(yudi_stage40_board_test_register(&fake.backend) ==
          YUDI_STAGE40_BOARD_OK);
    CHECK(yudi_stage40_board_test_register(&fake.backend) ==
          YUDI_STAGE40_BOARD_ERR_ORDER);
    fake.boot_arg = 0;
    CHECK(yudi_stage40_xnu_census() == YUDI_STAGE40_BOARD_ERR_DISABLED);
    CHECK(fake.boot_arg_calls == 1u && fake.acquire_calls == 0u &&
          fake.census_calls == 0u && fake.release_calls == 0u);
    CHECK(fake.map.map_calls == 0u && fake.map.read_calls == 0u);
    CHECK(yudi_stage40_board_test_register(&fake.backend) ==
          YUDI_STAGE40_BOARD_ERR_ORDER);
}

static void test_boot_arg_gate(void)
{
    FakeBoard fake;

    install_fake(&fake);
    fake.boot_arg = 0;
    CHECK(yudi_stage40_xnu_census() == YUDI_STAGE40_BOARD_ERR_DISABLED);
    CHECK(fake.boot_arg_calls == 1u && fake.acquire_calls == 0u &&
          fake.census_calls == 0u && fake.map.map_calls == 0u &&
          fake.map.read_calls == 0u);
    CHECK(yudi_stage40_xnu_census() == YUDI_STAGE40_BOARD_ERR_DISABLED);
    CHECK(fake.boot_arg_calls == 1u && fake.acquire_calls == 0u);

    install_fake(&fake);
    fake.boot_arg = 2;
    CHECK(yudi_stage40_xnu_census() == YUDI_STAGE40_BOARD_ERR_DISABLED);
    CHECK(fake.acquire_calls == 0u && fake.map.map_calls == 0u);

    install_fake(&fake);
    fake.boot_arg = -1;
    CHECK(yudi_stage40_xnu_census() == YUDI_STAGE40_BOARD_ERR_DISABLED);
    CHECK(fake.acquire_calls == 0u && fake.map.map_calls == 0u);
}

static void test_enabled_success_and_lifecycle(void)
{
    FakeBoard fake;

    install_fake(&fake);
    CHECK(yudi_stage40_xnu_census() == YUDI_STAGE40_BOARD_OK);
    CHECK(fake.boot_arg_calls == 1u && fake.acquire_calls == 1u &&
          fake.census_calls == 1u && fake.release_calls == 1u);
    CHECK(fake.map.map_calls == 2u && fake.map.unmap_calls == 2u);
    CHECK(fake.map.read_calls == 1u);
    CHECK(fake.census_read_rc == YUDI_STAGE40_OK);
    CHECK(fake.census_read_value == fake.map.rsc_word);
    CHECK(fake.map.open_mask == 0u);
    CHECK(yudi_stage40_xnu_census() == YUDI_STAGE40_BOARD_ERR_REPEAT);
    CHECK(fake.boot_arg_calls == 1u && fake.acquire_calls == 1u &&
          fake.census_calls == 1u && fake.release_calls == 1u);
    CHECK(fake.map.read_calls == 1u);
}

static void test_read_failure_and_retained(void)
{
    FakeBoard fake;

    install_fake(&fake);
    fake.map.fail_read_offset = 0x0c;
    CHECK(yudi_stage40_xnu_census() == YUDI_STAGE40_BOARD_ERR_CENSUS);
    CHECK(fake.census_calls == 1u);
    CHECK(fake.census_read_rc == YUDI_STAGE40_ERR_MMIO);
    CHECK(fake.census_read_value == 0u);
    CHECK(fake.map.unmap_calls == 2u && fake.map.open_mask == 0u);
    CHECK(fake.release_calls == 1u);
    CHECK(yudi_stage40_xnu_census() == YUDI_STAGE40_BOARD_ERR_RETAINED);
    CHECK(fake.boot_arg_calls == 1u && fake.acquire_calls == 1u &&
          fake.census_calls == 1u);
    CHECK(fake.map.read_calls == 1u);
}

static void test_invalid_tcs_and_backend_failures(void)
{
    FakeBoard fake;
    YudiStage40BoardBackend malformed;

    install_fake(&fake);
    fake.geometry_mode = 1;
    CHECK(yudi_stage40_xnu_census() == YUDI_STAGE40_BOARD_ERR_GEOMETRY);
    CHECK(fake.census_calls == 0u && fake.map.map_calls == 0u &&
          fake.map.read_calls == 0u && fake.release_calls == 1u);
    CHECK(yudi_stage40_xnu_census() == YUDI_STAGE40_BOARD_ERR_RETAINED);

    install_fake(&fake);
    fake.acquire_rc = 1;
    CHECK(yudi_stage40_xnu_census() == YUDI_STAGE40_BOARD_ERR_BACKEND);
    CHECK(fake.census_calls == 0u && fake.map.map_calls == 0u &&
          fake.release_calls == 1u);

    install_fake(&fake);
    fake.map.fail_map_window = YUDI_STAGE40_CMD_DB_WINDOW;
    CHECK(yudi_stage40_xnu_census() == YUDI_STAGE40_BOARD_ERR_MMIO);
    CHECK(fake.census_calls == 0u && fake.map.read_calls == 0u);
    CHECK(fake.map.unmap_calls == 1u && fake.release_calls == 1u);
    CHECK(yudi_stage40_xnu_census() == YUDI_STAGE40_BOARD_ERR_RETAINED);

    /* Re-entry during the one-time boot-arg callback is retained. */
    install_fake(&fake);
    fake.reenter_calls = 1u;
    CHECK(yudi_stage40_xnu_census() == YUDI_STAGE40_BOARD_OK);
    CHECK(fake.reenter_rc == YUDI_STAGE40_BOARD_ERR_RETAINED);
    CHECK(fake.boot_arg_calls == 1u && fake.acquire_calls == 1u &&
          fake.census_calls == 1u);

    yudi_stage40_board_test_reset();
    memset(&malformed, 0, sizeof(malformed));
    malformed = fake.backend;
    malformed.struct_version = 99u;
    CHECK(yudi_stage40_board_test_register(&malformed) ==
          YUDI_STAGE40_BOARD_ERR_BACKEND);
}

int main(void)
{
    (void)g_fake_board;
    test_fdt_geometry();
    test_illegal_geometry();
    test_mmio_binding();
    test_registration_order();
    test_boot_arg_gate();
    test_enabled_success_and_lifecycle();
    test_read_failure_and_retained();
    test_invalid_tcs_and_backend_failures();
    puts("PASS: stage40 board registration host suite");
    return 0;
}
