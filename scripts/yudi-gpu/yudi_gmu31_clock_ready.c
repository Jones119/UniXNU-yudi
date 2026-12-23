/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 CLOCK owner readiness producer. Freestanding: no libc, no IOKit, no
 * allocation, no global or static writable state, no write and no delay path. */
#include "yudi_gmu31_clock_ready.h"

typedef struct {
    const char *name;
    const char *reg;
} CondMeta;

/* Contract order. Conditions 1 and 2 read GCC when the caller supplies that
 * window; the label lists only the offsets this module actually reads. */
static const CondMeta kConds[YUDI_GMU31_CLK_READY_COUNT] = {
    { "gpll0-lock", "gcc+0x00000000" },
    { "gcc-gpll0-div", "gcc+0x00062000/0x00081004/0x00081010" },
    { "gmu-rcg", "win+0x00031318/0x0003131c" },
    { "hub-rcg", "win+0x000313ec/0x000313f0/0x00031430" },
    { "branches", "win+0x0003113c/0x00031144/0x00031148/0x0003111c" },
    { "measured-tap", "none" },
};

static const char *const kStateNames[4] = {
    "none", "true", "false", "unknown",
};

static const char *const kReasonNames[8] = {
    "none",
    "no-gcc-window",
    "write-required",
    "mismatch",
    "read-failed",
    "not-run",
    "window-rejected",
    "non-board-window",
};

static void zero_bytes(void *destination, size_t bytes)
{
    unsigned char *p = (unsigned char *)destination;

    for (size_t i = 0; i < bytes; ++i) p[i] = 0;
}

unsigned yudi_gmu31_clock_ready_count(void)
{
    return YUDI_GMU31_CLK_READY_COUNT;
}

const char *yudi_gmu31_clock_ready_name(unsigned index)
{
    return index < YUDI_GMU31_CLK_READY_COUNT ? kConds[index].name : NULL;
}

const char *yudi_gmu31_clock_ready_register(unsigned index)
{
    return index < YUDI_GMU31_CLK_READY_COUNT ? kConds[index].reg : NULL;
}

int yudi_gmu31_clock_ready_wanted(int present, int value)
{
    return present == 1 && value >= YUDI_GMU31_CLK_READY_MIN_MODE &&
                   value <= YUDI_GMU31_CLK_READY_MAX_MODE
               ? 1
               : 0;
}

int yudi_gmu31_clock_ready_window_matches_board(uint32_t window_base,
                                                uint32_t window_size)
{
    return window_base == YUDI_GMU31_CLK_READY_WINDOW_BASE &&
                   window_size == YUDI_GMU31_CLK_READY_WINDOW_SIZE
               ? 1
               : 0;
}

/* Every offset the walk may read, in contract order. Kept separate from the
 * condition metadata so a condition can name a GCC register in its label
 * without ever handing that offset to the read callback. */
static const uint32_t kReadOffsets[] = {
    YUDI_GMU31_CLK_READY_GMU_RCG_CMD,
    YUDI_GMU31_CLK_READY_GMU_RCG_CFG,
    YUDI_GMU31_CLK_READY_HUB_RCG_CMD,
    YUDI_GMU31_CLK_READY_HUB_RCG_CFG,
    YUDI_GMU31_CLK_READY_HUB_AHB_DIV,
    YUDI_GMU31_CLK_READY_BRANCH_CX_GMU,
    YUDI_GMU31_CLK_READY_BRANCH_CXO,
    YUDI_GMU31_CLK_READY_BRANCH_HUB,
    YUDI_GMU31_CLK_READY_BRANCH_AHB,
};

/* True only when the whole 32-bit window is representable and every read
 * offset is aligned and inside it. Checked before the first read. */
static int window_covers_offsets(uint32_t window_base, uint32_t window_size)
{
    if (window_size == 0u || (window_base & 3u) != 0u ||
        (window_size & 3u) != 0u)
        return 0;
    if ((uint64_t)window_base + (uint64_t)window_size > 0x100000000ull)
        return 0;
    for (size_t i = 0; i < sizeof(kReadOffsets) / sizeof(kReadOffsets[0]); ++i) {
        if ((kReadOffsets[i] & 3u) != 0u) return 0;
        if ((uint64_t)kReadOffsets[i] + 4u > (uint64_t)window_size) return 0;
    }
    return 1;
}

static int read_word(YudiGmu31ClockReadyRead32 read32, void *ctx,
                     YudiGmu31ClockReadyResult *out, unsigned condition,
                     uint32_t offset, uint32_t *value)
{
    uint32_t word = 0;

    if (read32(ctx, offset, &word) != 0) return -1;
    if (out->read_count >= YUDI_GMU31_CLK_READY_MAX_READS) return -1;
    out->read_offset[out->read_count] = offset;
    out->read_value[out->read_count] = word;
    ++out->read_count;
    ++out->read_len[condition];
    *value = word;
    return 0;
}

static void mark(YudiGmu31ClockReadyResult *out, unsigned condition,
                 uint32_t state, uint32_t reason)
{
    out->state[condition] = state;
    out->reason[condition] = reason;
}

static void mark_rest_unknown(YudiGmu31ClockReadyResult *out,
                              unsigned first, uint32_t reason)
{
    for (unsigned i = first; i < YUDI_GMU31_CLK_READY_COUNT; ++i)
        mark(out, i, YUDI_GMU31_CLK_READY_UNKNOWN, reason);
}

/* Derives the three masks and the report bit from the verdicts. The report bit
 * is 1 when required conditions 1..5 (YUDI_GMU31_CLK_READY_REQUIRED_MASK) are all
 * TRUE with no FALSE; condition 6 (measured-tap) stays UNKNOWN(write-required)
 * as an observational field and does not veto reporting. */
static void finalize(YudiGmu31ClockReadyResult *out)
{
    uint32_t t = 0, f = 0, u = 0;

    for (unsigned i = 0; i < YUDI_GMU31_CLK_READY_COUNT; ++i) {
        if (out->state[i] == YUDI_GMU31_CLK_READY_TRUE)
            t |= 1u << i;
        else if (out->state[i] == YUDI_GMU31_CLK_READY_FALSE)
            f |= 1u << i;
        else
            u |= 1u << i;
    }
    out->true_mask = t;
    out->false_mask = f;
    out->unknown_mask = u;
    out->report = ((t & YUDI_GMU31_CLK_READY_REQUIRED_MASK) ==
                       YUDI_GMU31_CLK_READY_REQUIRED_MASK &&
                   f == 0u &&
                   (u & YUDI_GMU31_CLK_READY_REQUIRED_MASK) == 0u)
                      ? 1u
                      : 0u;
}

/* Conditions 3 and 4 share one shape: CMD settled (UPDATE and ROOT_OFF clear)
 * and CFG carrying exactly the recorded row in the fields the RCG owns. */
static uint32_t rcg_verdict(uint32_t cmd, uint32_t cfg, uint32_t row)
{
    if ((cmd & YUDI_GMU31_CLK_READY_CMD_UPDATE) != 0u) return 0;
    if ((cmd & YUDI_GMU31_CLK_READY_CMD_ROOT_OFF) != 0u) return 0;
    if ((cfg & YUDI_GMU31_CLK_READY_CFG_FIELD_MASK) !=
        (row & YUDI_GMU31_CLK_READY_CFG_FIELD_MASK))
        return 0;
    return 1;
}

/* Every GCC offset the walk may read, in contract order. */
static const uint32_t kGccOffsets[] = {
    YUDI_GMU31_CLK_READY_GCC_GPLL0_MODE,
    YUDI_GMU31_CLK_READY_GCC_GPLL0_BRANCH,
    YUDI_GMU31_CLK_READY_GCC_CFG_AHB,
    YUDI_GMU31_CLK_READY_GCC_MEMNOC,
};

/* The GCC base/size tuple must be the board one: a syscon node is not a
 * generic window, so any other tuple is refused before a read. */
static int gcc_window_ok(uint32_t gcc_base, uint32_t gcc_size)
{
    if (gcc_base != YUDI_GMU31_CLK_READY_GCC_BASE ||
        gcc_size != YUDI_GMU31_CLK_READY_GCC_SIZE)
        return 0;
    for (size_t i = 0; i < sizeof(kGccOffsets) / sizeof(kGccOffsets[0]); ++i) {
        if ((kGccOffsets[i] & 3u) != 0u) return 0;
        if ((uint64_t)kGccOffsets[i] + 4u > (uint64_t)gcc_size) return 0;
    }
    return 1;
}

/* Conditions 1 and 2. Returns 1 when a read failed; the GPUCC walk still runs
 * because the two windows are independent. A missing or non-board GCC window
 * leaves both UNKNOWN and reads nothing at all. */
static int evaluate_gcc(uint32_t gcc_base, uint32_t gcc_size,
                        YudiGmu31ClockReadyRead32 gcc_read, void *gcc_ctx,
                        YudiGmu31ClockReadyResult *out)
{
    uint32_t mode, branches, cfg_ahb, memnoc;
    int ok;

    if (!gcc_read) {
        mark(out, 0u, YUDI_GMU31_CLK_READY_UNKNOWN,
             YUDI_GMU31_CLK_READY_REASON_NO_GCC_WINDOW);
        mark(out, 1u, YUDI_GMU31_CLK_READY_UNKNOWN,
             YUDI_GMU31_CLK_READY_REASON_NO_GCC_WINDOW);
        return 0;
    }
    if (!gcc_window_ok(gcc_base, gcc_size)) {
        mark(out, 0u, YUDI_GMU31_CLK_READY_UNKNOWN,
             YUDI_GMU31_CLK_READY_REASON_NON_BOARD_WINDOW);
        mark(out, 1u, YUDI_GMU31_CLK_READY_UNKNOWN,
             YUDI_GMU31_CLK_READY_REASON_NON_BOARD_WINDOW);
        return 0;
    }

    /* Condition 1: GPLL0 lock. L/ALPHA and the vote register are outside the
     * four read targets, so "locked" is not a rate and not "enabled". */
    out->first_read[0] = out->read_count;
    if (read_word(gcc_read, gcc_ctx, out, 0u,
                  YUDI_GMU31_CLK_READY_GCC_GPLL0_MODE, &mode) != 0) {
        mark(out, 0u, YUDI_GMU31_CLK_READY_UNKNOWN,
             YUDI_GMU31_CLK_READY_REASON_READ_FAILED);
        mark(out, 1u, YUDI_GMU31_CLK_READY_UNKNOWN,
             YUDI_GMU31_CLK_READY_REASON_NOT_RUN);
        return 1;
    }
    ok = (mode & YUDI_GMU31_CLK_READY_GCC_LOCK) != 0u;
    mark(out, 0u, ok ? YUDI_GMU31_CLK_READY_TRUE : YUDI_GMU31_CLK_READY_FALSE,
         ok ? YUDI_GMU31_CLK_READY_REASON_NONE
            : YUDI_GMU31_CLK_READY_REASON_MISMATCH);

    /* Condition 2: the out_main_div GPU GPLL0 branch (bit16) is requested.
     * Decision §4.1 narrowed the predicate to that bit, because both target
     * rows (GMU 200 MHz, HUB 150 MHz) use src_sel=6 = gpll0_out_main_div and
     * stock leaves bit15 clear. bit15 is still part of this word, so it is
     * sampled and printed for diagnostics only; the formatter appends
     * main-branch-not-requested when it is clear. 0x81004 and 0x81010 stay
     * observations; their on/off bit is not proven on yudi. */
    out->first_read[1] = out->read_count;
    if (read_word(gcc_read, gcc_ctx, out, 1u,
                  YUDI_GMU31_CLK_READY_GCC_GPLL0_BRANCH, &branches) != 0 ||
        read_word(gcc_read, gcc_ctx, out, 1u,
                  YUDI_GMU31_CLK_READY_GCC_CFG_AHB, &cfg_ahb) != 0 ||
        read_word(gcc_read, gcc_ctx, out, 1u,
                  YUDI_GMU31_CLK_READY_GCC_MEMNOC, &memnoc) != 0) {
        mark(out, 1u, YUDI_GMU31_CLK_READY_UNKNOWN,
             YUDI_GMU31_CLK_READY_REASON_READ_FAILED);
        return 1;
    }
    (void)cfg_ahb;
    (void)memnoc;
    ok = (branches & YUDI_GMU31_CLK_READY_GCC_DIV_BRANCH) != 0u;
    mark(out, 1u, ok ? YUDI_GMU31_CLK_READY_TRUE : YUDI_GMU31_CLK_READY_FALSE,
         ok ? YUDI_GMU31_CLK_READY_REASON_NONE
            : YUDI_GMU31_CLK_READY_REASON_MISMATCH);
    return 0;
}

static int probe_impl(uint32_t window_base, uint32_t window_size,
                      uint32_t gcc_base, uint32_t gcc_size,
                      YudiGmu31ClockReadyState *state,
                      YudiGmu31ClockReadyRead32 read32, void *ctx,
                      YudiGmu31ClockReadyRead32 gcc_read, void *gcc_ctx,
                      YudiGmu31ClockReadyResult *out)
{
    uint32_t gmu_cmd, gmu_cfg, hub_cmd, hub_cfg, div;
    uint32_t cbc[4];
    int gcc_read_failed;
    int ok;

    if (!state || !read32 || !out) return YUDI_GMU31_CLK_READY_ERR_INPUT;
    if (state->struct_version != YUDI_GMU31_CLK_READY_VERSION ||
        state->struct_size != (uint32_t)sizeof(*state))
        return YUDI_GMU31_CLK_READY_ERR_INPUT;

    /* Written in place: a local copy of this struct turns into a memcpy import
     * in the freestanding arm64 object, which the arm64 gate forbids. */
    zero_bytes(out, sizeof(*out));
    out->struct_version = YUDI_GMU31_CLK_READY_VERSION;
    out->struct_size = (uint32_t)sizeof(*out);
    out->window_base = window_base;
    out->window_size = window_size;

    if (!window_covers_offsets(window_base, window_size)) {
        zero_bytes(out, sizeof(*out));
        return YUDI_GMU31_CLK_READY_ERR_WINDOW;
    }
    if (state->attempts != 0u) {
        zero_bytes(out, sizeof(*out));
        return YUDI_GMU31_CLK_READY_ERR_REPEAT;
    }
    state->attempts = 1u;

    /* Not the board window: one refused record, no read, no mapping upstream.
     * The offsets would be wrong for any other window, so this is a refusal,
     * not an UNKNOWN per condition. */
    if (!yudi_gmu31_clock_ready_window_matches_board(window_base,
                                                     window_size)) {
        out->outcome = YUDI_GMU31_CLK_READY_OUTCOME_WINDOW_REJECTED;
        mark_rest_unknown(out, 0u,
                          YUDI_GMU31_CLK_READY_REASON_WINDOW_REJECTED);
        finalize(out);
        return YUDI_GMU31_CLK_READY_OK;
    }

    /* Conditions 1 and 2 first: they live in GCC and are the parents of every
     * GPUCC row below. Without that window they stay UNKNOWN, never "0 = off". */
    gcc_read_failed = evaluate_gcc(gcc_base, gcc_size, gcc_read, gcc_ctx,
                                   out);

    /* Condition 3: GMU RCG. */
    out->first_read[2] = out->read_count;
    if (read_word(read32, ctx, out, 2u, YUDI_GMU31_CLK_READY_GMU_RCG_CMD,
                  &gmu_cmd) != 0 ||
        read_word(read32, ctx, out, 2u, YUDI_GMU31_CLK_READY_GMU_RCG_CFG,
                  &gmu_cfg) != 0) {
        mark(out, 2u, YUDI_GMU31_CLK_READY_UNKNOWN,
             YUDI_GMU31_CLK_READY_REASON_READ_FAILED);
        mark_rest_unknown(out, 3u, YUDI_GMU31_CLK_READY_REASON_NOT_RUN);
        out->outcome = YUDI_GMU31_CLK_READY_OUTCOME_READ_FAIL;
        finalize(out);
        return YUDI_GMU31_CLK_READY_ERR_READ;
    }
    ok = rcg_verdict(gmu_cmd, gmu_cfg, YUDI_GMU31_CLK_READY_GMU_ROW);
    mark(out, 2u, ok ? YUDI_GMU31_CLK_READY_TRUE
                     : YUDI_GMU31_CLK_READY_FALSE,
         ok ? YUDI_GMU31_CLK_READY_REASON_NONE
            : YUDI_GMU31_CLK_READY_REASON_MISMATCH);

    /* Condition 4: HUB RCG CMD/CFG row only. The read-only divider (0x9430,
     * third word) is still sampled and printed, but is OBSERVATIONAL and never
     * participates in this verdict: stage12 measured the ahb tap at 150 MHz
     * while 0x9430 stayed zero, and diting's DitingAdrenoClocks.c has no
     * divider gate. */
    out->first_read[3] = out->read_count;
    if (read_word(read32, ctx, out, 3u, YUDI_GMU31_CLK_READY_HUB_RCG_CMD,
                  &hub_cmd) != 0 ||
        read_word(read32, ctx, out, 3u, YUDI_GMU31_CLK_READY_HUB_RCG_CFG,
                  &hub_cfg) != 0 ||
        read_word(read32, ctx, out, 3u, YUDI_GMU31_CLK_READY_HUB_AHB_DIV,
                  &div) != 0) {
        mark(out, 3u, YUDI_GMU31_CLK_READY_UNKNOWN,
             YUDI_GMU31_CLK_READY_REASON_READ_FAILED);
        mark_rest_unknown(out, 4u, YUDI_GMU31_CLK_READY_REASON_NOT_RUN);
        out->outcome = YUDI_GMU31_CLK_READY_OUTCOME_READ_FAIL;
        finalize(out);
        return YUDI_GMU31_CLK_READY_ERR_READ;
    }
    (void)div;
    ok = rcg_verdict(hub_cmd, hub_cfg, YUDI_GMU31_CLK_READY_HUB_ROW);
    mark(out, 3u, ok ? YUDI_GMU31_CLK_READY_TRUE
                     : YUDI_GMU31_CLK_READY_FALSE,
         ok ? YUDI_GMU31_CLK_READY_REASON_NONE
            : YUDI_GMU31_CLK_READY_REASON_MISMATCH);

    /* Condition 5: check CLK_OFF only on the three halt-polled branch CBCRs
     * (0x913c, 0x9144, 0x9148). Index 3 (0x911c, gpu_cc_ahb_clk) is
     * BRANCH_HALT_DELAY (delayed sample only, matching DitingAdrenoClocks.c
     * and yudi_gmu31_clock_write.c); it is still sampled and printed but never
     * fails this verdict. Software bit0 is not used because this board does
     * not keep it set. */
    out->first_read[4] = out->read_count;
    for (unsigned i = 0; i < 4u; ++i) {
        if (read_word(read32, ctx, out, 4u, kReadOffsets[5u + i],
                      &cbc[i]) != 0) {
            mark(out, 4u, YUDI_GMU31_CLK_READY_UNKNOWN,
                 YUDI_GMU31_CLK_READY_REASON_READ_FAILED);
            mark_rest_unknown(out, 5u,
                              YUDI_GMU31_CLK_READY_REASON_NOT_RUN);
            out->outcome = YUDI_GMU31_CLK_READY_OUTCOME_READ_FAIL;
            finalize(out);
            return YUDI_GMU31_CLK_READY_ERR_READ;
        }
    }
    ok = 1;
    for (unsigned i = 0; i < 3u; ++i) {
        if ((cbc[i] & YUDI_GMU31_CLK_READY_CBCR_CLK_OFF) != 0u) ok = 0;
    }
    mark(out, 4u, ok ? YUDI_GMU31_CLK_READY_TRUE
                     : YUDI_GMU31_CLK_READY_FALSE,
         ok ? YUDI_GMU31_CLK_READY_REASON_NONE
            : YUDI_GMU31_CLK_READY_REASON_MISMATCH);

    /* Condition 6: a real rate needs a debug-mux measurement, which is a
     * write. Read-only cannot close it. */
    mark(out, 5u, YUDI_GMU31_CLK_READY_UNKNOWN,
         YUDI_GMU31_CLK_READY_REASON_WRITE_REQUIRED);

    out->outcome = gcc_read_failed
                         ? YUDI_GMU31_CLK_READY_OUTCOME_READ_FAIL
                         : YUDI_GMU31_CLK_READY_OUTCOME_PROBED;
    finalize(out);
    return gcc_read_failed ? YUDI_GMU31_CLK_READY_ERR_READ
                           : YUDI_GMU31_CLK_READY_OK;
}

int yudi_gmu31_clock_ready_probe_once(uint32_t window_base,
                                      uint32_t window_size,
                                      YudiGmu31ClockReadyState *state,
                                      YudiGmu31ClockReadyRead32 read32,
                                      void *ctx,
                                      YudiGmu31ClockReadyResult *out)
{
    return probe_impl(window_base, window_size, 0u, 0u, state, read32, ctx,
                      NULL, NULL, out);
}

int yudi_gmu31_clock_ready_probe_once_gcc(
    uint32_t window_base, uint32_t window_size, uint32_t gcc_base,
    uint32_t gcc_size, YudiGmu31ClockReadyState *state,
    YudiGmu31ClockReadyRead32 read32, void *ctx,
    YudiGmu31ClockReadyRead32 gcc_read, void *gcc_ctx,
    YudiGmu31ClockReadyResult *out)
{
    return probe_impl(window_base, window_size, gcc_base, gcc_size, state,
                      read32, ctx, gcc_read, gcc_ctx, out);
}

int yudi_gmu31_clock_ready_should_report(
    const YudiGmu31ClockReadyResult *result)
{
    uint32_t req = YUDI_GMU31_CLK_READY_REQUIRED_MASK;

    if (!result) return 0;
    if (result->struct_version != YUDI_GMU31_CLK_READY_VERSION ||
        result->struct_size != (uint32_t)sizeof(*result))
        return 0;
    if (result->outcome != YUDI_GMU31_CLK_READY_OUTCOME_PROBED) return 0;
    /* Both the probe's own decision bit and a recomputation from the required
     * verdicts (cond1..5) must agree; condition 6 is observational only. */
    if (result->report != 1u) return 0;
    if ((result->true_mask & req) != req ||
        (result->unknown_mask & req) != 0u ||
        result->false_mask != 0u)
        return 0;
    for (unsigned i = 0; i < 5u; ++i) {
        if (result->state[i] != YUDI_GMU31_CLK_READY_TRUE) return 0;
    }
    return 1;
}

typedef struct {
    char *buffer;
    size_t capacity;
    size_t length;
    unsigned overflow;
} BlockWriter;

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

static void put_hex(BlockWriter *w, uint32_t value, unsigned digits)
{
    static const char kHex[] = "0123456789abcdef";

    put_text(w, "0x");
    for (unsigned i = 0; i < digits; ++i)
        put_char(w, kHex[(value >> ((digits - 1u - i) * 4u)) & 0xfu]);
}

/* Rebuilds the three masks from the verdicts and requires the stored copy to
 * match, so a doctored record cannot be formatted into a plausible log. */
static int masks_consistent(const YudiGmu31ClockReadyResult *result,
                            uint32_t *true_mask, uint32_t *false_mask,
                            uint32_t *unknown_mask)
{
    uint32_t t = 0, f = 0, u = 0;

    for (unsigned i = 0; i < YUDI_GMU31_CLK_READY_COUNT; ++i) {
        switch (result->state[i]) {
        case YUDI_GMU31_CLK_READY_TRUE:
            t |= 1u << i;
            break;
        case YUDI_GMU31_CLK_READY_FALSE:
            f |= 1u << i;
            break;
        case YUDI_GMU31_CLK_READY_UNKNOWN:
            u |= 1u << i;
            break;
        default:
            return 0;
        }
        if (result->reason[i] > YUDI_GMU31_CLK_READY_REASON_NON_BOARD_WINDOW)
            return 0;
        /* Bounds first, then the sum: first_read + read_len must not be able
         * to wrap around a 32-bit counter before it is compared. */
        if (result->first_read[i] > result->read_count ||
            result->read_len[i] > result->read_count)
            return 0;
        if (result->first_read[i] + result->read_len[i] >
            result->read_count)
            return 0;
        if (result->read_len[i] != 0u &&
            result->state[i] == YUDI_GMU31_CLK_READY_UNKNOWN &&
            result->reason[i] != YUDI_GMU31_CLK_READY_REASON_READ_FAILED)
            return 0;
    }
    if ((t | f | u) != (1u << YUDI_GMU31_CLK_READY_COUNT) - 1u) return 0;
    if (result->read_count > YUDI_GMU31_CLK_READY_MAX_READS) return 0;
    if (t != result->true_mask || f != result->false_mask ||
        u != result->unknown_mask)
        return 0;
    if (result->report !=
        (((t & YUDI_GMU31_CLK_READY_REQUIRED_MASK) ==
              YUDI_GMU31_CLK_READY_REQUIRED_MASK &&
          f == 0u &&
          (u & YUDI_GMU31_CLK_READY_REQUIRED_MASK) == 0u)
             ? 1u
             : 0u))
        return 0;
    *true_mask = t;
    *false_mask = f;
    *unknown_mask = u;
    return 1;
}

/* Diagnostic only: bit15 of the same gcc+0x62000 word is clear, so the main
 * GPU GPLL0 branch is not requested. It never decides condition 2, no mask and
 * no report bit depends on it. The note carries a verdict, so it is appended
 * only when condition 2 actually reached TRUE or FALSE; an UNKNOWN condition 2
 * (no window, window refused, or a read failure after the branch word was read)
 * keeps its sampled word as evidence but makes no claim. */
static int main_branch_not_requested(const YudiGmu31ClockReadyResult *result)
{
    if (result->state[1] != YUDI_GMU31_CLK_READY_TRUE &&
        result->state[1] != YUDI_GMU31_CLK_READY_FALSE)
        return 0;
    if (result->read_len[1] == 0u) return 0;
    return (result->read_value[result->first_read[1]] &
            YUDI_GMU31_CLK_READY_GCC_MAIN_BRANCH) == 0u;
}

static void put_tag(BlockWriter *w, const char *phase)
{
    put_text(w, "yudi-gmu31: clk-ready: ");
    if (phase && phase[0]) {
        put_text(w, "phase=");
        put_text(w, phase);
        put_char(w, ' ');
    }
}

int yudi_gmu31_clock_ready_format_phase(
    const YudiGmu31ClockReadyResult *result, const char *phase, char *buffer,
    size_t capacity, size_t *out_len)
{
    BlockWriter w;
    uint32_t t = 0, f = 0, u = 0;

    if (!buffer || capacity == 0u) return YUDI_GMU31_CLK_READY_ERR_INPUT;
    zero_bytes(buffer, capacity);
    if (out_len) *out_len = 0u;
    if (!result) return YUDI_GMU31_CLK_READY_ERR_INPUT;
    if (result->struct_version != YUDI_GMU31_CLK_READY_VERSION ||
        result->struct_size != (uint32_t)sizeof(*result))
        return YUDI_GMU31_CLK_READY_ERR_INPUT;
    if (result->outcome == YUDI_GMU31_CLK_READY_OUTCOME_NONE ||
        result->outcome > YUDI_GMU31_CLK_READY_OUTCOME_WINDOW_REJECTED)
        return YUDI_GMU31_CLK_READY_ERR_INPUT;
    if (!masks_consistent(result, &t, &f, &u))
        return YUDI_GMU31_CLK_READY_ERR_INPUT;

    w.buffer = buffer;
    w.capacity = capacity;
    w.length = 0u;
    w.overflow = 0u;

    put_tag(&w, phase);
    put_text(&w, "window=");
    put_hex(&w, result->window_base, 8u);
    put_char(&w, '+');
    put_hex(&w, result->window_size, 8u);
    if (result->outcome == YUDI_GMU31_CLK_READY_OUTCOME_WINDOW_REJECTED) {
        put_text(&w, " rejected expected=");
        put_hex(&w, YUDI_GMU31_CLK_READY_WINDOW_BASE, 8u);
        put_char(&w, '+');
        put_hex(&w, YUDI_GMU31_CLK_READY_WINDOW_SIZE, 8u);
    }

    if (result->outcome != YUDI_GMU31_CLK_READY_OUTCOME_WINDOW_REJECTED) {
        for (unsigned i = 0; i < YUDI_GMU31_CLK_READY_COUNT; ++i) {
            put_char(&w, '\n');
            put_tag(&w, phase);
            put_text(&w, "cond=");
            put_char(&w, (char)('1' + i));
            put_text(&w, " name=");
            put_text(&w, kConds[i].name);
            put_text(&w, " state=");
            put_text(&w, kStateNames[result->state[i] & 3u]);
            put_text(&w, " reason=");
            put_text(&w, kReasonNames[result->reason[i] & 7u]);
            put_text(&w, " reg=");
            put_text(&w, kConds[i].reg);
            put_text(&w, " value=");
            if (result->read_len[i] == 0u) {
                put_text(&w, "UNREAD");
            } else {
                for (unsigned r = 0; r < result->read_len[i]; ++r) {
                    if (r != 0u) put_char(&w, ',');
                    put_hex(&w,
                            result->read_value[result->first_read[i] + r],
                            8u);
                }
            }
            if (i == 1u && main_branch_not_requested(result))
                put_text(&w, " note=main-branch-not-requested");
            if (i == 3u && result->read_len[3] == 3u)
                put_text(&w, " note=div-observational");
            if (i == 4u && result->read_len[4] == 4u)
                put_text(&w, " note=ahb-delay-only");
        }
    }

    put_char(&w, '\n');
    put_tag(&w, phase);
    put_text(&w, "ready=");
    put_char(&w, ((t & YUDI_GMU31_CLK_READY_REQUIRED_MASK) ==
                      YUDI_GMU31_CLK_READY_REQUIRED_MASK &&
                  f == 0u &&
                  (u & YUDI_GMU31_CLK_READY_REQUIRED_MASK) == 0u)
                     ? '1'
                     : '0');
    put_text(&w, " report=");
    put_char(&w, result->report != 0u ? '1' : '0');
    put_text(&w, " true=");
    put_hex(&w, t, 2u);
    put_text(&w, " false=");
    put_hex(&w, f, 2u);
    put_text(&w, " unknown=");
    put_hex(&w, u, 2u);

    if (w.overflow) {
        zero_bytes(buffer, capacity);
        return YUDI_GMU31_CLK_READY_ERR_SPACE;
    }
    buffer[w.length] = '\0';
    if (out_len) *out_len = w.length;
    return YUDI_GMU31_CLK_READY_OK;
}

int yudi_gmu31_clock_ready_format(const YudiGmu31ClockReadyResult *result,
                                  char *buffer, size_t capacity,
                                  size_t *out_len)
{
    return yudi_gmu31_clock_ready_format_phase(result, NULL, buffer, capacity,
                                               out_len);
}
