/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test for the GMU31 CX read-only snapshot core.
 *
 * The fake MMIO keeps a value per fixed offset, records every read in order,
 * counts write-callback invocations (which must stay 0) and can fail at a
 * chosen read index. The test asserts behaviour only: powered 0/1, the exact
 * offset order, the raw values, window/argument/one-shot errors, the formatted
 * block and the absence of any write or mutation of the fake window.
 *
 * Host-only: no device, no kernel, no real MMIO. */
#include <stdio.h>
#include <string.h>

#include "yudi_gmu31_cx_read.h"

#define FIXED_READS (YUDI_GMU31_CX_READ_COUNT + 1u)
#define MAX_READS 16u

typedef struct {
    uint32_t offset[MAX_READS];
    uint32_t value[MAX_READS];
    unsigned count;
    unsigned reads;
    unsigned writes;
    uint32_t order[MAX_READS];
    unsigned unknown_offsets;
    unsigned fail_at_read; /* 1-based read index; 0 = never fail */
} Fake;

static uint32_t fake_lookup(Fake *fake, uint32_t offset, unsigned *index)
{
    for (unsigned i = 0; i < fake->count; ++i) {
        if (fake->offset[i] == offset) {
            *index = i;
            return fake->value[i];
        }
    }
    ++fake->unknown_offsets;
    return 0u;
}

static int fake_read(void *ctx, uint32_t offset, uint32_t *value)
{
    Fake *fake = (Fake *)ctx;
    unsigned index = 0;

    ++fake->reads;
    if (fake->fail_at_read != 0u && fake->reads == fake->fail_at_read)
        return -1;
    if (!value) return -1;
    if (fake->reads <= MAX_READS) fake->order[fake->reads - 1u] = offset;
    *value = fake_lookup(fake, offset, &index);
    return 0;
}

/* Never wired into the core: it exists so the "no write" assertion names a
 * concrete callback instead of a comment. */
static int fake_write(void *ctx, uint32_t offset, uint32_t value)
{
    Fake *fake = (Fake *)ctx;

    (void)offset;
    (void)value;
    ++fake->writes;
    return 0;
}

static void fake_init(Fake *fake, uint32_t gdscr, uint32_t seed)
{
    static const uint32_t kOffsets[YUDI_GMU31_CX_READ_COUNT] = {
        0x31318u, 0x3131cu, 0x313ecu, 0x313f0u, 0x31010u,
        0x31014u, 0x3111cu, 0x31150u, 0x31430u, 0x31108u,
    };

    memset(fake, 0, sizeof(*fake));
    fake->offset[0] = YUDI_GMU31_CX_READ_GDSCR_OFFSET;
    fake->value[0] = gdscr;
    fake->count = 1u;
    for (unsigned i = 0; i < YUDI_GMU31_CX_READ_COUNT; ++i) {
        if (kOffsets[i] == YUDI_GMU31_CX_READ_GDSCR_OFFSET) {
            fake->value[0] = gdscr;
            continue;
        }
        fake->offset[fake->count] = kOffsets[i];
        fake->value[fake->count] = seed + i;
        ++fake->count;
    }
}

static YudiGmu31CxReadState fresh_state(void)
{
    YudiGmu31CxReadState state;

    state.struct_version = YUDI_GMU31_CX_READ_VERSION;
    state.struct_size = (uint32_t)sizeof(state);
    state.attempts = 0u;
    return state;
}

static int check(int condition, const char *what)
{
    if (!condition) {
        printf("FAIL: %s\n", what);
        return 1;
    }
    return 0;
}

#define CHECK(cond) \
    do { \
        if (check((cond), #cond)) return 1; \
    } while (0)

static const uint32_t kExpectedOrder[FIXED_READS] = {
    0x31108u, 0x31318u, 0x3131cu, 0x313ecu, 0x313f0u,
    0x31010u, 0x31014u, 0x3111cu, 0x31150u, 0x31430u, 0x31108u,
};

static int test_window_rejections(void)
{
    int rc;

    do {
        Fake fake;
        YudiGmu31CxReadState state = fresh_state();
        YudiGmu31CxReadResult result;

        fake_init(&fake, 0xf822f000u, 0x10u);

        /* 0x31318 excludes 0x31318 itself and everything above it. */
        rc = yudi_gmu31_cx_read_once(0x03d68000u, 0x31318u, &state, fake_read,
                                     &fake, &result);
        CHECK(rc == YUDI_GMU31_CX_READ_ERR_WINDOW);
        CHECK(fake.reads == 0u);
        CHECK(result.struct_version == 0u);
        CHECK(state.attempts == 0u);

        /* Alignment and 32-bit wrap are refused before any read. */
        rc = yudi_gmu31_cx_read_once(0x03d68001u, 0x37000u, &state, fake_read,
                                     &fake, &result);
        CHECK(rc == YUDI_GMU31_CX_READ_ERR_WINDOW);
        rc = yudi_gmu31_cx_read_once(0xfffff000u, 0x2000u, &state, fake_read,
                                     &fake, &result);
        CHECK(rc == YUDI_GMU31_CX_READ_ERR_WINDOW);
        rc = yudi_gmu31_cx_read_once(0x03d68000u, 0x37001u, &state, fake_read,
                                     &fake, &result);
        CHECK(rc == YUDI_GMU31_CX_READ_ERR_WINDOW);
        rc = yudi_gmu31_cx_read_once(0x03d68000u, 0u, &state, fake_read,
                                     &fake, &result);
        CHECK(rc == YUDI_GMU31_CX_READ_ERR_WINDOW);
        CHECK(fake.reads == 0u);
        CHECK(state.attempts == 0u);

        /* A refused window does not consume the single attempt. */
        rc = yudi_gmu31_cx_read_once(0x03d68000u, 0x37000u, &state, fake_read,
                                     &fake, &result);
        CHECK(rc == YUDI_GMU31_CX_READ_OK);
        CHECK(fake.reads == FIXED_READS);
    } while (0);
    return 0;
}

static int test_null_inputs(void)
{
    Fake fake;
    YudiGmu31CxReadState state = fresh_state();
    YudiGmu31CxReadResult result;
    int rc;

    fake_init(&fake, 0xf822f000u, 0x20u);
    rc = yudi_gmu31_cx_read_once(0x03d68000u, 0x37000u, &state, NULL, &fake,
                                 &result);
    CHECK(rc == YUDI_GMU31_CX_READ_ERR_INPUT);
    rc = yudi_gmu31_cx_read_once(0x03d68000u, 0x37000u, NULL, fake_read, &fake,
                                 &result);
    CHECK(rc == YUDI_GMU31_CX_READ_ERR_INPUT);
    rc = yudi_gmu31_cx_read_once(0x03d68000u, 0x37000u, &state, fake_read, &fake,
                                 NULL);
    CHECK(rc == YUDI_GMU31_CX_READ_ERR_INPUT);
    CHECK(fake.reads == 0u);
    CHECK(state.attempts == 0u);

    state.struct_version = 9u;
    rc = yudi_gmu31_cx_read_once(0x03d68000u, 0x37000u, &state, fake_read, &fake,
                                 &result);
    CHECK(rc == YUDI_GMU31_CX_READ_ERR_INPUT);
    CHECK(fake.reads == 0u);
    return 0;
}

static int test_powered_off_skips_gpucc(void)
{
    Fake fake;
    YudiGmu31CxReadState state = fresh_state();
    YudiGmu31CxReadResult result;
    char block[YUDI_GMU31_CX_READ_MIN_BYTES];
    size_t length = 0;
    uint32_t before[MAX_READS];
    int rc;

    /* Historical stage13 idle encoding: SW_COLLAPSE=1 and PWR_ON=0. */
    fake_init(&fake, 0x0022f001u, 0x30u);
    memcpy(before, fake.value, sizeof(fake.value));
    rc = yudi_gmu31_cx_read_once(0x03d68000u, 0x37000u, &state, fake_read, &fake,
                                 &result);
    CHECK(rc == YUDI_GMU31_CX_READ_OK);
    CHECK(result.outcome == YUDI_GMU31_CX_READ_OUTCOME_SKIPPED);
    CHECK(result.powered == 0u);
    CHECK(result.gdscr == 0x0022f001u);
    CHECK(result.read_mask == 0u);
    CHECK(fake.reads == 1u);
    CHECK(fake.unknown_offsets == 0u);
    CHECK(state.attempts == 1u);
    CHECK(fake.writes == 0u);
    CHECK(memcmp(before, fake.value, sizeof(fake.value)) == 0);

    rc = yudi_gmu31_cx_read_format(&result, block, sizeof(block), &length);
    CHECK(rc == YUDI_GMU31_CX_READ_OK);
    CHECK(strcmp(block,
                 "yudi-gmu31: cx-read: window=0x03d68000 "
                 "gdscr=0x0022f001 powered=0 skip") == 0);
    CHECK(length == strlen(block));

    /* One attempt only, even after a successful skip. */
    rc = yudi_gmu31_cx_read_once(0x03d68000u, 0x37000u, &state, fake_read, &fake,
                                 &result);
    CHECK(rc == YUDI_GMU31_CX_READ_ERR_REPEAT);
    CHECK(fake.reads == 1u);
    return 0;
}

static int test_powered_reads_ten_entries(void)
{
    Fake fake;
    YudiGmu31CxReadState state = fresh_state();
    YudiGmu31CxReadResult result;
    char block[YUDI_GMU31_CX_READ_MIN_BYTES];
    size_t length = 0;
    uint32_t before[MAX_READS];
    int rc;

    /* Stage13 active encoding: PWR_ON=1, not collapsed. */
    fake_init(&fake, 0xf822f000u, 0x40u);
    memcpy(before, fake.value, sizeof(fake.value));
    rc = yudi_gmu31_cx_read_once(0x03d68000u, 0x37000u, &state, fake_read, &fake,
                                 &result);
    CHECK(rc == YUDI_GMU31_CX_READ_OK);
    CHECK(result.outcome == YUDI_GMU31_CX_READ_OUTCOME_READ);
    CHECK(result.powered == 1u);
    CHECK(result.read_mask == (1u << YUDI_GMU31_CX_READ_COUNT) - 1u);
    CHECK(fake.reads == FIXED_READS);
    CHECK(fake.unknown_offsets == 0u);
    CHECK(fake.writes == 0u);
    CHECK(memcmp(before, fake.value, sizeof(fake.value)) == 0);
    CHECK(memcmp(fake.order, kExpectedOrder, sizeof(kExpectedOrder)) == 0);
    for (unsigned i = 0; i < YUDI_GMU31_CX_READ_COUNT; ++i) {
        uint32_t want = 0u;

        if (i == YUDI_GMU31_CX_READ_COUNT - 1u) {
            want = 0xf822f000u; /* entry 10 repeats the GDSCR gate read */
        } else {
            want = 0x40u + i;
        }
        if (result.value[i] != want) {
            printf("FAIL: entry %u value 0x%08x != 0x%08x\n", i,
                   result.value[i], want);
            return 1;
        }
    }

    rc = yudi_gmu31_cx_read_format(&result, block, sizeof(block), &length);
    CHECK(rc == YUDI_GMU31_CX_READ_OK);
    CHECK(strncmp(block,
                  "yudi-gmu31: cx-read: window=0x03d68000 "
                  "gdscr=0xf822f000 powered=1\n",
                  strlen("yudi-gmu31: cx-read: window=0x03d68000 "
                         "gdscr=0xf822f000 powered=1\n")) == 0);
    CHECK(strstr(block, "yudi-gmu31: cx-read: gmu_rcg_cmd=0x00000040") != NULL);
    CHECK(strstr(block, "yudi-gmu31: cx-read: gmu_rcg_cfg=0x00000041") != NULL);
    CHECK(strstr(block, "yudi-gmu31: cx-read: hub_rcg_cmd=0x00000042") != NULL);
    CHECK(strstr(block, "yudi-gmu31: cx-read: hub_rcg_cfg=0x00000043") != NULL);
    CHECK(strstr(block, "yudi-gmu31: cx-read: xo_rcg_cmd=0x00000044") != NULL);
    CHECK(strstr(block, "yudi-gmu31: cx-read: xo_rcg_cfg=0x00000045") != NULL);
    CHECK(strstr(block, "yudi-gmu31: cx-read: ahb_cbcr=0x00000046") != NULL);
    CHECK(strstr(block, "yudi-gmu31: cx-read: memnoc_gfx_cbcr=0x00000047") != NULL);
    CHECK(strstr(block, "yudi-gmu31: cx-read: hub_ahb_div=0x00000048") != NULL);
    CHECK(strstr(block, "yudi-gmu31: cx-read: cx_gdscr=0xf822f000") != NULL);
    CHECK(block[strlen(block) - 1u] != '\n');
    CHECK(length == strlen(block));
    CHECK(length + 1u <= YUDI_GMU31_CX_READ_MIN_BYTES);
    return 0;
}

static int test_board_window_gate(void)
{
    Fake fake;
    YudiGmu31CxReadState state = fresh_state();
    YudiGmu31CxReadResult result;
    char block[YUDI_GMU31_CX_READ_MIN_BYTES];
    size_t length = 0;
    int rc;

    CHECK(yudi_gmu31_cx_read_window_matches_board(0x03d68000u, 0x37000u) == 1);
    CHECK(yudi_gmu31_cx_read_window_matches_board(0x03d70000u, 0x37000u) == 0);
    CHECK(yudi_gmu31_cx_read_window_matches_board(0x03d68000u, 0x36000u) == 0);

    /* Inside 32 bits and covering every offset, but not the board window: one
     * line, zero reads, attempt consumed, no mapping needed. */
    fake_init(&fake, 0xf822f000u, 0x80u);
    rc = yudi_gmu31_cx_read_once(0x03d70000u, 0x37000u, &state, fake_read, &fake,
                                 &result);
    CHECK(rc == YUDI_GMU31_CX_READ_OK);
    CHECK(result.outcome == YUDI_GMU31_CX_READ_OUTCOME_WINDOW_REJECTED);
    CHECK(result.window_base == 0x03d70000u);
    CHECK(result.window_size == 0x37000u);
    CHECK(result.powered == 0u);
    CHECK(result.read_mask == 0u);
    CHECK(fake.reads == 0u);
    CHECK(fake.writes == 0u);
    CHECK(state.attempts == 1u);

    rc = yudi_gmu31_cx_read_format(&result, block, sizeof(block), &length);
    CHECK(rc == YUDI_GMU31_CX_READ_OK);
    CHECK(strcmp(block,
                 "yudi-gmu31: cx-read: window=0x03d70000+0x00037000 "
                 "rejected expected=0x03d68000+0x00037000") == 0);
    CHECK(length == strlen(block));

    /* The reject is retained: no second attempt, no retry. */
    rc = yudi_gmu31_cx_read_once(0x03d68000u, 0x37000u, &state, fake_read, &fake,
                                 &result);
    CHECK(rc == YUDI_GMU31_CX_READ_ERR_REPEAT);
    CHECK(fake.reads == 0u);
    return 0;
}

static int test_format_space_and_inconsistent(void)
{
    Fake fake;
    YudiGmu31CxReadState state = fresh_state();
    YudiGmu31CxReadResult result;
    char block[YUDI_GMU31_CX_READ_MIN_BYTES];
    size_t length = 0;
    int rc;

    fake_init(&fake, 0xf822f000u, 0x50u);
    rc = yudi_gmu31_cx_read_once(0x03d68000u, 0x37000u, &state, fake_read, &fake,
                                 &result);
    CHECK(rc == YUDI_GMU31_CX_READ_OK);
    CHECK(yudi_gmu31_cx_read_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CX_READ_OK);

    /* One byte short of the exact block: zeroed, fixed error. */
    memset(block, 0x5a, sizeof(block));
    rc = yudi_gmu31_cx_read_format(&result, block, length, NULL);
    CHECK(rc == YUDI_GMU31_CX_READ_ERR_SPACE);
    for (size_t i = 0; i < length; ++i) CHECK(block[i] == 0);

    /* A record that claims powered=1 without all ten entries is refused. */
    result.read_mask &= ~1u;
    rc = yudi_gmu31_cx_read_format(&result, block, sizeof(block), &length);
    CHECK(rc == YUDI_GMU31_CX_READ_ERR_INPUT);
    result.read_mask |= 1u;

    /* A skipped record that still carries entries is refused too. */
    result.outcome = YUDI_GMU31_CX_READ_OUTCOME_SKIPPED;
    rc = yudi_gmu31_cx_read_format(&result, block, sizeof(block), &length);
    CHECK(rc == YUDI_GMU31_CX_READ_ERR_INPUT);
    return 0;
}

static int test_read_failure_is_retained(void)
{
    Fake fake;
    YudiGmu31CxReadState state = fresh_state();
    YudiGmu31CxReadResult result;
    char block[YUDI_GMU31_CX_READ_MIN_BYTES];
    size_t length = 0;
    int rc;

    /* Fail on the gate read: nothing was read and nothing is formatted. */
    fake_init(&fake, 0xf822f000u, 0x60u);
    fake.fail_at_read = 1u;
    rc = yudi_gmu31_cx_read_once(0x03d68000u, 0x37000u, &state, fake_read, &fake,
                                 &result);
    CHECK(rc == YUDI_GMU31_CX_READ_ERR_READ);
    CHECK(result.outcome == YUDI_GMU31_CX_READ_OUTCOME_NONE);
    CHECK(fake.reads == 1u);
    CHECK(state.attempts == 1u);
    CHECK(yudi_gmu31_cx_read_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CX_READ_ERR_INPUT);
    rc = yudi_gmu31_cx_read_once(0x03d68000u, 0x37000u, &state, fake_read, &fake,
                                 &result);
    CHECK(rc == YUDI_GMU31_CX_READ_ERR_REPEAT);
    CHECK(fake.reads == 1u);

    /* Fail on the fifth entry: partial reads are not a result either. */
    fake_init(&fake, 0xf822f000u, 0x70u);
    fake.fail_at_read = 5u;
    state = fresh_state();
    rc = yudi_gmu31_cx_read_once(0x03d68000u, 0x37000u, &state, fake_read, &fake,
                                 &result);
    CHECK(rc == YUDI_GMU31_CX_READ_ERR_READ);
    CHECK(result.outcome == YUDI_GMU31_CX_READ_OUTCOME_NONE);
    CHECK(result.read_mask == 0x07u);
    CHECK(fake.reads == 5u);
    CHECK(yudi_gmu31_cx_read_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CX_READ_ERR_INPUT);
    return 0;
}

static int test_boot_arg_predicate(void)
{
    CHECK(yudi_gmu31_cx_read_wanted(0, 0) == 0);
    CHECK(yudi_gmu31_cx_read_wanted(0, 1) == 0);
    CHECK(yudi_gmu31_cx_read_wanted(1, 0) == 0);
    CHECK(yudi_gmu31_cx_read_wanted(1, 2) == 0);
    CHECK(yudi_gmu31_cx_read_wanted(1, -1) == 0);
    CHECK(yudi_gmu31_cx_read_wanted(1, 0x10001) == 0);
    CHECK(yudi_gmu31_cx_read_wanted(1, 1) == 1);
    return 0;
}

static int test_entry_contract(void)
{
    CHECK(yudi_gmu31_cx_read_count() == YUDI_GMU31_CX_READ_COUNT);
    CHECK(yudi_gmu31_cx_read_count() == 10u);
    for (unsigned i = 0; i < YUDI_GMU31_CX_READ_COUNT; ++i) {
        CHECK(yudi_gmu31_cx_read_offset(i) ==
              (i == YUDI_GMU31_CX_READ_COUNT - 1u
                   ? YUDI_GMU31_CX_READ_GDSCR_OFFSET
                   : kExpectedOrder[i + 1u]));
        CHECK(yudi_gmu31_cx_read_name(i) != NULL);
    }
    CHECK(yudi_gmu31_cx_read_offset(YUDI_GMU31_CX_READ_COUNT) == 0u);
    CHECK(yudi_gmu31_cx_read_name(YUDI_GMU31_CX_READ_COUNT) == NULL);
    return 0;
}

int main(void)
{
    (void)&fake_write; /* named, never invoked: the counter must stay 0 */

    if (test_window_rejections()) return 1;
    if (test_null_inputs()) return 1;
    if (test_powered_off_skips_gpucc()) return 1;
    if (test_powered_reads_ten_entries()) return 1;
    if (test_board_window_gate()) return 1;
    if (test_format_space_and_inconsistent()) return 1;
    if (test_read_failure_is_retained()) return 1;
    if (test_boot_arg_predicate()) return 1;
    if (test_entry_contract()) return 1;
    printf("PASS: 9 GMU31 cx-read core cases (read-only, zero writes, "
           "one-shot)\n");
    return 0;
}
