/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test for the GMU31 CX diting-style enable core.
 *
 * The fake MMIO keeps a value per tracked offset, records every read, every
 * write (offset + value) and every requested delay, can fail a chosen read or
 * every write, and can hand +0x3153c a scripted status sequence so the ack
 * arrives on a chosen poll. The test asserts behaviour only: the exact write
 * count/offset/value, the preserved bits outside the mask, the read order, the
 * 1 us settle plus 1 us poll cadence, the timeout cap, the poison rule, the
 * busy/already-on/already-out zero-work gates, the read_fail UNREAD form, the
 * boot-arg selector and the formatted block.
 *
 * Host-only: no device, no kernel, no real MMIO. */
#include <stdio.h>
#include <string.h>

#include "yudi_gmu31_cx_enable.h"

#define MAX_REGS 16u
#define MAX_EVENTS 1100u
#define MAX_WRITES 8u
#define MAX_DELAYS 1100u
#define WINDOW_BASE 0x03d68000u
#define WINDOW_SIZE 0x37000u

typedef struct {
    uint32_t offset[MAX_REGS];
    uint32_t value[MAX_REGS];
    unsigned count;
    uint32_t read_log[MAX_EVENTS];
    unsigned reads;
    uint32_t write_offset[MAX_WRITES];
    uint32_t write_value[MAX_WRITES];
    unsigned writes;
    uint32_t delay_log[MAX_DELAYS];
    unsigned delays;
    uint32_t delay_total;
    uint32_t hw_ctrl_series[4];
    unsigned series_len;
    unsigned series_pos;
    unsigned fail_read_at; /* 1-based read index; 0 = never fail */
    unsigned fail_write;   /* nonzero: every write callback fails */
    unsigned unknown_offsets;
    unsigned out_of_window;
    uint32_t window_size;
    uint32_t last_write_value;
} Fake;

static uint32_t fake_lookup(Fake *fake, uint32_t offset)
{
    for (unsigned i = 0; i < fake->count; ++i)
        if (fake->offset[i] == offset) return fake->value[i];
    ++fake->unknown_offsets;
    return 0u;
}

static void fake_store(Fake *fake, uint32_t offset, uint32_t value)
{
    for (unsigned i = 0; i < fake->count; ++i)
        if (fake->offset[i] == offset) {
            fake->value[i] = value;
            return;
        }
    ++fake->unknown_offsets;
}

static int fake_read(void *ctx, uint32_t offset, uint32_t *value)
{
    Fake *fake = (Fake *)ctx;

    ++fake->reads;
    if (fake->fail_read_at != 0u && fake->reads == fake->fail_read_at)
        return -1;
    if (!value) return -1;
    if ((offset & 3u) != 0u || offset + 4u > fake->window_size) {
        ++fake->out_of_window;
        return -1;
    }
    if (fake->reads <= MAX_EVENTS) fake->read_log[fake->reads - 1u] = offset;
    if (offset == YUDI_GMU31_CX_EN_HW_CTRL_OFFSET && fake->series_len != 0u) {
        unsigned index = fake->series_pos < fake->series_len
                             ? fake->series_pos
                             : fake->series_len - 1u;

        if (fake->series_pos < fake->series_len) ++fake->series_pos;
        *value = fake->hw_ctrl_series[index];
        return 0;
    }
    *value = fake_lookup(fake, offset);
    return 0;
}

static int fake_write(void *ctx, uint32_t offset, uint32_t value)
{
    Fake *fake = (Fake *)ctx;

    if (fake->fail_write) return -1;
    if ((offset & 3u) != 0u || offset + 4u > fake->window_size) {
        ++fake->out_of_window;
        return -1;
    }
    if (fake->writes < MAX_WRITES) {
        fake->write_offset[fake->writes] = offset;
        fake->write_value[fake->writes] = value;
    }
    ++fake->writes;
    fake->last_write_value = value;
    fake_store(fake, offset, value);
    return 0;
}

static void fake_delay(void *ctx, uint32_t microseconds)
{
    Fake *fake = (Fake *)ctx;

    if (fake->delays < MAX_DELAYS) fake->delay_log[fake->delays] = microseconds;
    ++fake->delays;
    fake->delay_total += microseconds;
}

static void fake_init(Fake *fake, uint32_t gdscr, uint32_t seed)
{
    memset(fake, 0, sizeof(*fake));
    fake->window_size = WINDOW_SIZE;
    fake->offset[0] = YUDI_GMU31_CX_EN_GDSCR_OFFSET;
    fake->value[0] = gdscr;
    fake->offset[1] = YUDI_GMU31_CX_EN_HW_CTRL_OFFSET;
    fake->value[1] = 0x00005ff4u;
    fake->count = 2u;
    for (unsigned i = 0; i < yudi_gmu31_cx_read_count(); ++i) {
        uint32_t offset = yudi_gmu31_cx_read_offset(i);

        if (offset == YUDI_GMU31_CX_EN_GDSCR_OFFSET) continue;
        fake->offset[fake->count] = offset;
        fake->value[fake->count] = seed + i;
        ++fake->count;
    }
}

static void fake_ack(Fake *fake, const uint32_t *series, unsigned length)
{
    for (unsigned i = 0; i < length && i < 4u; ++i)
        fake->hw_ctrl_series[i] = series[i];
    fake->series_len = length;
    fake->series_pos = 0u;
}

static YudiGmu31CxEnableState fresh_state(void)
{
    YudiGmu31CxEnableState state;

    state.struct_version = YUDI_GMU31_CX_EN_VERSION;
    state.struct_size = (uint32_t)sizeof(state);
    state.attempts = 0u;
    return state;
}

static YudiGmu31CxEnableOps ops_for(Fake *fake)
{
    YudiGmu31CxEnableOps ops;

    ops.read32 = fake_read;
    ops.write32 = fake_write;
    ops.delay_us = fake_delay;
    ops.ctx = fake;
    return ops;
}

static int check(int condition, const char *what, int line)
{
    if (!condition) {
        printf("FAIL: line %d: %s\n", line, what);
        return 1;
    }
    return 0;
}

#define CHECK(cond) \
    do { \
        if (check((cond), #cond, __LINE__)) return 1; \
    } while (0)

/* Every callback offset must be inside the window and 4-byte aligned; the only
 * offset ever written must be GDSCR. */
static int check_offsets(const Fake *fake)
{
    for (unsigned i = 0; i < fake->reads && i < MAX_EVENTS; ++i) {
        uint32_t offset = fake->read_log[i];

        if ((offset & 3u) != 0u || offset + 4u > WINDOW_SIZE) return 1;
    }
    for (unsigned i = 0; i < fake->writes && i < MAX_WRITES; ++i) {
        if (fake->write_offset[i] != YUDI_GMU31_CX_EN_GDSCR_OFFSET) return 1;
        if ((fake->write_offset[i] & 3u) != 0u) return 1;
    }
    return fake->out_of_window != 0u;
}

static int test_write_value_derivation(void)
{
    /* Only bit0 and [15:12] may change; every other bit is preserved. */
    static const uint32_t kBefore[] = {
        0x0022f001u, /* the session 4726C479 reading */
        0xf822f000u, /* powered, wait already 8 */
        0x5022f001u,
        0x0000ffffu,
        0xffffffffu,
        0x00000001u,
        0x00000000u,
    };

    for (unsigned i = 0; i < sizeof(kBefore) / sizeof(kBefore[0]); ++i) {
        uint32_t before = kBefore[i];
        uint32_t after = yudi_gmu31_cx_enable_write_value(before);

        CHECK((after & ~(uint32_t)YUDI_GMU31_CX_EN_WRITE_MASK) ==
              (before & ~(uint32_t)YUDI_GMU31_CX_EN_WRITE_MASK));
        CHECK((after & YUDI_GMU31_CX_EN_SW_COLLAPSE) == 0u);
        CHECK(((after & YUDI_GMU31_CX_EN_CLK_DIS_WAIT_MASK) >>
               YUDI_GMU31_CX_EN_CLK_DIS_WAIT_SHIFT) ==
              YUDI_GMU31_CX_EN_CLK_DIS_WAIT_VALUE);
        /* PWR_ON is hardware owned and is never invented by this path. */
        CHECK((after & YUDI_GMU31_CX_EN_PWR_ON) ==
              (before & YUDI_GMU31_CX_EN_PWR_ON));
    }
    CHECK(yudi_gmu31_cx_enable_write_value(0x0022f001u) == 0x00228000u);
    CHECK(yudi_gmu31_cx_enable_write_value(0xf822f000u) == 0xf8228000u);
    return 0;
}

static int test_mode_selector(void)
{
    CHECK(yudi_gmu31_cx_enable_mode(0, 0) == YUDI_GMU31_CX_EN_MODE_OFF);
    CHECK(yudi_gmu31_cx_enable_mode(0, 1) == YUDI_GMU31_CX_EN_MODE_OFF);
    CHECK(yudi_gmu31_cx_enable_mode(0, 2) == YUDI_GMU31_CX_EN_MODE_OFF);
    CHECK(yudi_gmu31_cx_enable_mode(1, 0) == YUDI_GMU31_CX_EN_MODE_OFF);
    CHECK(yudi_gmu31_cx_enable_mode(1, 1) == YUDI_GMU31_CX_EN_MODE_READ_ONLY);
    CHECK(yudi_gmu31_cx_enable_mode(1, 2) == YUDI_GMU31_CX_EN_MODE_ENABLE);
    CHECK(yudi_gmu31_cx_enable_mode(1, 3) == YUDI_GMU31_CX_EN_MODE_OFF);
    CHECK(yudi_gmu31_cx_enable_mode(1, -1) == YUDI_GMU31_CX_EN_MODE_OFF);
    CHECK(yudi_gmu31_cx_enable_mode(1, 0x10002) == YUDI_GMU31_CX_EN_MODE_OFF);
    return 0;
}

static int test_window_rejections(void)
{
    Fake fake;
    YudiGmu31CxEnableState state = fresh_state();
    YudiGmu31CxEnableResult result;
    YudiGmu31CxEnableOps ops;
    int rc;

    fake_init(&fake, 0x0022f001u, 0x10u);
    ops = ops_for(&fake);

    /* 0x3153c excludes itself and everything above it. */
    rc = yudi_gmu31_cx_enable_once(WINDOW_BASE, YUDI_GMU31_CX_EN_HW_CTRL_OFFSET,
                                   &state, &ops, &result);
    CHECK(rc == YUDI_GMU31_CX_EN_ERR_WINDOW);
    CHECK(result.struct_version == 0u);
    CHECK(state.attempts == 0u);

    rc = yudi_gmu31_cx_enable_once(WINDOW_BASE + 1u, WINDOW_SIZE, &state, &ops,
                                   &result);
    CHECK(rc == YUDI_GMU31_CX_EN_ERR_WINDOW);
    rc = yudi_gmu31_cx_enable_once(0xfffff000u, 0x2000u, &state, &ops, &result);
    CHECK(rc == YUDI_GMU31_CX_EN_ERR_WINDOW);
    rc = yudi_gmu31_cx_enable_once(WINDOW_BASE, WINDOW_SIZE + 1u, &state, &ops,
                                   &result);
    CHECK(rc == YUDI_GMU31_CX_EN_ERR_WINDOW);
    rc = yudi_gmu31_cx_enable_once(WINDOW_BASE, 0u, &state, &ops, &result);
    CHECK(rc == YUDI_GMU31_CX_EN_ERR_WINDOW);
    CHECK(fake.reads == 0u);
    CHECK(fake.writes == 0u);
    CHECK(fake.delays == 0u);
    CHECK(state.attempts == 0u);
    return 0;
}

static int test_null_inputs(void)
{
    Fake fake;
    YudiGmu31CxEnableState state = fresh_state();
    YudiGmu31CxEnableResult result;
    YudiGmu31CxEnableOps ops;
    int rc;

    fake_init(&fake, 0x0022f001u, 0x20u);
    ops = ops_for(&fake);

    rc = yudi_gmu31_cx_enable_once(WINDOW_BASE, WINDOW_SIZE, &state, NULL,
                                   &result);
    CHECK(rc == YUDI_GMU31_CX_EN_ERR_INPUT);
    rc = yudi_gmu31_cx_enable_once(WINDOW_BASE, WINDOW_SIZE, NULL, &ops,
                                   &result);
    CHECK(rc == YUDI_GMU31_CX_EN_ERR_INPUT);
    rc = yudi_gmu31_cx_enable_once(WINDOW_BASE, WINDOW_SIZE, &state, &ops, NULL);
    CHECK(rc == YUDI_GMU31_CX_EN_ERR_INPUT);

    /* A path that cannot delay must not write: the settle is part of the
     * sequence, so a missing delay callback refuses before any callback. */
    ops.delay_us = NULL;
    rc = yudi_gmu31_cx_enable_once(WINDOW_BASE, WINDOW_SIZE, &state, &ops,
                                   &result);
    CHECK(rc == YUDI_GMU31_CX_EN_ERR_INPUT);
    ops = ops_for(&fake);
    ops.read32 = NULL;
    rc = yudi_gmu31_cx_enable_once(WINDOW_BASE, WINDOW_SIZE, &state, &ops,
                                   &result);
    CHECK(rc == YUDI_GMU31_CX_EN_ERR_INPUT);
    ops = ops_for(&fake);
    ops.write32 = NULL;
    rc = yudi_gmu31_cx_enable_once(WINDOW_BASE, WINDOW_SIZE, &state, &ops,
                                   &result);
    CHECK(rc == YUDI_GMU31_CX_EN_ERR_INPUT);
    CHECK(fake.reads == 0u);
    CHECK(fake.writes == 0u);
    CHECK(fake.delays == 0u);
    CHECK(state.attempts == 0u);

    ops = ops_for(&fake);
    state.struct_version = 9u;
    rc = yudi_gmu31_cx_enable_once(WINDOW_BASE, WINDOW_SIZE, &state, &ops,
                                   &result);
    CHECK(rc == YUDI_GMU31_CX_EN_ERR_INPUT);
    CHECK(fake.reads == 0u);
    CHECK(fake.writes == 0u);
    return 0;
}

static int test_busy_is_zero_write(void)
{
    Fake fake;
    YudiGmu31CxEnableState state = fresh_state();
    YudiGmu31CxEnableResult result;
    YudiGmu31CxEnableOps ops;
    char block[YUDI_GMU31_CX_EN_MIN_BYTES];
    size_t length = 0;
    int rc;

    /* bit1 HW_CONTROL set: hardware owns the domain. */
    fake_init(&fake, 0x0022f003u, 0x30u);
    ops = ops_for(&fake);
    rc = yudi_gmu31_cx_enable_once(WINDOW_BASE, WINDOW_SIZE, &state, &ops,
                                   &result);
    CHECK(rc == YUDI_GMU31_CX_EN_OK);
    CHECK(result.outcome == YUDI_GMU31_CX_EN_OUTCOME_BUSY);
    CHECK(result.writes == 0u);
    CHECK(result.polls == 0u);
    CHECK(result.delays_us == 0u);
    CHECK(result.read_mask == 0u);
    CHECK(result.gdscr_before == 0x0022f003u);
    CHECK(fake.writes == 0u);
    CHECK(fake.delays == 0u);
    /* Only the GDSCR gate read: no hw-ctrl read, no entry read. */
    CHECK(fake.reads == 1u);
    CHECK(fake.read_log[0] == YUDI_GMU31_CX_EN_GDSCR_OFFSET);
    CHECK(state.attempts == 1u);

    rc = yudi_gmu31_cx_enable_format(&result, block, sizeof(block), &length);
    CHECK(rc == YUDI_GMU31_CX_EN_OK);
    CHECK(strcmp(block,
                 "yudi-gmu31: cx-enable: window=0x03d68000 "
                 "gdscr_before=0x0022f003 busy hw_control=1 writes=0") == 0);
    CHECK(length == strlen(block));

    /* Retained: no second attempt and no further callback. */
    rc = yudi_gmu31_cx_enable_once(WINDOW_BASE, WINDOW_SIZE, &state, &ops,
                                   &result);
    CHECK(rc == YUDI_GMU31_CX_EN_ERR_REPEAT);
    CHECK(fake.reads == 1u);
    CHECK(fake.writes == 0u);
    return 0;
}

/* bit31 PWR_ON and "SW_COLLAPSE already clear" are settled states: nothing may
 * be written, polled or delayed, and the single GDSCR read is the whole access.
 * The pairs match the existing yudi_cx_gdsc_enable() codes -3 (powered) and -4
 * (already out of collapse), including its -3-before--4 order, so 0xf822f000
 * must read as already-on and not as already-out. */
static int test_already_settled_gates(void)
{
    static const struct {
        uint32_t gdscr;
        uint32_t outcome;
        const char *line;
    } kCases[] = {
        { 0xf822f000u, YUDI_GMU31_CX_EN_OUTCOME_ALREADY_ON,
          "yudi-gmu31: cx-enable: window=0x03d68000 gdscr=0xf822f000 "
          "already-on pwr_on=1 writes=0" },
        { 0xf822f001u, YUDI_GMU31_CX_EN_OUTCOME_ALREADY_ON,
          "yudi-gmu31: cx-enable: window=0x03d68000 gdscr=0xf822f001 "
          "already-on pwr_on=1 writes=0" },
        /* Powered with the wait field already at 8: still already-on. */
        { 0xf8228000u, YUDI_GMU31_CX_EN_OUTCOME_ALREADY_ON,
          "yudi-gmu31: cx-enable: window=0x03d68000 gdscr=0xf8228000 "
          "already-on pwr_on=1 writes=0" },
        /* Not powered, collapse already cleared: the -4 state. */
        { 0x0022f000u, YUDI_GMU31_CX_EN_OUTCOME_ALREADY_OUT,
          "yudi-gmu31: cx-enable: window=0x03d68000 gdscr=0x0022f000 "
          "already-out sw_collapse=0 writes=0" },
        { 0x00228000u, YUDI_GMU31_CX_EN_OUTCOME_ALREADY_OUT,
          "yudi-gmu31: cx-enable: window=0x03d68000 gdscr=0x00228000 "
          "already-out sw_collapse=0 writes=0" },
        { 0x00000000u, YUDI_GMU31_CX_EN_OUTCOME_ALREADY_OUT,
          "yudi-gmu31: cx-enable: window=0x03d68000 gdscr=0x00000000 "
          "already-out sw_collapse=0 writes=0" },
    };

    for (unsigned i = 0; i < sizeof(kCases) / sizeof(kCases[0]); ++i) {
        Fake fake;
        YudiGmu31CxEnableState state = fresh_state();
        YudiGmu31CxEnableResult result;
        YudiGmu31CxEnableOps ops;
        char block[YUDI_GMU31_CX_EN_MIN_BYTES];
        size_t length = 0;
        int rc;

        fake_init(&fake, kCases[i].gdscr, 0x38u);
        ops = ops_for(&fake);
        rc = yudi_gmu31_cx_enable_once(WINDOW_BASE, WINDOW_SIZE, &state, &ops,
                                       &result);
        CHECK(rc == YUDI_GMU31_CX_EN_OK);
        CHECK(result.outcome == kCases[i].outcome);
        CHECK(result.gdscr_before == kCases[i].gdscr);
        CHECK(result.gdscr_write == 0u);
        CHECK(result.gdscr_after == 0u);
        CHECK(result.hw_ctrl_before == 0u);
        CHECK(result.hw_ctrl_final == 0u);
        CHECK(result.writes == 0u);
        CHECK(result.polls == 0u);
        CHECK(result.delays_us == 0u);
        CHECK(result.read_mask == 0u);
        /* Zero callbacks except the one GDSCR read: no status read, no entry
         * read, no write, no delay. */
        CHECK(fake.reads == 1u);
        CHECK(fake.read_log[0] == YUDI_GMU31_CX_EN_GDSCR_OFFSET);
        CHECK(fake.writes == 0u);
        CHECK(fake.delays == 0u);
        CHECK(check_offsets(&fake) == 0);

        rc = yudi_gmu31_cx_enable_format(&result, block, sizeof(block), &length);
        CHECK(rc == YUDI_GMU31_CX_EN_OK);
        CHECK(strcmp(block, kCases[i].line) == 0);
        CHECK(length == strlen(block));
        CHECK(block[length] == '\0');

        /* The settled state consumes the one attempt: a second call reports
         * ERR_REPEAT and issues no callback at all. */
        CHECK(state.attempts == 1u);
        rc = yudi_gmu31_cx_enable_once(WINDOW_BASE, WINDOW_SIZE, &state, &ops,
                                       &result);
        CHECK(rc == YUDI_GMU31_CX_EN_ERR_REPEAT);
        CHECK(fake.reads == 1u);
        CHECK(fake.writes == 0u);
        CHECK(fake.delays == 0u);
    }
    return 0;
}

static int test_enable_sequence(void)
{
    /* Element 0 is the pre-write status observation; the poll then consumes
     * the remaining three, so the ack arrives on the third poll. */
    static const uint32_t kAck[] = { 0x00005ff4u, 0x00001feau, 0x00001fe6u,
                                     0x80001fe0u };
    Fake fake;
    YudiGmu31CxEnableState state = fresh_state();
    YudiGmu31CxEnableResult result;
    YudiGmu31CxEnableOps ops;
    char block[YUDI_GMU31_CX_EN_MIN_BYTES];
    size_t length = 0;
    int rc;

    fake_init(&fake, 0x0022f001u, 0x40u);
    fake_ack(&fake, kAck, 4u);
    ops = ops_for(&fake);

    rc = yudi_gmu31_cx_enable_once(WINDOW_BASE, WINDOW_SIZE, &state, &ops,
                                   &result);
    CHECK(rc == YUDI_GMU31_CX_EN_OK);
    CHECK(result.outcome == YUDI_GMU31_CX_EN_OUTCOME_ENABLED);
    CHECK(result.gdscr_before == 0x0022f001u);
    CHECK(result.gdscr_write == 0x00228000u);
    /* The fake stores the written value, so the readback is that value. */
    CHECK(result.gdscr_after == 0x00228000u);
    CHECK(result.hw_ctrl_before == 0x00005ff4u);
    CHECK(result.hw_ctrl_final == 0x80001fe0u);
    CHECK(result.polls == 3u);
    CHECK(result.writes == 1u);
    CHECK(result.read_mask == (1u << YUDI_GMU31_CX_READ_COUNT) - 1u);
    CHECK(result.delays_us == 1u + 2u);

    /* Exactly one write: offset, width (a 32-bit callback) and value. */
    CHECK(fake.writes == 1u);
    CHECK(fake.write_offset[0] == YUDI_GMU31_CX_EN_GDSCR_OFFSET);
    CHECK(fake.write_value[0] == 0x00228000u);
    CHECK(fake.writes < MAX_WRITES);
    /* Settle 1 us first, then one 1 us delay between the two failed polls; no
     * delay after the acking read. */
    CHECK(fake.delays == 3u);
    CHECK(fake.delay_log[0] == YUDI_GMU31_CX_EN_ENABLE_DELAY_US);
    CHECK(fake.delay_log[1] == YUDI_GMU31_CX_EN_POLL_INTERVAL_US);
    CHECK(fake.delay_log[2] == YUDI_GMU31_CX_EN_POLL_INTERVAL_US);
    /* Read order: gate, status, status, status, status, readback, ten
     * entries. */
    CHECK(fake.reads == 6u + YUDI_GMU31_CX_READ_COUNT);
    CHECK(fake.read_log[0] == YUDI_GMU31_CX_EN_GDSCR_OFFSET);
    CHECK(fake.read_log[1] == YUDI_GMU31_CX_EN_HW_CTRL_OFFSET);
    CHECK(fake.read_log[2] == YUDI_GMU31_CX_EN_HW_CTRL_OFFSET);
    CHECK(fake.read_log[3] == YUDI_GMU31_CX_EN_HW_CTRL_OFFSET);
    CHECK(fake.read_log[4] == YUDI_GMU31_CX_EN_HW_CTRL_OFFSET);
    CHECK(fake.read_log[5] == YUDI_GMU31_CX_EN_GDSCR_OFFSET);
    for (unsigned i = 0; i < YUDI_GMU31_CX_READ_COUNT; ++i) {
        CHECK(fake.read_log[6u + i] == yudi_gmu31_cx_read_offset(i));
        if (yudi_gmu31_cx_read_offset(i) == YUDI_GMU31_CX_EN_GDSCR_OFFSET)
            CHECK(result.value[i] == 0x00228000u);
        else
            CHECK(result.value[i] == 0x40u + i);
    }
    CHECK(check_offsets(&fake) == 0);
    CHECK(state.attempts == 1u);

    rc = yudi_gmu31_cx_enable_format(&result, block, sizeof(block), &length);
    CHECK(rc == YUDI_GMU31_CX_EN_OK);
    CHECK(strncmp(block,
                  "yudi-gmu31: cx-enable: window=0x03d68000 "
                  "gdscr_before=0x0022f001 write=0x00228000 "
                  "readback=0x00228000 hw_ctrl_final=0x80001fe0 polls=3 "
                  "enabled\n",
                  strlen("yudi-gmu31: cx-enable: window=0x03d68000 "
                         "gdscr_before=0x0022f001 write=0x00228000 "
                         "readback=0x00228000 hw_ctrl_final=0x80001fe0 "
                         "polls=3 enabled\n")) == 0);
    CHECK(strstr(block, "yudi-gmu31: cx-enable: gmu_rcg_cmd=0x00000040") != NULL);
    CHECK(strstr(block, "yudi-gmu31: cx-enable: hub_ahb_div=0x00000048") != NULL);
    CHECK(strstr(block, "yudi-gmu31: cx-enable: cx_gdscr=0x00228000") != NULL);
    CHECK(block[strlen(block) - 1u] != '\n');
    CHECK(length == strlen(block));
    CHECK(length + 1u <= YUDI_GMU31_CX_EN_MIN_BYTES);
    return 0;
}

static int test_timeout_is_final(void)
{
    Fake fake;
    YudiGmu31CxEnableState state = fresh_state();
    YudiGmu31CxEnableResult result;
    YudiGmu31CxEnableOps ops;
    char block[YUDI_GMU31_CX_EN_MIN_BYTES];
    size_t length = 0;
    int rc;

    /* The ack never arrives: +0x3153c stays at its pre-write value. */
    fake_init(&fake, 0x0022f001u, 0x50u);
    ops = ops_for(&fake);
    rc = yudi_gmu31_cx_enable_once(WINDOW_BASE, WINDOW_SIZE, &state, &ops,
                                   &result);
    CHECK(rc == YUDI_GMU31_CX_EN_ERR_TIMEOUT);
    CHECK(result.outcome == YUDI_GMU31_CX_EN_OUTCOME_TIMEOUT);
    CHECK(result.writes == 1u);
    CHECK(result.polls == YUDI_GMU31_CX_EN_POLL_LIMIT);
    CHECK(result.polls == 1000u);
    CHECK(result.read_mask == 0u);
    CHECK(result.gdscr_write == 0x00228000u);
    CHECK(result.gdscr_after == 0u); /* not read: no fabricated readback */
    CHECK(result.hw_ctrl_final == 0x00005ff4u);
    /* 1 us settle plus 999 one-us intervals: there is no delay after the final
     * failed poll, so the delay budget equals the poll cap and never exceeds
     * it. */
    CHECK(result.delays_us == YUDI_GMU31_CX_EN_POLL_LIMIT);
    CHECK(result.delays_us == 1000u);
    CHECK(result.delays_us <= YUDI_GMU31_CX_EN_POLL_LIMIT);
    CHECK(fake.writes == 1u);
    /* Only the poll reads followed the write: no readback, no entry read. */
    CHECK(fake.reads == 2u + YUDI_GMU31_CX_EN_POLL_LIMIT);
    for (unsigned i = 2u; i < fake.reads; ++i)
        CHECK(fake.read_log[i] == YUDI_GMU31_CX_EN_HW_CTRL_OFFSET);
    CHECK(state.attempts == 1u);
    CHECK(check_offsets(&fake) == 0);

    rc = yudi_gmu31_cx_enable_format(&result, block, sizeof(block), &length);
    CHECK(rc == YUDI_GMU31_CX_EN_OK);
    CHECK(strcmp(block,
                 "yudi-gmu31: cx-enable: window=0x03d68000 "
                 "gdscr_before=0x0022f001 write=0x00228000 "
                 "hw_ctrl_final=0x00005ff4 polls=1000 timeout poisoned") == 0);
    CHECK(length == strlen(block));

    /* Poisoned: nothing is read or written again. */
    rc = yudi_gmu31_cx_enable_once(WINDOW_BASE, WINDOW_SIZE, &state, &ops,
                                   &result);
    CHECK(rc == YUDI_GMU31_CX_EN_ERR_REPEAT);
    CHECK(fake.reads == 2u + YUDI_GMU31_CX_EN_POLL_LIMIT);
    CHECK(fake.writes == 1u);
    CHECK(fake.delays == YUDI_GMU31_CX_EN_POLL_LIMIT);
    return 0;
}

/* A poll read that fails leaves no status value at all, so the line must say
 * hw_ctrl_final=UNREAD instead of 0x00000000; a readback failure after a real
 * ack still carries that ack value. */
static int test_read_fail_status_form(void)
{
    Fake fake;
    YudiGmu31CxEnableState state;
    YudiGmu31CxEnableResult result;
    YudiGmu31CxEnableOps ops;
    char block[YUDI_GMU31_CX_EN_MIN_BYTES];
    size_t length = 0;
    int rc;

    /* gate read, status read, then the first poll read fails. */
    state = fresh_state();
    fake_init(&fake, 0x0022f001u, 0xa0u);
    fake.fail_read_at = 3u;
    ops = ops_for(&fake);
    rc = yudi_gmu31_cx_enable_once(WINDOW_BASE, WINDOW_SIZE, &state, &ops,
                                   &result);
    CHECK(rc == YUDI_GMU31_CX_EN_ERR_READ);
    CHECK(result.outcome == YUDI_GMU31_CX_EN_OUTCOME_READ_FAIL);
    CHECK(result.writes == 1u);
    CHECK(result.gdscr_write == 0x00228000u);
    CHECK(result.gdscr_after == 0u);
    CHECK(result.polls == 0u);
    CHECK(result.hw_ctrl_final == 0u);
    CHECK(result.read_mask == 0u);
    CHECK(result.delays_us == YUDI_GMU31_CX_EN_ENABLE_DELAY_US);
    CHECK(fake.reads == 3u);
    CHECK(fake.writes == 1u);
    CHECK(fake.delays == 1u); /* settle only: a failed poll is not delayed */
    CHECK(state.attempts == 1u);

    rc = yudi_gmu31_cx_enable_format(&result, block, sizeof(block), &length);
    CHECK(rc == YUDI_GMU31_CX_EN_OK);
    CHECK(strcmp(block,
                 "yudi-gmu31: cx-enable: window=0x03d68000 "
                 "gdscr_before=0x0022f001 write=0x00228000 "
                 "hw_ctrl_final=UNREAD polls=0 read_fail poisoned") == 0);
    CHECK(length == strlen(block));
    /* No fabricated zero anywhere on this line. */
    CHECK(strstr(block, "0x00000000") == NULL);

    rc = yudi_gmu31_cx_enable_once(WINDOW_BASE, WINDOW_SIZE, &state, &ops,
                                   &result);
    CHECK(rc == YUDI_GMU31_CX_EN_ERR_REPEAT);
    CHECK(fake.reads == 3u);
    CHECK(fake.writes == 1u);

    /* Post-ack GDSCR readback fails: the ack was really read, so that value is
     * printed and UNREAD must not appear. */
    state = fresh_state();
    fake_init(&fake, 0x0022f001u, 0xa1u);
    {
        static const uint32_t kAck[] = { 0x80001fe0u };

        fake_ack(&fake, kAck, 1u);
    }
    fake.fail_read_at = 4u; /* gate, status, poll(ack), readback */
    ops = ops_for(&fake);
    rc = yudi_gmu31_cx_enable_once(WINDOW_BASE, WINDOW_SIZE, &state, &ops,
                                   &result);
    CHECK(rc == YUDI_GMU31_CX_EN_ERR_READ);
    CHECK(result.outcome == YUDI_GMU31_CX_EN_OUTCOME_READ_FAIL);
    CHECK(result.polls == 1u);
    CHECK(result.hw_ctrl_final == 0x80001fe0u);
    CHECK(result.gdscr_after == 0u);
    rc = yudi_gmu31_cx_enable_format(&result, block, sizeof(block), &length);
    CHECK(rc == YUDI_GMU31_CX_EN_OK);
    CHECK(strstr(block, "hw_ctrl_final=0x80001fe0 polls=1 read_fail poisoned") !=
          NULL);
    CHECK(strstr(block, "UNREAD") == NULL);
    CHECK(strstr(block, "gmu_rcg_cmd") == NULL);
    return 0;
}

static int test_read_failure_paths(void)
{
    Fake fake;
    YudiGmu31CxEnableState state;
    YudiGmu31CxEnableResult result;
    YudiGmu31CxEnableOps ops;
    char block[YUDI_GMU31_CX_EN_MIN_BYTES];
    size_t length = 0;
    int rc;

    /* Gate read fails: nothing was written and nothing is formatted. */
    state = fresh_state();
    fake_init(&fake, 0x0022f001u, 0x60u);
    fake.fail_read_at = 1u;
    ops = ops_for(&fake);
    rc = yudi_gmu31_cx_enable_once(WINDOW_BASE, WINDOW_SIZE, &state, &ops,
                                   &result);
    CHECK(rc == YUDI_GMU31_CX_EN_ERR_READ);
    CHECK(result.outcome == YUDI_GMU31_CX_EN_OUTCOME_NONE);
    CHECK(result.writes == 0u);
    CHECK(fake.writes == 0u);
    CHECK(fake.reads == 1u);
    CHECK(yudi_gmu31_cx_enable_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CX_EN_ERR_INPUT);

    /* Pre-write status read fails: still no write. */
    state = fresh_state();
    fake_init(&fake, 0x0022f001u, 0x61u);
    fake.fail_read_at = 2u;
    ops = ops_for(&fake);
    rc = yudi_gmu31_cx_enable_once(WINDOW_BASE, WINDOW_SIZE, &state, &ops,
                                   &result);
    CHECK(rc == YUDI_GMU31_CX_EN_ERR_READ);
    CHECK(result.outcome == YUDI_GMU31_CX_EN_OUTCOME_NONE);
    CHECK(fake.writes == 0u);

    /* A write callback that refuses is not retried. */
    state = fresh_state();
    fake_init(&fake, 0x0022f001u, 0x62u);
    fake.fail_write = 1u;
    ops = ops_for(&fake);
    rc = yudi_gmu31_cx_enable_once(WINDOW_BASE, WINDOW_SIZE, &state, &ops,
                                   &result);
    CHECK(rc == YUDI_GMU31_CX_EN_ERR_WRITE);
    CHECK(result.outcome == YUDI_GMU31_CX_EN_OUTCOME_NONE);
    CHECK(result.writes == 0u);
    CHECK(fake.delays == 0u);
    CHECK(fake.reads == 2u); /* gate + status only */
    rc = yudi_gmu31_cx_enable_once(WINDOW_BASE, WINDOW_SIZE, &state, &ops,
                                   &result);
    CHECK(rc == YUDI_GMU31_CX_EN_ERR_REPEAT);

    /* Ack arrives, then an entry read fails: one line, no entry values. */
    state = fresh_state();
    fake_init(&fake, 0x0022f001u, 0x63u);
    {
        static const uint32_t kAck[] = { 0x80001fe0u };

        fake_ack(&fake, kAck, 1u);
    }
    /* reads: 1 gate, 2 status, 3 poll(ack), 4 readback, 5..14 entries. */
    fake.fail_read_at = 8u;
    ops = ops_for(&fake);
    rc = yudi_gmu31_cx_enable_once(WINDOW_BASE, WINDOW_SIZE, &state, &ops,
                                   &result);
    CHECK(rc == YUDI_GMU31_CX_EN_ERR_READ);
    CHECK(result.outcome == YUDI_GMU31_CX_EN_OUTCOME_READ_FAIL);
    CHECK(result.writes == 1u);
    CHECK(result.read_mask != (1u << YUDI_GMU31_CX_READ_COUNT) - 1u);
    rc = yudi_gmu31_cx_enable_format(&result, block, sizeof(block), &length);
    CHECK(rc == YUDI_GMU31_CX_EN_OK);
    CHECK(strstr(block, "read_fail poisoned") != NULL);
    CHECK(strstr(block, "gmu_rcg_cmd") == NULL);
    rc = yudi_gmu31_cx_enable_once(WINDOW_BASE, WINDOW_SIZE, &state, &ops,
                                   &result);
    CHECK(rc == YUDI_GMU31_CX_EN_ERR_REPEAT);
    CHECK(fake.writes == 1u);
    return 0;
}

static int test_board_window_gate(void)
{
    Fake fake;
    YudiGmu31CxEnableState state = fresh_state();
    YudiGmu31CxEnableResult result;
    YudiGmu31CxEnableOps ops;
    char block[YUDI_GMU31_CX_EN_MIN_BYTES];
    size_t length = 0;
    int rc;

    fake_init(&fake, 0x0022f001u, 0x70u);
    ops = ops_for(&fake);
    rc = yudi_gmu31_cx_enable_once(0x03d70000u, WINDOW_SIZE, &state, &ops,
                                   &result);
    CHECK(rc == YUDI_GMU31_CX_EN_OK);
    CHECK(result.outcome == YUDI_GMU31_CX_EN_OUTCOME_WINDOW_REJECTED);
    CHECK(result.writes == 0u);
    CHECK(fake.reads == 0u);
    CHECK(fake.writes == 0u);
    CHECK(state.attempts == 1u);

    rc = yudi_gmu31_cx_enable_format(&result, block, sizeof(block), &length);
    CHECK(rc == YUDI_GMU31_CX_EN_OK);
    CHECK(strcmp(block,
                 "yudi-gmu31: cx-enable: window=0x03d70000+0x00037000 "
                 "rejected expected=0x03d68000+0x00037000") == 0);
    CHECK(length == strlen(block));

    rc = yudi_gmu31_cx_enable_once(WINDOW_BASE, WINDOW_SIZE, &state, &ops,
                                   &result);
    CHECK(rc == YUDI_GMU31_CX_EN_ERR_REPEAT);
    CHECK(fake.reads == 0u);
    CHECK(fake.writes == 0u);
    return 0;
}

static int test_format_refuses_inconsistent(void)
{
    static const uint32_t kAck[] = { 0x80001fe0u };
    Fake fake;
    YudiGmu31CxEnableState state = fresh_state();
    YudiGmu31CxEnableResult result;
    YudiGmu31CxEnableOps ops;
    char block[YUDI_GMU31_CX_EN_MIN_BYTES];
    size_t length = 0;
    int rc;

    fake_init(&fake, 0x0022f001u, 0x80u);
    fake_ack(&fake, kAck, 1u);
    ops = ops_for(&fake);
    rc = yudi_gmu31_cx_enable_once(WINDOW_BASE, WINDOW_SIZE, &state, &ops,
                                   &result);
    CHECK(rc == YUDI_GMU31_CX_EN_OK);
    rc = yudi_gmu31_cx_enable_format(&result, block, sizeof(block), &length);
    CHECK(rc == YUDI_GMU31_CX_EN_OK);

    /* One byte short of the exact block: zeroed, fixed error. */
    memset(block, 0x5a, sizeof(block));
    rc = yudi_gmu31_cx_enable_format(&result, block, length, NULL);
    CHECK(rc == YUDI_GMU31_CX_EN_ERR_SPACE);
    for (size_t i = 0; i < length; ++i) CHECK(block[i] == 0);

    /* Enabled without all ten entries. */
    result.read_mask &= ~1u;
    CHECK(yudi_gmu31_cx_enable_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CX_EN_ERR_INPUT);
    result.read_mask |= 1u;

    /* A write value that is not the derived one. */
    result.gdscr_write ^= 1u;
    CHECK(yudi_gmu31_cx_enable_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CX_EN_ERR_INPUT);
    result.gdscr_write ^= 1u;

    /* A busy record that still claims work: each field is refused on its own. */
    memset(&result, 0, sizeof(result));
    result.struct_version = YUDI_GMU31_CX_EN_VERSION;
    result.struct_size = (uint32_t)sizeof(result);
    result.window_base = WINDOW_BASE;
    result.window_size = WINDOW_SIZE;
    result.outcome = YUDI_GMU31_CX_EN_OUTCOME_BUSY;
    result.gdscr_before = 0x0022f003u;
    CHECK(yudi_gmu31_cx_enable_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CX_EN_OK);
    result.writes = 1u;
    CHECK(yudi_gmu31_cx_enable_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CX_EN_ERR_INPUT);
    result.writes = 0u;
    result.delays_us = 1u;
    CHECK(yudi_gmu31_cx_enable_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CX_EN_ERR_INPUT);
    result.delays_us = 0u;
    result.polls = 1u;
    CHECK(yudi_gmu31_cx_enable_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CX_EN_ERR_INPUT);
    result.polls = 0u;
    result.gdscr_before = 0x0022f001u; /* bit1 clear: not busy at all */
    CHECK(yudi_gmu31_cx_enable_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CX_EN_ERR_INPUT);

    /* Timeout that still carries entry values. */
    result.gdscr_before = 0x0022f001u;
    result.outcome = YUDI_GMU31_CX_EN_OUTCOME_TIMEOUT;
    result.writes = 1u;
    result.read_mask = 1u;
    CHECK(yudi_gmu31_cx_enable_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CX_EN_ERR_INPUT);

    /* A non-zero outcome with no line shape (NONE) is never formatted. */
    result.read_mask = 0u;
    result.outcome = YUDI_GMU31_CX_EN_OUTCOME_NONE;
    CHECK(yudi_gmu31_cx_enable_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CX_EN_ERR_INPUT);

    /* A timeout that polled fewer times than the cap understates what was
     * tried and is refused. */
    memset(&result, 0, sizeof(result));
    result.struct_version = YUDI_GMU31_CX_EN_VERSION;
    result.struct_size = (uint32_t)sizeof(result);
    result.window_base = WINDOW_BASE;
    result.window_size = WINDOW_SIZE;
    result.gdscr_before = 0x0022f001u;
    result.gdscr_write = yudi_gmu31_cx_enable_write_value(0x0022f001u);
    result.outcome = YUDI_GMU31_CX_EN_OUTCOME_TIMEOUT;
    result.writes = 1u;
    result.polls = YUDI_GMU31_CX_EN_POLL_LIMIT - 1u;
    CHECK(yudi_gmu31_cx_enable_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CX_EN_ERR_INPUT);
    result.polls = YUDI_GMU31_CX_EN_POLL_LIMIT;
    CHECK(yudi_gmu31_cx_enable_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CX_EN_OK);
    /* No record may claim more delay than the poll cap allows. */
    result.delays_us = YUDI_GMU31_CX_EN_POLL_LIMIT + 1u;
    CHECK(yudi_gmu31_cx_enable_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CX_EN_ERR_INPUT);
    result.delays_us = YUDI_GMU31_CX_EN_POLL_LIMIT;

    /* Settled states that still claim work are refused field by field. */
    memset(&result, 0, sizeof(result));
    result.struct_version = YUDI_GMU31_CX_EN_VERSION;
    result.struct_size = (uint32_t)sizeof(result);
    result.window_base = WINDOW_BASE;
    result.window_size = WINDOW_SIZE;
    result.outcome = YUDI_GMU31_CX_EN_OUTCOME_ALREADY_ON;
    result.gdscr_before = 0xf822f000u;
    CHECK(yudi_gmu31_cx_enable_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CX_EN_OK);
    result.writes = 1u;
    CHECK(yudi_gmu31_cx_enable_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CX_EN_ERR_INPUT);
    result.writes = 0u;
    result.delays_us = 1u;
    CHECK(yudi_gmu31_cx_enable_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CX_EN_ERR_INPUT);
    result.delays_us = 0u;
    result.polls = 1u;
    CHECK(yudi_gmu31_cx_enable_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CX_EN_ERR_INPUT);
    result.polls = 0u;
    result.gdscr_before = 0x0022f000u; /* bit31 clear: not powered */
    CHECK(yudi_gmu31_cx_enable_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CX_EN_ERR_INPUT);

    memset(&result, 0, sizeof(result));
    result.struct_version = YUDI_GMU31_CX_EN_VERSION;
    result.struct_size = (uint32_t)sizeof(result);
    result.window_base = WINDOW_BASE;
    result.window_size = WINDOW_SIZE;
    result.outcome = YUDI_GMU31_CX_EN_OUTCOME_ALREADY_OUT;
    result.gdscr_before = 0x0022f000u;
    CHECK(yudi_gmu31_cx_enable_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CX_EN_OK);
    result.polls = 1u;
    CHECK(yudi_gmu31_cx_enable_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CX_EN_ERR_INPUT);
    result.polls = 0u;
    result.gdscr_before = 0x0022f001u; /* still collapsed: not already-out */
    CHECK(yudi_gmu31_cx_enable_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CX_EN_ERR_INPUT);
    result.gdscr_before = 0xf822f000u; /* powered: that would be already-on */
    CHECK(yudi_gmu31_cx_enable_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CX_EN_ERR_INPUT);

    /* read_fail with no successful status read may not carry a status value. */
    memset(&result, 0, sizeof(result));
    result.struct_version = YUDI_GMU31_CX_EN_VERSION;
    result.struct_size = (uint32_t)sizeof(result);
    result.window_base = WINDOW_BASE;
    result.window_size = WINDOW_SIZE;
    result.outcome = YUDI_GMU31_CX_EN_OUTCOME_READ_FAIL;
    result.gdscr_before = 0x0022f001u;
    result.gdscr_write = yudi_gmu31_cx_enable_write_value(0x0022f001u);
    result.writes = 1u;
    CHECK(yudi_gmu31_cx_enable_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CX_EN_OK);
    CHECK(strstr(block, "hw_ctrl_final=UNREAD") != NULL);
    result.hw_ctrl_final = 0x00005ff4u;
    CHECK(yudi_gmu31_cx_enable_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CX_EN_ERR_INPUT);
    return 0;
}

static int test_entry_contract_matches_read_core(void)
{
    CHECK(yudi_gmu31_cx_read_count() == 10u);
    CHECK(YUDI_GMU31_CX_EN_GDSCR_OFFSET == 0x31108u);
    CHECK(YUDI_GMU31_CX_EN_HW_CTRL_OFFSET == 0x3153cu);
    CHECK(YUDI_GMU31_CX_EN_WINDOW_BASE == 0x03d68000u);
    CHECK(YUDI_GMU31_CX_EN_WINDOW_SIZE == 0x37000u);
    for (unsigned i = 0; i < yudi_gmu31_cx_read_count(); ++i) {
        CHECK(yudi_gmu31_cx_read_name(i) != NULL);
        CHECK((yudi_gmu31_cx_read_offset(i) & 3u) == 0u);
        CHECK(yudi_gmu31_cx_read_offset(i) + 4u <= YUDI_GMU31_CX_EN_WINDOW_SIZE);
    }
    return 0;
}

int main(void)
{
    if (test_write_value_derivation()) return 1;
    if (test_mode_selector()) return 1;
    if (test_window_rejections()) return 1;
    if (test_null_inputs()) return 1;
    if (test_busy_is_zero_write()) return 1;
    if (test_already_settled_gates()) return 1;
    if (test_enable_sequence()) return 1;
    if (test_timeout_is_final()) return 1;
    if (test_read_fail_status_form()) return 1;
    if (test_read_failure_paths()) return 1;
    if (test_board_window_gate()) return 1;
    if (test_format_refuses_inconsistent()) return 1;
    if (test_entry_contract_matches_read_core()) return 1;
    printf("PASS: 13 GMU31 cx-enable core cases (one write, busy/already-on/"
           "already-out zero-write, 1000 us delay cap, UNREAD read_fail, "
           "poisoned)\n");
    return 0;
}
