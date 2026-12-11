/* Host tests for the stock GX GDSC write/poll sequence. */
#include "yudi_gx.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    uint32_t regs[0xa000 / 4];
    struct {
        uint32_t offset;
        uint32_t value;
    } writes[64];
    unsigned write_count;
    unsigned reads;
    unsigned delays[600];
    unsigned delay_count;
    int stuck;
} GxFake;

static uint32_t gx_read(void *ctx, uint32_t offset)
{
    GxFake *f = ctx;
    ++f->reads;
    return f->regs[offset / 4];
}

static void gx_write(void *ctx, uint32_t offset, uint32_t value)
{
    GxFake *f = ctx;
    assert(f->write_count < 64);
    f->writes[f->write_count].offset = offset;
    f->writes[f->write_count].value = value;
    ++f->write_count;
    f->regs[offset / 4] = value;
    if (offset == YUDI_GX_GDSCR_OFFSET && !f->stuck) {
        if (value & 1u)
            f->regs[offset / 4] = value & ~(1u << 31);
        else
            f->regs[offset / 4] = value | (1u << 31);
    }
}

static void gx_delay(void *ctx, uint32_t us)
{
    GxFake *f = ctx;
    assert(f->delay_count < 600);
    f->delays[f->delay_count++] = us;
}

static YudiMmio gx_io(GxFake *f)
{
    YudiMmio io = {gx_read, gx_write, gx_delay, f};
    return io;
}

static void test_enable_matches_stock_sequence(void)
{
    GxFake f;
    memset(&f, 0, sizeof(f));
    f.regs[YUDI_GX_GDSCR_OFFSET / 4] = (1u << 31) | 1u;
    f.regs[YUDI_GX_DOMAIN_OFFSET / 4] = 0x33u;
    f.regs[YUDI_GX_BCR_GX / 4] = 0x4u;
    f.regs[YUDI_GX_BCR_ACD / 4] = 0x4u;
    f.regs[YUDI_GX_BCR_GMEM / 4] = 0x4u;
    YudiMmio io = gx_io(&f);
    YudiGxState state;
    memset(&state, 0, sizeof(state));

    assert(yudi_gx_enable(&io, &state) == YUDI_GX_OK);
    assert(state.enabled == 1 && state.hw_control == 0 && state.timed_out == 0);
    assert(state.gdscr_original == ((1u << 31) | 1u));
    assert(state.domain_original == 0x33u);

    static const struct { uint32_t offset; uint32_t value; } expected[] = {
        {YUDI_GX_BCR_GX, 0x5u}, {YUDI_GX_BCR_ACD, 0x5u},
        {YUDI_GX_BCR_GMEM, 0x5u},
        {YUDI_GX_BCR_GX, 0x4u}, {YUDI_GX_BCR_ACD, 0x4u},
        {YUDI_GX_BCR_GMEM, 0x4u},
        {YUDI_GX_DOMAIN_OFFSET, 0x33u},
        {YUDI_GX_DOMAIN_OFFSET, 0x23u},
        {YUDI_GX_DOMAIN_OFFSET, 0x22u},
        {YUDI_GX_GDSCR_OFFSET, 0x80000000u},
        {YUDI_GX_GDSCR_OFFSET, 0x80000800u},
    };
    assert(f.write_count == sizeof(expected) / sizeof(expected[0]));
    for (unsigned i = 0; i < f.write_count; ++i) {
        assert(f.writes[i].offset == expected[i].offset);
        assert(f.writes[i].value == expected[i].value);
    }
    assert(f.delay_count == 3);
    assert(f.delays[0] == 1 && f.delays[1] == 1 && f.delays[2] == 1);
    assert(f.regs[YUDI_GX_GDSCR_OFFSET / 4] == 0x80000800u);
    assert(f.regs[YUDI_GX_DOMAIN_OFFSET / 4] == 0x22u);
}

static void test_enable_rejects_hardware_control(void)
{
    GxFake f;
    memset(&f, 0, sizeof(f));
    f.regs[YUDI_GX_GDSCR_OFFSET / 4] = (1u << 31) | 2u;
    YudiMmio io = gx_io(&f);
    YudiGxState state;

    assert(yudi_gx_enable(&io, &state) == YUDI_GX_BUSY);
    assert(state.hw_control == 1 && state.enabled == 0);
    assert(f.write_count == 0);
}

static void test_enable_timeout_writes_no_retain(void)
{
    GxFake f;
    memset(&f, 0, sizeof(f));
    f.stuck = 1;
    f.regs[YUDI_GX_GDSCR_OFFSET / 4] = 1u;
    YudiMmio io = gx_io(&f);
    YudiGxState state;

    assert(yudi_gx_enable(&io, &state) == YUDI_GX_TIMEOUT);
    assert(state.timed_out == 1 && state.enabled == 0);
    assert(f.write_count == 10);
    assert(f.writes[9].offset == YUDI_GX_GDSCR_OFFSET);
    assert(f.writes[9].value == 0u); /* collapse clear, no retain */
    assert(f.delay_count == 3 + YUDI_GX_POLL_LIMIT);
}

static void test_disable_polls_off_then_clamps(void)
{
    GxFake f;
    memset(&f, 0, sizeof(f));
    f.regs[YUDI_GX_GDSCR_OFFSET / 4] = (1u << 31) | (1u << 11) | 1u;
    f.regs[YUDI_GX_DOMAIN_OFFSET / 4] = 0x22u;
    YudiMmio io = gx_io(&f);
    YudiGxState state;
    memset(&state, 0, sizeof(state));
    state.enabled = 1;

    assert(yudi_gx_disable(&io, &state) == YUDI_GX_OK);
    assert(state.enabled == 0 && state.timed_out == 0);
    assert(f.write_count == 2);
    assert(f.writes[0].offset == YUDI_GX_GDSCR_OFFSET);
    assert(f.writes[0].value == ((1u << 31) | (1u << 11) | 1u));
    assert(f.writes[1].offset == YUDI_GX_DOMAIN_OFFSET);
    assert(f.writes[1].value == 0x23u); /* clamp asserted, reset bit preserved */
    assert(f.delay_count == 2);         /* before collapse, before poll */
}

static void test_disable_timeout_still_clamps(void)
{
    GxFake f;
    memset(&f, 0, sizeof(f));
    f.stuck = 1;
    f.regs[YUDI_GX_GDSCR_OFFSET / 4] = (1u << 31) | 1u;
    YudiMmio io = gx_io(&f);
    YudiGxState state;
    memset(&state, 0, sizeof(state));
    state.enabled = 1;

    assert(yudi_gx_disable(&io, &state) == YUDI_GX_TIMEOUT);
    assert(state.timed_out == 1 && state.enabled == 1);
    assert(f.write_count == 2);
    assert(f.writes[1].offset == YUDI_GX_DOMAIN_OFFSET);
    assert(f.writes[1].value == 1u);
    assert(f.delay_count == 2 + YUDI_GX_POLL_LIMIT);
}

static void test_invalid_arguments_do_not_touch_mmio(void)
{
    GxFake f;
    YudiGxState state;
    YudiMmio bad = {NULL, NULL, NULL, NULL};
    memset(&f, 0, sizeof(f));

    assert(yudi_gx_enable(NULL, &state) == YUDI_GX_INVALID);
    assert(yudi_gx_enable(&bad, &state) == YUDI_GX_INVALID);
    assert(yudi_gx_enable(&bad, NULL) == YUDI_GX_INVALID);
    state.enabled = 1;
    assert(yudi_gx_disable(NULL, &state) == YUDI_GX_INVALID);
    assert(yudi_gx_disable(&bad, &state) == YUDI_GX_INVALID);
    state.enabled = 0;
    YudiMmio io = gx_io(&f);
    assert(yudi_gx_disable(&io, &state) == YUDI_GX_INVALID);
    assert(f.reads == 0 && f.write_count == 0 && f.delay_count == 0);
}

int main(void)
{
    test_enable_matches_stock_sequence();
    test_enable_rejects_hardware_control();
    test_enable_timeout_writes_no_retain();
    test_disable_polls_off_then_clamps();
    test_disable_timeout_still_clamps();
    test_invalid_arguments_do_not_touch_mmio();
    puts("PASS: yudi GX BCR/GMEM/CLAMP/SW_COLLAPSE sequence and bounded polls");
    return 0;
}
