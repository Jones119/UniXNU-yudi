/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 CLOCK read-only observation extension. Freestanding: no libc, no
 * IOKit, no allocation, no global or static writable state, no write and no
 * delay path, no owner report. */
#include "yudi_gmu31_clk_read_ext.h"

typedef struct {
    const char *name;
    const char *reg;
} ItemMeta;

/* Contract order. Item 3 names a GCC offset in its label; that offset is only
 * ever handed to the GCC callback, never to the GPUCC one. */
static const ItemMeta kItems[YUDI_GMU31_CLK_READ_EXT_COUNT] = {
    { "gx-gdscr", "win+0x0003105c" },
    { "cx-hw-ctrl", "win+0x0003153c" },
    { "gcc-gpll0-branch", "gcc+0x00062000" },
};

/* Eight entries so the formatter's index mask can never leave the array even
 * for a record that record_consistent() will refuse anyway. */
static const char *const kStateNames[8] = {
    "none", "stable", "changing", "read-failed", "unread", NULL, NULL, NULL,
};

static const char *const kReasonNames[8] = {
    "none",
    "no-gcc-window",
    "non-board-window",
    "read-failed",
    "window-rejected",
    NULL,
    NULL,
    NULL,
};

/* The two GPUCC offsets, in contract order. Item 3 is not in this table: it is
 * GCC-relative and must never reach the GPUCC callback. */
static const uint32_t kGpuOffsets[2] = {
    YUDI_GMU31_CLK_READ_EXT_GX_GDSCR,
    YUDI_GMU31_CLK_READ_EXT_CX_HW_CTRL,
};

static void zero_bytes(void *destination, size_t bytes)
{
    unsigned char *p = (unsigned char *)destination;

    for (size_t i = 0; i < bytes; ++i) p[i] = 0;
}

unsigned yudi_gmu31_clk_read_ext_count(void)
{
    return YUDI_GMU31_CLK_READ_EXT_COUNT;
}

const char *yudi_gmu31_clk_read_ext_name(unsigned index)
{
    return index < YUDI_GMU31_CLK_READ_EXT_COUNT ? kItems[index].name : NULL;
}

const char *yudi_gmu31_clk_read_ext_register(unsigned index)
{
    return index < YUDI_GMU31_CLK_READ_EXT_COUNT ? kItems[index].reg : NULL;
}

int yudi_gmu31_clk_read_ext_wanted(int present, int value)
{
    return present == 1 && value >= YUDI_GMU31_CLK_READ_EXT_MIN_MODE &&
                   value <= YUDI_GMU31_CLK_READ_EXT_MAX_MODE
               ? 1
               : 0;
}

int yudi_gmu31_clk_read_ext_window_matches_board(uint32_t window_base,
                                                 uint32_t window_size)
{
    return window_base == YUDI_GMU31_CLK_READ_EXT_WINDOW_BASE &&
                   window_size == YUDI_GMU31_CLK_READ_EXT_WINDOW_SIZE
               ? 1
               : 0;
}

/* True only when the whole 32-bit window is representable and every GPUCC
 * read offset is aligned and inside it. Checked before the first read. */
static int window_covers_offsets(uint32_t window_base, uint32_t window_size)
{
    if (window_size == 0u || (window_base & 3u) != 0u ||
        (window_size & 3u) != 0u)
        return 0;
    if ((uint64_t)window_base + (uint64_t)window_size > 0x100000000ull)
        return 0;
    for (size_t i = 0; i < sizeof(kGpuOffsets) / sizeof(kGpuOffsets[0]); ++i) {
        if ((kGpuOffsets[i] & 3u) != 0u) return 0;
        if ((uint64_t)kGpuOffsets[i] + 4u > (uint64_t)window_size) return 0;
    }
    return 1;
}

/* The GCC base/size tuple must be the board one: a syscon node is not a
 * generic window, so any other tuple is refused before a read. */
static int gcc_window_ok(uint32_t gcc_base, uint32_t gcc_size)
{
    uint32_t offset = YUDI_GMU31_CLK_READ_EXT_GCC_GPLL0_BRANCH;

    if (gcc_base != YUDI_GMU31_CLK_READ_EXT_GCC_BASE ||
        gcc_size != YUDI_GMU31_CLK_READ_EXT_GCC_SIZE)
        return 0;
    if ((offset & 3u) != 0u) return 0;
    if ((uint64_t)offset + 4u > (uint64_t)gcc_size) return 0;
    return 1;
}

static void mark(YudiGmu31ClkReadExtResult *out, unsigned item,
                 uint32_t state, uint32_t reason)
{
    out->state[item] = state;
    out->reason[item] = reason;
}

/* Samples one item exactly SAMPLES times. A failed callback stops this item,
 * retains the samples already read and returns 1; the caller keeps going with
 * the next item because the three items are independent observations. */
static int sample_item(YudiGmu31ClkReadExtRead32 read, void *ctx,
                       YudiGmu31ClkReadExtResult *out, unsigned item,
                       uint32_t offset)
{
    for (unsigned i = 0; i < YUDI_GMU31_CLK_READ_EXT_SAMPLES; ++i) {
        uint32_t word = 0;

        if (read(ctx, offset, &word) != 0) {
            mark(out, item, YUDI_GMU31_CLK_READ_EXT_READ_FAILED,
                 YUDI_GMU31_CLK_READ_EXT_REASON_READ_FAILED);
            return 1;
        }
        out->sample[item][i] = word;
        ++out->read_len[item];
        ++out->reads;
    }
    return 0;
}

/* Only called for an item with all three samples read: a stable zero is a
 * verdict, and a changing word is never folded into it. */
static void classify(YudiGmu31ClkReadExtResult *out, unsigned item)
{
    uint32_t first = out->sample[item][0];
    int equal = 1;

    for (unsigned i = 1; i < YUDI_GMU31_CLK_READ_EXT_SAMPLES; ++i) {
        if (out->sample[item][i] != first) equal = 0;
    }
    mark(out, item,
         equal ? YUDI_GMU31_CLK_READ_EXT_STABLE
               : YUDI_GMU31_CLK_READ_EXT_CHANGING,
         YUDI_GMU31_CLK_READ_EXT_REASON_NONE);
}

static int probe_impl(uint32_t window_base, uint32_t window_size,
                      uint32_t gcc_base, uint32_t gcc_size,
                      YudiGmu31ClkReadExtState *state,
                      YudiGmu31ClkReadExtRead32 read32, void *ctx,
                      YudiGmu31ClkReadExtRead32 gcc_read, void *gcc_ctx,
                      YudiGmu31ClkReadExtResult *out)
{
    int failed = 0;
    int gcc_failed = 0;

    if (!state || !read32 || !out) return YUDI_GMU31_CLK_READ_EXT_ERR_INPUT;
    if (state->struct_version != YUDI_GMU31_CLK_READ_EXT_VERSION ||
        state->struct_size != (uint32_t)sizeof(*state))
        return YUDI_GMU31_CLK_READ_EXT_ERR_INPUT;

    /* Written in place: a local copy of this struct turns into a memcpy import
     * in the freestanding arm64 object, which the arm64 gate forbids. */
    zero_bytes(out, sizeof(*out));
    out->struct_version = YUDI_GMU31_CLK_READ_EXT_VERSION;
    out->struct_size = (uint32_t)sizeof(*out);
    out->window_base = window_base;
    out->window_size = window_size;
    out->gcc_base = gcc_base;
    out->gcc_size = gcc_size;
    out->gcc_present = gcc_read ? 1u : 0u;

    if (!window_covers_offsets(window_base, window_size)) {
        zero_bytes(out, sizeof(*out));
        return YUDI_GMU31_CLK_READ_EXT_ERR_WINDOW;
    }
    if (state->attempts != 0u) {
        zero_bytes(out, sizeof(*out));
        return YUDI_GMU31_CLK_READ_EXT_ERR_REPEAT;
    }
    state->attempts = 1u;

    /* Not the board window: one refused record, no read, no mapping upstream.
     * The offsets would be wrong for any other window, so this is a refusal,
     * not an UNREAD per item. */
    if (!yudi_gmu31_clk_read_ext_window_matches_board(window_base,
                                                      window_size)) {
        out->outcome = YUDI_GMU31_CLK_READ_EXT_OUTCOME_WINDOW_REJECTED;
        for (unsigned i = 0; i < YUDI_GMU31_CLK_READ_EXT_COUNT; ++i)
            mark(out, i, YUDI_GMU31_CLK_READ_EXT_UNREAD,
                 YUDI_GMU31_CLK_READ_EXT_REASON_WINDOW_REJECTED);
        return YUDI_GMU31_CLK_READ_EXT_OK;
    }

    /* Items 1 and 2: GX GDSCR and CX HW_CTRL, read-only, in contract order. */
    for (unsigned item = 0; item < 2u; ++item) {
        if (sample_item(read32, ctx, out, item, kGpuOffsets[item]) != 0) {
            failed = 1;
            continue;
        }
        classify(out, item);
    }

    /* Item 3: GCC GPLL0 branch requests. A missing or non-board GCC window is
     * not a failed read: the item is unread with a named reason and zero GCC
     * reads, and the two GPUCC items keep their verdicts. */
    if (!gcc_read) {
        mark(out, 2u, YUDI_GMU31_CLK_READ_EXT_UNREAD,
             YUDI_GMU31_CLK_READ_EXT_REASON_NO_GCC_WINDOW);
    } else if (!gcc_window_ok(gcc_base, gcc_size)) {
        mark(out, 2u, YUDI_GMU31_CLK_READ_EXT_UNREAD,
             YUDI_GMU31_CLK_READ_EXT_REASON_NON_BOARD_WINDOW);
    } else {
        gcc_failed = sample_item(gcc_read, gcc_ctx, out, 2u,
                                 YUDI_GMU31_CLK_READ_EXT_GCC_GPLL0_BRANCH);
        if (!gcc_failed) classify(out, 2u);
        else failed = 1;
    }

    out->outcome = failed ? YUDI_GMU31_CLK_READ_EXT_OUTCOME_READ_FAIL
                          : YUDI_GMU31_CLK_READ_EXT_OUTCOME_SAMPLED;
    return failed ? YUDI_GMU31_CLK_READ_EXT_ERR_READ
                  : YUDI_GMU31_CLK_READ_EXT_OK;
}

int yudi_gmu31_clk_read_ext_probe_once(
    uint32_t window_base, uint32_t window_size, uint32_t gcc_base,
    uint32_t gcc_size, YudiGmu31ClkReadExtState *state,
    YudiGmu31ClkReadExtRead32 read32, void *ctx,
    YudiGmu31ClkReadExtRead32 gcc_read, void *gcc_ctx,
    YudiGmu31ClkReadExtResult *out)
{
    return probe_impl(window_base, window_size, gcc_base, gcc_size, state,
                      read32, ctx, gcc_read, gcc_ctx, out);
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

static void put_dec(BlockWriter *w, uint32_t value)
{
    char digits[11];
    unsigned count = 0;

    if (value == 0u) {
        put_char(w, '0');
        return;
    }
    while (value != 0u) {
        digits[count++] = (char)('0' + (value % 10u));
        value /= 10u;
    }
    while (count != 0u) put_char(w, digits[--count]);
}

/* Re-decodes every verdict from its stored samples and requires the record to
 * agree, so a doctored record cannot be formatted into a plausible log. This is
 * also what keeps `changing` from being printed as `stable`: the samples
 * decide, not the stored label. */
static int record_consistent(const YudiGmu31ClkReadExtResult *result,
                             uint32_t *stable_mask, uint32_t *changing_mask,
                             uint32_t *failed_mask, uint32_t *unread_mask)
{
    uint32_t s = 0, c = 0, f = 0, u = 0;
    uint32_t total = 0;

    for (unsigned i = 0; i < YUDI_GMU31_CLK_READ_EXT_COUNT; ++i) {
        uint32_t len = result->read_len[i];
        int equal = 1;

        if (len > YUDI_GMU31_CLK_READ_EXT_SAMPLES) return 0;
        if (result->reason[i] >
            YUDI_GMU31_CLK_READ_EXT_REASON_WINDOW_REJECTED)
            return 0;
        for (unsigned k = 1; k < len; ++k) {
            if (result->sample[i][k] != result->sample[i][0]) equal = 0;
        }
        switch (result->state[i]) {
        case YUDI_GMU31_CLK_READ_EXT_STABLE:
            if (len != YUDI_GMU31_CLK_READ_EXT_SAMPLES || !equal) return 0;
            s |= 1u << i;
            break;
        case YUDI_GMU31_CLK_READ_EXT_CHANGING:
            if (len != YUDI_GMU31_CLK_READ_EXT_SAMPLES || equal) return 0;
            c |= 1u << i;
            break;
        case YUDI_GMU31_CLK_READ_EXT_READ_FAILED:
            if (len >= YUDI_GMU31_CLK_READ_EXT_SAMPLES ||
                result->reason[i] !=
                    YUDI_GMU31_CLK_READ_EXT_REASON_READ_FAILED)
                return 0;
            f |= 1u << i;
            break;
        case YUDI_GMU31_CLK_READ_EXT_UNREAD:
            if (len != 0u) return 0;
            if (result->reason[i] !=
                    YUDI_GMU31_CLK_READ_EXT_REASON_NO_GCC_WINDOW &&
                result->reason[i] !=
                    YUDI_GMU31_CLK_READ_EXT_REASON_NON_BOARD_WINDOW &&
                result->reason[i] !=
                    YUDI_GMU31_CLK_READ_EXT_REASON_WINDOW_REJECTED)
                return 0;
            u |= 1u << i;
            break;
        default:
            return 0;
        }
        total += len;
    }
    if (total != result->reads) return 0;
    if (result->reads > YUDI_GMU31_CLK_READ_EXT_READS) return 0;

    /* The GCC item's unread reasons must match the recorded window state. */
    if (result->state[2] == YUDI_GMU31_CLK_READ_EXT_UNREAD &&
        result->reason[2] == YUDI_GMU31_CLK_READ_EXT_REASON_NO_GCC_WINDOW &&
        result->gcc_present != 0u)
        return 0;
    if (result->state[2] == YUDI_GMU31_CLK_READ_EXT_UNREAD &&
        result->reason[2] == YUDI_GMU31_CLK_READ_EXT_REASON_NON_BOARD_WINDOW &&
        result->gcc_present != 1u)
        return 0;

    switch (result->outcome) {
    case YUDI_GMU31_CLK_READ_EXT_OUTCOME_SAMPLED:
        /* An unread item (no GCC window) is allowed: the two GPUCC items were
         * still sampled. A failed sample is not. */
        if (f != 0u) return 0;
        break;
    case YUDI_GMU31_CLK_READ_EXT_OUTCOME_READ_FAIL:
        if (f == 0u) return 0;
        break;
    case YUDI_GMU31_CLK_READ_EXT_OUTCOME_WINDOW_REJECTED:
        if (result->reads != 0u || u != ((1u << YUDI_GMU31_CLK_READ_EXT_COUNT) - 1u))
            return 0;
        for (unsigned i = 0; i < YUDI_GMU31_CLK_READ_EXT_COUNT; ++i) {
            if (result->reason[i] !=
                YUDI_GMU31_CLK_READ_EXT_REASON_WINDOW_REJECTED)
                return 0;
        }
        break;
    default:
        return 0;
    }

    *stable_mask = s;
    *changing_mask = c;
    *failed_mask = f;
    *unread_mask = u;
    return 1;
}

int yudi_gmu31_clk_read_ext_format(const YudiGmu31ClkReadExtResult *result,
                                   char *buffer, size_t capacity,
                                   size_t *out_len)
{
    BlockWriter w;
    uint32_t s = 0, c = 0, f = 0, u = 0;

    if (!buffer || capacity == 0u) return YUDI_GMU31_CLK_READ_EXT_ERR_INPUT;
    zero_bytes(buffer, capacity);
    if (out_len) *out_len = 0u;
    if (!result) return YUDI_GMU31_CLK_READ_EXT_ERR_INPUT;
    if (result->struct_version != YUDI_GMU31_CLK_READ_EXT_VERSION ||
        result->struct_size != (uint32_t)sizeof(*result))
        return YUDI_GMU31_CLK_READ_EXT_ERR_INPUT;
    if (result->outcome == YUDI_GMU31_CLK_READ_EXT_OUTCOME_NONE)
        return YUDI_GMU31_CLK_READ_EXT_ERR_INPUT;
    if (!record_consistent(result, &s, &c, &f, &u))
        return YUDI_GMU31_CLK_READ_EXT_ERR_INPUT;

    w.buffer = buffer;
    w.capacity = capacity;
    w.length = 0u;
    w.overflow = 0u;

    put_text(&w, "yudi-gmu31: clk-read-ext: window=");
    put_hex(&w, result->window_base, 8u);
    put_char(&w, '+');
    put_hex(&w, result->window_size, 8u);
    if (result->outcome == YUDI_GMU31_CLK_READ_EXT_OUTCOME_WINDOW_REJECTED) {
        put_text(&w, " rejected expected=");
        put_hex(&w, YUDI_GMU31_CLK_READ_EXT_WINDOW_BASE, 8u);
        put_char(&w, '+');
        put_hex(&w, YUDI_GMU31_CLK_READ_EXT_WINDOW_SIZE, 8u);
    } else {
        put_text(&w, " gcc=");
        if (result->gcc_present) {
            put_hex(&w, result->gcc_base, 8u);
            put_char(&w, '+');
            put_hex(&w, result->gcc_size, 8u);
        } else {
            put_text(&w, "none");
        }
    }

    if (result->outcome != YUDI_GMU31_CLK_READ_EXT_OUTCOME_WINDOW_REJECTED) {
        for (unsigned i = 0; i < YUDI_GMU31_CLK_READ_EXT_COUNT; ++i) {
            put_char(&w, '\n');
            put_text(&w, "yudi-gmu31: clk-read-ext: item=");
            put_char(&w, (char)('1' + i));
            put_text(&w, " name=");
            put_text(&w, kItems[i].name);
            put_text(&w, " reg=");
            put_text(&w, kItems[i].reg);
            for (unsigned k = 0; k < YUDI_GMU31_CLK_READ_EXT_SAMPLES; ++k) {
                put_text(&w, k == 0u ? " s0=" : k == 1u ? " s1=" : " s2=");
                if (k < result->read_len[i])
                    put_hex(&w, result->sample[i][k], 8u);
                else
                    put_text(&w, "UNREAD");
            }
            put_text(&w, " state=");
            put_text(&w, kStateNames[result->state[i] & 7u]);
            put_text(&w, " reason=");
            put_text(&w, kReasonNames[result->reason[i] & 7u]);
        }
    }

    put_char(&w, '\n');
    put_text(&w, "yudi-gmu31: clk-read-ext: items=3 reads=");
    put_dec(&w, result->reads);
    put_text(&w, " stable=");
    put_hex(&w, s, 1u);
    put_text(&w, " changing=");
    put_hex(&w, c, 1u);
    put_text(&w, " read-failed=");
    put_hex(&w, f, 1u);
    put_text(&w, " unread=");
    put_hex(&w, u, 1u);

    if (w.overflow) {
        zero_bytes(buffer, capacity);
        return YUDI_GMU31_CLK_READ_EXT_ERR_SPACE;
    }
    buffer[w.length] = '\0';
    if (out_len) *out_len = w.length;
    return YUDI_GMU31_CLK_READ_EXT_OK;
}
