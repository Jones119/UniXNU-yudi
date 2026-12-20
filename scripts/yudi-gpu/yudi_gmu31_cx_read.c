/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 CX read-only snapshot core. Freestanding: no libc, no IOKit, no
 * allocation, no global or static writable state, no write path. */
#include "yudi_gmu31_cx_read.h"

typedef struct {
    uint32_t offset;
    const char *name;
} CxEntry;

/* Contract order: GDSCR is read first as the power gate and appears once more
 * as entry 10, so the gate read and the snapshot read can be compared.
 * Offsets are relative to the resolved GMU window; the absolute address is
 * only ever window_base + offset inside the caller's mapping. */
static const CxEntry kEntries[YUDI_GMU31_CX_READ_COUNT] = {
    { 0x31318u, "gmu_rcg_cmd" },
    { 0x3131cu, "gmu_rcg_cfg" },
    { 0x313ecu, "hub_rcg_cmd" },
    { 0x313f0u, "hub_rcg_cfg" },
    { 0x31010u, "xo_rcg_cmd" },
    { 0x31014u, "xo_rcg_cfg" },
    { 0x3111cu, "ahb_cbcr" },
    { 0x31150u, "memnoc_gfx_cbcr" },
    { 0x31430u, "hub_ahb_div" },
    { 0x31108u, "cx_gdscr" },
};

typedef struct {
    char *buffer;
    size_t capacity;
    size_t length;
    unsigned overflow;
} BlockWriter;

static void zero_bytes(void *destination, size_t bytes)
{
    unsigned char *p = (unsigned char *)destination;

    for (size_t i = 0; i < bytes; ++i) p[i] = 0;
}

static void put_char(BlockWriter *w, char c)
{
    if (w->overflow) return;
    /* Keep one byte for the terminator. */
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

/* True only when the whole 32-bit window is representable and every fixed
 * offset is aligned and inside it. Checked before the first read. */
static int window_covers_entries(uint32_t window_base, uint32_t window_size)
{
    if (window_size == 0u || (window_base & 3u) != 0u || (window_size & 3u) != 0u)
        return 0;
    if ((uint64_t)window_base + (uint64_t)window_size > 0x100000000ull)
        return 0;
    for (unsigned i = 0; i < YUDI_GMU31_CX_READ_COUNT; ++i) {
        if ((kEntries[i].offset & 3u) != 0u) return 0;
        if ((uint64_t)kEntries[i].offset + 4u > (uint64_t)window_size)
            return 0;
    }
    if ((YUDI_GMU31_CX_READ_GDSCR_OFFSET & 3u) != 0u) return 0;
    if ((uint64_t)YUDI_GMU31_CX_READ_GDSCR_OFFSET + 4u > (uint64_t)window_size)
        return 0;
    return 1;
}

unsigned yudi_gmu31_cx_read_count(void)
{
    return YUDI_GMU31_CX_READ_COUNT;
}

uint32_t yudi_gmu31_cx_read_offset(unsigned index)
{
    return index < YUDI_GMU31_CX_READ_COUNT ? kEntries[index].offset : 0u;
}

const char *yudi_gmu31_cx_read_name(unsigned index)
{
    return index < YUDI_GMU31_CX_READ_COUNT ? kEntries[index].name : NULL;
}

int yudi_gmu31_cx_read_wanted(int present, int value)
{
    return present != 0 && value == 1 ? 1 : 0;
}

int yudi_gmu31_cx_read_window_matches_board(uint32_t window_base,
                                            uint32_t window_size)
{
    return window_base == YUDI_GMU31_CX_READ_WINDOW_BASE &&
                   window_size == YUDI_GMU31_CX_READ_WINDOW_SIZE
               ? 1
               : 0;
}

int yudi_gmu31_cx_read_once(uint32_t window_base, uint32_t window_size,
                            YudiGmu31CxReadState *state,
                            YudiGmu31CxRead32 read32, void *ctx,
                            YudiGmu31CxReadResult *out)
{
    uint32_t gdscr = 0;
    int rc;

    if (!out) return YUDI_GMU31_CX_READ_ERR_INPUT;
    zero_bytes(out, sizeof(*out));
    if (!state || !read32) return YUDI_GMU31_CX_READ_ERR_INPUT;
    if (state->struct_version != YUDI_GMU31_CX_READ_VERSION ||
        state->struct_size != (uint32_t)sizeof(*state))
        return YUDI_GMU31_CX_READ_ERR_INPUT;
    if (state->attempts != 0u) return YUDI_GMU31_CX_READ_ERR_REPEAT;
    if (!window_covers_entries(window_base, window_size))
        return YUDI_GMU31_CX_READ_ERR_WINDOW;

    out->window_base = window_base;
    out->window_size = window_size;
    /* The attempt is consumed here: the window is inside 32 bits and covers
     * every fixed offset, so from now on the decision is retained for this
     * boot instead of retried. */
    state->attempts = 1u;

    /* Fail closed on any window that is not the board window, with one named
     * line. No callback runs, so the glue can take this path without a
     * mapping. */
    if (!yudi_gmu31_cx_read_window_matches_board(window_base, window_size)) {
        out->outcome = YUDI_GMU31_CX_READ_OUTCOME_WINDOW_REJECTED;
        out->struct_version = YUDI_GMU31_CX_READ_VERSION;
        out->struct_size = (uint32_t)sizeof(*out);
        return YUDI_GMU31_CX_READ_OK;
    }

    rc = read32(ctx, YUDI_GMU31_CX_READ_GDSCR_OFFSET, &gdscr);
    if (rc) goto fail_read;
    out->gdscr = gdscr;
    if ((gdscr & YUDI_GMU31_CX_READ_GDSCR_POWER_ON) == 0u) {
        out->powered = 0u;
        out->outcome = YUDI_GMU31_CX_READ_OUTCOME_SKIPPED;
        out->read_mask = 0u;
        out->struct_version = YUDI_GMU31_CX_READ_VERSION;
        out->struct_size = (uint32_t)sizeof(*out);
        return YUDI_GMU31_CX_READ_OK;
    }
    out->powered = 1u;

    for (unsigned i = 0; i < YUDI_GMU31_CX_READ_COUNT; ++i) {
        uint32_t value = 0;

        rc = read32(ctx, kEntries[i].offset, &value);
        if (rc) goto fail_read;
        out->value[i] = value;
        out->read_mask |= 1u << i;
    }

    out->outcome = YUDI_GMU31_CX_READ_OUTCOME_READ;
    out->struct_version = YUDI_GMU31_CX_READ_VERSION;
    out->struct_size = (uint32_t)sizeof(*out);
    return YUDI_GMU31_CX_READ_OK;

fail_read:
    /* No outcome and no partial entry lines: the formatter refuses this
     * record, so a failed read can never be printed as a value. */
    out->outcome = YUDI_GMU31_CX_READ_OUTCOME_NONE;
    out->struct_version = YUDI_GMU31_CX_READ_VERSION;
    out->struct_size = (uint32_t)sizeof(*out);
    return YUDI_GMU31_CX_READ_ERR_READ;
}

static int fail_clear(char *buffer, size_t capacity, int code)
{
    if (buffer && capacity) zero_bytes(buffer, capacity);
    return code;
}

int yudi_gmu31_cx_read_format(const YudiGmu31CxReadResult *result,
                              char *buffer, size_t capacity, size_t *out_len)
{
    BlockWriter w;

    if (out_len) *out_len = 0;
    if (!buffer || capacity < 2u)
        return fail_clear(buffer, capacity, YUDI_GMU31_CX_READ_ERR_INPUT);
    if (!result)
        return fail_clear(buffer, capacity, YUDI_GMU31_CX_READ_ERR_INPUT);
    if (result->struct_version != YUDI_GMU31_CX_READ_VERSION ||
        result->struct_size != (uint32_t)sizeof(*result))
        return fail_clear(buffer, capacity, YUDI_GMU31_CX_READ_ERR_INPUT);
    if (result->outcome == YUDI_GMU31_CX_READ_OUTCOME_WINDOW_REJECTED) {
        if (result->powered != 0u || result->read_mask != 0u)
            return fail_clear(buffer, capacity, YUDI_GMU31_CX_READ_ERR_INPUT);
    } else if (result->outcome == YUDI_GMU31_CX_READ_OUTCOME_SKIPPED) {
        if (result->powered != 0u || result->read_mask != 0u ||
            !yudi_gmu31_cx_read_window_matches_board(result->window_base,
                                                     result->window_size))
            return fail_clear(buffer, capacity, YUDI_GMU31_CX_READ_ERR_INPUT);
    } else if (result->outcome == YUDI_GMU31_CX_READ_OUTCOME_READ) {
        if (result->powered != 1u ||
            result->read_mask != (1u << YUDI_GMU31_CX_READ_COUNT) - 1u ||
            !yudi_gmu31_cx_read_window_matches_board(result->window_base,
                                                     result->window_size))
            return fail_clear(buffer, capacity, YUDI_GMU31_CX_READ_ERR_INPUT);
    } else {
        return fail_clear(buffer, capacity, YUDI_GMU31_CX_READ_ERR_INPUT);
    }

    w.buffer = buffer;
    w.capacity = capacity;
    w.length = 0;
    w.overflow = 0u;

    put_text(&w, "yudi-gmu31: cx-read: window=");
    put_hex32(&w, result->window_base);
    if (result->outcome == YUDI_GMU31_CX_READ_OUTCOME_WINDOW_REJECTED) {
        put_char(&w, '+');
        put_hex32(&w, result->window_size);
        put_text(&w, " rejected expected=");
        put_hex32(&w, YUDI_GMU31_CX_READ_WINDOW_BASE);
        put_char(&w, '+');
        put_hex32(&w, YUDI_GMU31_CX_READ_WINDOW_SIZE);
    } else {
        put_text(&w, " gdscr=");
        put_hex32(&w, result->gdscr);
    }
    if (result->outcome == YUDI_GMU31_CX_READ_OUTCOME_SKIPPED) {
        put_text(&w, " powered=0 skip");
    } else if (result->outcome == YUDI_GMU31_CX_READ_OUTCOME_READ) {
        put_text(&w, " powered=1");
        for (unsigned i = 0; i < YUDI_GMU31_CX_READ_COUNT; ++i) {
            put_char(&w, '\n');
            put_text(&w, "yudi-gmu31: cx-read: ");
            put_text(&w, kEntries[i].name);
            put_char(&w, '=');
            put_hex32(&w, result->value[i]);
        }
    }

    if (w.overflow) return fail_clear(buffer, capacity, YUDI_GMU31_CX_READ_ERR_SPACE);
    buffer[w.length] = '\0';
    if (out_len) *out_len = w.length;
    return YUDI_GMU31_CX_READ_OK;
}
