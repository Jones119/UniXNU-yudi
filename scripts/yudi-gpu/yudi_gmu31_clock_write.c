/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 stage31 clock-tree write candidate core. Freestanding: no libc, no
 * IOKit, no allocation, no global or static writable state. Every store goes
 * through the caller's write32 callback, only at the offsets named in the
 * header, and only after the same step read the register it modifies. */
#include "yudi_gmu31_clock_write.h"

typedef struct {
    char *buffer;
    size_t capacity;
    size_t length;
    unsigned overflow;
} BlockWriter;

typedef struct {
    const YudiGmu31ClockWriteOps *ops;
    YudiGmu31ClockWriteResult *out;
    int read_error;
    int write_error;
} Run;

static void zero_bytes(void *destination, size_t bytes)
{
    unsigned char *p = (unsigned char *)destination;

    for (size_t i = 0; i < bytes; ++i) p[i] = 0;
}

static int offset_fits(uint32_t size, uint32_t offset)
{
    if ((offset & 3u) != 0u) return 0;
    return (uint64_t)offset + 4u <= (uint64_t)size;
}

static int window_shape_ok(uint32_t base, uint32_t size)
{
    if (size == 0u || (base & 3u) != 0u || (size & 3u) != 0u) return 0;
    return (uint64_t)base + (uint64_t)size <= 0x100000000ull;
}

/* Every fixed offset must fit its own window before the first callback. */
static int offsets_fit(uint32_t window_size, uint32_t gcc_size)
{
    if (!offset_fits(window_size, YUDI_GMU31_CLK_WRITE_GX_GDSCR)) return 0;
    if (!offset_fits(window_size, YUDI_GMU31_CLK_WRITE_CX_HW_CTRL)) return 0;
    if (!offset_fits(window_size, YUDI_GMU31_CLK_WRITE_GMU_RCG_CMD)) return 0;
    if (!offset_fits(window_size, YUDI_GMU31_CLK_WRITE_GMU_RCG_CFG)) return 0;
    if (!offset_fits(window_size, YUDI_GMU31_CLK_WRITE_HUB_RCG_CMD)) return 0;
    if (!offset_fits(window_size, YUDI_GMU31_CLK_WRITE_HUB_RCG_CFG)) return 0;
    if (!offset_fits(window_size, YUDI_GMU31_CLK_WRITE_HUB_DIV_942C)) return 0;
    if (!offset_fits(window_size, YUDI_GMU31_CLK_WRITE_HUB_DIV_9430)) return 0;
    for (unsigned i = 0; i < YUDI_GMU31_CLK_WRITE_BRANCH_COUNT; ++i)
        if (!offset_fits(window_size,
                         yudi_gmu31_clock_write_branch_offset(i)))
            return 0;
    if (!offset_fits(gcc_size, YUDI_GMU31_CLK_WRITE_GCC_GPLL0_MODE)) return 0;
    if (!offset_fits(gcc_size, YUDI_GMU31_CLK_WRITE_GCC_GPLL0_L)) return 0;
    if (!offset_fits(gcc_size, YUDI_GMU31_CLK_WRITE_GCC_GPLL0_ALPHA)) return 0;
    if (!offset_fits(gcc_size, YUDI_GMU31_CLK_WRITE_GCC_GPLL0_USER_CTL)) return 0;
    if (!offset_fits(gcc_size, YUDI_GMU31_CLK_WRITE_GCC_GPLL0_BRANCH)) return 0;
    if (!offset_fits(gcc_size, YUDI_GMU31_CLK_WRITE_GCC_GPLL0_VOTE)) return 0;
    return 1;
}

static void stamp(YudiGmu31ClockWriteResult *out)
{
    out->struct_version = YUDI_GMU31_CLK_WRITE_VERSION;
    out->struct_size = (uint32_t)sizeof(*out);
}

uint32_t yudi_gmu31_clock_write_branch_offset(unsigned index)
{
    switch (index) {
    case 0u: return YUDI_GMU31_CLK_WRITE_BRANCH_CX_GMU;
    case 1u: return YUDI_GMU31_CLK_WRITE_BRANCH_CXO;
    case 2u: return YUDI_GMU31_CLK_WRITE_BRANCH_HUB;
    case 3u: return YUDI_GMU31_CLK_WRITE_BRANCH_AHB;
    default: return 0u;
    }
}

const char *yudi_gmu31_clock_write_branch_name(unsigned index)
{
    switch (index) {
    case 0u: return "branch_913c";
    case 1u: return "branch_9144";
    case 2u: return "branch_9148";
    case 3u: return "branch_911c";
    default: return "branch_invalid";
    }
}

const char *yudi_gmu31_clock_write_gate_name(uint32_t gate)
{
    switch (gate) {
    case YUDI_GMU31_CLK_WRITE_GATE_NONE: return "none";
    case YUDI_GMU31_CLK_WRITE_GATE_G1_PARENT_LOCK: return "g1-parent-lock";
    case YUDI_GMU31_CLK_WRITE_GATE_G2_PARENT_NOMINAL:
        return "g2-parent-nominal";
    case YUDI_GMU31_CLK_WRITE_GATE_G3_FSM_VOTE: return "g3-fsm-vote";
    case YUDI_GMU31_CLK_WRITE_GATE_G4_RCG_IDLE: return "g4-rcg-busy";
    case YUDI_GMU31_CLK_WRITE_GATE_G5_DIVIDER_BASELINE:
        return "g5-divider-baseline";
    case YUDI_GMU31_CLK_WRITE_GATE_G6_CX_NOT_ON: return "g6-cx-not-on";
    case YUDI_GMU31_CLK_WRITE_GATE_G7_BRANCH_CLK_DIS:
        return "g7-branch-clk-dis";
    case YUDI_GMU31_CLK_WRITE_GATE_G8_BASELINE_UNSAMPLED:
        return "g8-baseline-unsampled";
    default: return "gate-invalid";
    }
}

const char *yudi_gmu31_clock_write_stop_name(uint32_t reason)
{
    switch (reason) {
    case YUDI_GMU31_CLK_WRITE_STOP_NONE: return "none";
    case YUDI_GMU31_CLK_WRITE_STOP_GATE: return "gate";
    case YUDI_GMU31_CLK_WRITE_STOP_READ: return "read";
    case YUDI_GMU31_CLK_WRITE_STOP_WRITE: return "write";
    case YUDI_GMU31_CLK_WRITE_STOP_S1_READBACK: return "s1-readback";
    case YUDI_GMU31_CLK_WRITE_STOP_ROOT_OFF_TIMEOUT: return "root-off-timeout";
    case YUDI_GMU31_CLK_WRITE_STOP_UPDATE_TIMEOUT: return "update-timeout";
    case YUDI_GMU31_CLK_WRITE_STOP_CFG_MISMATCH: return "cfg-mismatch";
    case YUDI_GMU31_CLK_WRITE_STOP_BRANCH_TIMEOUT: return "branch-timeout";
    case YUDI_GMU31_CLK_WRITE_STOP_S5_READBACK: return "s5-readback";
    case YUDI_GMU31_CLK_WRITE_STOP_BRANCH_CLK_DIS_AFTER:
        return "branch-clk-dis-after";
    default: return "stop-invalid";
    }
}

const char *yudi_gmu31_clock_write_step_name(uint32_t state)
{
    switch (state) {
    case YUDI_GMU31_CLK_WRITE_STEP_NONE: return "none";
    case YUDI_GMU31_CLK_WRITE_STEP_DONE: return "done";
    case YUDI_GMU31_CLK_WRITE_STEP_ALREADY: return "already";
    case YUDI_GMU31_CLK_WRITE_STEP_STOPPED: return "stopped";
    default: return "step-invalid";
    }
}

int yudi_gmu31_clock_write_mode(int present, int value)
{
    if (!present) return YUDI_GMU31_CLK_WRITE_MODE_OFF;
    return value == 1 ? YUDI_GMU31_CLK_WRITE_MODE_WRITE
                      : YUDI_GMU31_CLK_WRITE_MODE_OFF;
}

int yudi_gmu31_clock_write_window_matches_board(uint32_t window_base,
                                                uint32_t window_size)
{
    return window_base == YUDI_GMU31_CLK_WRITE_WINDOW_BASE &&
                   window_size == YUDI_GMU31_CLK_WRITE_WINDOW_SIZE
               ? 1
               : 0;
}

int yudi_gmu31_clock_write_gcc_matches_board(uint32_t gcc_base,
                                             uint32_t gcc_size)
{
    return gcc_base == YUDI_GMU31_CLK_WRITE_GCC_BASE &&
                   gcc_size == YUDI_GMU31_CLK_WRITE_GCC_SIZE
               ? 1
               : 0;
}

int yudi_gmu31_clock_write_already_on(unsigned gx_gdscr_read,
                                      uint32_t gx_gdscr,
                                      unsigned cx_hw_ctrl_read,
                                      uint32_t cx_hw_ctrl)
{
    unsigned defined = 0;
    unsigned on = 0;

    /* A bit that is not defined on this board drops out of the conjunction; a
     * bit that did not read always counts as "not on". If no bit is defined the
     * skip never happens and the full sequence runs (fail-closed). */
#if YUDI_GMU31_CLK_WRITE_GX_GDSCR_DEFINED
    ++defined;
    if (gx_gdscr_read && (gx_gdscr & YUDI_GMU31_CLK_WRITE_PWR_ON) != 0u) ++on;
#endif
#if YUDI_GMU31_CLK_WRITE_CX_HW_CTRL_DEFINED
    ++defined;
    if (cx_hw_ctrl_read && (cx_hw_ctrl & YUDI_GMU31_CLK_WRITE_PWR_ON) != 0u)
        ++on;
#endif
    if (defined == 0u) return 0;
    return on == defined ? 1 : 0;
}

uint32_t yudi_gmu31_clock_write_gcc_branch_value(uint32_t before)
{
    /* bit16 only: bit15 (gcc_gpu_gpll0_clk_src) and every other bit stay exactly
     * as read. Both bits are BRANCH_HALT_DELAY requests without a ready bit. */
    return before | YUDI_GMU31_CLK_WRITE_GCC_DIV_BRANCH;
}

uint32_t yudi_gmu31_clock_write_cfg_value(uint32_t before, uint32_t row)
{
    return (before & ~(uint32_t)YUDI_GMU31_CLK_WRITE_CFG_FIELD_MASK) |
           (row & YUDI_GMU31_CLK_WRITE_CFG_FIELD_MASK);
}

uint32_t yudi_gmu31_clock_write_branch_value(uint32_t before)
{
    /* Only bit0 may be added; CLK_DIS(bit22) is cleared in the value so a
     * request can never force a channel off. */
    return (before & ~(uint32_t)YUDI_GMU31_CLK_WRITE_CBCR_CLK_DIS) |
           YUDI_GMU31_CLK_WRITE_CBCR_CLK_EN;
}

static int rd(Run *r, unsigned window, uint32_t offset, uint32_t *value)
{
    uint32_t ignored = 0;
    uint32_t *slot = value ? value : &ignored;
    int rc;

    ++r->out->reads;
    rc = r->ops->read32(r->ops->ctx, window, offset, slot);
    if (rc) r->read_error = rc;
    return rc ? -1 : 0;
}

static int wr(Run *r, unsigned window, uint32_t offset, uint32_t value)
{
    int rc;

    ++r->out->writes;
    rc = r->ops->write32(r->ops->ctx, window, offset, value);
    if (rc) {
        --r->out->writes;
        r->write_error = rc;
        return -1;
    }
    return 0;
}

static void wait_us(Run *r, uint32_t microseconds)
{
    r->ops->delay_us(r->ops->ctx, microseconds);
    r->out->delays_us += microseconds;
}

/* Stops the sequence at `step` with `reason`. Every stop is final for the boot:
 * the caller never retries, and no register is written a second time. */
static int stop_at(Run *r, uint32_t step, uint32_t reason)
{
    r->out->stop_step = step;
    r->out->stop_reason = reason;
    return reason == YUDI_GMU31_CLK_WRITE_STOP_WRITE
               ? YUDI_GMU31_CLK_WRITE_ERR_WRITE
               : YUDI_GMU31_CLK_WRITE_ERR_STOPPED;
}

static int read_stop(Run *r, uint32_t step)
{
    r->out->stop_step = step;
    r->out->stop_reason = YUDI_GMU31_CLK_WRITE_STOP_READ;
    return YUDI_GMU31_CLK_WRITE_ERR_READ;
}

/* Reads `offset` until the masked bits are clear, at most the clk_rcg2 budget of
 * 500 polls with a 1 us interval after every failed poll except the last.
 * Returns 1 settled, 0 timed out, -1 when a read failed. */
static int poll_clear(Run *r, unsigned window, uint32_t offset, uint32_t mask,
                      uint32_t *out_value, uint32_t *out_polls)
{
    for (uint32_t poll = 0; poll < YUDI_GMU31_CLK_WRITE_POLL_LIMIT; ++poll) {
        uint32_t value = 0;

        if (rd(r, window, offset, &value)) return -1;
        *out_value = value;
        if (out_polls) *out_polls = poll + 1u;
        if ((value & mask) == 0u) return 1;
        if (poll + 1u < YUDI_GMU31_CLK_WRITE_POLL_LIMIT)
            wait_us(r, YUDI_GMU31_CLK_WRITE_POLL_INTERVAL_US);
    }
    return 0;
}

/* Reads `offset` until CLK_OFF is clear or the NOC FSM reports on. Same bounded
 * budget. Returns 1 settled, 0 timed out, -1 when a read failed. */
static int poll_branch_on(Run *r, unsigned window, uint32_t offset,
                          uint32_t *out_value, uint32_t *out_polls)
{
    for (uint32_t poll = 0; poll < YUDI_GMU31_CLK_WRITE_POLL_LIMIT; ++poll) {
        uint32_t value = 0;

        if (rd(r, window, offset, &value)) return -1;
        if (out_value) *out_value = value;
        if (out_polls) *out_polls = poll + 1u;
        if ((value & YUDI_GMU31_CLK_WRITE_CBCR_CLK_OFF) == 0u) return 1;
        if ((value & YUDI_GMU31_CLK_WRITE_CBCR_NOC_MASK) ==
            YUDI_GMU31_CLK_WRITE_CBCR_NOC_ON)
            return 1;
        if (poll + 1u < YUDI_GMU31_CLK_WRITE_POLL_LIMIT)
            wait_us(r, YUDI_GMU31_CLK_WRITE_POLL_INTERVAL_US);
    }
    return 0;
}

/* Every gate G1-G8, all read-only, so a refusal here is a zero-write stop.
 * Returns 0 when every gate held, the gate id when one refused, and -1 when a
 * read failed. `cx_on` carries the already-on
 * probe's CX HW_CTRL value so G6 reads the register once per boot. */
static int evaluate_gates(Run *r, unsigned cx_read, uint32_t cx_hw_ctrl)
{
    uint32_t mode = 0, l = 0, alpha = 0, user_ctl = 0, vote = 0;
    uint32_t gmu_cmd = 0, hub_cmd = 0, div_942c = 0, div_9430 = 0;

    if (rd(r, YUDI_GMU31_CLK_WRITE_WINDOW_GCC,
           YUDI_GMU31_CLK_WRITE_GCC_GPLL0_MODE, &mode))
        return -1;
    r->out->gcc_mode = mode;
    r->out->gate_read_mask |= YUDI_GMU31_CLK_WRITE_GATE_READ_MODE;
    if ((mode & YUDI_GMU31_CLK_WRITE_GPLL0_LOCK) == 0u)
        return (int)YUDI_GMU31_CLK_WRITE_GATE_G1_PARENT_LOCK;

    /* G2 is the recorded nominal pair, not a frequency: A1's own gate required
     * L=31 and ALPHA=0x4000 and stage11 measured 600,001,336 Hz through the
     * debug counter, so "600 MHz" is a nominal value.
     *
     * NOT IMPLEMENTED, NOT COVERED: the gcc_gpll0_out_even (/2) post-divider is
     * not checked. No archived record in this repository names a field offset or
     * a bit meaning for it, so reading one would be a guessed address. G2
     * therefore covers only MODE.LOCK, L and ALPHA of gcc_gpll0; the /2 stage
     * after it is neither verified by this gate nor implied by it. S2/S3 setting
     * src_sel=6 (out_main_div) selects the divider output and says nothing about
     * whether its /2 is programmed, so it is not evidence for this field. */
    if (rd(r, YUDI_GMU31_CLK_WRITE_WINDOW_GCC,
           YUDI_GMU31_CLK_WRITE_GCC_GPLL0_L, &l))
        return -1;
    r->out->gcc_l = l;
    r->out->gate_read_mask |= YUDI_GMU31_CLK_WRITE_GATE_READ_L;
    if (rd(r, YUDI_GMU31_CLK_WRITE_WINDOW_GCC,
           YUDI_GMU31_CLK_WRITE_GCC_GPLL0_ALPHA, &alpha))
        return -1;
    r->out->gcc_alpha = alpha;
    r->out->gate_read_mask |= YUDI_GMU31_CLK_WRITE_GATE_READ_ALPHA;
    if ((l & YUDI_GMU31_CLK_WRITE_GPLL0_L_MASK) !=
            YUDI_GMU31_CLK_WRITE_GPLL0_L_EXPECTED ||
        (alpha & YUDI_GMU31_CLK_WRITE_GPLL0_ALPHA_MASK) !=
            YUDI_GMU31_CLK_WRITE_GPLL0_ALPHA_EXPECTED)
        return (int)YUDI_GMU31_CLK_WRITE_GATE_G2_PARENT_NOMINAL;

    if (rd(r, YUDI_GMU31_CLK_WRITE_WINDOW_GCC,
           YUDI_GMU31_CLK_WRITE_GCC_GPLL0_USER_CTL, &user_ctl))
        return -1;
    r->out->gcc_user_ctl = user_ctl;
    r->out->gate_read_mask |= YUDI_GMU31_CLK_WRITE_GATE_READ_USER_CTL;
    if (rd(r, YUDI_GMU31_CLK_WRITE_WINDOW_GCC,
           YUDI_GMU31_CLK_WRITE_GCC_GPLL0_VOTE, &vote))
        return -1;
    r->out->gcc_vote = vote;
    r->out->gate_read_mask |= YUDI_GMU31_CLK_WRITE_GATE_READ_VOTE;
    if ((user_ctl & YUDI_GMU31_CLK_WRITE_GPLL0_FSM_ENABLE) == 0u ||
        (vote & YUDI_GMU31_CLK_WRITE_GPLL0_VOTE_FSM) == 0u)
        return (int)YUDI_GMU31_CLK_WRITE_GATE_G3_FSM_VOTE;

    if (rd(r, YUDI_GMU31_CLK_WRITE_WINDOW_GMU, YUDI_GMU31_CLK_WRITE_GMU_RCG_CMD,
           &gmu_cmd))
        return -1;
    if (rd(r, YUDI_GMU31_CLK_WRITE_WINDOW_GMU, YUDI_GMU31_CLK_WRITE_HUB_RCG_CMD,
           &hub_cmd))
        return -1;
    if ((gmu_cmd & YUDI_GMU31_CLK_WRITE_CMD_UPDATE) != 0u ||
        (hub_cmd & YUDI_GMU31_CLK_WRITE_CMD_UPDATE) != 0u)
        return (int)YUDI_GMU31_CLK_WRITE_GATE_G4_RCG_IDLE;

    /* G5 is a baseline record only. stage12 measured a 150 MHz tap while 0x9430
     * stayed 0, so a zero is NOT read as "/1" and a nonzero value is NOT read as
     * "divided": a nonzero baseline simply means the recorded baseline changed,
     * which is not this candidate's starting point. The register is never
     * written. */
    if (rd(r, YUDI_GMU31_CLK_WRITE_WINDOW_GMU,
           YUDI_GMU31_CLK_WRITE_HUB_DIV_942C, &div_942c))
        return -1;
    r->out->div_942c = div_942c;
    r->out->gate_read_mask |= YUDI_GMU31_CLK_WRITE_GATE_READ_DIV_942C;
    if (rd(r, YUDI_GMU31_CLK_WRITE_WINDOW_GMU,
           YUDI_GMU31_CLK_WRITE_HUB_DIV_9430, &div_9430))
        return -1;
    r->out->div_9430 = div_9430;
    r->out->gate_read_mask |= YUDI_GMU31_CLK_WRITE_GATE_READ_DIV_9430;
    if (div_942c != 0u || div_9430 != 0u)
        return (int)YUDI_GMU31_CLK_WRITE_GATE_G5_DIVIDER_BASELINE;

    /* G6 is the permission to write at all. A failed already-on probe read is
     * "not on", never "on". */
    if (!cx_read || (cx_hw_ctrl & YUDI_GMU31_CLK_WRITE_PWR_ON) == 0u)
        return (int)YUDI_GMU31_CLK_WRITE_GATE_G6_CX_NOT_ON;

    /* G7 belongs to this read-only phase, not to S4: the four channel CBCRs are
     * sampled here so a CLK_DIS=1 baseline refuses the whole sequence with zero
     * writes instead of stopping after S1-S3 have stored. S4 re-reads the word
     * it is about to write (G8) and stops before that channel's store if the bit
     * changed in between; that re-check cannot make the sequence zero-write, so
     * this loop is what carries the guarantee. The first channel with CLK_DIS
     * set stops the phase and the rest stay UNREAD. */
    for (unsigned i = 0; i < YUDI_GMU31_CLK_WRITE_BRANCH_COUNT; ++i) {
        uint32_t offset = yudi_gmu31_clock_write_branch_offset(i);
        uint32_t value = 0;

        if (rd(r, YUDI_GMU31_CLK_WRITE_WINDOW_GMU, offset, &value)) return -1;
        r->out->branch_gate[i] = value;
        r->out->branch_gate_mask |= 1u << i;
        r->out->read_mask |= YUDI_GMU31_CLK_WRITE_READ_BRANCH_GATE0 << i;
        if ((value & YUDI_GMU31_CLK_WRITE_CBCR_CLK_DIS) != 0u) {
            r->out->gate = YUDI_GMU31_CLK_WRITE_GATE_G7_BRANCH_CLK_DIS;
            return (int)YUDI_GMU31_CLK_WRITE_GATE_G7_BRANCH_CLK_DIS;
        }
    }

    /* G8: every written register is read in its own step before its write, so
     * the baseline is sampled by construction. */
    return 0;
}

static int step_s1(Run *r)
{
    uint32_t before = 0, after = 0, value;

    if (rd(r, YUDI_GMU31_CLK_WRITE_WINDOW_GCC,
           YUDI_GMU31_CLK_WRITE_GCC_GPLL0_BRANCH, &before)) {
        r->out->s1_state = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
        return read_stop(r, 1u);
    }
    r->out->gcc_branch_before = before;
    r->out->read_mask |= YUDI_GMU31_CLK_WRITE_READ_GCC_BRANCH_BEFORE;

    if ((before & YUDI_GMU31_CLK_WRITE_GCC_DIV_BRANCH) != 0u) {
        /* The request is already there: no store, but the step is "already",
         * not "done", so the log never claims a write that did not happen. */
        r->out->s1_state = YUDI_GMU31_CLK_WRITE_STEP_ALREADY;
        r->out->gcc_branch_after = before;
        r->out->read_mask |= YUDI_GMU31_CLK_WRITE_READ_GCC_BRANCH_AFTER;
        return 0;
    }

    value = yudi_gmu31_clock_write_gcc_branch_value(before);
    if (wr(r, YUDI_GMU31_CLK_WRITE_WINDOW_GCC,
           YUDI_GMU31_CLK_WRITE_GCC_GPLL0_BRANCH, value)) {
        r->out->s1_state = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
        return stop_at(r, 1u, YUDI_GMU31_CLK_WRITE_STOP_WRITE);
    }
    r->out->gcc_branch_write = value;
    r->out->gcc_branch_written = 1u;
    /* BRANCH_HALT_DELAY settle: reference value, not calibrated on yudi. */
    wait_us(r, YUDI_GMU31_CLK_WRITE_BRANCH_SETTLE_US);

    if (rd(r, YUDI_GMU31_CLK_WRITE_WINDOW_GCC,
           YUDI_GMU31_CLK_WRITE_GCC_GPLL0_BRANCH, &after)) {
        r->out->s1_state = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
        return read_stop(r, 1u);
    }
    r->out->gcc_branch_after = after;
    r->out->read_mask |= YUDI_GMU31_CLK_WRITE_READ_GCC_BRANCH_AFTER;
    /* Expected readback is exactly before|bit16. A changed neighbour bit is not
     * explained by anything this repository proves, so it stops instead of being
     * ignored, and bit16 clear stops because the request was not held. */
    if (after != value) {
        r->out->s1_state = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
        return stop_at(r, 1u, YUDI_GMU31_CLK_WRITE_STOP_S1_READBACK);
    }
    r->out->s1_state = YUDI_GMU31_CLK_WRITE_STEP_DONE;
    return 0;
}

typedef struct {
    unsigned window;
    uint32_t cmd_offset;
    uint32_t cfg_offset;
    uint32_t row;
    uint32_t step;
    uint32_t read_cmd;
    uint32_t read_cfg;
    uint32_t read_cfg_after;
    uint32_t read_cmd_after;
    uint32_t *cmd_before;
    uint32_t *cfg_before;
    uint32_t *cfg_write;
    uint32_t *cfg_after;
    uint32_t *cmd_after;
    uint32_t *root_polls;
    uint32_t *update_polls;
    uint32_t *writes;
    uint32_t *state;
} RcgPlan;

/* S2/S3: ROOT_EN -> ROOT_OFF poll -> CFG -> UPDATE -> UPDATE poll. */
static int run_rcg(Run *r, const RcgPlan *plan)
{
    uint32_t cmd = 0, cfg = 0, value = 0, polls = 0;
    unsigned root_owner;
    int settled;

    if (rd(r, plan->window, plan->cmd_offset, &cmd)) {
        *plan->state = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
        return read_stop(r, plan->step);
    }
    *plan->cmd_before = cmd;
    r->out->read_mask |= plan->read_cmd;
    if (rd(r, plan->window, plan->cfg_offset, &cfg)) {
        *plan->state = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
        return read_stop(r, plan->step);
    }
    *plan->cfg_before = cfg;
    r->out->read_mask |= plan->read_cfg;

    /* 2. ROOT_EN. The force is requested when it is not already held, and the
     * ROOT_OFF poll below runs unconditionally: §3.3 step 2 is "poll until
     * ROOT_OFF reads 0", not "poll only after our own request". A baseline that
     * already holds ROOT_EN and also reads ROOT_OFF=1 is a forced-but-not-halted
     * divider, and writing CFG into it would be a store with no settle behind
     * it, so that state stops here with zero CFG writes. */
    root_owner = (cmd & YUDI_GMU31_CLK_WRITE_CMD_ROOT_EN) == 0u;
    if (root_owner) {
        if (wr(r, plan->window, plan->cmd_offset,
               cmd | YUDI_GMU31_CLK_WRITE_CMD_ROOT_EN)) {
            *plan->state = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
            return stop_at(r, plan->step, YUDI_GMU31_CLK_WRITE_STOP_WRITE);
        }
        ++(*plan->writes);
        cmd |= YUDI_GMU31_CLK_WRITE_CMD_ROOT_EN;
    }

    settled = poll_clear(r, plan->window, plan->cmd_offset,
                         YUDI_GMU31_CLK_WRITE_CMD_ROOT_OFF, &value, &polls);
    *plan->root_polls = polls;
    if (settled < 0) {
        /* ROOT_EN is held (either just requested or already set) and the force
         * is unread: the domain must be kept. */
        r->out->keep_cx = 1u;
        *plan->state = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
        return read_stop(r, plan->step);
    }
    if (settled == 0) {
        *plan->state = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
        if (!root_owner) {
            /* ROOT_EN was already held before this run: the clear-force tail
             * would write a register this module did not set, so it is not
             * issued. ROOT_EN stays held, hence keep_cx. */
            r->out->keep_cx = 1u;
            return stop_at(r, plan->step,
                           YUDI_GMU31_CLK_WRITE_STOP_ROOT_OFF_TIMEOUT);
        }
        /* The only write this design allows after a failure: the RCG protocol's
         * own clear-force tail on the same register, because this module set
         * ROOT_EN and must not leave it behind. CFG and the parent are
         * untouched, and the tail is not repeated. A refused tail leaves
         * ROOT_EN set, so the domain is kept. */
        if (wr(r, plan->window, plan->cmd_offset,
               value & ~(uint32_t)YUDI_GMU31_CLK_WRITE_CMD_ROOT_EN)) {
            r->out->keep_cx = 1u;
            return stop_at(r, plan->step, YUDI_GMU31_CLK_WRITE_STOP_WRITE);
        }
        ++(*plan->writes);
        return stop_at(r, plan->step,
                       YUDI_GMU31_CLK_WRITE_STOP_ROOT_OFF_TIMEOUT);
    }

    if ((cfg & YUDI_GMU31_CLK_WRITE_CFG_FIELD_MASK) !=
        (plan->row & YUDI_GMU31_CLK_WRITE_CFG_FIELD_MASK)) {
        value = yudi_gmu31_clock_write_cfg_value(cfg, plan->row);
        if (wr(r, plan->window, plan->cfg_offset, value)) {
            /* ROOT_EN was established above and S5 has not run: keep it. */
            r->out->keep_cx = 1u;
            *plan->state = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
            return stop_at(r, plan->step, YUDI_GMU31_CLK_WRITE_STOP_WRITE);
        }
        *plan->cfg_write = value;
        ++(*plan->writes);
    }

    value = 0;
    if (rd(r, plan->window, plan->cfg_offset, &value)) {
        r->out->keep_cx = 1u;
        *plan->state = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
        return read_stop(r, plan->step);
    }
    *plan->cfg_after = value;
    r->out->read_mask |= plan->read_cfg_after;
    if ((value & YUDI_GMU31_CLK_WRITE_CFG_FIELD_MASK) !=
        (plan->row & YUDI_GMU31_CLK_WRITE_CFG_FIELD_MASK)) {
        /* Never rewritten: a second write of the same CFG would be an
         * unverified write. ROOT_EN stays set and the domain is kept. */
        r->out->keep_cx = 1u;
        *plan->state = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
        return stop_at(r, plan->step, YUDI_GMU31_CLK_WRITE_STOP_CFG_MISMATCH);
    }

    if ((cmd & YUDI_GMU31_CLK_WRITE_CMD_UPDATE) == 0u) {
        if (wr(r, plan->window, plan->cmd_offset,
               cmd | YUDI_GMU31_CLK_WRITE_CMD_UPDATE)) {
            r->out->keep_cx = 1u;
            *plan->state = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
            return stop_at(r, plan->step, YUDI_GMU31_CLK_WRITE_STOP_WRITE);
        }
        ++(*plan->writes);
    }
    settled = poll_clear(r, plan->window, plan->cmd_offset,
                         YUDI_GMU31_CLK_WRITE_CMD_UPDATE, &value, &polls);
    *plan->update_polls = polls;
    if (settled < 0) {
        r->out->keep_cx = 1u;
        *plan->state = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
        return read_stop(r, plan->step);
    }
    if (settled == 0) {
        /* ROOT_EN is deliberately kept: clearing it after a stuck UPDATE is a
         * second unverified write. */
        r->out->keep_cx = 1u;
        *plan->state = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
        return stop_at(r, plan->step, YUDI_GMU31_CLK_WRITE_STOP_UPDATE_TIMEOUT);
    }

    if (rd(r, plan->window, plan->cmd_offset, &value)) {
        r->out->keep_cx = 1u;
        *plan->state = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
        return read_stop(r, plan->step);
    }
    *plan->cmd_after = value;
    r->out->read_mask |= plan->read_cmd_after;
    if ((value & YUDI_GMU31_CLK_WRITE_CMD_UPDATE) != 0u) {
        r->out->keep_cx = 1u;
        *plan->state = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
        return stop_at(r, plan->step, YUDI_GMU31_CLK_WRITE_STOP_UPDATE_TIMEOUT);
    }

    *plan->state = *plan->writes == 0u ? YUDI_GMU31_CLK_WRITE_STEP_ALREADY
                                      : YUDI_GMU31_CLK_WRITE_STEP_DONE;
    return 0;
}

static int step_s4(Run *r)
{
    for (unsigned i = 0; i < YUDI_GMU31_CLK_WRITE_BRANCH_COUNT; ++i) {
        uint32_t offset = yudi_gmu31_clock_write_branch_offset(i);
        uint32_t read_bit = YUDI_GMU31_CLK_WRITE_READ_BRANCH0 << i;
        uint32_t before = 0, value, after = 0, polls = 0;
        int settled;

        if (rd(r, YUDI_GMU31_CLK_WRITE_WINDOW_GMU, offset, &before)) {
            /* S2/S3 already hold ROOT_EN, so a stopped S4 keeps the domain. */
            r->out->keep_cx = 1u;
            r->out->branch_state[i] = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
            r->out->s4_state = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
            return read_stop(r, 4u);
        }
        r->out->branch_before[i] = before;
        r->out->read_mask |= read_bit;

        /* G8 re-check of G7: the gate phase already refused a CLK_DIS baseline
         * before any store. If the bit is set here, the channel changed between
         * the gate phase and this sample, so this channel's store is not issued
         * and the sequence stops naming G7. This is the late-detected case, not
         * the zero-write guarantee: that one is the gate phase. */
        if ((before & YUDI_GMU31_CLK_WRITE_CBCR_CLK_DIS) != 0u) {
            r->out->keep_cx = 1u;
            r->out->gate = YUDI_GMU31_CLK_WRITE_GATE_G7_BRANCH_CLK_DIS;
            r->out->branch_state[i] = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
            r->out->s4_state = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
            return stop_at(r, 4u, YUDI_GMU31_CLK_WRITE_STOP_GATE);
        }

        if ((before & YUDI_GMU31_CLK_WRITE_CBCR_CLK_EN) != 0u) {
            /* CLK_EN already 1: no store. CLK_OFF is still sampled and recorded,
             * because EN=1 with CLK_OFF=1 is a third state. */
            r->out->branch_state[i] = YUDI_GMU31_CLK_WRITE_STEP_ALREADY;
            settled = 1;
            after = before;
            if (i + 1u < YUDI_GMU31_CLK_WRITE_BRANCH_COUNT) {
                settled = poll_branch_on(r, YUDI_GMU31_CLK_WRITE_WINDOW_GMU,
                                         offset, &after, &polls);
            }
        } else {
            value = yudi_gmu31_clock_write_branch_value(before);
            if (wr(r, YUDI_GMU31_CLK_WRITE_WINDOW_GMU, offset, value)) {
                r->out->keep_cx = 1u;
                r->out->branch_write_refused |= 1u << i;
                r->out->branch_state[i] = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
                r->out->s4_state = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
                return stop_at(r, 4u, YUDI_GMU31_CLK_WRITE_STOP_WRITE);
            }
            r->out->branch_write[i] = value;
            r->out->branch_state[i] = YUDI_GMU31_CLK_WRITE_STEP_DONE;
            if (i + 1u == YUDI_GMU31_CLK_WRITE_BRANCH_COUNT) {
                /* 0x911c is BRANCH_HALT_DELAY: 10 us, one sample, no judgement.
                 * EN=1 is "no new request needed", never "the clock runs". */
                wait_us(r, YUDI_GMU31_CLK_WRITE_BRANCH_SETTLE_US);
                settled = 1;
                if (rd(r, YUDI_GMU31_CLK_WRITE_WINDOW_GMU, offset, &after)) {
                    r->out->keep_cx = 1u;
                    r->out->branch_state[i] =
                        YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
                    r->out->s4_state = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
                    return read_stop(r, 4u);
                }
            } else {
                settled = poll_branch_on(r, YUDI_GMU31_CLK_WRITE_WINDOW_GMU,
                                         offset, &after, &polls);
            }
        }

        if (settled < 0) {
            r->out->keep_cx = 1u;
            r->out->branch_state[i] = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
            r->out->s4_state = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
            return read_stop(r, 4u);
        }
        r->out->branch_after[i] = after;
        r->out->read_mask |= YUDI_GMU31_CLK_WRITE_READ_BRANCH_AFTER0 << i;
        r->out->branch_polls[i] = polls;
        if (settled == 0) {
            /* Stop the remaining channels; the channels already written are not
             * rolled back (a rollback is another write). */
            r->out->keep_cx = 1u;
            r->out->branch_state[i] = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
            r->out->s4_state = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
            return stop_at(r, 4u, YUDI_GMU31_CLK_WRITE_STOP_BRANCH_TIMEOUT);
        }
        /* The delay-only channel's CLK_OFF is recorded, never judged. A judged
         * channel that reads CLK_DIS back as set did turn off, which is neither
         * a poll timeout nor a refused store, so it has its own reason. */
        if (i + 1u < YUDI_GMU31_CLK_WRITE_BRANCH_COUNT &&
            (after & YUDI_GMU31_CLK_WRITE_CBCR_CLK_DIS) != 0u) {
            r->out->keep_cx = 1u;
            r->out->branch_state[i] = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
            r->out->s4_state = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
            return stop_at(r, 4u,
                           YUDI_GMU31_CLK_WRITE_STOP_BRANCH_CLK_DIS_AFTER);
        }
    }
    r->out->s4_state = YUDI_GMU31_CLK_WRITE_STEP_DONE;
    return 0;
}

static int step_s5(Run *r)
{
    uint32_t gmu_cmd = 0, hub_cmd = 0, gmu_after = 0, hub_after = 0;
    unsigned wrote = 0;

    if (rd(r, YUDI_GMU31_CLK_WRITE_WINDOW_GMU, YUDI_GMU31_CLK_WRITE_GMU_RCG_CMD,
           &gmu_cmd)) {
        /* ROOT_EN may still be held and the force is unread: keep the domain. */
        r->out->keep_cx = 1u;
        r->out->s5_state = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
        return read_stop(r, 5u);
    }
    r->out->s5_gmu_cmd = gmu_cmd;
    r->out->read_mask |= YUDI_GMU31_CLK_WRITE_READ_S5_GMU_CMD;
    if (rd(r, YUDI_GMU31_CLK_WRITE_WINDOW_GMU, YUDI_GMU31_CLK_WRITE_HUB_RCG_CMD,
           &hub_cmd)) {
        r->out->keep_cx = 1u;
        r->out->s5_state = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
        return read_stop(r, 5u);
    }
    r->out->s5_hub_cmd = hub_cmd;
    r->out->read_mask |= YUDI_GMU31_CLK_WRITE_READ_S5_HUB_CMD;

    if ((gmu_cmd & YUDI_GMU31_CLK_WRITE_CMD_ROOT_EN) != 0u) {
        if (wr(r, YUDI_GMU31_CLK_WRITE_WINDOW_GMU,
               YUDI_GMU31_CLK_WRITE_GMU_RCG_CMD,
               gmu_cmd & ~(uint32_t)YUDI_GMU31_CLK_WRITE_CMD_ROOT_EN)) {
            r->out->keep_cx = 1u;
            r->out->s5_state = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
            return stop_at(r, 5u, YUDI_GMU31_CLK_WRITE_STOP_WRITE);
        }
        ++wrote;
    }
    if ((hub_cmd & YUDI_GMU31_CLK_WRITE_CMD_ROOT_EN) != 0u) {
        if (wr(r, YUDI_GMU31_CLK_WRITE_WINDOW_GMU,
               YUDI_GMU31_CLK_WRITE_HUB_RCG_CMD,
               hub_cmd & ~(uint32_t)YUDI_GMU31_CLK_WRITE_CMD_ROOT_EN)) {
            r->out->keep_cx = 1u;
            r->out->s5_state = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
            return stop_at(r, 5u, YUDI_GMU31_CLK_WRITE_STOP_WRITE);
        }
        ++wrote;
    }

    if (rd(r, YUDI_GMU31_CLK_WRITE_WINDOW_GMU, YUDI_GMU31_CLK_WRITE_GMU_RCG_CMD,
           &gmu_after)) {
        r->out->keep_cx = 1u;
        r->out->s5_state = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
        return read_stop(r, 5u);
    }
    if (rd(r, YUDI_GMU31_CLK_WRITE_WINDOW_GMU, YUDI_GMU31_CLK_WRITE_HUB_RCG_CMD,
           &hub_after)) {
        r->out->keep_cx = 1u;
        r->out->s5_state = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
        return read_stop(r, 5u);
    }
    /* Expected readback: ROOT_EN=0 and UPDATE=0. ROOT_OFF is deliberately not a
     * predicate here: its behaviour after a clear was never sampled on yudi. */
    r->out->s5_gmu_after = gmu_after;
    r->out->read_mask |= YUDI_GMU31_CLK_WRITE_READ_S5_GMU_AFTER;
    r->out->s5_hub_after = hub_after;
    r->out->read_mask |= YUDI_GMU31_CLK_WRITE_READ_S5_HUB_AFTER;
    if ((gmu_after & (YUDI_GMU31_CLK_WRITE_CMD_ROOT_EN |
                      YUDI_GMU31_CLK_WRITE_CMD_UPDATE)) != 0u ||
        (hub_after & (YUDI_GMU31_CLK_WRITE_CMD_ROOT_EN |
                      YUDI_GMU31_CLK_WRITE_CMD_UPDATE)) != 0u) {
        /* No store was refused and nothing timed out: the clear did not read
         * back, so the reason names the readback, not the write. */
        r->out->keep_cx = 1u;
        r->out->s5_state = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;
        return stop_at(r, 5u, YUDI_GMU31_CLK_WRITE_STOP_S5_READBACK);
    }

    r->out->s5_state = wrote == 0u ? YUDI_GMU31_CLK_WRITE_STEP_ALREADY
                                  : YUDI_GMU31_CLK_WRITE_STEP_DONE;
    return 0;
}

int yudi_gmu31_clock_write_once(uint32_t window_base, uint32_t window_size,
                                uint32_t gcc_base, uint32_t gcc_size,
                                YudiGmu31ClockWriteState *state,
                                const YudiGmu31ClockWriteOps *ops,
                                YudiGmu31ClockWriteResult *out)
{
    Run run;
    uint32_t gx = 0, cx = 0;
    unsigned gx_read, cx_read;
    int gate, rc;

    if (!out) return YUDI_GMU31_CLK_WRITE_ERR_INPUT;
    zero_bytes(out, sizeof(*out));
    if (!state || !ops || !ops->read32 || !ops->write32 || !ops->delay_us)
        return YUDI_GMU31_CLK_WRITE_ERR_INPUT;
    if (state->struct_version != YUDI_GMU31_CLK_WRITE_VERSION ||
        state->struct_size != (uint32_t)sizeof(*state))
        return YUDI_GMU31_CLK_WRITE_ERR_INPUT;
    if (state->attempts != 0u) return YUDI_GMU31_CLK_WRITE_ERR_REPEAT;
    if (!window_shape_ok(window_base, window_size) ||
        !window_shape_ok(gcc_base, gcc_size) ||
        !offsets_fit(window_size, gcc_size))
        return YUDI_GMU31_CLK_WRITE_ERR_WINDOW;

    out->window_base = window_base;
    out->window_size = window_size;
    out->gcc_base = gcc_base;
    out->gcc_size = gcc_size;
    /* Consumed from here on: every decision, including a refusal, is retained
     * for the rest of the boot. */
    state->attempts = 1u;

    if (!yudi_gmu31_clock_write_window_matches_board(window_base, window_size) ||
        !yudi_gmu31_clock_write_gcc_matches_board(gcc_base, gcc_size)) {
        out->outcome = YUDI_GMU31_CLK_WRITE_OUTCOME_WINDOW_REJECTED;
        stamp(out);
        return YUDI_GMU31_CLK_WRITE_OK;
    }

    run.ops = ops;
    run.out = out;
    run.read_error = 0;
    run.write_error = 0;

    /* already-on probe: two reads, before any gate, so the skip decision never
     * needs a write and a failed read simply means "do not skip". */
    gx_read = rd(&run, YUDI_GMU31_CLK_WRITE_WINDOW_GMU,
                 YUDI_GMU31_CLK_WRITE_GX_GDSCR, &gx) == 0
                  ? 1u
                  : 0u;
    if (gx_read) {
        out->gx_gdscr = gx;
        out->read_mask |= YUDI_GMU31_CLK_WRITE_READ_GX_GDSCR;
    }
    cx_read = rd(&run, YUDI_GMU31_CLK_WRITE_WINDOW_GMU,
                 YUDI_GMU31_CLK_WRITE_CX_HW_CTRL, &cx) == 0
                  ? 1u
                  : 0u;
    if (cx_read) {
        out->cx_hw_ctrl = cx;
        out->read_mask |= YUDI_GMU31_CLK_WRITE_READ_CX_HW_CTRL;
    }
    if (yudi_gmu31_clock_write_already_on(gx_read, gx, cx_read, cx)) {
        out->outcome = YUDI_GMU31_CLK_WRITE_OUTCOME_ALREADY_ON;
        stamp(out);
        return YUDI_GMU31_CLK_WRITE_OK;
    }

    gate = evaluate_gates(&run, cx_read, cx);
    if (gate < 0) {
        out->outcome = YUDI_GMU31_CLK_WRITE_OUTCOME_READ_FAIL;
        out->stop_reason = YUDI_GMU31_CLK_WRITE_STOP_READ;
        out->stop_step = 0u;
        stamp(out);
        return YUDI_GMU31_CLK_WRITE_ERR_READ;
    }
    if (gate != 0) {
        out->outcome = YUDI_GMU31_CLK_WRITE_OUTCOME_GATE_STOP;
        out->gate = (uint32_t)gate;
        out->stop_reason = YUDI_GMU31_CLK_WRITE_STOP_GATE;
        out->stop_step = 0u;
        stamp(out);
        return YUDI_GMU31_CLK_WRITE_OK;
    }

    rc = step_s1(&run);
    if (rc == 0) {
        RcgPlan plan;

        plan.window = YUDI_GMU31_CLK_WRITE_WINDOW_GMU;
        plan.cmd_offset = YUDI_GMU31_CLK_WRITE_GMU_RCG_CMD;
        plan.cfg_offset = YUDI_GMU31_CLK_WRITE_GMU_RCG_CFG;
        plan.row = YUDI_GMU31_CLK_WRITE_GMU_ROW;
        plan.step = 2u;
        plan.read_cmd = YUDI_GMU31_CLK_WRITE_READ_GMU_CMD;
        plan.read_cfg = YUDI_GMU31_CLK_WRITE_READ_GMU_CFG;
        plan.read_cfg_after = YUDI_GMU31_CLK_WRITE_READ_GMU_CFG_AFTER;
        plan.read_cmd_after = YUDI_GMU31_CLK_WRITE_READ_GMU_CMD_AFTER;
        plan.cmd_before = &out->gmu_cmd_before;
        plan.cfg_before = &out->gmu_cfg_before;
        plan.cfg_write = &out->gmu_cfg_write;
        plan.cfg_after = &out->gmu_cfg_after;
        plan.cmd_after = &out->gmu_cmd_after;
        plan.root_polls = &out->gmu_root_polls;
        plan.update_polls = &out->gmu_update_polls;
        plan.writes = &out->gmu_writes;
        plan.state = &out->s2_state;
        rc = run_rcg(&run, &plan);
    }
    if (rc == 0) {
        RcgPlan plan;

        plan.window = YUDI_GMU31_CLK_WRITE_WINDOW_GMU;
        plan.cmd_offset = YUDI_GMU31_CLK_WRITE_HUB_RCG_CMD;
        plan.cfg_offset = YUDI_GMU31_CLK_WRITE_HUB_RCG_CFG;
        plan.row = YUDI_GMU31_CLK_WRITE_HUB_ROW;
        plan.step = 3u;
        plan.read_cmd = YUDI_GMU31_CLK_WRITE_READ_HUB_CMD;
        plan.read_cfg = YUDI_GMU31_CLK_WRITE_READ_HUB_CFG;
        plan.read_cfg_after = YUDI_GMU31_CLK_WRITE_READ_HUB_CFG_AFTER;
        plan.read_cmd_after = YUDI_GMU31_CLK_WRITE_READ_HUB_CMD_AFTER;
        plan.cmd_before = &out->hub_cmd_before;
        plan.cfg_before = &out->hub_cfg_before;
        plan.cfg_write = &out->hub_cfg_write;
        plan.cfg_after = &out->hub_cfg_after;
        plan.cmd_after = &out->hub_cmd_after;
        plan.root_polls = &out->hub_root_polls;
        plan.update_polls = &out->hub_update_polls;
        plan.writes = &out->hub_writes;
        plan.state = &out->s3_state;
        rc = run_rcg(&run, &plan);
    }
    if (rc == 0) rc = step_s4(&run);
    if (rc == 0) rc = step_s5(&run);

    if (rc != 0) {
        /* A read failure keeps its own outcome so every unread value prints
         * UNREAD. Every other stop is STOPPED: a gate stop inside S4 keeps
         * reason=gate, and a refused or stuck write keeps reason=write /
         * *-timeout, so the reason is never lost. */
        if (out->stop_reason == YUDI_GMU31_CLK_WRITE_STOP_READ)
            out->outcome = YUDI_GMU31_CLK_WRITE_OUTCOME_READ_FAIL;
        else
            out->outcome = YUDI_GMU31_CLK_WRITE_OUTCOME_STOPPED;
        stamp(out);
        return rc;
    }

    out->outcome = YUDI_GMU31_CLK_WRITE_OUTCOME_DONE;
    stamp(out);
    return YUDI_GMU31_CLK_WRITE_OK;
}

static int fail_clear(char *buffer, size_t capacity, int code)
{
    if (buffer && capacity) zero_bytes(buffer, capacity);
    return code;
}

static void put_char(BlockWriter *w, char c)
{
    if (w->overflow) return;
    if (w->length + 1u >= w->capacity) {
        w->overflow = 1u;
        return;
    }
    w->buffer[w->length++] = c;
}

static void put_text(BlockWriter *w, const char *text)
{
    if (!text) return;
    for (size_t i = 0; text[i]; ++i) put_char(w, text[i]);
}

static void put_hex32(BlockWriter *w, uint32_t value)
{
    static const char kHex[] = "0123456789abcdef";

    put_text(w, "0x");
    for (unsigned i = 0; i < 8u; ++i)
        put_char(w, kHex[(value >> ((7u - i) * 4u)) & 0xfu]);
}

static void put_decimal(BlockWriter *w, uint32_t value)
{
    char digits[10];
    unsigned count = 0;

    if (value == 0u) {
        put_char(w, '0');
        return;
    }
    while (value != 0u && count < sizeof(digits)) {
        digits[count++] = (char)('0' + (value % 10u));
        value /= 10u;
    }
    while (count != 0u) put_char(w, digits[--count]);
}

/* A value that was never read prints UNREAD, never 0x00000000. */
static void put_value(BlockWriter *w, uint32_t read_mask, uint32_t bit,
                      uint32_t value)
{
    if ((read_mask & bit) != 0u)
        put_hex32(w, value);
    else
        put_text(w, "UNREAD");
}

int yudi_gmu31_clock_write_format(const YudiGmu31ClockWriteResult *result,
                                  char *buffer, size_t capacity,
                                  size_t *out_len)
{
    BlockWriter w;

    if (out_len) *out_len = 0;
    if (!buffer || capacity < 2u)
        return fail_clear(buffer, capacity, YUDI_GMU31_CLK_WRITE_ERR_INPUT);
    if (!result)
        return fail_clear(buffer, capacity, YUDI_GMU31_CLK_WRITE_ERR_INPUT);
    if (result->struct_version != YUDI_GMU31_CLK_WRITE_VERSION ||
        result->struct_size != (uint32_t)sizeof(*result))
        return fail_clear(buffer, capacity, YUDI_GMU31_CLK_WRITE_ERR_INPUT);

    switch (result->outcome) {
    case YUDI_GMU31_CLK_WRITE_OUTCOME_ALREADY_ON:
        /* The skip is a zero-write decision that must carry every defined
         * PWR_ON bit it claims. */
        if (result->writes != 0u || result->delays_us != 0u ||
            !yudi_gmu31_clock_write_already_on(
                (result->read_mask & YUDI_GMU31_CLK_WRITE_READ_GX_GDSCR) != 0u,
                result->gx_gdscr,
                (result->read_mask & YUDI_GMU31_CLK_WRITE_READ_CX_HW_CTRL) != 0u,
                result->cx_hw_ctrl))
            return fail_clear(buffer, capacity, YUDI_GMU31_CLK_WRITE_ERR_INPUT);
        break;
    case YUDI_GMU31_CLK_WRITE_OUTCOME_GATE_STOP:
        /* A gate stop is before any write, so a record that claims a store, a
         * delay or a step is self-contradictory. */
        if (result->writes != 0u || result->delays_us != 0u ||
            result->stop_reason != YUDI_GMU31_CLK_WRITE_STOP_GATE ||
            result->gate < YUDI_GMU31_CLK_WRITE_GATE_G1_PARENT_LOCK ||
            result->gate > YUDI_GMU31_CLK_WRITE_GATE_G8_BASELINE_UNSAMPLED)
            return fail_clear(buffer, capacity, YUDI_GMU31_CLK_WRITE_ERR_INPUT);
        break;
    case YUDI_GMU31_CLK_WRITE_OUTCOME_WINDOW_REJECTED:
        if (result->reads != 0u || result->writes != 0u ||
            result->delays_us != 0u)
            return fail_clear(buffer, capacity, YUDI_GMU31_CLK_WRITE_ERR_INPUT);
        break;
    case YUDI_GMU31_CLK_WRITE_OUTCOME_DONE:
        if (result->stop_reason != YUDI_GMU31_CLK_WRITE_STOP_NONE ||
            result->stop_step != 0u || result->keep_cx != 0u)
            return fail_clear(buffer, capacity, YUDI_GMU31_CLK_WRITE_ERR_INPUT);
        break;
    case YUDI_GMU31_CLK_WRITE_OUTCOME_STOPPED:
        if (result->stop_reason == YUDI_GMU31_CLK_WRITE_STOP_NONE ||
            result->stop_step < 1u || result->stop_step > 5u)
            return fail_clear(buffer, capacity, YUDI_GMU31_CLK_WRITE_ERR_INPUT);
        break;
    case YUDI_GMU31_CLK_WRITE_OUTCOME_READ_FAIL:
        if (result->stop_reason != YUDI_GMU31_CLK_WRITE_STOP_READ ||
            result->stop_step > 5u)
            return fail_clear(buffer, capacity, YUDI_GMU31_CLK_WRITE_ERR_INPUT);
        break;
    default:
        return fail_clear(buffer, capacity, YUDI_GMU31_CLK_WRITE_ERR_INPUT);
    }
    if (result->outcome != YUDI_GMU31_CLK_WRITE_OUTCOME_WINDOW_REJECTED) {
        if (!yudi_gmu31_clock_write_window_matches_board(result->window_base,
                                                         result->window_size) ||
            !yudi_gmu31_clock_write_gcc_matches_board(result->gcc_base,
                                                      result->gcc_size))
            return fail_clear(buffer, capacity, YUDI_GMU31_CLK_WRITE_ERR_INPUT);
    }

    w.buffer = buffer;
    w.capacity = capacity;
    w.length = 0;
    w.overflow = 0u;

    put_text(&w, "yudi-gmu31: clock-write: window=");
    put_hex32(&w, result->window_base);
    put_char(&w, '+');
    put_hex32(&w, result->window_size);
    put_text(&w, " gcc=");
    put_hex32(&w, result->gcc_base);
    put_char(&w, '+');
    put_hex32(&w, result->gcc_size);
    put_text(&w, " reads=");
    put_decimal(&w, result->reads);
    put_text(&w, " writes=");
    put_decimal(&w, result->writes);
    put_text(&w, " delays_us=");
    put_decimal(&w, result->delays_us);

    switch (result->outcome) {
    case YUDI_GMU31_CLK_WRITE_OUTCOME_ALREADY_ON:
        put_text(&w, " already-on gx_gdscr=");
        put_value(&w, result->read_mask, YUDI_GMU31_CLK_WRITE_READ_GX_GDSCR,
                  result->gx_gdscr);
        put_text(&w, " cx_hw_ctrl=");
        put_value(&w, result->read_mask, YUDI_GMU31_CLK_WRITE_READ_CX_HW_CTRL,
                  result->cx_hw_ctrl);
        put_text(&w, " skip writes=0");
        break;
    case YUDI_GMU31_CLK_WRITE_OUTCOME_GATE_STOP:
        put_text(&w, " gate=");
        put_text(&w, yudi_gmu31_clock_write_gate_name(result->gate));
        put_text(&w, " stop writes=0");
        break;
    case YUDI_GMU31_CLK_WRITE_OUTCOME_WINDOW_REJECTED:
        put_text(&w, " rejected expected-gmu=0x03d68000+0x00037000 "
                     "expected-gcc=0x00100000+0x001f4200 writes=0");
        break;
    case YUDI_GMU31_CLK_WRITE_OUTCOME_DONE:
        put_text(&w, " done");
        break;
    default:
        put_text(&w, result->outcome == YUDI_GMU31_CLK_WRITE_OUTCOME_READ_FAIL
                          ? " read-fail step="
                          : " stopped step=");
        put_decimal(&w, result->stop_step);
        if (result->outcome == YUDI_GMU31_CLK_WRITE_OUTCOME_STOPPED) {
            put_text(&w, " reason=");
            put_text(&w, yudi_gmu31_clock_write_stop_name(result->stop_reason));
            if (result->stop_reason == YUDI_GMU31_CLK_WRITE_STOP_GATE) {
                put_text(&w, " gate=");
                put_text(&w, yudi_gmu31_clock_write_gate_name(result->gate));
            }
        }
        put_text(&w, " keep_cx=");
        put_decimal(&w, result->keep_cx ? 1u : 0u);
        break;
    }

    /* Gate visibility on the outcomes that reached the gate phase: done,
     * already-on and gate stop. Without this a successful run only implies the
     * gate values, and the A1 baseline (all gates held) could not be compared
     * with a later run. already-on never reads them, so its line is UNREAD rather
     * than fabricated zeros. */
    if (result->outcome == YUDI_GMU31_CLK_WRITE_OUTCOME_DONE ||
        result->outcome == YUDI_GMU31_CLK_WRITE_OUTCOME_ALREADY_ON ||
        result->outcome == YUDI_GMU31_CLK_WRITE_OUTCOME_GATE_STOP) {
        put_char(&w, '\n');
        put_text(&w, "yudi-gmu31: clock-write: gates gate_read_mask=");
        put_hex32(&w, result->gate_read_mask);
        put_text(&w, " gcc_mode=");
        put_value(&w, result->gate_read_mask,
                  YUDI_GMU31_CLK_WRITE_GATE_READ_MODE, result->gcc_mode);
        put_text(&w, " gcc_l=");
        put_value(&w, result->gate_read_mask,
                  YUDI_GMU31_CLK_WRITE_GATE_READ_L, result->gcc_l);
        put_text(&w, " gcc_alpha=");
        put_value(&w, result->gate_read_mask,
                  YUDI_GMU31_CLK_WRITE_GATE_READ_ALPHA, result->gcc_alpha);
        put_text(&w, " gcc_user_ctl=");
        put_value(&w, result->gate_read_mask,
                  YUDI_GMU31_CLK_WRITE_GATE_READ_USER_CTL,
                  result->gcc_user_ctl);
        put_text(&w, " gcc_vote=");
        put_value(&w, result->gate_read_mask,
                  YUDI_GMU31_CLK_WRITE_GATE_READ_VOTE, result->gcc_vote);
        put_text(&w, " div_942c=");
        put_value(&w, result->gate_read_mask,
                  YUDI_GMU31_CLK_WRITE_GATE_READ_DIV_942C, result->div_942c);
        put_text(&w, " div_9430=");
        put_value(&w, result->gate_read_mask,
                  YUDI_GMU31_CLK_WRITE_GATE_READ_DIV_9430, result->div_9430);
        put_text(&w, " gx_gdscr=");
        put_value(&w, result->read_mask, YUDI_GMU31_CLK_WRITE_READ_GX_GDSCR,
                  result->gx_gdscr);
        put_text(&w, " cx_hw_ctrl=");
        put_value(&w, result->read_mask, YUDI_GMU31_CLK_WRITE_READ_CX_HW_CTRL,
                  result->cx_hw_ctrl);
    }

    /* A G7 refusal happens before S1, so no step line follows. The four words
     * it sampled are the whole evidence for the zero-write stop; an unread
     * channel prints UNREAD. A read failure part-way through G7 keeps the same
     * line for the words already read, because `read-fail step=0` alone would
     * discard the gate conclusions that were already sampled. */
    if (result->branch_gate_mask != 0u &&
        ((result->outcome == YUDI_GMU31_CLK_WRITE_OUTCOME_GATE_STOP &&
          result->gate == YUDI_GMU31_CLK_WRITE_GATE_G7_BRANCH_CLK_DIS) ||
         (result->outcome == YUDI_GMU31_CLK_WRITE_OUTCOME_READ_FAIL &&
          result->stop_step == 0u))) {
        put_char(&w, '\n');
        put_text(&w, "yudi-gmu31: clock-write: g7");
        for (unsigned i = 0; i < YUDI_GMU31_CLK_WRITE_BRANCH_COUNT; ++i) {
            put_char(&w, ' ');
            put_text(&w, yudi_gmu31_clock_write_branch_name(i));
            put_char(&w, '=');
            put_value(&w, result->read_mask,
                      YUDI_GMU31_CLK_WRITE_READ_BRANCH_GATE0 << i,
                      result->branch_gate[i]);
        }
    }

    if (result->s1_state != YUDI_GMU31_CLK_WRITE_STEP_NONE) {
        put_char(&w, '\n');
        put_text(&w, "yudi-gmu31: clock-write: s1 gcc_62000=");
        put_value(&w, result->read_mask,
                  YUDI_GMU31_CLK_WRITE_READ_GCC_BRANCH_BEFORE,
                  result->gcc_branch_before);
        put_text(&w, " write=");
        if (result->gcc_branch_written)
            put_hex32(&w, result->gcc_branch_write);
        else
            put_text(&w, "none");
        put_text(&w, " readback=");
        put_value(&w, result->read_mask,
                  YUDI_GMU31_CLK_WRITE_READ_GCC_BRANCH_AFTER,
                  result->gcc_branch_after);
        put_text(&w, " state=");
        put_text(&w, yudi_gmu31_clock_write_step_name(result->s1_state));
    }
    if (result->s2_state != YUDI_GMU31_CLK_WRITE_STEP_NONE) {
        put_char(&w, '\n');
        put_text(&w, "yudi-gmu31: clock-write: s2 gmu_rcg cmd=");
        put_value(&w, result->read_mask, YUDI_GMU31_CLK_WRITE_READ_GMU_CMD,
                  result->gmu_cmd_before);
        put_text(&w, " cfg=");
        put_value(&w, result->read_mask, YUDI_GMU31_CLK_WRITE_READ_GMU_CFG,
                  result->gmu_cfg_before);
        put_text(&w, " cfg_after=");
        put_value(&w, result->read_mask,
                  YUDI_GMU31_CLK_WRITE_READ_GMU_CFG_AFTER,
                  result->gmu_cfg_after);
        put_text(&w, " cmd_after=");
        put_value(&w, result->read_mask,
                  YUDI_GMU31_CLK_WRITE_READ_GMU_CMD_AFTER,
                  result->gmu_cmd_after);
        put_text(&w, " root_polls=");
        put_decimal(&w, result->gmu_root_polls);
        put_text(&w, " update_polls=");
        put_decimal(&w, result->gmu_update_polls);
        put_text(&w, " state=");
        put_text(&w, yudi_gmu31_clock_write_step_name(result->s2_state));
    }
    if (result->s3_state != YUDI_GMU31_CLK_WRITE_STEP_NONE) {
        put_char(&w, '\n');
        put_text(&w, "yudi-gmu31: clock-write: s3 hub_rcg cmd=");
        put_value(&w, result->read_mask, YUDI_GMU31_CLK_WRITE_READ_HUB_CMD,
                  result->hub_cmd_before);
        put_text(&w, " cfg=");
        put_value(&w, result->read_mask, YUDI_GMU31_CLK_WRITE_READ_HUB_CFG,
                  result->hub_cfg_before);
        put_text(&w, " cfg_after=");
        put_value(&w, result->read_mask,
                  YUDI_GMU31_CLK_WRITE_READ_HUB_CFG_AFTER,
                  result->hub_cfg_after);
        put_text(&w, " cmd_after=");
        put_value(&w, result->read_mask,
                  YUDI_GMU31_CLK_WRITE_READ_HUB_CMD_AFTER,
                  result->hub_cmd_after);
        put_text(&w, " root_polls=");
        put_decimal(&w, result->hub_root_polls);
        put_text(&w, " update_polls=");
        put_decimal(&w, result->hub_update_polls);
        put_text(&w, " state=");
        put_text(&w, yudi_gmu31_clock_write_step_name(result->s3_state));
    }
    if (result->s4_state != YUDI_GMU31_CLK_WRITE_STEP_NONE) {
        put_char(&w, '\n');
        put_text(&w, "yudi-gmu31: clock-write: s4");
        /* Per channel: the value read immediately before the store, the value
         * this run wrote (none when the request bit was already 1, failed when
         * write32 refused that channel's store) and the value read after. The
         * 0x911c channel now has its own write/after fields instead of only
         * appearing inside states/polls. */
        for (unsigned i = 0; i < YUDI_GMU31_CLK_WRITE_BRANCH_COUNT; ++i) {
            put_char(&w, ' ');
            put_text(&w, yudi_gmu31_clock_write_branch_name(i));
            put_text(&w, "_before=");
            put_value(&w, result->read_mask,
                      YUDI_GMU31_CLK_WRITE_READ_BRANCH0 << i,
                      result->branch_before[i]);
            put_text(&w, " write=");
            if (result->branch_state[i] == YUDI_GMU31_CLK_WRITE_STEP_DONE)
                put_hex32(&w, result->branch_write[i]);
            else if ((result->branch_write_refused & (1u << i)) != 0u)
                put_text(&w, "failed");
            else
                put_text(&w, "none");
            put_text(&w, " after=");
            put_value(&w, result->read_mask,
                      YUDI_GMU31_CLK_WRITE_READ_BRANCH_AFTER0 << i,
                      result->branch_after[i]);
        }
        put_text(&w, " states=");
        for (unsigned i = 0; i < YUDI_GMU31_CLK_WRITE_BRANCH_COUNT; ++i) {
            if (i) put_char(&w, ',');
            put_decimal(&w, result->branch_state[i]);
        }
        put_text(&w, " polls=");
        for (unsigned i = 0; i < YUDI_GMU31_CLK_WRITE_BRANCH_COUNT; ++i) {
            if (i) put_char(&w, ',');
            put_decimal(&w, result->branch_polls[i]);
        }
        put_text(&w, " state=");
        put_text(&w, yudi_gmu31_clock_write_step_name(result->s4_state));
    }
    if (result->s5_state != YUDI_GMU31_CLK_WRITE_STEP_NONE) {
        put_char(&w, '\n');
        /* Two lines so `root_en_before` and `root_en_after` can never be read
         * as each other: the first is what the clear decision saw, the second is
         * the measured CMD after the clear, with ROOT_EN and UPDATE in it. */
        put_text(&w, "yudi-gmu31: clock-write: s5 root_en_before gmu=");
        put_value(&w, result->read_mask, YUDI_GMU31_CLK_WRITE_READ_S5_GMU_CMD,
                  result->s5_gmu_cmd);
        put_text(&w, " hub=");
        put_value(&w, result->read_mask, YUDI_GMU31_CLK_WRITE_READ_S5_HUB_CMD,
                  result->s5_hub_cmd);
        put_char(&w, '\n');
        put_text(&w, "yudi-gmu31: clock-write: s5 root_en_after gmu=");
        put_value(&w, result->read_mask, YUDI_GMU31_CLK_WRITE_READ_S5_GMU_AFTER,
                  result->s5_gmu_after);
        put_text(&w, " hub=");
        put_value(&w, result->read_mask, YUDI_GMU31_CLK_WRITE_READ_S5_HUB_AFTER,
                  result->s5_hub_after);
        put_text(&w, " state=");
        put_text(&w, yudi_gmu31_clock_write_step_name(result->s5_state));
    }

    if (w.overflow)
        return fail_clear(buffer, capacity, YUDI_GMU31_CLK_WRITE_ERR_SPACE);
    buffer[w.length] = '\0';
    if (out_len) *out_len = w.length;
    return YUDI_GMU31_CLK_WRITE_OK;
}
