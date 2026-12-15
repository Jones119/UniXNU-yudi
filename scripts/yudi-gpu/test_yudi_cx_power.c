// Host-side state machine tests for the gated yudi CX power experiment.
#include "yudi_cx_power.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    uint32_t regs[0x20000 / 4];
    uint32_t writes[128];
    uint32_t write_values[128];
    unsigned write_count;
    unsigned polls;
    unsigned power_on_after_polls;
    int complete_after_write;
    int command_complete;
} Fake;

static uint32_t fake_read(void *ctx, uint32_t offset)
{
    Fake *f = (Fake *)ctx;
    assert((offset & 3) == 0 && offset < sizeof(f->regs) * 4);
    if (offset == YUDI_CX_HW_CTRL_OFFSET && f->power_on_after_polls) {
        if (++f->polls >= f->power_on_after_polls)
            return f->regs[offset / 4] | YUDI_CX_PWR_ON;
        return f->regs[offset / 4] & ~YUDI_CX_PWR_ON;
    }
    if (f->command_complete && offset >= YUDI_RSC_TCS_OFFSET &&
        (offset - YUDI_RSC_TCS_OFFSET) % YUDI_RSC_TCS_STRIDE == YUDI_RSC_CMD_STATUS)
        return YUDI_RSC_CMD_STATUS_COMPLETE;
    return f->regs[offset / 4];
}

static void fake_write(void *ctx, uint32_t offset, uint32_t value)
{
    Fake *f = (Fake *)ctx;
    assert((offset & 3) == 0 && offset < sizeof(f->regs) * 4);
    assert(f->write_count < sizeof(f->writes) / sizeof(f->writes[0]));
    f->writes[f->write_count] = offset;
    f->write_values[f->write_count] = value;
    ++f->write_count;
    f->regs[offset / 4] = value;
    if (offset == YUDI_CX_GDSCR_OFFSET && !(value & YUDI_CX_SW_COLLAPSE))
        f->regs[YUDI_CX_HW_CTRL_OFFSET / 4] |= YUDI_CX_PWR_ON;
}

static void fake_delay(void *ctx, uint32_t us)
{
    (void)ctx;
    assert(us > 0);
}

static YudiMmio fake_mmio(Fake *f)
{
    YudiMmio io;
    memset(&io, 0, sizeof(io));
    io.read = fake_read;
    io.write = fake_write;
    io.udelay = fake_delay;
    io.ctx = f;
    return io;
}

static void test_cx_enable_and_collapse(void)
{
    Fake f;
    memset(&f, 0, sizeof(f));
    f.regs[YUDI_CX_GDSCR_OFFSET / 4] = 0x0022f001;
    f.regs[YUDI_CX_HW_CTRL_OFFSET / 4] = 0x00005ff4;
    YudiMmio io = fake_mmio(&f);
    uint32_t original = 0;

    assert(yudi_cx_gdsc_enable(&io, &original) == 0);
    assert(original == 0x0022f001);
    assert(f.write_count == 1);
    assert(f.writes[0] == YUDI_CX_GDSCR_OFFSET);
    assert(f.write_values[0] == 0x0022f000);
    assert(yudi_cx_gdsc_collapse(&io, original) == 0);
    assert(f.write_count == 2);
    assert(f.writes[1] == YUDI_CX_GDSCR_OFFSET);
    assert(f.write_values[1] == 0x0022f001);

    /* Hardware may update other GDSCR bits while powered. Restore must read
     * the current value and change only SW_COLLAPSE, not the stale snapshot. */
    f.regs[YUDI_CX_GDSCR_OFFSET / 4] = 0x0023f000;
    assert(yudi_cx_gdsc_collapse(&io, original) == 0);
    assert(f.write_count == 3);
    assert(f.write_values[2] == 0x0023f001);
}

static void test_cx_rejects_unknown_or_busy_state(void)
{
    Fake f;
    memset(&f, 0, sizeof(f));
    YudiMmio io = fake_mmio(&f);
    uint32_t original = 0xdeadbeef;

    f.regs[YUDI_CX_GDSCR_OFFSET / 4] = 0x0022f003; /* HW_CONTROL */
    assert(yudi_cx_gdsc_enable(&io, &original) == -2);
    assert(f.write_count == 0 && original == 0xdeadbeef);

    f.write_count = 0;
    f.regs[YUDI_CX_GDSCR_OFFSET / 4] = 0x0022f001;
    f.regs[YUDI_CX_HW_CTRL_OFFSET / 4] = YUDI_CX_PWR_ON; /* authoritative status */
    assert(yudi_cx_gdsc_enable(&io, &original) == -3);
    assert(f.write_count == 0);

    f.write_count = 0;
    f.regs[YUDI_CX_HW_CTRL_OFFSET / 4] = 0;
    f.regs[YUDI_CX_GDSCR_OFFSET / 4] = 0x0022f000; /* unexpected already-enabled SW */
    assert(yudi_cx_gdsc_enable(&io, &original) == -4);
    assert(f.write_count == 0);
}

static void test_cx_timeout_attempts_restore(void)
{
    Fake f;
    memset(&f, 0, sizeof(f));
    f.regs[YUDI_CX_GDSCR_OFFSET / 4] = 0x0022f001;
    f.regs[YUDI_CX_HW_CTRL_OFFSET / 4] = 0;
    f.power_on_after_polls = 0; /* fake_write would power on; undo it below */
    YudiMmio io = fake_mmio(&f);
    /* Use a read wrapper that never reports PWR_ON despite the GDSCR write. */
    f.regs[YUDI_CX_GDSCR_OFFSET / 4] = 0x0022f001;

    /* The normal fake powers on. For timeout, clear the status after every write
     * by using a dedicated flag. */
    f.complete_after_write = 0;
    f.command_complete = 0;
    f.regs[YUDI_CX_HW_CTRL_OFFSET / 4] = 0;
    /* fake_write sets PWR_ON; override the write callback via wrapper is not
     * necessary: set power_on_after_polls and let polls exceed the timeout. */
    f.power_on_after_polls = 2000;
    assert(yudi_cx_gdsc_enable(&io, &(uint32_t){0}) == -5);
    assert(f.write_count == 2);
    assert(f.writes[0] == YUDI_CX_GDSCR_OFFSET);
    assert(f.writes[1] == YUDI_CX_GDSCR_OFFSET);
    assert(f.write_values[1] == 0x0022f001);
}

static void test_rsc_success_sequence(void)
{
    Fake f;
    memset(&f, 0, sizeof(f));
    f.command_complete = 1;
    YudiMmio io = fake_mmio(&f);
    unsigned tcs = 99;

    assert(yudi_rsc_find_active_tcs(&io, &tcs) == 0 && tcs == 0);
    assert(yudi_rsc_send_single(&io, tcs, YUDI_CX_CMD_DB_ADDR,
                                YUDI_CX_HLVL_180) == 0);
    assert(f.regs[yudi_rsc_cmd_reg(tcs, 0, YUDI_RSC_CMD_MSGID) / 4] == YUDI_RSC_MSGID_WRITE_WAIT);
    assert(f.regs[yudi_rsc_cmd_reg(tcs, 0, YUDI_RSC_CMD_ADDR) / 4] == 0x30000);
    assert(f.regs[yudi_rsc_cmd_reg(tcs, 0, YUDI_RSC_CMD_DATA) / 4] == 6);
    assert(f.regs[yudi_rsc_cmd_reg(tcs, 0, YUDI_RSC_CMD_ENABLE) / 4] == 0);
    assert(f.regs[yudi_rsc_cmd_reg(tcs, 0, YUDI_RSC_WAIT_COMPLETE) / 4] == 0);
    assert(f.regs[yudi_rsc_tcs_reg(tcs, YUDI_RSC_CONTROL) / 4] == 0);
    assert(f.write_count >= 9);
    unsigned control_writes = 0;
    for (unsigned i = 0; i < f.write_count; ++i) {
        assert(f.writes[i] < YUDI_RSC_TCS_OFFSET + 3 * YUDI_RSC_TCS_STRIDE);
        if (f.writes[i] == yudi_rsc_tcs_reg(tcs, YUDI_RSC_CONTROL)) {
            assert(f.write_values[i] == (control_writes == 0 ?
                   YUDI_RSC_TCS_AMC_ENABLE :
                   (control_writes == 1 ?
                    YUDI_RSC_TCS_AMC_ENABLE | YUDI_RSC_TCS_TRIGGER : 0)));
            ++control_writes;
        }
    }
    assert(control_writes >= 2);
}

static void test_rsc_busy_and_invalid_tcs(void)
{
    Fake f;
    memset(&f, 0, sizeof(f));
    YudiMmio io = fake_mmio(&f);
    unsigned tcs = 99;

    f.regs[yudi_rsc_tcs_reg(0, YUDI_RSC_CONTROL) / 4] = YUDI_RSC_TCS_TRIGGER;
    assert(yudi_rsc_find_active_tcs(&io, &tcs) == 0 && tcs == 1);
    assert(f.write_count == 0);
    assert(yudi_rsc_send_single(&io, 3, 0x30000, 6) == -1);
    assert(yudi_rsc_send_single(&io, 0, 0, 6) == -3);
    assert(f.write_count == 0);

    f.regs[yudi_rsc_tcs_reg(0, YUDI_RSC_CONTROL) / 4] = 0;
    for (unsigned i = 0; i < YUDI_RSC_ACTIVE_TCS_COUNT; ++i)
        f.regs[yudi_rsc_tcs_reg(i, YUDI_RSC_CMD_ENABLE) / 4] = 1;
    assert(yudi_rsc_find_active_tcs(&io, &tcs) == -2);
    assert(f.write_count == 0);
}

static void test_cx_clk_dis_wait_exact_mask_and_enable_sequence(void)
{
    Fake f;
    memset(&f, 0, sizeof(f));
    f.regs[YUDI_CX_GDSCR_OFFSET / 4] = 0x0022f801;
    f.regs[YUDI_CX_HW_CTRL_OFFSET / 4] = 0x00005ff4;
    YudiMmio io = fake_mmio(&f);
    YudiCxClkDisWait wait_state;
    memset(&wait_state, 0, sizeof(wait_state));
    unsigned wait_now = 0;

    assert(yudi_cx_gdsc_clk_dis_wait(&io, &wait_now) == 0 && wait_now == 15);
    assert(yudi_cx_gdsc_set_clk_dis_wait(&io, 8, &wait_state) == 1);
    assert(wait_state.armed && wait_state.original == 0x0022f801);
    assert(f.write_count == 1);
    assert(f.writes[0] == YUDI_CX_GDSCR_OFFSET);
    assert(f.write_values[0] == 0x00228801); /* wait[15:12], retain bit11 and SW bit0 preserved */
    assert(yudi_cx_gdsc_clk_dis_wait(&io, &wait_now) == 0 && wait_now == 8);

    uint32_t original = 0;
    assert(yudi_cx_gdsc_enable(&io, &original) == 0);
    assert(f.write_count == 2 && f.write_values[1] == 0x00228800);
    assert(yudi_cx_gdsc_collapse(&io, original) == 0);
    assert(f.write_count == 3 && f.write_values[2] == 0x00228801);
    assert(yudi_cx_gdsc_restore_clk_dis_wait(&io, &wait_state) == 1);
    assert(f.write_count == 4 && f.write_values[3] == 0x0022f801);
    assert(!wait_state.armed);

    /* Restore after collapse uses the current register, so hardware updates
     * outside [15:12] survive and only the original wait nibble returns. */
    f.regs[YUDI_CX_GDSCR_OFFSET / 4] = 0x00238800;
    wait_state.armed = 1;
    wait_state.original = 0x0022f801;
    assert(yudi_cx_gdsc_collapse(&io, original) == 0);
    assert(yudi_cx_gdsc_restore_clk_dis_wait(&io, &wait_state) == 1);
    assert(f.write_values[f.write_count - 2] == 0x00238801);
    assert(f.write_values[f.write_count - 1] == 0x0023f801);
}

static void test_cx_clk_dis_wait_rejects_bad_input_and_disarms_on_restore(void)
{
    Fake f;
    memset(&f, 0, sizeof(f));
    f.regs[YUDI_CX_GDSCR_OFFSET / 4] = 0x0022f001;
    YudiMmio io = fake_mmio(&f);
    YudiCxClkDisWait state;
    memset(&state, 0, sizeof(state));
    unsigned wait_now = 99;

    assert(yudi_cx_gdsc_set_clk_dis_wait(&io, 16, &state) == -1);
    assert(!state.armed && f.write_count == 0);
    assert(yudi_cx_gdsc_set_clk_dis_wait(NULL, 8, &state) == -1);
    assert(yudi_cx_gdsc_set_clk_dis_wait(&io, 8, NULL) == -1);
    assert(yudi_cx_gdsc_clk_dis_wait(&io, NULL) == -1);
    assert(yudi_cx_gdsc_clk_dis_wait(NULL, &wait_now) == -1);
    assert(f.write_count == 0);

    state.armed = 0;
    assert(yudi_cx_gdsc_restore_clk_dis_wait(&io, &state) == 0);
    assert(f.write_count == 0);
    assert(yudi_cx_gdsc_set_clk_dis_wait(&io, 15, &state) == 0);
    assert(state.armed); /* already requested: remember state, no MMIO write */
    assert(f.write_count == 0);
    assert(yudi_cx_gdsc_restore_clk_dis_wait(&io, &state) == 0);
    assert(!state.armed && f.write_count == 0);

    assert(yudi_cx_gdsc_set_clk_dis_wait(&io, 8, &state) == 1);
    io.write = NULL;
    assert(yudi_cx_gdsc_restore_clk_dis_wait(&io, &state) == -1);
    assert(state.armed); /* failed cleanup must remain pending */
}

static void test_clock_stage_classification(void)
{
    const int exits[] = {18, 20, 25, 26, 28, 29, 30, 40};
    for (unsigned stage = 1; stage <= 40; ++stage) {
        int expected = YUDI_CLOCK_STAGE_COMMON_VOTE;
        for (size_t i = 0; i < sizeof(exits) / sizeof(exits[0]); ++i)
            if ((int)stage == exits[i]) expected = exits[i];
        if (stage == 27 || (stage > 30 && stage != 40))
            expected = YUDI_CLOCK_STAGE_INVALID;
        assert(yudi_clock_stage_classify(stage) == expected);
    }
    assert(yudi_clock_stage_classify(0) == YUDI_CLOCK_STAGE_INVALID);
    assert(yudi_clock_stage_classify(41) == YUDI_CLOCK_STAGE_INVALID);
    assert(yudi_clock_stage_classify(99) == YUDI_CLOCK_STAGE_INVALID);
}

int main(void)
{
    test_cx_enable_and_collapse();
    test_cx_rejects_unknown_or_busy_state();
    test_cx_timeout_attempts_restore();
    test_rsc_success_sequence();
    test_rsc_busy_and_invalid_tcs();
    test_cx_clk_dis_wait_exact_mask_and_enable_sequence();
    test_cx_clk_dis_wait_rejects_bad_input_and_disarms_on_restore();
    test_clock_stage_classification();
    puts("PASS: yudi CX GDSC/RSC state machine, CLK_DIS_WAIT RMW/restore, busy/timeout fallback");
    return 0;
}
