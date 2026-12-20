/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 CLOCK owner readiness producer. Freestanding: no libc, no IOKit, no
 * allocation, no global or static writable state, no write and no delay path. */
#include "yudi_gmu31_clock_ready.h"

typedef struct {
    const char *name;
    const char *reg;
} CondMeta;

/* Contract order. Conditions 1 and 2 name registers in GCC: the label is the
 * register the condition would need, not an offset this module may read. */
static const CondMeta kConds[YUDI_GMU31_CLK_READY_COUNT] = {
    { "gpll0-parent",
      "gcc+0x00000000/0x00000010/0x00000014/0x00062018/0x00062000" },
    { "gcc-gpll0-div", "gcc+0x00062000" },
    { "gmu-rcg", "win+0x00031318/0x0003131c" },
    { "hub-rcg", "win+0x000313ec/0x000313f0/0x00031430" },
    { "branches", "win+0x0003111c/0x0003113c/0x00031144/0x00031148" },
    { "measured-tap", "none" },
};

static const char *const kStateNames[4] = {
    "none", "true", "false", "unknown",
};

static const char *const kReasonNames[7] = {
    "none",
    "no-gcc-window",
    "write-required",
    "mismatch",
    "read-failed",
    "not-run",
    "window-rejected",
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
 * is 1 only when all six conditions are TRUE; every other mix stays 0. */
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
    out->report = t == (1u << YUDI_GMU31_CLK_READY_COUNT) - 1u ? 1u : 0u;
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

int yudi_gmu31_clock_ready_probe_once(uint32_t window_base,
                                      uint32_t window_size,
                                      YudiGmu31ClockReadyState *state,
                                      YudiGmu31ClockReadyRead32 read32,
                                      void *ctx,
                                      YudiGmu31ClockReadyResult *out)
{
    YudiGmu31ClockReadyResult result;
    uint32_t gmu_cmd, gmu_cfg, hub_cmd, hub_cfg, div;
    uint32_t cbc[4];
    int ok;

    if (!state || !read32 || !out) return YUDI_GMU31_CLK_READY_ERR_INPUT;
    if (state->struct_version != YUDI_GMU31_CLK_READY_VERSION ||
        state->struct_size != (uint32_t)sizeof(*state))
        return YUDI_GMU31_CLK_READY_ERR_INPUT;

    zero_bytes(&result, sizeof(result));
    zero_bytes(out, sizeof(*out));
    result.struct_version = YUDI_GMU31_CLK_READY_VERSION;
    result.struct_size = (uint32_t)sizeof(result);
    result.window_base = window_base;
    result.window_size = window_size;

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
        result.outcome = YUDI_GMU31_CLK_READY_OUTCOME_WINDOW_REJECTED;
        mark_rest_unknown(&result, 0u,
                          YUDI_GMU31_CLK_READY_REASON_WINDOW_REJECTED);
        finalize(&result);
        *out = result;
        return YUDI_GMU31_CLK_READY_OK;
    }

    /* Conditions 1 and 2: GPLL0 and its GPU branches live in GCC. This path
     * maps one window, so they are UNKNOWN, never "0 means off". */
    mark(&result, 0u, YUDI_GMU31_CLK_READY_UNKNOWN,
         YUDI_GMU31_CLK_READY_REASON_NO_GCC_WINDOW);
    mark(&result, 1u, YUDI_GMU31_CLK_READY_UNKNOWN,
         YUDI_GMU31_CLK_READY_REASON_NO_GCC_WINDOW);

    /* Condition 3: GMU RCG. */
    result.first_read[2] = result.read_count;
    if (read_word(read32, ctx, &result, 2u, YUDI_GMU31_CLK_READY_GMU_RCG_CMD,
                  &gmu_cmd) != 0 ||
        read_word(read32, ctx, &result, 2u, YUDI_GMU31_CLK_READY_GMU_RCG_CFG,
                  &gmu_cfg) != 0) {
        mark(&result, 2u, YUDI_GMU31_CLK_READY_UNKNOWN,
             YUDI_GMU31_CLK_READY_REASON_READ_FAILED);
        mark_rest_unknown(&result, 3u, YUDI_GMU31_CLK_READY_REASON_NOT_RUN);
        result.outcome = YUDI_GMU31_CLK_READY_OUTCOME_READ_FAIL;
        finalize(&result);
        *out = result;
        return YUDI_GMU31_CLK_READY_ERR_READ;
    }
    ok = rcg_verdict(gmu_cmd, gmu_cfg, YUDI_GMU31_CLK_READY_GMU_ROW);
    mark(&result, 2u, ok ? YUDI_GMU31_CLK_READY_TRUE
                         : YUDI_GMU31_CLK_READY_FALSE,
         ok ? YUDI_GMU31_CLK_READY_REASON_NONE
            : YUDI_GMU31_CLK_READY_REASON_MISMATCH);

    /* Condition 4: HUB RCG plus the read-only divider. A zero divider is the
     * state stage12 saw while the ahb tap was still parked at CXO, so it is a
     * necessary (not sufficient) part of "the 150 MHz row took effect". */
    result.first_read[3] = result.read_count;
    if (read_word(read32, ctx, &result, 3u, YUDI_GMU31_CLK_READY_HUB_RCG_CMD,
                  &hub_cmd) != 0 ||
        read_word(read32, ctx, &result, 3u, YUDI_GMU31_CLK_READY_HUB_RCG_CFG,
                  &hub_cfg) != 0 ||
        read_word(read32, ctx, &result, 3u, YUDI_GMU31_CLK_READY_HUB_AHB_DIV,
                  &div) != 0) {
        mark(&result, 3u, YUDI_GMU31_CLK_READY_UNKNOWN,
             YUDI_GMU31_CLK_READY_REASON_READ_FAILED);
        mark_rest_unknown(&result, 4u, YUDI_GMU31_CLK_READY_REASON_NOT_RUN);
        result.outcome = YUDI_GMU31_CLK_READY_OUTCOME_READ_FAIL;
        finalize(&result);
        *out = result;
        return YUDI_GMU31_CLK_READY_ERR_READ;
    }
    ok = rcg_verdict(hub_cmd, hub_cfg, YUDI_GMU31_CLK_READY_HUB_ROW) &&
         div != 0u;
    mark(&result, 3u, ok ? YUDI_GMU31_CLK_READY_TRUE
                         : YUDI_GMU31_CLK_READY_FALSE,
         ok ? YUDI_GMU31_CLK_READY_REASON_NONE
            : YUDI_GMU31_CLK_READY_REASON_MISMATCH);

    /* Condition 5: the four in-bulk branch CBCRs. CLK_OFF is a live status;
     * bit0 is not used because this board does not keep it set. */
    result.first_read[4] = result.read_count;
    for (unsigned i = 0; i < 4u; ++i) {
        if (read_word(read32, ctx, &result, 4u, kReadOffsets[5u + i],
                      &cbc[i]) != 0) {
            mark(&result, 4u, YUDI_GMU31_CLK_READY_UNKNOWN,
                 YUDI_GMU31_CLK_READY_REASON_READ_FAILED);
            mark_rest_unknown(&result, 5u,
                              YUDI_GMU31_CLK_READY_REASON_NOT_RUN);
            result.outcome = YUDI_GMU31_CLK_READY_OUTCOME_READ_FAIL;
            finalize(&result);
            *out = result;
            return YUDI_GMU31_CLK_READY_ERR_READ;
        }
    }
    ok = 1;
    for (unsigned i = 0; i < 4u; ++i) {
        if ((cbc[i] & YUDI_GMU31_CLK_READY_CBCR_CLK_OFF) != 0u) ok = 0;
    }
    mark(&result, 4u, ok ? YUDI_GMU31_CLK_READY_TRUE
                         : YUDI_GMU31_CLK_READY_FALSE,
         ok ? YUDI_GMU31_CLK_READY_REASON_NONE
            : YUDI_GMU31_CLK_READY_REASON_MISMATCH);

    /* Condition 6: a real rate needs a debug-mux measurement, which is a
     * write. Read-only cannot close it. */
    mark(&result, 5u, YUDI_GMU31_CLK_READY_UNKNOWN,
         YUDI_GMU31_CLK_READY_REASON_WRITE_REQUIRED);

    result.outcome = YUDI_GMU31_CLK_READY_OUTCOME_PROBED;
    finalize(&result);
    *out = result;
    return YUDI_GMU31_CLK_READY_OK;
}

int yudi_gmu31_clock_ready_should_report(
    const YudiGmu31ClockReadyResult *result)
{
    uint32_t all = (1u << YUDI_GMU31_CLK_READY_COUNT) - 1u;

    if (!result) return 0;
    if (result->struct_version != YUDI_GMU31_CLK_READY_VERSION ||
        result->struct_size != (uint32_t)sizeof(*result))
        return 0;
    if (result->outcome != YUDI_GMU31_CLK_READY_OUTCOME_PROBED) return 0;
    /* Both the probe's own decision bit and a recomputation from the verdicts
     * must agree; either one being short is not a report. */
    if (result->report != 1u) return 0;
    if (result->true_mask != all || result->unknown_mask != 0u ||
        result->false_mask != 0u)
        return 0;
    for (unsigned i = 0; i < YUDI_GMU31_CLK_READY_COUNT; ++i) {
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
        if (result->reason[i] > YUDI_GMU31_CLK_READY_REASON_WINDOW_REJECTED)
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
    if (result->report != (t == (1u << YUDI_GMU31_CLK_READY_COUNT) - 1u ? 1u : 0u))
        return 0;
    *true_mask = t;
    *false_mask = f;
    *unknown_mask = u;
    return 1;
}

int yudi_gmu31_clock_ready_format(const YudiGmu31ClockReadyResult *result,
                                  char *buffer, size_t capacity,
                                  size_t *out_len)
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

    put_text(&w, "yudi-gmu31: clk-ready: window=");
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
            put_text(&w, "yudi-gmu31: clk-ready: cond=");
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
        }
    }

    put_char(&w, '\n');
    put_text(&w, "yudi-gmu31: clk-ready: ready=");
    put_char(&w, t == (1u << YUDI_GMU31_CLK_READY_COUNT) - 1u ? '1' : '0');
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
