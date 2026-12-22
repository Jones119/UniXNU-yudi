/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test for the GMU31 stage31 clock-tree write candidate core.
 *
 * The fake MMIO keeps the twelve GMU-window registers and the six GCC-window
 * registers this module may touch, records every read (window + offset), every
 * write (window + offset + value) and every delay, models "the hardware clears
 * UPDATE after the write" and can make one read fail, one write fail, a CFG
 * write not stick, a ROOT_OFF/UPDATE poll stick, a branch CLK_OFF stick, a
 * branch that reads CLK_DIS back after its own request, a GMU CMD that never
 * drops ROOT_EN or the GCC branch word drop bit16 again. The test asserts
 * behaviour only: the exact
 * step order, the exact write list and values, the poll/delay budgets, the
 * already-on conjunction, every zero-write gate, the stop-and-never-retry rule,
 * the UNREAD form and the formatted block.
 *
 * Host-only: no device, no kernel, no real MMIO. */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "yudi_gmu31_clock_write.h"

#define MAX_EVENTS 4096u
#define MAX_WRITES 32u
#define MAX_DELAYS 64u
#define WINDOW_BASE 0x03d68000u
#define WINDOW_SIZE 0x37000u
#define GCC_BASE 0x00100000u
#define GCC_SIZE 0x1f4200u

typedef struct {
    uint32_t offset;
    uint32_t value;
} Reg;

typedef struct {
    Reg gmu[12];
    unsigned gmu_count;
    Reg gcc[6];
    unsigned gcc_count;
    uint32_t read_window[MAX_EVENTS];
    uint32_t read_offset[MAX_EVENTS];
    unsigned reads;
    uint32_t write_window[MAX_WRITES];
    uint32_t write_offset[MAX_WRITES];
    uint32_t write_value[MAX_WRITES];
    unsigned writes;
    uint32_t delays[MAX_DELAYS];
    unsigned delays_count;
    uint32_t delay_total;
    unsigned fail_read_at;
    unsigned fail_write_at;
    unsigned cfg_ignored;
    unsigned gcc_readback_ignored;
    unsigned root_off_stuck_gmu;
    unsigned root_off_stuck_hub;
    unsigned update_stuck_gmu;
    unsigned update_stuck_hub;
    unsigned update_pending_gmu;
    unsigned update_pending_hub;
    unsigned branch_stuck_mask;
    unsigned branch_clk_dis_after_mask;
    unsigned root_en_stuck_gmu;
    unsigned unknown_offsets;
} Fake;

static Reg *lookup(Reg *regs, unsigned count, uint32_t offset)
{
    for (unsigned i = 0; i < count; ++i)
        if (regs[i].offset == offset) return &regs[i];
    return NULL;
}

static void set_gmu(Fake *fake, uint32_t offset, uint32_t value)
{
    Reg *reg = lookup(fake->gmu, fake->gmu_count, offset);

    if (reg) reg->value = value;
}

static void set_gcc(Fake *fake, uint32_t offset, uint32_t value)
{
    Reg *reg = lookup(fake->gcc, fake->gcc_count, offset);

    if (reg) reg->value = value;
}

static int fake_read(void *ctx, unsigned window, uint32_t offset,
                     uint32_t *value)
{
    Fake *fake = (Fake *)ctx;
    Reg *reg;

    ++fake->reads;
    if (fake->reads <= MAX_EVENTS) {
        fake->read_window[fake->reads - 1u] = window;
        fake->read_offset[fake->reads - 1u] = offset;
    }
    if (fake->fail_read_at != 0u && fake->reads == fake->fail_read_at)
        return -1;
    reg = window == YUDI_GMU31_CLK_WRITE_WINDOW_GCC
              ? lookup(fake->gcc, fake->gcc_count, offset)
              : lookup(fake->gmu, fake->gmu_count, offset);
    if (!reg) {
        ++fake->unknown_offsets;
        return -1;
    }
    if (window == YUDI_GMU31_CLK_WRITE_WINDOW_GMU) {
        bool is_gmu_cmd = offset == YUDI_GMU31_CLK_WRITE_GMU_RCG_CMD;
        bool is_hub_cmd = offset == YUDI_GMU31_CLK_WRITE_HUB_RCG_CMD;

        /* A real RCG clears UPDATE by itself after the write that requested it;
         * a baseline word that already reads UPDATE=1 is not cleared, so the
         * G4 gate can still observe it. */
        if (is_gmu_cmd && fake->update_pending_gmu &&
            fake->update_stuck_gmu == 0u) {
            reg->value &= ~(uint32_t)YUDI_GMU31_CLK_WRITE_CMD_UPDATE;
            fake->update_pending_gmu = 0u;
        }
        if (is_hub_cmd && fake->update_pending_hub &&
            fake->update_stuck_hub == 0u) {
            reg->value &= ~(uint32_t)YUDI_GMU31_CLK_WRITE_CMD_UPDATE;
            fake->update_pending_hub = 0u;
        }
        /* A stuck ROOT_OFF keeps bit31 set on the CMD the module just wrote. */
        if (is_gmu_cmd && fake->root_off_stuck_gmu)
            reg->value |= YUDI_GMU31_CLK_WRITE_CMD_ROOT_OFF;
        if (is_hub_cmd && fake->root_off_stuck_hub)
            reg->value |= YUDI_GMU31_CLK_WRITE_CMD_ROOT_OFF;
        for (unsigned i = 0; i < YUDI_GMU31_CLK_WRITE_BRANCH_COUNT; ++i)
            if (offset == yudi_gmu31_clock_write_branch_offset(i) &&
                (fake->branch_stuck_mask & (1u << i)) != 0u)
                reg->value |= YUDI_GMU31_CLK_WRITE_CBCR_CLK_OFF;
    }
    *value = reg->value;
    return 0;
}

static int fake_write(void *ctx, unsigned window, uint32_t offset,
                      uint32_t value)
{
    Fake *fake = (Fake *)ctx;
    Reg *reg;

    ++fake->writes;
    if (fake->writes <= MAX_WRITES) {
        fake->write_window[fake->writes - 1u] = window;
        fake->write_offset[fake->writes - 1u] = offset;
        fake->write_value[fake->writes - 1u] = value;
    }
    if (fake->fail_write_at != 0u && fake->writes == fake->fail_write_at)
        return -1;
    reg = window == YUDI_GMU31_CLK_WRITE_WINDOW_GCC
              ? lookup(fake->gcc, fake->gcc_count, offset)
              : lookup(fake->gmu, fake->gmu_count, offset);
    if (!reg) {
        ++fake->unknown_offsets;
        return -1;
    }
    if (window == YUDI_GMU31_CLK_WRITE_WINDOW_GCC &&
        offset == YUDI_GMU31_CLK_WRITE_GCC_GPLL0_BRANCH &&
        fake->gcc_readback_ignored)
        return 0;
    if (window == YUDI_GMU31_CLK_WRITE_WINDOW_GMU && fake->cfg_ignored &&
        (offset == YUDI_GMU31_CLK_WRITE_GMU_RCG_CFG ||
         offset == YUDI_GMU31_CLK_WRITE_HUB_RCG_CFG))
        return 0;
    /* Forcing the root on clears the ROOT_OFF status bit; without this the
     * documented ROOT_OFF poll could never settle. A "stuck" flag puts bit31
     * back on every read (see fake_read). */
    if (window == YUDI_GMU31_CLK_WRITE_WINDOW_GMU &&
        (offset == YUDI_GMU31_CLK_WRITE_GMU_RCG_CMD ||
         offset == YUDI_GMU31_CLK_WRITE_HUB_RCG_CMD) &&
        (value & YUDI_GMU31_CLK_WRITE_CMD_ROOT_EN) != 0u)
        value &= ~(uint32_t)YUDI_GMU31_CLK_WRITE_CMD_ROOT_OFF;
    if (window == YUDI_GMU31_CLK_WRITE_WINDOW_GMU &&
        (offset == YUDI_GMU31_CLK_WRITE_GMU_RCG_CMD ||
         offset == YUDI_GMU31_CLK_WRITE_HUB_RCG_CMD) &&
        (value & YUDI_GMU31_CLK_WRITE_CMD_UPDATE) != 0u) {
        if (offset == YUDI_GMU31_CLK_WRITE_GMU_RCG_CMD)
            fake->update_pending_gmu = 1u;
        else
            fake->update_pending_hub = 1u;
    }
    /* A GMU CMD that never drops ROOT_EN: S5's clear does not read back. */
    if (window == YUDI_GMU31_CLK_WRITE_WINDOW_GMU &&
        offset == YUDI_GMU31_CLK_WRITE_GMU_RCG_CMD && fake->root_en_stuck_gmu)
        value |= YUDI_GMU31_CLK_WRITE_CMD_ROOT_EN;
    /* A channel that reads CLK_DIS set right after its own request. */
    for (unsigned i = 0; i < YUDI_GMU31_CLK_WRITE_BRANCH_COUNT; ++i)
        if (window == YUDI_GMU31_CLK_WRITE_WINDOW_GMU &&
            offset == yudi_gmu31_clock_write_branch_offset(i) &&
            (fake->branch_clk_dis_after_mask & (1u << i)) != 0u)
            value |= YUDI_GMU31_CLK_WRITE_CBCR_CLK_DIS;
    reg->value = value;
    return 0;
}

static void fake_delay(void *ctx, uint32_t microseconds)
{
    Fake *fake = (Fake *)ctx;

    if (fake->delays_count < MAX_DELAYS)
        fake->delays[fake->delays_count] = microseconds;
    ++fake->delays_count;
    fake->delay_total += microseconds;
}

/* Healthy baseline: every gate holds, every register still needs its write. */
static void fake_init(Fake *fake)
{
    memset(fake, 0, sizeof(*fake));
    fake->gmu_count = 12u;
    fake->gmu[0].offset = YUDI_GMU31_CLK_WRITE_GX_GDSCR;
    fake->gmu[0].value = 0x0022f001u;
    fake->gmu[1].offset = YUDI_GMU31_CLK_WRITE_CX_HW_CTRL;
    fake->gmu[1].value = 0x80005ff4u;
    fake->gmu[2].offset = YUDI_GMU31_CLK_WRITE_GMU_RCG_CMD;
    fake->gmu[2].value = 0x80000000u;
    fake->gmu[3].offset = YUDI_GMU31_CLK_WRITE_GMU_RCG_CFG;
    fake->gmu[3].value = 0x00000000u;
    fake->gmu[4].offset = YUDI_GMU31_CLK_WRITE_HUB_RCG_CMD;
    fake->gmu[4].value = 0x00000000u;
    fake->gmu[5].offset = YUDI_GMU31_CLK_WRITE_HUB_RCG_CFG;
    fake->gmu[5].value = 0x00000000u;
    fake->gmu[6].offset = YUDI_GMU31_CLK_WRITE_HUB_DIV_942C;
    fake->gmu[6].value = 0x00000000u;
    fake->gmu[7].offset = YUDI_GMU31_CLK_WRITE_HUB_DIV_9430;
    fake->gmu[7].value = 0x00000000u;
    fake->gmu[8].offset = YUDI_GMU31_CLK_WRITE_BRANCH_CX_GMU;
    fake->gmu[8].value = 0x00000000u;
    fake->gmu[9].offset = YUDI_GMU31_CLK_WRITE_BRANCH_CXO;
    fake->gmu[9].value = 0x00000000u;
    fake->gmu[10].offset = YUDI_GMU31_CLK_WRITE_BRANCH_HUB;
    fake->gmu[10].value = 0x00000000u;
    fake->gmu[11].offset = YUDI_GMU31_CLK_WRITE_BRANCH_AHB;
    fake->gmu[11].value = 0x80000000u;

    fake->gcc_count = 6u;
    fake->gcc[0].offset = YUDI_GMU31_CLK_WRITE_GCC_GPLL0_MODE;
    fake->gcc[0].value = 0xe0000005u;
    fake->gcc[1].offset = YUDI_GMU31_CLK_WRITE_GCC_GPLL0_L;
    fake->gcc[1].value = 0x0000001fu;
    fake->gcc[2].offset = YUDI_GMU31_CLK_WRITE_GCC_GPLL0_ALPHA;
    fake->gcc[2].value = 0x00004000u;
    fake->gcc[3].offset = YUDI_GMU31_CLK_WRITE_GCC_GPLL0_USER_CTL;
    fake->gcc[3].value = 0x02000000u;
    fake->gcc[4].offset = YUDI_GMU31_CLK_WRITE_GCC_GPLL0_BRANCH;
    fake->gcc[4].value = 0x00e0257fu;
    fake->gcc[5].offset = YUDI_GMU31_CLK_WRITE_GCC_GPLL0_VOTE;
    fake->gcc[5].value = 0x00000001u;
}

static YudiGmu31ClockWriteState fresh_state(void)
{
    YudiGmu31ClockWriteState state;

    state.struct_version = YUDI_GMU31_CLK_WRITE_VERSION;
    state.struct_size = (uint32_t)sizeof(state);
    state.attempts = 0u;
    return state;
}

static YudiGmu31ClockWriteOps ops_for(Fake *fake)
{
    YudiGmu31ClockWriteOps ops;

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

/* Every callback offset must belong to the window it names; the unknown-offset
 * counter must have stayed 0. */
static int check_offsets(const Fake *fake)
{
    return fake->unknown_offsets == 0u ? 0 : 1;
}

static int run(Fake *fake, YudiGmu31ClockWriteState *state, uint32_t window_base,
               uint32_t window_size, uint32_t gcc_base, uint32_t gcc_size,
               YudiGmu31ClockWriteResult *result)
{
    YudiGmu31ClockWriteOps ops = ops_for(fake);

    return yudi_gmu31_clock_write_once(window_base, window_size, gcc_base,
                                       gcc_size, state, &ops, result);
}

static int test_mode_selector(void)
{
    CHECK(yudi_gmu31_clock_write_mode(0, 1) ==
          YUDI_GMU31_CLK_WRITE_MODE_OFF);
    CHECK(yudi_gmu31_clock_write_mode(1, 0) ==
          YUDI_GMU31_CLK_WRITE_MODE_OFF);
    CHECK(yudi_gmu31_clock_write_mode(1, 1) ==
          YUDI_GMU31_CLK_WRITE_MODE_WRITE);
    CHECK(yudi_gmu31_clock_write_mode(1, 2) ==
          YUDI_GMU31_CLK_WRITE_MODE_OFF);
    CHECK(yudi_gmu31_clock_write_mode(1, -1) ==
          YUDI_GMU31_CLK_WRITE_MODE_OFF);
    CHECK(yudi_gmu31_clock_write_mode(1, 0x10001) ==
          YUDI_GMU31_CLK_WRITE_MODE_OFF);
    return 0;
}

static int test_value_derivations(void)
{
    CHECK(yudi_gmu31_clock_write_gcc_branch_value(0x00e0257fu) == 0x00e1257fu);
    /* bit15 (and every other bit) is preserved; only bit16 is added. */
    CHECK(yudi_gmu31_clock_write_gcc_branch_value(0x00008000u) ==
          0x00018000u);
    CHECK(yudi_gmu31_clock_write_gcc_branch_value(0x00e1257fu) ==
          0x00e1257fu);

    /* Only the five documented CFG fields may change. */
    {
        static const uint32_t kBefore[] = { 0x00000000u, 0xffffffffu,
                                            0x0000001fu, 0x0010371fu };
        for (unsigned i = 0; i < sizeof(kBefore) / sizeof(kBefore[0]); ++i) {
            uint32_t before = kBefore[i];
            uint32_t after = yudi_gmu31_clock_write_cfg_value(
                before, YUDI_GMU31_CLK_WRITE_GMU_ROW);

            CHECK((after & ~(uint32_t)YUDI_GMU31_CLK_WRITE_CFG_FIELD_MASK) ==
                  (before & ~(uint32_t)YUDI_GMU31_CLK_WRITE_CFG_FIELD_MASK));
            CHECK((after & YUDI_GMU31_CLK_WRITE_CFG_FIELD_MASK) ==
                  YUDI_GMU31_CLK_WRITE_GMU_ROW);
        }
    }
    CHECK(yudi_gmu31_clock_write_cfg_value(0xffffffffu,
                                           YUDI_GMU31_CLK_WRITE_HUB_ROW) ==
          0xffffcee3u);

    /* A branch value can never set CLK_DIS(bit22) and preserves the rest. */
    CHECK(yudi_gmu31_clock_write_branch_value(0x00000000u) == 0x00000001u);
    CHECK(yudi_gmu31_clock_write_branch_value(0x80000000u) == 0x80000001u);
    CHECK((yudi_gmu31_clock_write_branch_value(0x80400000u) &
           YUDI_GMU31_CLK_WRITE_CBCR_CLK_DIS) == 0u);
    return 0;
}

static int test_window_and_input_refusals(void)
{
    Fake fake;
    YudiGmu31ClockWriteState state = fresh_state();
    YudiGmu31ClockWriteResult result;
    YudiGmu31ClockWriteOps ops;
    int rc;

    fake_init(&fake);
    ops = ops_for(&fake);

    /* A window that cannot contain the fixed offsets, or a bad shape. */
    rc = yudi_gmu31_clock_write_once(WINDOW_BASE, YUDI_GMU31_CLK_WRITE_CX_HW_CTRL,
                                     GCC_BASE, GCC_SIZE, &state, &ops, &result);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_ERR_WINDOW);
    rc = yudi_gmu31_clock_write_once(WINDOW_BASE, WINDOW_SIZE, GCC_BASE,
                                     YUDI_GMU31_CLK_WRITE_GCC_GPLL0_VOTE, &state,
                                     &ops, &result);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_ERR_WINDOW);
    rc = yudi_gmu31_clock_write_once(WINDOW_BASE + 1u, WINDOW_SIZE, GCC_BASE,
                                     GCC_SIZE, &state, &ops, &result);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_ERR_WINDOW);
    rc = yudi_gmu31_clock_write_once(WINDOW_BASE, 0u, GCC_BASE, GCC_SIZE, &state,
                                     &ops, &result);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_ERR_WINDOW);
    CHECK(fake.reads == 0u);
    CHECK(fake.writes == 0u);
    CHECK(state.attempts == 0u);

    /* A path that cannot delay must not write. */
    ops.delay_us = NULL;
    rc = yudi_gmu31_clock_write_once(WINDOW_BASE, WINDOW_SIZE, GCC_BASE,
                                     GCC_SIZE, &state, &ops, &result);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_ERR_INPUT);
    ops = ops_for(&fake);
    ops.write32 = NULL;
    rc = yudi_gmu31_clock_write_once(WINDOW_BASE, WINDOW_SIZE, GCC_BASE,
                                     GCC_SIZE, &state, &ops, &result);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_ERR_INPUT);
    ops = ops_for(&fake);
    ops.read32 = NULL;
    rc = yudi_gmu31_clock_write_once(WINDOW_BASE, WINDOW_SIZE, GCC_BASE,
                                     GCC_SIZE, &state, &ops, &result);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_ERR_INPUT);
    rc = yudi_gmu31_clock_write_once(WINDOW_BASE, WINDOW_SIZE, GCC_BASE,
                                     GCC_SIZE, &state, &ops, NULL);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_ERR_INPUT);
    CHECK(fake.reads == 0u);
    CHECK(fake.writes == 0u);
    CHECK(state.attempts == 0u);
    return 0;
}

/* A representable but non-board window pair is refused with one line and no
 * callback at all, and the attempt is consumed. */
static int test_board_window_gate(void)
{
    Fake fake;
    YudiGmu31ClockWriteState state = fresh_state();
    YudiGmu31ClockWriteResult result;
    char block[YUDI_GMU31_CLK_WRITE_MIN_BYTES];
    size_t length = 0;
    int rc;

    fake_init(&fake);
    rc = run(&fake, &state, 0x03d70000u, WINDOW_SIZE, GCC_BASE, GCC_SIZE,
             &result);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_OK);
    CHECK(result.outcome == YUDI_GMU31_CLK_WRITE_OUTCOME_WINDOW_REJECTED);
    CHECK(fake.reads == 0u);
    CHECK(fake.writes == 0u);
    CHECK(state.attempts == 1u);
    rc = yudi_gmu31_clock_write_format(&result, block, sizeof(block), &length);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_OK);
    CHECK(strstr(block, "rejected expected-gmu=0x03d68000+0x00037000") != NULL);
    CHECK(strstr(block, "writes=0") != NULL);
    CHECK(strstr(block, "s1") == NULL);

    rc = run(&fake, &state, WINDOW_BASE, WINDOW_SIZE, GCC_BASE, GCC_SIZE,
             &result);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_ERR_REPEAT);
    CHECK(fake.reads == 0u);
    CHECK(fake.writes == 0u);
    return 0;
}

/* Decision §4.3: the skip needs GX GDSCR bit31 AND CX HW_CTRL bit31. Every
 * other combination - including an unreadable bit - means "do not skip", and
 * whether the sequence runs is then decided by G6 alone. */
static int test_already_on_conjunction(void)
{
    CHECK(yudi_gmu31_clock_write_already_on(1u, 0x80100000u, 1u, 0x80000000u) ==
          1);
    CHECK(yudi_gmu31_clock_write_already_on(1u, 0x00100000u, 1u, 0x80000000u) ==
          0);
    CHECK(yudi_gmu31_clock_write_already_on(1u, 0x80100000u, 1u, 0x00000000u) ==
          0);
    CHECK(yudi_gmu31_clock_write_already_on(0u, 0xffffffffu, 1u, 0x80000000u) ==
          0);
    CHECK(yudi_gmu31_clock_write_already_on(1u, 0x80100000u, 0u, 0xffffffffu) ==
          0);
    CHECK(yudi_gmu31_clock_write_already_on(0u, 0u, 0u, 0u) == 0);

    {
        Fake fake;
        YudiGmu31ClockWriteState state = fresh_state();
        YudiGmu31ClockWriteResult result;
        char block[YUDI_GMU31_CLK_WRITE_MIN_BYTES];
        size_t length = 0;
        int rc;

        fake_init(&fake);
        set_gmu(&fake, YUDI_GMU31_CLK_WRITE_GX_GDSCR, 0x80100000u);
        rc = run(&fake, &state, WINDOW_BASE, WINDOW_SIZE, GCC_BASE, GCC_SIZE,
                 &result);
        CHECK(rc == YUDI_GMU31_CLK_WRITE_OK);
        CHECK(result.outcome == YUDI_GMU31_CLK_WRITE_OUTCOME_ALREADY_ON);
        CHECK(result.writes == 0u);
        CHECK(result.delays_us == 0u);
        CHECK(fake.reads == 2u);
        CHECK(fake.writes == 0u);
        CHECK(fake.delays_count == 0u);
        CHECK(state.attempts == 1u);
        rc = yudi_gmu31_clock_write_format(&result, block, sizeof(block),
                                           &length);
        CHECK(rc == YUDI_GMU31_CLK_WRITE_OK);
        CHECK(strstr(block,
                     "already-on gx_gdscr=0x80100000 cx_hw_ctrl=0x80005ff4 "
                     "skip writes=0") != NULL);
        /* The gates line is still emitted, and it is honest: already-on skips
         * before the gate phase, so every gate input prints UNREAD. */
        CHECK(strstr(block, "gates gate_read_mask=0x00000000 "
                            "gcc_mode=UNREAD gcc_l=UNREAD "
                            "gcc_alpha=UNREAD gcc_user_ctl=UNREAD "
                            "gcc_vote=UNREAD div_942c=UNREAD div_9430=UNREAD "
                            "gx_gdscr=0x80100000 cx_hw_ctrl=0x80005ff4") != NULL);
        CHECK(result.gate_read_mask == 0u);
        CHECK(strstr(block, "s1") == NULL);
        rc = run(&fake, &state, WINDOW_BASE, WINDOW_SIZE, GCC_BASE, GCC_SIZE,
                 &result);
        CHECK(rc == YUDI_GMU31_CLK_WRITE_ERR_REPEAT);
        CHECK(fake.reads == 2u);
    }
    return 0;
}

/* Every zero-write gate: no write, no delay, the gate id in the record, one
 * consume attempt. G6 in particular must stop even though the GCC gates held. */
static int test_gates_stop_with_zero_writes(void)
{
    static const struct {
        uint32_t gx;
        uint32_t cx;
        uint32_t mode;
        uint32_t l;
        uint32_t alpha;
        uint32_t user_ctl;
        uint32_t vote;
        uint32_t gmu_cmd;
        uint32_t hub_cmd;
        uint32_t div_942c;
        uint32_t div_9430;
        uint32_t gate;
        const char *name;
    } kCases[] = {
        { 0x0022f001u, 0x80005ff4u, 0xe0000005u, 0x0000001fu, 0x00002000u,
          0x02000000u, 0x00000001u, 0x80000000u, 0x00000000u, 0u, 0u,
          YUDI_GMU31_CLK_WRITE_GATE_G2_PARENT_NOMINAL, "g2-parent-nominal" },
        { 0x0022f001u, 0x80005ff4u, 0xe0000005u, 0x0000001eu, 0x00004000u,
          0x02000000u, 0x00000001u, 0x80000000u, 0x00000000u, 0u, 0u,
          YUDI_GMU31_CLK_WRITE_GATE_G2_PARENT_NOMINAL, "g2-parent-nominal" },
        { 0x0022f001u, 0x80005ff4u, 0x60000005u, 0x0000001fu, 0x00004000u,
          0x02000000u, 0x00000001u, 0x80000000u, 0x00000000u, 0u, 0u,
          YUDI_GMU31_CLK_WRITE_GATE_G1_PARENT_LOCK, "g1-parent-lock" },
        { 0x0022f001u, 0x80005ff4u, 0xe0000005u, 0x0000001fu, 0x00004000u,
          0x00000000u, 0x00000001u, 0x80000000u, 0x00000000u, 0u, 0u,
          YUDI_GMU31_CLK_WRITE_GATE_G3_FSM_VOTE, "g3-fsm-vote" },
        { 0x0022f001u, 0x80005ff4u, 0xe0000005u, 0x0000001fu, 0x00004000u,
          0x02000000u, 0x00000000u, 0x80000000u, 0x00000000u, 0u, 0u,
          YUDI_GMU31_CLK_WRITE_GATE_G3_FSM_VOTE, "g3-fsm-vote" },
        { 0x0022f001u, 0x80005ff4u, 0xe0000005u, 0x0000001fu, 0x00004000u,
          0x02000000u, 0x00000001u, 0x80000001u, 0x00000000u, 0u, 0u,
          YUDI_GMU31_CLK_WRITE_GATE_G4_RCG_IDLE, "g4-rcg-busy" },
        { 0x0022f001u, 0x80005ff4u, 0xe0000005u, 0x0000001fu, 0x00004000u,
          0x02000000u, 0x00000001u, 0x80000000u, 0x00000000u, 1u, 0u,
          YUDI_GMU31_CLK_WRITE_GATE_G5_DIVIDER_BASELINE,
          "g5-divider-baseline" },
        { 0x0022f001u, 0x80005ff4u, 0xe0000005u, 0x0000001fu, 0x00004000u,
          0x02000000u, 0x00000001u, 0x80000000u, 0x00000000u, 0u, 1u,
          YUDI_GMU31_CLK_WRITE_GATE_G5_DIVIDER_BASELINE,
          "g5-divider-baseline" },
        /* G6: GX GDSCR is off and CX HW_CTRL is off -> stop, zero writes. */
        { 0x0022f001u, 0x00005ff4u, 0xe0000005u, 0x0000001fu, 0x00004000u,
          0x02000000u, 0x00000001u, 0x80000000u, 0x00000000u, 0u, 0u,
          YUDI_GMU31_CLK_WRITE_GATE_G6_CX_NOT_ON, "g6-cx-not-on" },
    };

    for (unsigned i = 0; i < sizeof(kCases) / sizeof(kCases[0]); ++i) {
        Fake fake;
        YudiGmu31ClockWriteState state = fresh_state();
        YudiGmu31ClockWriteResult result;
        char block[YUDI_GMU31_CLK_WRITE_MIN_BYTES];
        size_t length = 0;
        int rc;

        fake_init(&fake);
        set_gmu(&fake, YUDI_GMU31_CLK_WRITE_GX_GDSCR, kCases[i].gx);
        set_gmu(&fake, YUDI_GMU31_CLK_WRITE_CX_HW_CTRL, kCases[i].cx);
        set_gmu(&fake, YUDI_GMU31_CLK_WRITE_GMU_RCG_CMD, kCases[i].gmu_cmd);
        set_gmu(&fake, YUDI_GMU31_CLK_WRITE_HUB_RCG_CMD, kCases[i].hub_cmd);
        set_gmu(&fake, YUDI_GMU31_CLK_WRITE_HUB_DIV_942C, kCases[i].div_942c);
        set_gmu(&fake, YUDI_GMU31_CLK_WRITE_HUB_DIV_9430, kCases[i].div_9430);
        set_gcc(&fake, YUDI_GMU31_CLK_WRITE_GCC_GPLL0_MODE, kCases[i].mode);
        set_gcc(&fake, YUDI_GMU31_CLK_WRITE_GCC_GPLL0_L, kCases[i].l);
        set_gcc(&fake, YUDI_GMU31_CLK_WRITE_GCC_GPLL0_ALPHA, kCases[i].alpha);
        set_gcc(&fake, YUDI_GMU31_CLK_WRITE_GCC_GPLL0_USER_CTL,
                kCases[i].user_ctl);
        set_gcc(&fake, YUDI_GMU31_CLK_WRITE_GCC_GPLL0_VOTE, kCases[i].vote);

        rc = run(&fake, &state, WINDOW_BASE, WINDOW_SIZE, GCC_BASE, GCC_SIZE,
                 &result);
        if (rc != YUDI_GMU31_CLK_WRITE_OK ||
            result.outcome != YUDI_GMU31_CLK_WRITE_OUTCOME_GATE_STOP)
            printf("DEBUG gate case %u rc=%d outcome=%u gate=%u reason=%u "
                   "step=%u writes=%u\n", i, rc, result.outcome, result.gate,
                   result.stop_reason, result.stop_step, result.writes);
        CHECK(rc == YUDI_GMU31_CLK_WRITE_OK);
        CHECK(result.outcome == YUDI_GMU31_CLK_WRITE_OUTCOME_GATE_STOP);
        CHECK(result.gate == kCases[i].gate);
        CHECK(result.stop_reason == YUDI_GMU31_CLK_WRITE_STOP_GATE);
        CHECK(result.writes == 0u);
        CHECK(result.delays_us == 0u);
        CHECK(fake.writes == 0u);
        CHECK(fake.delays_count == 0u);
        CHECK(state.attempts == 1u);
        CHECK(check_offsets(&fake) == 0);

        rc = yudi_gmu31_clock_write_format(&result, block, sizeof(block),
                                           &length);
        CHECK(rc == YUDI_GMU31_CLK_WRITE_OK);
        CHECK(strstr(block, "gate=") != NULL);
        CHECK(strstr(block, kCases[i].name) != NULL);
        CHECK(strstr(block, "writes=0") != NULL);
        CHECK(strstr(block, "s1") == NULL);
        /* A gate stop prints the same snapshot line, and its mask names exactly
         * the inputs that were sampled before the refusal: the untouched ones
         * stay UNREAD instead of appearing as zeros. */
        {
            uint32_t mask = 0x7fu;
            char expected[64];

            switch (kCases[i].gate) {
            case YUDI_GMU31_CLK_WRITE_GATE_G1_PARENT_LOCK: mask = 0x01u; break;
            case YUDI_GMU31_CLK_WRITE_GATE_G2_PARENT_NOMINAL: mask = 0x07u; break;
            case YUDI_GMU31_CLK_WRITE_GATE_G3_FSM_VOTE:
            case YUDI_GMU31_CLK_WRITE_GATE_G4_RCG_IDLE: mask = 0x1fu; break;
            default: mask = 0x7fu; break;
            }
            snprintf(expected, sizeof(expected), "gates gate_read_mask=0x%08x ",
                     mask);
            CHECK(strstr(block, expected) != NULL);
        }
        CHECK(length == strlen(block));
    }
    return 0;
}

static int test_full_sequence(void)
{
    static const struct {
        unsigned window;
        uint32_t offset;
        uint32_t value;
    } kExpected[] = {
        { YUDI_GMU31_CLK_WRITE_WINDOW_GCC,
          YUDI_GMU31_CLK_WRITE_GCC_GPLL0_BRANCH, 0x00e1257fu },
        { YUDI_GMU31_CLK_WRITE_WINDOW_GMU, YUDI_GMU31_CLK_WRITE_GMU_RCG_CMD,
          0x80000002u },
        { YUDI_GMU31_CLK_WRITE_WINDOW_GMU, YUDI_GMU31_CLK_WRITE_GMU_RCG_CFG,
          0x00100602u },
        { YUDI_GMU31_CLK_WRITE_WINDOW_GMU, YUDI_GMU31_CLK_WRITE_GMU_RCG_CMD,
          0x80000003u },
        { YUDI_GMU31_CLK_WRITE_WINDOW_GMU, YUDI_GMU31_CLK_WRITE_HUB_RCG_CMD,
          0x00000002u },
        { YUDI_GMU31_CLK_WRITE_WINDOW_GMU, YUDI_GMU31_CLK_WRITE_HUB_RCG_CFG,
          0x00100603u },
        { YUDI_GMU31_CLK_WRITE_WINDOW_GMU, YUDI_GMU31_CLK_WRITE_HUB_RCG_CMD,
          0x00000003u },
        { YUDI_GMU31_CLK_WRITE_WINDOW_GMU, YUDI_GMU31_CLK_WRITE_BRANCH_CX_GMU,
          0x00000001u },
        { YUDI_GMU31_CLK_WRITE_WINDOW_GMU, YUDI_GMU31_CLK_WRITE_BRANCH_CXO,
          0x00000001u },
        { YUDI_GMU31_CLK_WRITE_WINDOW_GMU, YUDI_GMU31_CLK_WRITE_BRANCH_HUB,
          0x00000001u },
        { YUDI_GMU31_CLK_WRITE_WINDOW_GMU, YUDI_GMU31_CLK_WRITE_BRANCH_AHB,
          0x80000001u },
        { YUDI_GMU31_CLK_WRITE_WINDOW_GMU, YUDI_GMU31_CLK_WRITE_GMU_RCG_CMD,
          0x00000000u },
        { YUDI_GMU31_CLK_WRITE_WINDOW_GMU, YUDI_GMU31_CLK_WRITE_HUB_RCG_CMD,
          0x00000000u },
    };
    Fake fake;
    YudiGmu31ClockWriteState state = fresh_state();
    YudiGmu31ClockWriteResult result;
    char block[YUDI_GMU31_CLK_WRITE_MIN_BYTES];
    size_t length = 0;
    int rc;

    fake_init(&fake);
    rc = run(&fake, &state, WINDOW_BASE, WINDOW_SIZE, GCC_BASE, GCC_SIZE,
             &result);
    if (rc != YUDI_GMU31_CLK_WRITE_OK)
        printf("DEBUG rc=%d outcome=%u stop_reason=%u stop_step=%u writes=%u "
               "s1=%u s2=%u s3=%u s4=%u s5=%u\n", rc, result.outcome,
               result.stop_reason, result.stop_step, result.writes,
               result.s1_state, result.s2_state, result.s3_state,
               result.s4_state, result.s5_state);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_OK);
    CHECK(result.outcome == YUDI_GMU31_CLK_WRITE_OUTCOME_DONE);
    CHECK(result.stop_reason == YUDI_GMU31_CLK_WRITE_STOP_NONE);
    CHECK(result.keep_cx == 0u);
    CHECK(check_offsets(&fake) == 0);

    /* The exact S1 -> S2 -> S3 -> S4 -> S5 write list, including the S5 clears
     * and never a CFG rewrite. */
    CHECK(fake.writes == sizeof(kExpected) / sizeof(kExpected[0]));
    CHECK(fake.writes == result.writes);
    for (unsigned i = 0; i < sizeof(kExpected) / sizeof(kExpected[0]); ++i) {
        CHECK(fake.write_window[i] == kExpected[i].window);
        CHECK(fake.write_offset[i] == kExpected[i].offset);
        CHECK(fake.write_value[i] == kExpected[i].value);
    }
    CHECK(fake.writes < MAX_WRITES);

    /* Branch order is the contracted 0x913c -> 0x9144 -> 0x9148 -> 0x911c. */
    CHECK(fake.write_offset[7] == 0x3113cu);
    CHECK(fake.write_offset[8] == 0x31144u);
    CHECK(fake.write_offset[9] == 0x31148u);
    CHECK(fake.write_offset[10] == 0x3111cu);

    CHECK(result.s1_state == YUDI_GMU31_CLK_WRITE_STEP_DONE);
    CHECK(result.gcc_branch_before == 0x00e0257fu);
    CHECK(result.gcc_branch_write == 0x00e1257fu);
    CHECK(result.gcc_branch_after == 0x00e1257fu);
    CHECK(result.gcc_branch_written == 1u);

    CHECK(result.s2_state == YUDI_GMU31_CLK_WRITE_STEP_DONE);
    CHECK(result.gmu_cmd_before == 0x80000000u);
    CHECK(result.gmu_cfg_before == 0x00000000u);
    CHECK(result.gmu_cfg_write == 0x00100602u);
    CHECK(result.gmu_cfg_after == 0x00100602u);
    CHECK(result.gmu_cmd_after == 0x00000002u);
    CHECK(result.gmu_root_polls == 1u);
    CHECK(result.gmu_update_polls == 1u);
    CHECK(result.gmu_writes == 3u);

    CHECK(result.s3_state == YUDI_GMU31_CLK_WRITE_STEP_DONE);
    CHECK(result.hub_cfg_write == 0x00100603u);
    CHECK(result.hub_cfg_after == 0x00100603u);
    CHECK(result.hub_cmd_after == 0x00000002u);
    CHECK(result.hub_writes == 3u);

    CHECK(result.s4_state == YUDI_GMU31_CLK_WRITE_STEP_DONE);
    CHECK(result.branch_before[0] == 0x00000000u);
    CHECK(result.branch_after[3] == 0x80000001u);
    CHECK(result.branch_polls[0] == 1u);
    CHECK(result.branch_polls[1] == 1u);
    CHECK(result.branch_polls[2] == 1u);
    /* The delay-only AHB channel is sampled once, so it never polls. */
    CHECK(result.branch_polls[3] == 0u);
    CHECK(result.branch_state[0] == YUDI_GMU31_CLK_WRITE_STEP_DONE);
    CHECK(result.branch_state[3] == YUDI_GMU31_CLK_WRITE_STEP_DONE);

    CHECK(result.s5_state == YUDI_GMU31_CLK_WRITE_STEP_DONE);
    CHECK(result.s5_gmu_cmd == 0x00000002u);
    CHECK(result.s5_hub_cmd == 0x00000002u);

    /* Two settles of 10 us, and no poll interval was needed. */
    CHECK(result.delays_us == 2u * YUDI_GMU31_CLK_WRITE_BRANCH_SETTLE_US);
    CHECK(fake.delay_total == result.delays_us);
    CHECK(fake.delays_count == 2u);
    CHECK(fake.reads == result.reads);
    CHECK(state.attempts == 1u);

    rc = yudi_gmu31_clock_write_format(&result, block, sizeof(block), &length);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_OK);
    CHECK(length == strlen(block));
    CHECK(block[length] == '\0');
    CHECK(length + 1u <= YUDI_GMU31_CLK_WRITE_MIN_BYTES);
    CHECK(strncmp(block,
                  "yudi-gmu31: clock-write: window=0x03d68000+0x00037000 "
                  "gcc=0x00100000+0x001f4200 ",
                  strlen("yudi-gmu31: clock-write: "
                         "window=0x03d68000+0x00037000 "
                         "gcc=0x00100000+0x001f4200 ")) == 0);
    CHECK(strstr(block, " done\n") != NULL);
    CHECK(strstr(block, "s1 gcc_62000=0x00e0257f write=0x00e1257f "
                        "readback=0x00e1257f state=done") != NULL);
    CHECK(strstr(block, "s2 gmu_rcg cmd=0x80000000 cfg=0x00000000 "
                        "cfg_after=0x00100602 cmd_after=0x00000002 "
                        "root_polls=1 update_polls=1 state=done") != NULL);
    CHECK(strstr(block, "s3 hub_rcg cmd=0x00000000 cfg=0x00000000 "
                        "cfg_after=0x00100603 cmd_after=0x00000002 "
                        "root_polls=1 update_polls=1 state=done") != NULL);
    /* Gate visibility on a successful run: the same nine inputs a failing run
     * would print, all read here. */
    CHECK(strstr(block, "gates gate_read_mask=0x0000007f "
                        "gcc_mode=0xe0000005 gcc_l=0x0000001f "
                        "gcc_alpha=0x00004000 gcc_user_ctl=0x02000000 "
                        "gcc_vote=0x00000001 div_942c=0x00000000 "
                        "div_9430=0x00000000 gx_gdscr=0x0022f001 "
                        "cx_hw_ctrl=0x80005ff4") != NULL);
    /* Every channel now carries its own before / write / after triple, including
     * the delay-only 0x911c one. */
    CHECK(strstr(block, "s4 branch_913c_before=0x00000000 write=0x00000001 "
                        "after=0x00000001 "
                        "branch_9144_before=0x00000000 write=0x00000001 "
                        "after=0x00000001 "
                        "branch_9148_before=0x00000000 write=0x00000001 "
                        "after=0x00000001 "
                        "branch_911c_before=0x80000000 write=0x80000001 "
                        "after=0x80000001 "
                        "states=1,1,1,1 polls=1,1,1,0 state=done") != NULL);
    CHECK(strstr(block, "s5 root_en_before gmu=0x00000002 hub=0x00000002") !=
          NULL);
    CHECK(strstr(block, "s5 root_en_after gmu=0x00000000 hub=0x00000000 "
                        "state=done") != NULL);
    /* The old ambiguous field name must be gone. */
    CHECK(strstr(block, "s5 root_en gmu=") == NULL);
    CHECK(strstr(block, "UNREAD") == NULL);
    CHECK(block[length - 1u] != '\n');

    /* Retained: no second pass, no extra callback. */
    rc = run(&fake, &state, WINDOW_BASE, WINDOW_SIZE, GCC_BASE, GCC_SIZE,
             &result);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_ERR_REPEAT);
    CHECK(fake.writes == sizeof(kExpected) / sizeof(kExpected[0]));
    return 0;
}

/* The S1 request is not held: stop at step 1 with no GMU write, no retry. */
static int test_s1_readback_stop(void)
{
    Fake fake;
    YudiGmu31ClockWriteState state = fresh_state();
    YudiGmu31ClockWriteResult result;
    char block[YUDI_GMU31_CLK_WRITE_MIN_BYTES];
    size_t length = 0;
    int rc;

    fake_init(&fake);
    fake.gcc_readback_ignored = 1u;
    rc = run(&fake, &state, WINDOW_BASE, WINDOW_SIZE, GCC_BASE, GCC_SIZE,
             &result);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_ERR_STOPPED);
    CHECK(result.outcome == YUDI_GMU31_CLK_WRITE_OUTCOME_STOPPED);
    CHECK(result.stop_reason == YUDI_GMU31_CLK_WRITE_STOP_S1_READBACK);
    CHECK(result.stop_step == 1u);
    CHECK(result.keep_cx == 0u);
    CHECK(result.s1_state == YUDI_GMU31_CLK_WRITE_STEP_STOPPED);
    CHECK(result.gcc_branch_after == 0x00e0257fu);
    CHECK(result.s2_state == YUDI_GMU31_CLK_WRITE_STEP_NONE);
    CHECK(result.s3_state == YUDI_GMU31_CLK_WRITE_STEP_NONE);
    CHECK(result.s4_state == YUDI_GMU31_CLK_WRITE_STEP_NONE);
    CHECK(result.s5_state == YUDI_GMU31_CLK_WRITE_STEP_NONE);
    /* Exactly one write, and it is the GCC branch word: nothing was retried and
     * no GMU register was touched. */
    CHECK(fake.writes == 1u);
    CHECK(fake.write_window[0] == YUDI_GMU31_CLK_WRITE_WINDOW_GCC);
    CHECK(fake.write_offset[0] == YUDI_GMU31_CLK_WRITE_GCC_GPLL0_BRANCH);
    CHECK(result.writes == 1u);

    rc = yudi_gmu31_clock_write_format(&result, block, sizeof(block), &length);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_OK);
    CHECK(strstr(block, "stopped step=1 reason=s1-readback keep_cx=0") != NULL);
    CHECK(strstr(block, "s1 gcc_62000=0x00e0257f write=0x00e1257f "
                        "readback=0x00e0257f state=stopped") != NULL);

    rc = run(&fake, &state, WINDOW_BASE, WINDOW_SIZE, GCC_BASE, GCC_SIZE,
             &result);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_ERR_REPEAT);
    CHECK(fake.writes == 1u);
    return 0;
}

/* ROOT_OFF never clears: the only allowed extra write is the clear-force tail on
 * the same CMD, CFG is not written, and nothing is retried. */
static int test_root_off_timeout(void)
{
    Fake fake;
    YudiGmu31ClockWriteState state = fresh_state();
    YudiGmu31ClockWriteResult result;
    char block[YUDI_GMU31_CLK_WRITE_MIN_BYTES];
    size_t length = 0;
    int rc;

    fake_init(&fake);
    fake.root_off_stuck_gmu = 1u;
    rc = run(&fake, &state, WINDOW_BASE, WINDOW_SIZE, GCC_BASE, GCC_SIZE,
             &result);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_ERR_STOPPED);
    CHECK(result.outcome == YUDI_GMU31_CLK_WRITE_OUTCOME_STOPPED);
    CHECK(result.stop_reason == YUDI_GMU31_CLK_WRITE_STOP_ROOT_OFF_TIMEOUT);
    CHECK(result.stop_step == 2u);
    CHECK(result.keep_cx == 0u);
    CHECK(result.s2_state == YUDI_GMU31_CLK_WRITE_STEP_STOPPED);
    CHECK(result.gmu_root_polls == YUDI_GMU31_CLK_WRITE_POLL_LIMIT);
    CHECK(result.gmu_update_polls == 0u);
    /* S1, ROOT_EN set, clear-force tail: three writes, and the tail clears only
     * bit1 of the word that was read. */
    CHECK(fake.writes == 3u);
    CHECK(fake.write_offset[1] == YUDI_GMU31_CLK_WRITE_GMU_RCG_CMD);
    CHECK(fake.write_value[1] == 0x80000002u);
    CHECK(fake.write_offset[2] == YUDI_GMU31_CLK_WRITE_GMU_RCG_CMD);
    CHECK(fake.write_value[2] == 0x80000000u);
    CHECK(result.gmu_cfg_write == 0u);
    CHECK(result.s3_state == YUDI_GMU31_CLK_WRITE_STEP_NONE);
    /* Poll budget: 500 reads with an interval only between failed polls. */
    CHECK(result.delays_us == YUDI_GMU31_CLK_WRITE_BRANCH_SETTLE_US +
                                   (YUDI_GMU31_CLK_WRITE_POLL_LIMIT - 1u) *
                                       YUDI_GMU31_CLK_WRITE_POLL_INTERVAL_US);

    rc = yudi_gmu31_clock_write_format(&result, block, sizeof(block), &length);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_OK);
    CHECK(strstr(block, "reason=root-off-timeout") != NULL);
    CHECK(strstr(block, "s2 gmu_rcg") != NULL);
    CHECK(strstr(block, "s3") == NULL);
    return 0;
}

/* UPDATE never clears: ROOT_EN is deliberately kept (no second write) and the
 * record asks the caller to keep the domain. */
static int test_update_timeout_keeps_root(void)
{
    Fake fake;
    YudiGmu31ClockWriteState state = fresh_state();
    YudiGmu31ClockWriteResult result;
    char block[YUDI_GMU31_CLK_WRITE_MIN_BYTES];
    size_t length = 0;
    int rc;

    fake_init(&fake);
    fake.update_stuck_gmu = 1u;
    rc = run(&fake, &state, WINDOW_BASE, WINDOW_SIZE, GCC_BASE, GCC_SIZE,
             &result);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_ERR_STOPPED);
    CHECK(result.stop_reason == YUDI_GMU31_CLK_WRITE_STOP_UPDATE_TIMEOUT);
    CHECK(result.stop_step == 2u);
    CHECK(result.keep_cx == 1u);
    CHECK(result.gmu_update_polls == YUDI_GMU31_CLK_WRITE_POLL_LIMIT);
    /* S1, ROOT_EN, CFG, UPDATE: four writes and no clear. */
    CHECK(fake.writes == 4u);
    CHECK(fake.write_value[3] == 0x80000003u);
    CHECK(result.s3_state == YUDI_GMU31_CLK_WRITE_STEP_NONE);
    rc = yudi_gmu31_clock_write_format(&result, block, sizeof(block), &length);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_OK);
    CHECK(strstr(block, "reason=update-timeout keep_cx=1") != NULL);
    return 0;
}

/* A CFG that does not stick is never rewritten. */
static int test_cfg_mismatch_no_rewrite(void)
{
    Fake fake;
    YudiGmu31ClockWriteState state = fresh_state();
    YudiGmu31ClockWriteResult result;
    char block[YUDI_GMU31_CLK_WRITE_MIN_BYTES];
    size_t length = 0;
    int rc;

    fake_init(&fake);
    fake.cfg_ignored = 1u;
    rc = run(&fake, &state, WINDOW_BASE, WINDOW_SIZE, GCC_BASE, GCC_SIZE,
             &result);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_ERR_STOPPED);
    CHECK(result.stop_reason == YUDI_GMU31_CLK_WRITE_STOP_CFG_MISMATCH);
    CHECK(result.stop_step == 2u);
    CHECK(result.keep_cx == 1u);
    CHECK(result.gmu_cfg_write == 0x00100602u);
    CHECK(result.gmu_cfg_after == 0x00000000u);
    CHECK(result.gmu_cmd_after == 0u);
    /* S1, ROOT_EN, CFG: three writes; no UPDATE and no second CFG write. */
    CHECK(fake.writes == 3u);
    CHECK(fake.write_offset[2] == YUDI_GMU31_CLK_WRITE_GMU_RCG_CFG);
    rc = yudi_gmu31_clock_write_format(&result, block, sizeof(block), &length);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_OK);
    CHECK(strstr(block, "reason=cfg-mismatch keep_cx=1") != NULL);
    CHECK(strstr(block, "cfg_after=0x00000000") != NULL);
    return 0;
}

/* A branch that never reports CLK_OFF low stops the remaining channels; the
 * channels already written are not rolled back. */
static int test_branch_timeout_stops(void)
{
    Fake fake;
    YudiGmu31ClockWriteState state = fresh_state();
    YudiGmu31ClockWriteResult result;
    char block[YUDI_GMU31_CLK_WRITE_MIN_BYTES];
    size_t length = 0;
    int rc;

    fake_init(&fake);
    fake.branch_stuck_mask = 1u << 1u; /* 0x9144 never clears CLK_OFF */
    rc = run(&fake, &state, WINDOW_BASE, WINDOW_SIZE, GCC_BASE, GCC_SIZE,
             &result);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_ERR_STOPPED);
    CHECK(result.stop_reason == YUDI_GMU31_CLK_WRITE_STOP_BRANCH_TIMEOUT);
    CHECK(result.stop_step == 4u);
    CHECK(result.keep_cx == 1u);
    CHECK(result.branch_state[0] == YUDI_GMU31_CLK_WRITE_STEP_DONE);
    CHECK(result.branch_state[1] == YUDI_GMU31_CLK_WRITE_STEP_STOPPED);
    CHECK(result.branch_state[2] == YUDI_GMU31_CLK_WRITE_STEP_NONE);
    CHECK(result.branch_polls[1] == YUDI_GMU31_CLK_WRITE_POLL_LIMIT);
    /* S1, the three GMU RCG writes, the three HUB RCG writes and the one
     * channel 1 write: nothing else happened after the timeout. */
    CHECK(fake.writes == 9u);
    CHECK(result.s5_state == YUDI_GMU31_CLK_WRITE_STEP_NONE);
    rc = yudi_gmu31_clock_write_format(&result, block, sizeof(block), &length);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_OK);
    CHECK(strstr(block, "reason=branch-timeout keep_cx=1") != NULL);
    CHECK(strstr(block, "states=1,3,0,0") != NULL);
    return 0;
}

/* EN=1 with CLK_OFF=1 is a third state: no store for that channel, but it is
 * judged by CLK_OFF, so it is never reported as a success. */
static int test_branch_en_without_off_is_not_success(void)
{
    Fake fake;
    YudiGmu31ClockWriteState state = fresh_state();
    YudiGmu31ClockWriteResult result;
    char block[YUDI_GMU31_CLK_WRITE_MIN_BYTES];
    size_t length = 0;
    int rc;

    fake_init(&fake);
    /* The A532DE72 baseline: EN=1 and CLK_OFF=1 on the three judged channels. */
    set_gmu(&fake, YUDI_GMU31_CLK_WRITE_BRANCH_CX_GMU, 0x80000001u);
    set_gmu(&fake, YUDI_GMU31_CLK_WRITE_BRANCH_CXO, 0x80000001u);
    set_gmu(&fake, YUDI_GMU31_CLK_WRITE_BRANCH_HUB, 0x80000001u);
    fake.branch_stuck_mask = 0x7u;
    rc = run(&fake, &state, WINDOW_BASE, WINDOW_SIZE, GCC_BASE, GCC_SIZE,
             &result);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_ERR_STOPPED);
    CHECK(result.stop_reason == YUDI_GMU31_CLK_WRITE_STOP_BRANCH_TIMEOUT);
    CHECK(result.branch_state[0] == YUDI_GMU31_CLK_WRITE_STEP_STOPPED);
    /* Zero branch writes: the only stores are S1, S2 and S3. */
    CHECK(fake.writes == 7u);
    CHECK(result.branch_polls[0] == YUDI_GMU31_CLK_WRITE_POLL_LIMIT);
    rc = yudi_gmu31_clock_write_format(&result, block, sizeof(block), &length);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_OK);
    /* An already-requested channel writes nothing (write=none) but still prints
     * both the value it read and the value it read after its CLK_OFF poll. */
    CHECK(strstr(block, "branch_913c_before=0x80000001 write=none "
                        "after=0x80000001") != NULL);
    CHECK(strstr(block, "states=3,0,0,0") != NULL);
    CHECK(strstr(block, " done") == NULL);
    return 0;
}

/* A failed read prints UNREAD for the value that was never read, never 0. */
static int test_read_failure_prints_unread(void)
{
    Fake fake;
    YudiGmu31ClockWriteState state;
    YudiGmu31ClockWriteResult result;
    char block[YUDI_GMU31_CLK_WRITE_MIN_BYTES];
    size_t length = 0;
    int rc;

    /* Reads before S1: gx(1), cx(2), mode(3), L(4), alpha(5), uctl(6), vote(7),
     * gmu cmd(8), hub cmd(9), 942c(10), 9430(11), the four G7 channel words
     * (12-15). Fail the S1 branch read (16). */
    state = fresh_state();
    fake_init(&fake);
    fake.fail_read_at = 16u;
    rc = run(&fake, &state, WINDOW_BASE, WINDOW_SIZE, GCC_BASE, GCC_SIZE,
             &result);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_ERR_READ);
    CHECK(result.outcome == YUDI_GMU31_CLK_WRITE_OUTCOME_READ_FAIL);
    CHECK(result.stop_step == 1u);
    CHECK(fake.writes == 0u);
    rc = yudi_gmu31_clock_write_format(&result, block, sizeof(block), &length);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_OK);
    CHECK(strstr(block, "read-fail step=1 keep_cx=0") != NULL);
    CHECK(strstr(block, "s1 gcc_62000=UNREAD write=none readback=UNREAD "
                        "state=stopped") != NULL);
    CHECK(strstr(block, "0x00000000") == NULL);

    /* A failed read after a write: the CFG readback is UNREAD, not zero, and
     * ROOT_EN is held so the record keeps the domain. */
    state = fresh_state();
    fake_init(&fake);
    /* Fail the CFG readback after the ROOT_EN write: reads gx..9430 (11), the
     * four G7 channel words (12-15), S1 branch (16) + readback (17), S2 cmd
     * (18), cfg (19), the unconditional root poll (20), then the CFG readback
     * is read 21. */
    fake.fail_read_at = 21u;
    rc = run(&fake, &state, WINDOW_BASE, WINDOW_SIZE, GCC_BASE, GCC_SIZE,
             &result);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_ERR_READ);
    CHECK(result.outcome == YUDI_GMU31_CLK_WRITE_OUTCOME_READ_FAIL);
    CHECK(result.stop_step == 2u);
    CHECK(result.keep_cx == 1u);
    rc = yudi_gmu31_clock_write_format(&result, block, sizeof(block), &length);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_OK);
    CHECK(strstr(block, "cfg_after=UNREAD") != NULL);
    CHECK(strstr(block, "read-fail step=2") != NULL);

    /* A gate read failure is reported as read-fail step=0 with no write. Read 3
     * is the first GCC gate word (mode). */
    state = fresh_state();
    fake_init(&fake);
    fake.fail_read_at = 3u;
    rc = run(&fake, &state, WINDOW_BASE, WINDOW_SIZE, GCC_BASE, GCC_SIZE,
             &result);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_ERR_READ);
    CHECK(result.stop_step == 0u);
    CHECK(result.stop_reason == YUDI_GMU31_CLK_WRITE_STOP_READ);
    CHECK(fake.writes == 0u);
    rc = yudi_gmu31_clock_write_format(&result, block, sizeof(block), &length);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_OK);
    CHECK(strstr(block, "read-fail step=0 keep_cx=0") != NULL);

    /* A read failure inside G7 keeps the channel words already sampled: the
     * record still carries the g7 line, and only the unread channels print
     * UNREAD. Read 13 is the second G7 channel (0x9144); channel 0 read 12. */
    state = fresh_state();
    fake_init(&fake);
    fake.fail_read_at = 13u;
    rc = run(&fake, &state, WINDOW_BASE, WINDOW_SIZE, GCC_BASE, GCC_SIZE,
             &result);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_ERR_READ);
    CHECK(result.outcome == YUDI_GMU31_CLK_WRITE_OUTCOME_READ_FAIL);
    CHECK(result.stop_step == 0u);
    CHECK(result.stop_reason == YUDI_GMU31_CLK_WRITE_STOP_READ);
    CHECK(result.keep_cx == 0u);
    CHECK(fake.writes == 0u);
    CHECK(result.branch_gate_mask == 0x1u);
    CHECK(result.branch_gate[0] == 0u);
    rc = yudi_gmu31_clock_write_format(&result, block, sizeof(block), &length);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_OK);
    CHECK(strstr(block, "read-fail step=0 keep_cx=0") != NULL);
    CHECK(strstr(block, "g7 branch_913c=0x00000000 branch_9144=UNREAD "
                        "branch_9148=UNREAD branch_911c=UNREAD") != NULL);

    /* An unreadable PWR_ON bit does not skip and does not stop by itself: the
     * gates then decide, and G6 uses the CX word that did read. */
    state = fresh_state();
    fake_init(&fake);
    fake.fail_read_at = 1u;
    rc = run(&fake, &state, WINDOW_BASE, WINDOW_SIZE, GCC_BASE, GCC_SIZE,
             &result);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_OK);
    CHECK(result.outcome == YUDI_GMU31_CLK_WRITE_OUTCOME_DONE);
    CHECK((result.read_mask & YUDI_GMU31_CLK_WRITE_READ_GX_GDSCR) == 0u);
    CHECK(result.gx_gdscr == 0u);
    rc = yudi_gmu31_clock_write_format(&result, block, sizeof(block), &length);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_OK);
    CHECK(strstr(block, " done") != NULL);
    return 0;
}

/* A refused write stops immediately and is never retried. */
static int test_write_refused(void)
{
    Fake fake;
    YudiGmu31ClockWriteState state = fresh_state();
    YudiGmu31ClockWriteResult result;
    int rc;

    fake_init(&fake);
    fake.fail_write_at = 1u;
    rc = run(&fake, &state, WINDOW_BASE, WINDOW_SIZE, GCC_BASE, GCC_SIZE,
             &result);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_ERR_WRITE);
    CHECK(result.outcome == YUDI_GMU31_CLK_WRITE_OUTCOME_STOPPED);
    CHECK(result.stop_reason == YUDI_GMU31_CLK_WRITE_STOP_WRITE);
    CHECK(result.stop_step == 1u);
    CHECK(result.writes == 0u);
    /* No ROOT_EN store happened, so the domain is not held by this run. */
    CHECK(result.keep_cx == 0u);
    CHECK(result.gcc_branch_written == 0u);
    CHECK(fake.writes == 1u);
    CHECK(fake.delays_count == 0u);
    rc = run(&fake, &state, WINDOW_BASE, WINDOW_SIZE, GCC_BASE, GCC_SIZE,
             &result);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_ERR_REPEAT);
    CHECK(fake.writes == 1u);
    return 0;
}

/* Already-satisfied registers are never rewritten: the ROOT_EN/CFG/UPDATE words
 * and the branch CLK_EN bits are compared by bit, not by whole word. */
static int test_already_satisfied_is_zero_write(void)
{
    Fake fake;
    YudiGmu31ClockWriteState state = fresh_state();
    YudiGmu31ClockWriteResult result;
    int rc;

    fake_init(&fake);
    /* GMU RCG already on its row with ROOT_EN held; HUB RCG likewise. */
    set_gmu(&fake, YUDI_GMU31_CLK_WRITE_GMU_RCG_CMD, 0x00000002u);
    set_gmu(&fake, YUDI_GMU31_CLK_WRITE_GMU_RCG_CFG, 0x00100602u);
    set_gmu(&fake, YUDI_GMU31_CLK_WRITE_HUB_RCG_CMD, 0x00000002u);
    set_gmu(&fake, YUDI_GMU31_CLK_WRITE_HUB_RCG_CFG, 0x00100603u);
    /* The three judged branches already request their clock and read CLK_OFF
     * low; the AHB channel already has bit0 with CLK_OFF clear. */
    set_gmu(&fake, YUDI_GMU31_CLK_WRITE_BRANCH_CX_GMU, 0x00000001u);
    set_gmu(&fake, YUDI_GMU31_CLK_WRITE_BRANCH_CXO, 0x00000001u);
    set_gmu(&fake, YUDI_GMU31_CLK_WRITE_BRANCH_HUB, 0x00000001u);
    set_gmu(&fake, YUDI_GMU31_CLK_WRITE_BRANCH_AHB, 0x00000001u);
    /* S1 still needs its bit16 request. */
    rc = run(&fake, &state, WINDOW_BASE, WINDOW_SIZE, GCC_BASE, GCC_SIZE,
             &result);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_OK);
    CHECK(result.outcome == YUDI_GMU31_CLK_WRITE_OUTCOME_DONE);
    /* Only S1's request, the two UPDATE requests and the two S5 clears. */
    CHECK(fake.writes == 5u);
    CHECK(fake.write_offset[0] == YUDI_GMU31_CLK_WRITE_GCC_GPLL0_BRANCH);
    CHECK(fake.write_offset[1] == YUDI_GMU31_CLK_WRITE_GMU_RCG_CMD);
    CHECK(fake.write_value[1] == 0x00000003u);
    CHECK(fake.write_offset[2] == YUDI_GMU31_CLK_WRITE_HUB_RCG_CMD);
    CHECK(fake.write_value[2] == 0x00000003u);
    CHECK(fake.write_offset[3] == YUDI_GMU31_CLK_WRITE_GMU_RCG_CMD);
    CHECK(fake.write_value[3] == 0x00000000u);
    CHECK(fake.write_offset[4] == YUDI_GMU31_CLK_WRITE_HUB_RCG_CMD);
    CHECK(fake.write_value[4] == 0x00000000u);
    CHECK(result.s2_state == YUDI_GMU31_CLK_WRITE_STEP_DONE);
    /* §3.3 step 2 polls ROOT_OFF unconditionally, even when ROOT_EN was already
     * held: one poll finding ROOT_OFF clear, and no ROOT_EN write. */
    CHECK(result.gmu_root_polls == 1u);
    CHECK(result.gmu_writes == 1u);
    CHECK(result.branch_state[0] == YUDI_GMU31_CLK_WRITE_STEP_ALREADY);
    CHECK(result.branch_state[3] == YUDI_GMU31_CLK_WRITE_STEP_ALREADY);
    CHECK(result.s5_state == YUDI_GMU31_CLK_WRITE_STEP_DONE);
    return 0;
}

/* G7 is a read-only gate: a channel baseline with CLK_DIS set refuses the whole
 * sequence before S1, so nothing is stored at all. The later channels stay
 * unread and print UNREAD rather than a fabricated zero. */
static int test_g7_clk_dis_is_zero_write(void)
{
    Fake fake;
    YudiGmu31ClockWriteState state = fresh_state();
    YudiGmu31ClockWriteResult result;
    char block[YUDI_GMU31_CLK_WRITE_MIN_BYTES];
    size_t length = 0;
    int rc;

    fake_init(&fake);
    /* Channel 1 (0x9144) reads CLK_DIS set; channel 0 is clean. */
    set_gmu(&fake, YUDI_GMU31_CLK_WRITE_BRANCH_CXO,
            0x00400000u | YUDI_GMU31_CLK_WRITE_CBCR_CLK_EN);
    rc = run(&fake, &state, WINDOW_BASE, WINDOW_SIZE, GCC_BASE, GCC_SIZE,
             &result);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_OK);
    CHECK(result.outcome == YUDI_GMU31_CLK_WRITE_OUTCOME_GATE_STOP);
    CHECK(result.gate == YUDI_GMU31_CLK_WRITE_GATE_G7_BRANCH_CLK_DIS);
    CHECK(result.stop_reason == YUDI_GMU31_CLK_WRITE_STOP_GATE);
    CHECK(result.stop_step == 0u);
    CHECK(result.writes == 0u);
    CHECK(fake.writes == 0u);
    CHECK(fake.delays_count == 0u);
    CHECK(result.delays_us == 0u);
    /* Channels 0 and 1 were sampled, 2 and 3 never were. */
    CHECK(result.branch_gate_mask == 0x3u);
    CHECK(result.branch_gate[1] == (0x00400000u | YUDI_GMU31_CLK_WRITE_CBCR_CLK_EN));
    CHECK((result.read_mask & YUDI_GMU31_CLK_WRITE_READ_BRANCH_GATE0) != 0u);
    CHECK((result.read_mask & YUDI_GMU31_CLK_WRITE_READ_BRANCH_GATE1) != 0u);
    CHECK((result.read_mask & YUDI_GMU31_CLK_WRITE_READ_BRANCH_GATE2) == 0u);
    CHECK((result.read_mask & YUDI_GMU31_CLK_WRITE_READ_BRANCH_GATE3) == 0u);
    /* No step ran, so no step line exists. */
    CHECK(result.s1_state == YUDI_GMU31_CLK_WRITE_STEP_NONE);
    CHECK(result.s2_state == YUDI_GMU31_CLK_WRITE_STEP_NONE);
    CHECK(result.s4_state == YUDI_GMU31_CLK_WRITE_STEP_NONE);

    rc = yudi_gmu31_clock_write_format(&result, block, sizeof(block), &length);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_OK);
    CHECK(strstr(block, "writes=0 delays_us=0 gate=g7-branch-clk-dis "
                        "stop writes=0") != NULL);
    CHECK(strstr(block, "g7 branch_913c=0x00000000 branch_9144=0x00400001 "
                        "branch_9148=UNREAD branch_911c=UNREAD") != NULL);
    CHECK(strstr(block, "s1 ") == NULL);
    return 0;
}

/* ROOT_EN held with ROOT_OFF still set: the poll is unconditional, so this
 * stops at §3.3 step 2 with no CFG write and without the clear-force tail (the
 * module did not set that bit). ROOT_EN stays held, so keep_cx is 1. */
static int test_root_held_but_not_halted_stops(void)
{
    Fake fake;
    YudiGmu31ClockWriteState state = fresh_state();
    YudiGmu31ClockWriteResult result;
    char block[YUDI_GMU31_CLK_WRITE_MIN_BYTES];
    size_t length = 0;
    int rc;

    fake_init(&fake);
    set_gmu(&fake, YUDI_GMU31_CLK_WRITE_GMU_RCG_CMD,
            YUDI_GMU31_CLK_WRITE_CMD_ROOT_EN);
    fake.root_off_stuck_gmu = 1u;
    rc = run(&fake, &state, WINDOW_BASE, WINDOW_SIZE, GCC_BASE, GCC_SIZE,
             &result);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_ERR_STOPPED);
    CHECK(result.outcome == YUDI_GMU31_CLK_WRITE_OUTCOME_STOPPED);
    CHECK(result.stop_reason == YUDI_GMU31_CLK_WRITE_STOP_ROOT_OFF_TIMEOUT);
    CHECK(result.stop_step == 2u);
    CHECK(result.keep_cx == 1u);
    CHECK(result.gmu_writes == 0u);
    CHECK(result.gmu_root_polls == YUDI_GMU31_CLK_WRITE_POLL_LIMIT);
    CHECK(result.gmu_cfg_write == 0u);
    /* Only S1 stored; the RCG CMD was never written and no tail was issued. */
    CHECK(fake.writes == 1u);
    CHECK(fake.write_offset[0] == YUDI_GMU31_CLK_WRITE_GCC_GPLL0_BRANCH);
    CHECK(result.s2_state == YUDI_GMU31_CLK_WRITE_STEP_STOPPED);
    CHECK(result.s3_state == YUDI_GMU31_CLK_WRITE_STEP_NONE);
    rc = yudi_gmu31_clock_write_format(&result, block, sizeof(block), &length);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_OK);
    CHECK(strstr(block, "stopped step=2 reason=root-off-timeout keep_cx=1") !=
          NULL);
    return 0;
}

/* Every stop that leaves ROOT_EN set and never reaches S5 must ask the caller to
 * keep the CX domain: the refused clear-force tail, the refused CFG/UPDATE
 * stores and the failed ROOT_OFF/CFG/UPDATE/CMD reads. The two stops that are
 * not keep_cx are S1's own refusal (no ROOT_EN store yet) and the ROOT_OFF
 * timeout whose tail succeeded (ROOT_EN was removed). */
static int test_keep_cx_when_root_en_held(void)
{
    /* Read indices, after the two already-on probes: 3-7 G1-G3, 8-11 G4/G5,
     * 12-15 G7, 16 S1 before, 17 S1 readback, 18 S2 cmd, 19 S2 cfg, 20 ROOT_OFF
     * poll, 21 CFG readback, 22 UPDATE poll, 23 CMD readback. Write indices:
     * 1 S1 request, 2 ROOT_EN, 3 CFG (or the clear-force tail), 4 UPDATE. */
    static const struct {
        unsigned fail_read_at;
        unsigned fail_write_at;
        unsigned root_off_stuck_gmu;
        uint32_t reason;
        const char *line;
    } kCases[] = {
        { 20u, 0u, 0u, YUDI_GMU31_CLK_WRITE_STOP_READ,
          "read-fail step=2 keep_cx=1" },
        { 0u, 3u, 1u, YUDI_GMU31_CLK_WRITE_STOP_WRITE,
          "stopped step=2 reason=write keep_cx=1" },
        { 0u, 3u, 0u, YUDI_GMU31_CLK_WRITE_STOP_WRITE,
          "stopped step=2 reason=write keep_cx=1" },
        { 21u, 0u, 0u, YUDI_GMU31_CLK_WRITE_STOP_READ,
          "read-fail step=2 keep_cx=1" },
        { 0u, 4u, 0u, YUDI_GMU31_CLK_WRITE_STOP_WRITE,
          "stopped step=2 reason=write keep_cx=1" },
        { 22u, 0u, 0u, YUDI_GMU31_CLK_WRITE_STOP_READ,
          "read-fail step=2 keep_cx=1" },
        { 23u, 0u, 0u, YUDI_GMU31_CLK_WRITE_STOP_READ,
          "read-fail step=2 keep_cx=1" },
    };

    for (unsigned i = 0; i < sizeof(kCases) / sizeof(kCases[0]); ++i) {
        Fake fake;
        YudiGmu31ClockWriteState state = fresh_state();
        YudiGmu31ClockWriteResult result;
        char block[YUDI_GMU31_CLK_WRITE_MIN_BYTES];
        size_t length = 0;
        int rc;

        fake_init(&fake);
        fake.fail_read_at = kCases[i].fail_read_at;
        fake.fail_write_at = kCases[i].fail_write_at;
        fake.root_off_stuck_gmu = kCases[i].root_off_stuck_gmu;
        rc = run(&fake, &state, WINDOW_BASE, WINDOW_SIZE, GCC_BASE, GCC_SIZE,
                 &result);
        if (result.stop_reason != kCases[i].reason || result.keep_cx != 1u)
            printf("DEBUG keep_cx case %u rc=%d reason=%u keep_cx=%u "
                   "step=%u\n", i, rc, result.stop_reason, result.keep_cx,
                   result.stop_step);
        CHECK(rc == (kCases[i].reason == YUDI_GMU31_CLK_WRITE_STOP_WRITE
                         ? YUDI_GMU31_CLK_WRITE_ERR_WRITE
                         : YUDI_GMU31_CLK_WRITE_ERR_READ));
        CHECK(result.outcome ==
              (kCases[i].reason == YUDI_GMU31_CLK_WRITE_STOP_WRITE
                   ? YUDI_GMU31_CLK_WRITE_OUTCOME_STOPPED
                   : YUDI_GMU31_CLK_WRITE_OUTCOME_READ_FAIL));
        CHECK(result.stop_reason == kCases[i].reason);
        CHECK(result.stop_step == 2u);
        CHECK(result.keep_cx == 1u);
        CHECK(result.s5_state == YUDI_GMU31_CLK_WRITE_STEP_NONE);
        CHECK(result.s3_state == YUDI_GMU31_CLK_WRITE_STEP_NONE);
        CHECK(check_offsets(&fake) == 0);
        rc = yudi_gmu31_clock_write_format(&result, block, sizeof(block),
                                          &length);
        CHECK(rc == YUDI_GMU31_CLK_WRITE_OK);
        CHECK(strstr(block, kCases[i].line) != NULL);

        /* Retained: the refused/failed path is never retried. */
        rc = run(&fake, &state, WINDOW_BASE, WINDOW_SIZE, GCC_BASE, GCC_SIZE,
                 &result);
        CHECK(rc == YUDI_GMU31_CLK_WRITE_ERR_REPEAT);
    }

    /* The ROOT_OFF timeout whose clear-force tail succeeded is the one step-2
     * stop without keep_cx (test_root_off_timeout asserts it in full). */
    {
        Fake fake;
        YudiGmu31ClockWriteState state = fresh_state();
        YudiGmu31ClockWriteResult result;

        fake_init(&fake);
        fake.root_off_stuck_gmu = 1u;
        CHECK(run(&fake, &state, WINDOW_BASE, WINDOW_SIZE, GCC_BASE, GCC_SIZE,
                  &result) == YUDI_GMU31_CLK_WRITE_ERR_STOPPED);
        CHECK(result.stop_reason == YUDI_GMU31_CLK_WRITE_STOP_ROOT_OFF_TIMEOUT);
        CHECK(result.keep_cx == 0u);
    }
    return 0;
}

/* S5's own post-clear readback and the "a judged channel read CLK_DIS back"
 * stop have their own names: neither is a refused store or a poll timeout. */
static int test_s5_readback_and_branch_clk_dis_after(void)
{
    Fake fake;
    YudiGmu31ClockWriteState state = fresh_state();
    YudiGmu31ClockWriteResult result;
    char block[YUDI_GMU31_CLK_WRITE_MIN_BYTES];
    size_t length = 0;
    int rc;

    /* The GMU CMD never drops ROOT_EN, so S5's clear does not read back. */
    fake_init(&fake);
    fake.root_en_stuck_gmu = 1u;
    rc = run(&fake, &state, WINDOW_BASE, WINDOW_SIZE, GCC_BASE, GCC_SIZE,
             &result);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_ERR_STOPPED);
    CHECK(result.outcome == YUDI_GMU31_CLK_WRITE_OUTCOME_STOPPED);
    CHECK(result.stop_reason == YUDI_GMU31_CLK_WRITE_STOP_S5_READBACK);
    CHECK(result.stop_step == 5u);
    CHECK(result.keep_cx == 1u);
    CHECK(result.s5_state == YUDI_GMU31_CLK_WRITE_STEP_STOPPED);
    CHECK(result.s5_gmu_cmd == YUDI_GMU31_CLK_WRITE_CMD_ROOT_EN);
    CHECK(result.s5_hub_cmd == YUDI_GMU31_CLK_WRITE_CMD_ROOT_EN);
    /* The full sequence ran: S1 + three RCG stores per RCG + four channels + the
     * two clear writes. */
    CHECK(fake.writes == 13u);
    CHECK(result.writes == 13u);
    rc = yudi_gmu31_clock_write_format(&result, block, sizeof(block), &length);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_OK);
    CHECK(strstr(block, "stopped step=5 reason=s5-readback keep_cx=1") != NULL);
    CHECK(strstr(block, "s5 root_en_before gmu=0x00000002 hub=0x00000002") !=
          NULL);
    /* The clear was issued but the GMU CMD kept ROOT_EN (stuck flag) while the
     * HUB cleared: the after line shows both values separately, which the old
     * single root_en line could not. */
    CHECK(strstr(block, "s5 root_en_after gmu=0x00000002 hub=0x00000000 "
                        "state=stopped") != NULL);
    CHECK(strstr(block, " done") == NULL);

    /* Judged channel 2 (0x9148) reads CLK_DIS back as set after its request. */
    state = fresh_state();
    fake_init(&fake);
    fake.branch_clk_dis_after_mask = 1u << 2u;
    rc = run(&fake, &state, WINDOW_BASE, WINDOW_SIZE, GCC_BASE, GCC_SIZE,
             &result);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_ERR_STOPPED);
    CHECK(result.outcome == YUDI_GMU31_CLK_WRITE_OUTCOME_STOPPED);
    CHECK(result.stop_reason ==
          YUDI_GMU31_CLK_WRITE_STOP_BRANCH_CLK_DIS_AFTER);
    CHECK(result.stop_step == 4u);
    CHECK(result.keep_cx == 1u);
    CHECK(result.branch_state[0] == YUDI_GMU31_CLK_WRITE_STEP_DONE);
    CHECK(result.branch_state[1] == YUDI_GMU31_CLK_WRITE_STEP_DONE);
    CHECK(result.branch_state[2] == YUDI_GMU31_CLK_WRITE_STEP_STOPPED);
    CHECK(result.branch_state[3] == YUDI_GMU31_CLK_WRITE_STEP_NONE);
    CHECK((result.branch_after[2] & YUDI_GMU31_CLK_WRITE_CBCR_CLK_DIS) != 0u);
    CHECK(result.branch_polls[2] == 1u);
    /* S1, the three GMU RCG stores, the three HUB RCG stores and three branch
     * requests; the delay-only AHB channel was never written. */
    CHECK(fake.writes == 10u);
    CHECK(fake.write_offset[9] == YUDI_GMU31_CLK_WRITE_BRANCH_HUB);
    rc = yudi_gmu31_clock_write_format(&result, block, sizeof(block), &length);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_OK);
    CHECK(strstr(block, "stopped step=4 reason=branch-clk-dis-after "
                        "keep_cx=1") != NULL);
    CHECK(strstr(block, "states=1,1,3,0") != NULL);
    CHECK(strstr(block, " done") == NULL);
    return 0;
}

/* An unreadable CX HW_CTRL is "not on", so G6 refuses with zero writes. */
static int test_cx_unreadable_is_g6_stop(void)
{
    Fake fake;
    YudiGmu31ClockWriteState state = fresh_state();
    YudiGmu31ClockWriteResult result;
    char block[YUDI_GMU31_CLK_WRITE_MIN_BYTES];
    size_t length = 0;
    int rc;

    fake_init(&fake);
    /* Read 2 is CX HW_CTRL; the PWR_ON bit cannot be established. */
    fake.fail_read_at = 2u;
    rc = run(&fake, &state, WINDOW_BASE, WINDOW_SIZE, GCC_BASE, GCC_SIZE,
             &result);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_OK);
    CHECK(result.outcome == YUDI_GMU31_CLK_WRITE_OUTCOME_GATE_STOP);
    CHECK(result.gate == YUDI_GMU31_CLK_WRITE_GATE_G6_CX_NOT_ON);
    CHECK(result.stop_reason == YUDI_GMU31_CLK_WRITE_STOP_GATE);
    CHECK(result.writes == 0u);
    CHECK(fake.writes == 0u);
    CHECK((result.read_mask & YUDI_GMU31_CLK_WRITE_READ_GX_GDSCR) != 0u);
    CHECK((result.read_mask & YUDI_GMU31_CLK_WRITE_READ_CX_HW_CTRL) == 0u);
    rc = yudi_gmu31_clock_write_format(&result, block, sizeof(block), &length);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_OK);
    CHECK(strstr(block, "gate=g6-cx-not-on stop writes=0") != NULL);
    return 0;
}

static int test_format_refuses_inconsistent(void)
{
    Fake fake;
    YudiGmu31ClockWriteState state = fresh_state();
    YudiGmu31ClockWriteResult result;
    char block[YUDI_GMU31_CLK_WRITE_MIN_BYTES];
    size_t length = 0;
    int rc;

    fake_init(&fake);
    rc = run(&fake, &state, WINDOW_BASE, WINDOW_SIZE, GCC_BASE, GCC_SIZE,
             &result);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_OK);
    rc = yudi_gmu31_clock_write_format(&result, block, sizeof(block), &length);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_OK);

    /* One byte short of the exact block: zeroed, fixed error. */
    memset(block, 0x5a, sizeof(block));
    CHECK(yudi_gmu31_clock_write_format(&result, block, length, NULL) ==
          YUDI_GMU31_CLK_WRITE_ERR_SPACE);
    for (size_t i = 0; i < length; ++i) CHECK(block[i] == 0);

    /* An outcome with no line shape is never formatted. */
    result.outcome = YUDI_GMU31_CLK_WRITE_OUTCOME_NONE;
    CHECK(yudi_gmu31_clock_write_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CLK_WRITE_ERR_INPUT);
    result.outcome = YUDI_GMU31_CLK_WRITE_OUTCOME_DONE;

    /* DONE cannot carry a stop or a keep. */
    result.stop_reason = YUDI_GMU31_CLK_WRITE_STOP_WRITE;
    CHECK(yudi_gmu31_clock_write_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CLK_WRITE_ERR_INPUT);
    result.stop_reason = YUDI_GMU31_CLK_WRITE_STOP_NONE;
    result.keep_cx = 1u;
    CHECK(yudi_gmu31_clock_write_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CLK_WRITE_ERR_INPUT);
    result.keep_cx = 0u;

    /* A version from another build is refused. */
    result.struct_version = 9u;
    CHECK(yudi_gmu31_clock_write_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CLK_WRITE_ERR_INPUT);
    result.struct_version = YUDI_GMU31_CLK_WRITE_VERSION;

    /* A gate stop that claims a store, a delay or no gate is refused. */
    memset(&result, 0, sizeof(result));
    result.struct_version = YUDI_GMU31_CLK_WRITE_VERSION;
    result.struct_size = (uint32_t)sizeof(result);
    result.window_base = WINDOW_BASE;
    result.window_size = WINDOW_SIZE;
    result.gcc_base = GCC_BASE;
    result.gcc_size = GCC_SIZE;
    result.outcome = YUDI_GMU31_CLK_WRITE_OUTCOME_GATE_STOP;
    result.stop_reason = YUDI_GMU31_CLK_WRITE_STOP_GATE;
    result.gate = YUDI_GMU31_CLK_WRITE_GATE_G6_CX_NOT_ON;
    CHECK(yudi_gmu31_clock_write_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CLK_WRITE_OK);
    result.writes = 1u;
    CHECK(yudi_gmu31_clock_write_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CLK_WRITE_ERR_INPUT);
    result.writes = 0u;
    result.delays_us = 1u;
    CHECK(yudi_gmu31_clock_write_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CLK_WRITE_ERR_INPUT);
    result.delays_us = 0u;
    result.gate = YUDI_GMU31_CLK_WRITE_GATE_NONE;
    CHECK(yudi_gmu31_clock_write_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CLK_WRITE_ERR_INPUT);
    result.gate = YUDI_GMU31_CLK_WRITE_GATE_G6_CX_NOT_ON;

    /* An already-on record without both PWR_ON bits is refused. */
    result.outcome = YUDI_GMU31_CLK_WRITE_OUTCOME_ALREADY_ON;
    result.stop_reason = YUDI_GMU31_CLK_WRITE_STOP_NONE;
    result.read_mask = YUDI_GMU31_CLK_WRITE_READ_GX_GDSCR |
                       YUDI_GMU31_CLK_WRITE_READ_CX_HW_CTRL;
    result.gx_gdscr = 0x80100000u;
    result.cx_hw_ctrl = 0x80000000u;
    CHECK(yudi_gmu31_clock_write_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CLK_WRITE_OK);
    result.cx_hw_ctrl = 0x00000000u;
    CHECK(yudi_gmu31_clock_write_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CLK_WRITE_ERR_INPUT);

    /* A window that is not the board pair cannot be printed as a run record. */
    result.outcome = YUDI_GMU31_CLK_WRITE_OUTCOME_DONE;
    result.read_mask = 0u;
    result.window_base = 0x03d70000u;
    CHECK(yudi_gmu31_clock_write_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CLK_WRITE_ERR_INPUT);

    /* A stopped record must name its step and reason. */
    result.window_base = WINDOW_BASE;
    result.outcome = YUDI_GMU31_CLK_WRITE_OUTCOME_STOPPED;
    result.stop_reason = YUDI_GMU31_CLK_WRITE_STOP_NONE;
    result.stop_step = 2u;
    CHECK(yudi_gmu31_clock_write_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CLK_WRITE_ERR_INPUT);
    result.stop_reason = YUDI_GMU31_CLK_WRITE_STOP_UPDATE_TIMEOUT;
    result.stop_step = 0u;
    CHECK(yudi_gmu31_clock_write_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CLK_WRITE_ERR_INPUT);
    result.stop_step = 2u;
    CHECK(yudi_gmu31_clock_write_format(&result, block, sizeof(block), &length) ==
          YUDI_GMU31_CLK_WRITE_OK);
    return 0;
}

static int test_contract_constants(void)
{
    CHECK(YUDI_GMU31_CLK_WRITE_WINDOW_BASE == 0x03d68000u);
    CHECK(YUDI_GMU31_CLK_WRITE_WINDOW_SIZE == 0x37000u);
    CHECK(YUDI_GMU31_CLK_WRITE_GCC_BASE == 0x00100000u);
    CHECK(YUDI_GMU31_CLK_WRITE_GCC_SIZE == 0x1f4200u);
    CHECK(YUDI_GMU31_CLK_WRITE_CFG_FIELD_MASK == 0x10371fu);
    CHECK(YUDI_GMU31_CLK_WRITE_GMU_ROW == 0x00100602u);
    CHECK(YUDI_GMU31_CLK_WRITE_HUB_ROW == 0x00100603u);
    CHECK(YUDI_GMU31_CLK_WRITE_GCC_DIV_BRANCH == 0x00010000u);
    CHECK(YUDI_GMU31_CLK_WRITE_GCC_MAIN_BRANCH == 0x00008000u);
    CHECK(YUDI_GMU31_CLK_WRITE_BRANCH_COUNT == 4u);
    CHECK(yudi_gmu31_clock_write_branch_offset(0) == 0x3113cu);
    CHECK(yudi_gmu31_clock_write_branch_offset(1) == 0x31144u);
    CHECK(yudi_gmu31_clock_write_branch_offset(2) == 0x31148u);
    CHECK(yudi_gmu31_clock_write_branch_offset(3) == 0x3111cu);
    CHECK(yudi_gmu31_clock_write_branch_offset(4) == 0u);
    CHECK(strcmp(yudi_gmu31_clock_write_branch_name(3), "branch_911c") == 0);
    CHECK(strcmp(yudi_gmu31_clock_write_gate_name(6), "g6-cx-not-on") == 0);
    CHECK(strcmp(yudi_gmu31_clock_write_step_name(2), "already") == 0);
    CHECK(strcmp(yudi_gmu31_clock_write_stop_name(8), "branch-timeout") == 0);
    CHECK(YUDI_GMU31_CLK_WRITE_STOP_S5_READBACK == 9u);
    CHECK(strcmp(yudi_gmu31_clock_write_stop_name(9), "s5-readback") == 0);
    CHECK(YUDI_GMU31_CLK_WRITE_STOP_BRANCH_CLK_DIS_AFTER == 10u);
    CHECK(strcmp(yudi_gmu31_clock_write_stop_name(10),
                 "branch-clk-dis-after") == 0);
    return 0;
}

/* S4's own store can be refused as well. That channel must print write=failed,
 * not write=none, so "this run stored nothing because the request bit was
 * already 1" and "this run's store was refused" cannot be read as one state. */
static int test_s4_write_refused_prints_failed(void)
{
    Fake fake;
    YudiGmu31ClockWriteState state = fresh_state();
    YudiGmu31ClockWriteResult result;
    char block[YUDI_GMU31_CLK_WRITE_MIN_BYTES];
    size_t length = 0;
    int rc;

    fake_init(&fake);
    /* Writes before S4: 1 S1, 2 GMU ROOT_EN, 3 GMU CFG, 4 GMU UPDATE,
     * 5 HUB ROOT_EN, 6 HUB CFG, 7 HUB UPDATE; 8 is branch_913c, refused. */
    fake.fail_write_at = 8u;
    rc = run(&fake, &state, WINDOW_BASE, WINDOW_SIZE, GCC_BASE, GCC_SIZE,
             &result);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_ERR_WRITE);
    CHECK(result.outcome == YUDI_GMU31_CLK_WRITE_OUTCOME_STOPPED);
    CHECK(result.stop_step == 4u);
    CHECK(result.stop_reason == YUDI_GMU31_CLK_WRITE_STOP_WRITE);
    CHECK(result.branch_write_refused == 1u);
    CHECK(result.branch_state[0] == YUDI_GMU31_CLK_WRITE_STEP_STOPPED);
    CHECK(result.branch_state[1] == YUDI_GMU31_CLK_WRITE_STEP_NONE);
    /* A refused store is not counted as a write. */
    CHECK(result.writes == 7u);
    CHECK(fake.writes == 8u);
    rc = yudi_gmu31_clock_write_format(&result, block, sizeof(block), &length);
    CHECK(rc == YUDI_GMU31_CLK_WRITE_OK);
    CHECK(strstr(block, "stopped step=4 reason=write keep_cx=1") != NULL);
    CHECK(strstr(block, "s4 branch_913c_before=0x00000000 write=failed "
                        "after=UNREAD branch_9144_before=UNREAD write=none "
                        "after=UNREAD") != NULL);
    CHECK(strstr(block, "states=3,0,0,0 polls=0,0,0,0 state=stopped") != NULL);
    return 0;
}

int main(void)
{
    if (test_mode_selector()) return 1;
    if (test_value_derivations()) return 1;
    if (test_window_and_input_refusals()) return 1;
    if (test_board_window_gate()) return 1;
    if (test_already_on_conjunction()) return 1;
    if (test_gates_stop_with_zero_writes()) return 1;
    if (test_full_sequence()) return 1;
    if (test_s1_readback_stop()) return 1;
    if (test_root_off_timeout()) return 1;
    if (test_update_timeout_keeps_root()) return 1;
    if (test_cfg_mismatch_no_rewrite()) return 1;
    if (test_branch_timeout_stops()) return 1;
    if (test_branch_en_without_off_is_not_success()) return 1;
    if (test_g7_clk_dis_is_zero_write()) return 1;
    if (test_root_held_but_not_halted_stops()) return 1;
    if (test_keep_cx_when_root_en_held()) return 1;
    if (test_s5_readback_and_branch_clk_dis_after()) return 1;
    if (test_cx_unreadable_is_g6_stop()) return 1;
    if (test_read_failure_prints_unread()) return 1;
    if (test_write_refused()) return 1;
    if (test_s4_write_refused_prints_failed()) return 1;
    if (test_already_satisfied_is_zero_write()) return 1;
    if (test_format_refuses_inconsistent()) return 1;
    if (test_contract_constants()) return 1;
    printf("PASS: 24 GMU31 clock-write core cases (S1-S5 order, G1-G8 zero-write, "
           "already-on conjunction, stop-without-retry, keep-cx, UNREAD)\n");
    return 0;
}
