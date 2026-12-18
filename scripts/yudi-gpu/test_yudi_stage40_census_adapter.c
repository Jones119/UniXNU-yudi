/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* End-to-end fake-MMIO host test for the stage40 board adapter + S0 core +
 * shared JSONL emitter. Never touches a device or real platform mapping.
 *
 * Profile argv[1] selects one scenario. The captured JSONL is written to
 * stdout and ADAPTER_RC=<rc> to stderr; internal assertions also run in C.
 * The Python wrapper validates the emitted log with the existing strict
 * yudi_icc_census_log.py schema validator. */
#include "yudi_stage40_census_adapter.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "yudi_icc_census.h"
#include "yudi_icc_census_core.h"
#include "yudi_stage40_mmio.h"

#define WINDOW_SIZE 0x4000u
#define DB_WINDOW_SIZE 0x1000u
#define LOG_CAPACITY (256u * 1024u)

char bootsessionuuid_string[37] = "22743c62-496d-4957-84f7-9f51a1d5b200";

static char g_log[LOG_CAPACITY];
static size_t g_log_len;
static char g_fail_kind[16];
static uint32_t g_fail_seq;
static uint32_t g_tcs_ids[16];
static int g_use_tcs_ids;

static int check_failed(const char *expr, int line)
{
    fprintf(stderr, "CHECK FAILED line %d: %s\n", line, expr);
    return 1;
}

#define CHECK(expr) do { if (!(expr)) return check_failed(#expr, __LINE__); } while (0)

void IOLog(const char *format, ...)
{
    va_list args;
    int written;

    if (g_log_len + 1u >= sizeof(g_log)) return;
    va_start(args, format);
    written = vsnprintf(g_log + g_log_len, sizeof(g_log) - g_log_len,
                        format, args);
    va_end(args);
    if (written > 0) {
        size_t add = (size_t)written;
        if (g_log_len + add >= sizeof(g_log))
            g_log_len = sizeof(g_log) - 1u;
        else
            g_log_len += add;
    }
}

int yudi_stage40_census_adapter_host_sink_fault(const char *kind, uint32_t seq)
{
    if (!kind) return 0;
    if (strcmp(kind, g_fail_kind) != 0) return 0;
    return g_fail_seq == 0u || g_fail_seq == seq;
}

void yudi_stage40_census_adapter_host_tcs_ids(uint32_t ids[16])
{
    for (unsigned i = 0; i < 16u; ++i)
        ids[i] = g_use_tcs_ids ? g_tcs_ids[i] : i;
}

typedef struct {
    uint32_t regs[WINDOW_SIZE / 4u];
    uint8_t cmd_db[DB_WINDOW_SIZE];
    unsigned rsc_reads;
    unsigned cmd_db_reads;
    uint32_t fail_rsc_offset;
    unsigned fail_cmd_db_at;
} Fake;

static void fake_put16(uint8_t *p, unsigned v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void fake_put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/* Same synthetic command-db fixture shape used by the S0 core host test. */
static void make_cmd_db(uint8_t db[DB_WINDOW_SIZE])
{
    uint8_t *e0;
    uint8_t *e1;

    memset(db, 0, DB_WINDOW_SIZE);
    fake_put32(db + 0, 0x00010000u);
    db[4] = 0xdb; db[5] = 0x30; db[6] = 0x03; db[7] = 0x0c;
    fake_put16(db + 8 + 0, 5u);
    fake_put16(db + 8 + 2, 0u);
    fake_put16(db + 8 + 4, 240u);
    fake_put16(db + 8 + 6, 2u);
    fake_put16(db + 8 + 8, 0x0100u);
    e0 = db + 144;
    memcpy(e0, "SH0", 3);
    fake_put32(e0 + 16, 0x00050010u);
    fake_put16(e0 + 20, 8u);
    fake_put16(e0 + 22, 0u);
    e1 = db + 168;
    memcpy(e1, "MC0", 3);
    fake_put32(e1 + 16, 0x00050020u);
    fake_put16(e1 + 20, 8u);
    fake_put16(e1 + 22, 8u);
    fake_put32(db + 384 + 0, 12345u);
    fake_put16(db + 384 + 4, 16u);
    fake_put16(db + 384 + 6, 2u);
    fake_put32(db + 384 + 8, 12345u);
    fake_put16(db + 384 + 12, 16u);
    fake_put16(db + 384 + 14, 1u);
}

static void fake_init(Fake *f)
{
    memset(f, 0, sizeof(*f));
    f->fail_rsc_offset = UINT32_MAX;
    f->regs[0x0cu / 4u] = 8u << 12;
    for (unsigned tcs = 0; tcs < 8u; ++tcs) {
        uint32_t base = 0xd00u + tcs * 672u;
        f->regs[(base + 0x14u) / 4u] = 0u;
        f->regs[(base + 0x18u) / 4u] = 1u;
        f->regs[(base + 0x1cu) / 4u] = 0u;
        f->regs[(base + 0x10u) / 4u] = 0u;
        for (unsigned slot = 0; slot < 16u; ++slot) {
            uint32_t cmd = base + 0x30u + slot * 20u;
            f->regs[(cmd + 0x00u) / 4u] = 0x10108u;
            f->regs[(cmd + 0x04u) / 4u] = 0x5000u + slot;
            f->regs[(cmd + 0x08u) / 4u] = 0x100u + slot;
            f->regs[(cmd + 0x0cu) / 4u] =
                (slot & 1u) ? 0x00010000u : 0x00010001u;
        }
    }
    make_cmd_db(f->cmd_db);
}

static int fake_read32(void *ctx, unsigned window, uint32_t offset,
                       uint32_t *value)
{
    Fake *f = (Fake *)ctx;

    if (!f || !value) return YUDI_STAGE40_ERR_INPUT;
    if (window == YUDI_STAGE40_RSC_WINDOW) {
        ++f->rsc_reads;
        if (f->fail_rsc_offset != UINT32_MAX &&
            offset == f->fail_rsc_offset) {
            *value = 0xdeadbeefu; /* must never be published as hardware zero */
            return YUDI_STAGE40_ERR_MMIO;
        }
        if ((offset & 3u) != 0u || offset > WINDOW_SIZE - 4u)
            return YUDI_STAGE40_ERR_MMIO;
        *value = f->regs[offset / 4u];
        return YUDI_STAGE40_OK;
    }
    if (window == YUDI_STAGE40_CMD_DB_WINDOW) {
        ++f->cmd_db_reads;
        if (f->fail_cmd_db_at != 0u &&
            f->cmd_db_reads == f->fail_cmd_db_at) {
            *value = 0xdeadbeefu;
            return YUDI_STAGE40_ERR_MMIO;
        }
        if ((offset & 3u) != 0u || offset > DB_WINDOW_SIZE - 4u)
            return YUDI_STAGE40_ERR_MMIO;
        *value = (uint32_t)f->cmd_db[offset] |
                 ((uint32_t)f->cmd_db[offset + 1u] << 8) |
                 ((uint32_t)f->cmd_db[offset + 2u] << 16) |
                 ((uint32_t)f->cmd_db[offset + 3u] << 24);
        return YUDI_STAGE40_OK;
    }
    return YUDI_STAGE40_ERR_INPUT;
}

static void make_geometry(YudiStage40Geometry *g, unsigned total)
{
    static const uint32_t stock[10] = {2u, 3u, 0u, 2u, 1u, 2u,
                                       3u, 0u, 4u, 1u};
    static const uint32_t seven[10] = {2u, 3u, 0u, 2u, 1u, 1u,
                                       3u, 0u, 4u, 1u};
    static const uint32_t six[10] = {2u, 2u, 0u, 2u, 1u, 1u,
                                     3u, 0u, 4u, 1u};

    memset(g, 0, sizeof(*g));
    g->struct_version = YUDI_STAGE40_PLATFORM_VERSION;
    g->struct_size = (uint32_t)sizeof(*g);
    g->source = YUDI_STAGE40_SOURCE_ADT;
    g->voter_index = 0u;
    g->controller_base = 0x17a00000u;
    g->controller_size = 0x100000u;
    g->drv_window_base = 0x17a20000u;
    g->drv_window_size = WINDOW_SIZE;
    g->cmd_db_base = 0x23450000u;
    g->cmd_db_size = DB_WINDOW_SIZE;
    g->drv_id = 2u;
    g->tcs_offset = 0xd00u;
    g->wait_mask = 3u;
    g->total_tcs = total;
    if (total == 8u) memcpy(g->tcs_config, stock, sizeof(stock));
    else if (total == 7u) memcpy(g->tcs_config, seven, sizeof(seven));
    else memcpy(g->tcs_config, six, sizeof(six));
}

static unsigned count_lines(void)
{
    unsigned lines = 0;
    for (size_t i = 0; i < g_log_len; ++i)
        if (g_log[i] == '\n') ++lines;
    return lines;
}

static unsigned count_substr(const char *needle)
{
    unsigned count = 0;
    size_t len = strlen(needle);
    const char *p = g_log;
    while ((p = strstr(p, needle)) != NULL) {
        ++count;
        p += len;
    }
    return count;
}

static int has_record(const char *kind, const char *session, uint32_t seq)
{
    char needle[160];
    snprintf(needle, sizeof(needle),
             "{\"kind\":\"%s\",\"schema\":1,\"domain\":\"yudi-icc-census-v1\","
             "\"session\":\"%s\",\"seq\":%u,",
             kind, session, seq);
    return count_substr(needle) == 1u;
}

static int run_success(Fake *f, YudiStage40Geometry *g)
{
    static const char *const session =
        "22743c62-496d-4957-84f7-9f51a1d5b200";
    YudiStage40ReadOps ops = {fake_read32, f};
    int rc = yudi_stage40_census_adapter_run(g, &ops);

    CHECK(rc == 0);
    CHECK(count_lines() == 145u);
    CHECK(count_substr("\"kind\":\"geometry\"") == 1u);
    CHECK(count_substr("\"kind\":\"tcs\"") == 8u);
    CHECK(count_substr("\"kind\":\"cmd\"") == 128u);
    CHECK(count_substr("\"kind\":\"summary\"") == 1u);
    CHECK(has_record("geometry", session, 8u));
    CHECK(count_substr("\"hw_config\":32768,\"hw_read_status\":0") == 1u);
    for (unsigned i = 0; i < 8u; ++i) {
        CHECK(has_record("tcs", session, 9u + 17u * i));
        for (unsigned slot = 0; slot < 16u; ++slot)
            CHECK(has_record("cmd", session,
                             10u + 17u * i + slot));
    }
    CHECK(has_record("summary", session, 145u));
    CHECK(count_substr("\"rc\":0,\"tcs_records\":8,\"cmd_records\":128,"
                       "\"read_errors\":0,\"bound\":1") == 1u);
    CHECK(f->rsc_reads == 1u + 8u * (4u + 16u * 4u));
    CHECK(f->cmd_db_reads == DB_WINDOW_SIZE / 4u);
    return 0;
}

static int run_geometry_failure(YudiStage40Geometry *g)
{
    Fake f;
    YudiStage40ReadOps ops;
    int rc;

    fake_init(&f);
    ops.read32 = fake_read32;
    ops.ctx = &f;
    rc = yudi_stage40_census_adapter_run(g, &ops);
    CHECK(rc == -81);
    CHECK(count_lines() == 9u);
    CHECK(count_substr("\"kind\":\"geometry\"") == 1u);
    CHECK(count_substr("\"kind\":\"tcs\"") == 0u);
    CHECK(count_substr("\"kind\":\"cmd\"") == 0u);
    CHECK(count_substr("\"kind\":\"summary\"") == 1u);
    CHECK(has_record("geometry",
                     "22743c62-496d-4957-84f7-9f51a1d5b200", 8u));
    CHECK(has_record("summary",
                     "22743c62-496d-4957-84f7-9f51a1d5b200", 9u));
    if (g->total_tcs == 7u) {
        CHECK(count_substr("\"cfg_attempted\":1,\"cfg_rc\":0,"
                           "\"max_tcs\":8,\"total_tcs\":7") == 1u);
    } else {
        CHECK(count_substr("\"cfg_attempted\":1,\"cfg_rc\":0,"
                           "\"max_tcs\":8,\"total_tcs\":6") == 1u);
    }
    CHECK(count_substr("\"rc\":-81,") == 1u);
    return 0;
}

static int run_reverse(void)
{
    Fake f;
    YudiStage40Geometry g;
    YudiStage40ReadOps ops;
    int rc;

    fake_init(&f);
    make_geometry(&g, 8u);
    ops.read32 = fake_read32;
    ops.ctx = &f;
    g_use_tcs_ids = 1;
    for (unsigned i = 0; i < 16u; ++i) g_tcs_ids[i] = 15u - i;
    rc = yudi_stage40_census_adapter_run(&g, &ops);
    g_use_tcs_ids = 0;
    CHECK(rc == -81);
    CHECK(count_lines() == 8u);
    CHECK(count_substr("\"kind\":\"geometry\"") == 0u);
    CHECK(count_substr("\"kind\":\"summary\"") == 1u);
    CHECK(has_record("summary",
                     "22743c62-496d-4957-84f7-9f51a1d5b200", 8u));
    CHECK(count_substr("\"rc\":-81,") == 1u);
    CHECK(f.rsc_reads == 0u);
    CHECK(f.cmd_db_reads == 0u);
    return 0;
}

static int run_read_failure_hw(void)
{
    Fake f;
    YudiStage40Geometry g;
    YudiStage40ReadOps ops;
    int rc;

    fake_init(&f);
    make_geometry(&g, 8u);
    ops.read32 = fake_read32;
    ops.ctx = &f;
    f.fail_rsc_offset = 0x0cu;
    rc = yudi_stage40_census_adapter_run(&g, &ops);
    CHECK(rc == -82);
    CHECK(count_lines() == 9u);
    CHECK(count_substr("\"kind\":\"geometry\"") == 1u);
    CHECK(count_substr("\"hw_config\":null,\"hw_read_status\":2,"
                       "\"cfg_attempted\":0,\"cfg_rc\":-82") == 1u);
    CHECK(count_substr("\"kind\":\"tcs\"") == 0u);
    CHECK(count_substr("\"kind\":\"summary\"") == 1u);
    CHECK(count_substr("\"rc\":-82,\"tcs_records\":0,\"cmd_records\":0,"
                       "\"read_errors\":1,") == 1u);
    CHECK(has_record("summary",
                     "22743c62-496d-4957-84f7-9f51a1d5b200", 9u));
    return 0;
}

static int run_read_failure_mid(void)
{
    Fake f;
    YudiStage40Geometry g;
    YudiStage40ReadOps ops;
    int rc;

    fake_init(&f);
    make_geometry(&g, 8u);
    ops.read32 = fake_read32;
    ops.ctx = &f;
    /* Fail TCS1 CONTROL: TCS0 group (17 records) must be retained. */
    f.fail_rsc_offset = 0xd00u + 1u * 672u + 0x14u;
    rc = yudi_stage40_census_adapter_run(&g, &ops);
    CHECK(rc == -82);
    CHECK(count_lines() == 27u);
    CHECK(count_substr("\"kind\":\"geometry\"") == 1u);
    CHECK(count_substr("\"kind\":\"tcs\"") == 2u);
    CHECK(count_substr("\"kind\":\"cmd\"") == 16u);
    CHECK(count_substr("\"kind\":\"summary\"") == 1u);
    CHECK(has_record("tcs", "22743c62-496d-4957-84f7-9f51a1d5b200", 9u));
    CHECK(has_record("cmd", "22743c62-496d-4957-84f7-9f51a1d5b200", 25u));
    CHECK(has_record("tcs", "22743c62-496d-4957-84f7-9f51a1d5b200", 26u));
    CHECK(has_record("summary", "22743c62-496d-4957-84f7-9f51a1d5b200", 27u));
    CHECK(count_substr("\"complete_mask\":0,\"cmd_status_ok_mask\":0,"
                       "\"masks_valid\":0") == 1u);
    CHECK(count_substr("\"rc\":-82,\"tcs_records\":2,\"cmd_records\":16,"
                       "\"read_errors\":4,") == 1u);
    return 0;
}

static int run_write_attempt(Fake *f, YudiStage40Geometry *g)
{
    unsigned before_rsc;
    unsigned before_db;

    fake_init(f);
    before_rsc = f->rsc_reads;
    before_db = f->cmd_db_reads;
    CHECK(yudi_stage40_mmio_write32(NULL, YUDI_STAGE40_RSC_WINDOW, 0u,
                                    0x11223344u) ==
          YUDI_STAGE40_ERR_WRITE_BLOCKED);
    CHECK(yudi_stage40_mmio_write32(NULL, YUDI_STAGE40_CMD_DB_WINDOW, 4u,
                                    0x55667788u) ==
          YUDI_STAGE40_ERR_WRITE_BLOCKED);
    CHECK(f->rsc_reads == before_rsc && f->cmd_db_reads == before_db);
    return run_success(f, g);
}

static int run_sink_failure(const char *profile)
{
    Fake f;
    YudiStage40Geometry g;
    YudiStage40ReadOps ops;
    int rc;

    fake_init(&f);
    make_geometry(&g, 8u);
    ops.read32 = fake_read32;
    ops.ctx = &f;
    if (strcmp(profile, "sinkfail_geometry") == 0) {
        strcpy(g_fail_kind, "geometry");
        g_fail_seq = 8u;
    } else if (strcmp(profile, "sinkfail_tcs") == 0) {
        strcpy(g_fail_kind, "tcs");
        g_fail_seq = 9u;
    } else if (strcmp(profile, "sinkfail_cmd") == 0) {
        strcpy(g_fail_kind, "cmd");
        g_fail_seq = 10u;
    } else {
        strcpy(g_fail_kind, "summary");
        g_fail_seq = 145u;
    }
    rc = yudi_stage40_census_adapter_run(&g, &ops);
    g_fail_kind[0] = '\0';
    g_fail_seq = 0u;
    CHECK(rc == -80);
    CHECK(count_substr("\"kind\":\"summary\"") == 0u);
    if (strcmp(profile, "sinkfail_geometry") == 0) {
        CHECK(count_lines() == 7u);
    } else if (strcmp(profile, "sinkfail_tcs") == 0) {
        CHECK(count_lines() == 8u);
        CHECK(count_substr("\"kind\":\"geometry\"") == 1u);
        CHECK(count_substr("\"kind\":\"tcs\"") == 0u);
    } else if (strcmp(profile, "sinkfail_cmd") == 0) {
        CHECK(count_lines() == 9u);
        CHECK(count_substr("\"kind\":\"tcs\"") == 1u);
        CHECK(count_substr("\"kind\":\"cmd\"") == 0u);
    } else {
        CHECK(count_lines() == 144u);
        CHECK(count_substr("\"kind\":\"tcs\"") == 8u);
        CHECK(count_substr("\"kind\":\"cmd\"") == 128u);
    }
    return 0;
}

static int run_bad_session(void)
{
    Fake f;
    YudiStage40Geometry g;
    YudiStage40ReadOps ops;
    int rc;
    char saved[37];

    memcpy(saved, bootsessionuuid_string, sizeof(saved));
    memcpy(bootsessionuuid_string, "bad-session", 12);
    bootsessionuuid_string[11] = '\0';
    fake_init(&f);
    make_geometry(&g, 8u);
    ops.read32 = fake_read32;
    ops.ctx = &f;
    rc = yudi_stage40_census_adapter_run(&g, &ops);
    memcpy(bootsessionuuid_string, saved, sizeof(saved));
    CHECK(rc == -80);
    CHECK(count_lines() == 8u);
    CHECK(count_substr("\"kind\":\"geometry\"") == 0u);
    CHECK(count_substr("\"kind\":\"summary\"") == 1u);
    CHECK(count_substr("\"session_parse_rc\":-2") == 1u);
    CHECK(count_substr("\"session\":\"00000000-0000-0000-0000-000000000000\"")
          >= 1u);
    CHECK(count_substr("\"rc\":-80,\"tcs_records\":0,\"cmd_records\":0,"
                       "\"read_errors\":0,\"bound\":0") == 1u);
    CHECK(f.rsc_reads == 0u && f.cmd_db_reads == 0u);
    return 0;
}

int main(int argc, char **argv)
{
    const char *profile = argc > 1 ? argv[1] : "";
    Fake f;
    YudiStage40Geometry g;
    int rc;

    memset(g_log, 0, sizeof(g_log));
    g_log_len = 0u;
    g_fail_kind[0] = '\0';
    g_fail_seq = 0u;
    g_use_tcs_ids = 0;

    if (strcmp(profile, "success") == 0) {
        fake_init(&f);
        make_geometry(&g, 8u);
        rc = run_success(&f, &g);
    } else if (strcmp(profile, "total7") == 0) {
        make_geometry(&g, 7u);
        rc = run_geometry_failure(&g);
    } else if (strcmp(profile, "total6") == 0) {
        make_geometry(&g, 6u);
        rc = run_geometry_failure(&g);
    } else if (strcmp(profile, "reverse") == 0) {
        rc = run_reverse();
    } else if (strcmp(profile, "readfail_hw") == 0) {
        rc = run_read_failure_hw();
    } else if (strcmp(profile, "readfail_mid") == 0) {
        rc = run_read_failure_mid();
    } else if (strcmp(profile, "write") == 0) {
        make_geometry(&g, 8u);
        rc = run_write_attempt(&f, &g);
    } else if (strncmp(profile, "sinkfail_", 9) == 0) {
        rc = run_sink_failure(profile);
    } else if (strcmp(profile, "badsession") == 0) {
        rc = run_bad_session();
    } else {
        fprintf(stderr, "unknown profile '%s'\n", profile);
        return 2;
    }
    if (rc != 0) return 1;
    fwrite(g_log, 1, g_log_len, stdout);
    /* Report adapter RC 0 for these successful harness scenarios; failure
     * profiles already asserted exact negative rc and no summary where needed. */
    fprintf(stderr, "HARNESS_PROFILE=%s HARNESS_RC=0\n", profile);
    return 0;
}
