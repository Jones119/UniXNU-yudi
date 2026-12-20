/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 CX diting-style enable core. Freestanding: no libc, no IOKit, no
 * allocation, no global or static writable state. The only store in the whole
 * path goes through the caller's write32 callback, once, at GDSCR. */
#include "yudi_gmu31_cx_enable.h"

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

static int offset_fits(uint32_t window_size, uint32_t offset)
{
    if ((offset & 3u) != 0u) return 0;
    return (uint64_t)offset + 4u <= (uint64_t)window_size;
}

/* Every offset this module can touch must be aligned and inside the resolved
 * window before the first callback. The ten entry offsets come from the
 * read-only core, so the two modules cannot drift apart. */
static int window_is_sane(uint32_t window_base, uint32_t window_size)
{
    if (window_size == 0u || (window_base & 3u) != 0u ||
        (window_size & 3u) != 0u)
        return 0;
    if ((uint64_t)window_base + (uint64_t)window_size > 0x100000000ull)
        return 0;
    if (!offset_fits(window_size, YUDI_GMU31_CX_EN_GDSCR_OFFSET)) return 0;
    if (!offset_fits(window_size, YUDI_GMU31_CX_EN_HW_CTRL_OFFSET)) return 0;
    for (unsigned i = 0; i < yudi_gmu31_cx_read_count(); ++i)
        if (!offset_fits(window_size, yudi_gmu31_cx_read_offset(i))) return 0;
    return 1;
}

static void stamp_result(YudiGmu31CxEnableResult *out)
{
    out->struct_version = YUDI_GMU31_CX_EN_VERSION;
    out->struct_size = (uint32_t)sizeof(*out);
}

int yudi_gmu31_cx_enable_mode(int present, int value)
{
    if (!present) return YUDI_GMU31_CX_EN_MODE_OFF;
    if (value == 1) return YUDI_GMU31_CX_EN_MODE_READ_ONLY;
    if (value == 2) return YUDI_GMU31_CX_EN_MODE_ENABLE;
    return YUDI_GMU31_CX_EN_MODE_OFF;
}

uint32_t yudi_gmu31_cx_enable_write_value(uint32_t before)
{
    /* Read-modify-write: clear SW_COLLAPSE, set CLK_DIS_WAIT = 8, keep every
     * other bit of the value that was just read (including HW_CONTROL, the
     * EN_*_WAIT nibbles, retain and PWR_ON). */
    return (before & ~(uint32_t)YUDI_GMU31_CX_EN_WRITE_MASK) |
           (YUDI_GMU31_CX_EN_CLK_DIS_WAIT_VALUE
            << YUDI_GMU31_CX_EN_CLK_DIS_WAIT_SHIFT);
}

int yudi_gmu31_cx_enable_once(uint32_t window_base, uint32_t window_size,
                              YudiGmu31CxEnableState *state,
                              const YudiGmu31CxEnableOps *ops,
                              YudiGmu31CxEnableResult *out)
{
    uint32_t gdscr_before = 0;
    uint32_t hw_ctrl = 0;
    uint32_t write_value;
    int rc;

    if (!out) return YUDI_GMU31_CX_EN_ERR_INPUT;
    zero_bytes(out, sizeof(*out));
    if (!state || !ops || !ops->read32 || !ops->write32 || !ops->delay_us)
        return YUDI_GMU31_CX_EN_ERR_INPUT;
    if (state->struct_version != YUDI_GMU31_CX_EN_VERSION ||
        state->struct_size != (uint32_t)sizeof(*state))
        return YUDI_GMU31_CX_EN_ERR_INPUT;
    if (state->attempts != 0u) return YUDI_GMU31_CX_EN_ERR_REPEAT;
    if (!window_is_sane(window_base, window_size))
        return YUDI_GMU31_CX_EN_ERR_WINDOW;

    out->window_base = window_base;
    out->window_size = window_size;
    /* Consumed here: from this point the decision (including busy, timeout and
     * a failed read) is retained for the rest of the boot. */
    state->attempts = 1u;

    if (!yudi_gmu31_cx_read_window_matches_board(window_base, window_size)) {
        out->outcome = YUDI_GMU31_CX_EN_OUTCOME_WINDOW_REJECTED;
        stamp_result(out);
        return YUDI_GMU31_CX_EN_OK;
    }

    rc = ops->read32(ops->ctx, YUDI_GMU31_CX_EN_GDSCR_OFFSET, &gdscr_before);
    if (rc) {
        out->outcome = YUDI_GMU31_CX_EN_OUTCOME_NONE;
        stamp_result(out);
        return YUDI_GMU31_CX_EN_ERR_READ;
    }
    out->gdscr_before = gdscr_before;

    /* Hardware owns the domain: report and leave every register untouched. */
    if ((gdscr_before & YUDI_GMU31_CX_EN_HW_CONTROL) != 0u) {
        out->outcome = YUDI_GMU31_CX_EN_OUTCOME_BUSY;
        out->writes = 0u;
        out->polls = 0u;
        stamp_result(out);
        return YUDI_GMU31_CX_EN_OK;
    }

    /* Two settled-state gates, same order and same meaning as the existing
     * yudi_cx_gdsc_enable() (-3 powered, -4 already out of collapse). Both
     * consume the single attempt and do nothing else: the GDSCR read above is
     * the only read on this path, and there is no write, poll or delay. PWR_ON
     * comes first because a powered domain that also reads bit0=0 (e.g.
     * 0xf822f000) satisfies both tests, exactly like that core returning -3
     * before -4. */
    if ((gdscr_before & YUDI_GMU31_CX_EN_PWR_ON) != 0u) {
        out->outcome = YUDI_GMU31_CX_EN_OUTCOME_ALREADY_ON;
        stamp_result(out);
        return YUDI_GMU31_CX_EN_OK;
    }
    if ((gdscr_before & YUDI_GMU31_CX_EN_SW_COLLAPSE) == 0u) {
        out->outcome = YUDI_GMU31_CX_EN_OUTCOME_ALREADY_OUT;
        stamp_result(out);
        return YUDI_GMU31_CX_EN_OK;
    }

    /* Pre-write observation of the authoritative status register. */
    rc = ops->read32(ops->ctx, YUDI_GMU31_CX_EN_HW_CTRL_OFFSET, &hw_ctrl);
    if (rc) {
        out->outcome = YUDI_GMU31_CX_EN_OUTCOME_NONE;
        stamp_result(out);
        return YUDI_GMU31_CX_EN_ERR_READ;
    }
    out->hw_ctrl_before = hw_ctrl;

    write_value = yudi_gmu31_cx_enable_write_value(gdscr_before);
    rc = ops->write32(ops->ctx, YUDI_GMU31_CX_EN_GDSCR_OFFSET, write_value);
    if (rc) {
        /* The callback refused, so this module cannot claim a write happened.
         * No poll, no entry read, no retry. */
        out->outcome = YUDI_GMU31_CX_EN_OUTCOME_NONE;
        stamp_result(out);
        return YUDI_GMU31_CX_EN_ERR_WRITE;
    }
    out->writes = 1u;
    out->gdscr_write = write_value;

    ops->delay_us(ops->ctx, YUDI_GMU31_CX_EN_ENABLE_DELAY_US);
    out->delays_us += YUDI_GMU31_CX_EN_ENABLE_DELAY_US;

    for (uint32_t poll = 0; poll < YUDI_GMU31_CX_EN_POLL_LIMIT; ++poll) {
        rc = ops->read32(ops->ctx, YUDI_GMU31_CX_EN_HW_CTRL_OFFSET, &hw_ctrl);
        if (rc) break;
        out->hw_ctrl_final = hw_ctrl;
        out->polls = poll + 1u;
        if ((hw_ctrl & YUDI_GMU31_CX_EN_PWR_ON) != 0u) break;
        /* No delay after the final failed poll: the poll cap is also the delay
         * cap, so a timed-out attempt spends 1 us settle plus 999 intervals and
         * delays_us can never exceed YUDI_GMU31_CX_EN_POLL_LIMIT. */
        if (poll + 1u < YUDI_GMU31_CX_EN_POLL_LIMIT) {
            ops->delay_us(ops->ctx, YUDI_GMU31_CX_EN_POLL_INTERVAL_US);
            out->delays_us += YUDI_GMU31_CX_EN_POLL_INTERVAL_US;
        }
    }

    if (rc || (hw_ctrl & YUDI_GMU31_CX_EN_PWR_ON) == 0u) {
        /* Poisoned: the write is already in flight and nothing else is read or
         * written, so a stuck domain is never poked a second time. */
        out->outcome = rc ? YUDI_GMU31_CX_EN_OUTCOME_READ_FAIL
                          : YUDI_GMU31_CX_EN_OUTCOME_TIMEOUT;
        stamp_result(out);
        return rc ? YUDI_GMU31_CX_EN_ERR_READ : YUDI_GMU31_CX_EN_ERR_TIMEOUT;
    }

    rc = ops->read32(ops->ctx, YUDI_GMU31_CX_EN_GDSCR_OFFSET, &out->gdscr_after);
    if (rc) {
        out->outcome = YUDI_GMU31_CX_EN_OUTCOME_READ_FAIL;
        stamp_result(out);
        return YUDI_GMU31_CX_EN_ERR_READ;
    }

    for (unsigned i = 0; i < yudi_gmu31_cx_read_count(); ++i) {
        uint32_t value = 0;

        rc = ops->read32(ops->ctx, yudi_gmu31_cx_read_offset(i), &value);
        if (rc) {
            out->outcome = YUDI_GMU31_CX_EN_OUTCOME_READ_FAIL;
            stamp_result(out);
            return YUDI_GMU31_CX_EN_ERR_READ;
        }
        out->value[i] = value;
        out->read_mask |= 1u << i;
    }

    out->outcome = YUDI_GMU31_CX_EN_OUTCOME_ENABLED;
    stamp_result(out);
    return YUDI_GMU31_CX_EN_OK;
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

int yudi_gmu31_cx_enable_format(const YudiGmu31CxEnableResult *result,
                                char *buffer, size_t capacity,
                                size_t *out_len)
{
    const uint32_t all_entries = (1u << YUDI_GMU31_CX_READ_COUNT) - 1u;
    BlockWriter w;

    if (out_len) *out_len = 0;
    if (!buffer || capacity < 2u)
        return fail_clear(buffer, capacity, YUDI_GMU31_CX_EN_ERR_INPUT);
    if (!result)
        return fail_clear(buffer, capacity, YUDI_GMU31_CX_EN_ERR_INPUT);
    if (result->struct_version != YUDI_GMU31_CX_EN_VERSION ||
        result->struct_size != (uint32_t)sizeof(*result))
        return fail_clear(buffer, capacity, YUDI_GMU31_CX_EN_ERR_INPUT);

    switch (result->outcome) {
    case YUDI_GMU31_CX_EN_OUTCOME_WINDOW_REJECTED:
        if (result->writes != 0u || result->polls != 0u ||
            result->read_mask != 0u)
            return fail_clear(buffer, capacity, YUDI_GMU31_CX_EN_ERR_INPUT);
        break;
    case YUDI_GMU31_CX_EN_OUTCOME_BUSY:
        /* The whole point of the busy line: nothing was written, nothing was
         * polled and no entry was read. */
        if (result->writes != 0u || result->polls != 0u ||
            result->read_mask != 0u || result->delays_us != 0u ||
            (result->gdscr_before & YUDI_GMU31_CX_EN_HW_CONTROL) == 0u)
            return fail_clear(buffer, capacity, YUDI_GMU31_CX_EN_ERR_INPUT);
        break;
    case YUDI_GMU31_CX_EN_OUTCOME_ALREADY_ON:
        /* Powered already: the same zero-work contract as busy, and the record
         * must carry the PWR_ON bit it claims. */
        if (result->writes != 0u || result->polls != 0u ||
            result->read_mask != 0u || result->delays_us != 0u ||
            (result->gdscr_before & YUDI_GMU31_CX_EN_PWR_ON) == 0u)
            return fail_clear(buffer, capacity, YUDI_GMU31_CX_EN_ERR_INPUT);
        break;
    case YUDI_GMU31_CX_EN_OUTCOME_ALREADY_OUT:
        /* Collapse already clear: zero work, SW_COLLAPSE really clear and not
         * powered, or this record would have been already-on. */
        if (result->writes != 0u || result->polls != 0u ||
            result->read_mask != 0u || result->delays_us != 0u ||
            (result->gdscr_before & YUDI_GMU31_CX_EN_SW_COLLAPSE) != 0u ||
            (result->gdscr_before & YUDI_GMU31_CX_EN_PWR_ON) != 0u)
            return fail_clear(buffer, capacity, YUDI_GMU31_CX_EN_ERR_INPUT);
        break;
    case YUDI_GMU31_CX_EN_OUTCOME_ENABLED:
        if (result->writes != 1u || result->read_mask != all_entries ||
            result->polls == 0u ||
            (result->hw_ctrl_final & YUDI_GMU31_CX_EN_PWR_ON) == 0u ||
            result->gdscr_write !=
                yudi_gmu31_cx_enable_write_value(result->gdscr_before))
            return fail_clear(buffer, capacity, YUDI_GMU31_CX_EN_ERR_INPUT);
        break;
    case YUDI_GMU31_CX_EN_OUTCOME_TIMEOUT:
        /* A timeout that polled fewer times than the cap is an understated
         * observation: the cap is what the line claims. */
        if (result->writes != 1u || result->read_mask != 0u ||
            result->polls != YUDI_GMU31_CX_EN_POLL_LIMIT ||
            (result->hw_ctrl_final & YUDI_GMU31_CX_EN_PWR_ON) != 0u)
            return fail_clear(buffer, capacity, YUDI_GMU31_CX_EN_ERR_INPUT);
        break;
    case YUDI_GMU31_CX_EN_OUTCOME_READ_FAIL:
        /* A read failed after the write: the line carries no readback and no
         * entry value, so a partial read can never be printed as a value. The
         * partial read_mask stays in the record as an honest observation, but a
         * complete mask with this outcome is self-contradictory. polls==0 means
         * no status read ever succeeded, so nothing may be carried in
         * hw_ctrl_final either. */
        if (result->writes != 1u || result->read_mask == all_entries)
            return fail_clear(buffer, capacity, YUDI_GMU31_CX_EN_ERR_INPUT);
        if (result->polls == 0u && result->hw_ctrl_final != 0u)
            return fail_clear(buffer, capacity, YUDI_GMU31_CX_EN_ERR_INPUT);
        break;
    default:
        return fail_clear(buffer, capacity, YUDI_GMU31_CX_EN_ERR_INPUT);
    }
    if (result->outcome != YUDI_GMU31_CX_EN_OUTCOME_WINDOW_REJECTED &&
        !yudi_gmu31_cx_read_window_matches_board(result->window_base,
                                                 result->window_size))
        return fail_clear(buffer, capacity, YUDI_GMU31_CX_EN_ERR_INPUT);
    /* The poll cap is also the delay cap: no record may claim more waiting than
     * the sequence can ever spend. */
    if (result->delays_us > YUDI_GMU31_CX_EN_POLL_LIMIT)
        return fail_clear(buffer, capacity, YUDI_GMU31_CX_EN_ERR_INPUT);

    w.buffer = buffer;
    w.capacity = capacity;
    w.length = 0;
    w.overflow = 0u;

    put_text(&w, "yudi-gmu31: cx-enable: window=");
    put_hex32(&w, result->window_base);
    switch (result->outcome) {
    case YUDI_GMU31_CX_EN_OUTCOME_WINDOW_REJECTED:
        put_char(&w, '+');
        put_hex32(&w, result->window_size);
        put_text(&w, " rejected expected=");
        put_hex32(&w, YUDI_GMU31_CX_EN_WINDOW_BASE);
        put_char(&w, '+');
        put_hex32(&w, YUDI_GMU31_CX_EN_WINDOW_SIZE);
        break;
    case YUDI_GMU31_CX_EN_OUTCOME_BUSY:
        put_text(&w, " gdscr_before=");
        put_hex32(&w, result->gdscr_before);
        put_text(&w, " busy hw_control=1 writes=0");
        break;
    case YUDI_GMU31_CX_EN_OUTCOME_ALREADY_ON:
        put_text(&w, " gdscr=");
        put_hex32(&w, result->gdscr_before);
        put_text(&w, " already-on pwr_on=1 writes=0");
        break;
    case YUDI_GMU31_CX_EN_OUTCOME_ALREADY_OUT:
        put_text(&w, " gdscr=");
        put_hex32(&w, result->gdscr_before);
        put_text(&w, " already-out sw_collapse=0 writes=0");
        break;
    default:
        put_text(&w, " gdscr_before=");
        put_hex32(&w, result->gdscr_before);
        put_text(&w, " write=");
        put_hex32(&w, result->gdscr_write);
        if (result->outcome == YUDI_GMU31_CX_EN_OUTCOME_ENABLED) {
            put_text(&w, " readback=");
            put_hex32(&w, result->gdscr_after);
        }
        put_text(&w, " hw_ctrl_final=");
        /* polls==0 means no status read ever succeeded (only reachable on the
         * read_fail line), so print UNREAD rather than a fabricated 0. */
        if (result->polls == 0u)
            put_text(&w, "UNREAD");
        else
            put_hex32(&w, result->hw_ctrl_final);
        put_text(&w, " polls=");
        put_decimal(&w, result->polls);
        if (result->outcome == YUDI_GMU31_CX_EN_OUTCOME_ENABLED)
            put_text(&w, " enabled");
        else if (result->outcome == YUDI_GMU31_CX_EN_OUTCOME_TIMEOUT)
            put_text(&w, " timeout poisoned");
        else
            put_text(&w, " read_fail poisoned");
        break;
    }

    if (result->outcome == YUDI_GMU31_CX_EN_OUTCOME_ENABLED) {
        for (unsigned i = 0; i < YUDI_GMU31_CX_READ_COUNT; ++i) {
            put_char(&w, '\n');
            put_text(&w, "yudi-gmu31: cx-enable: ");
            put_text(&w, yudi_gmu31_cx_read_name(i));
            put_char(&w, '=');
            put_hex32(&w, result->value[i]);
        }
    }

    if (w.overflow) return fail_clear(buffer, capacity, YUDI_GMU31_CX_EN_ERR_SPACE);
    buffer[w.length] = '\0';
    if (out_len) *out_len = w.length;
    return YUDI_GMU31_CX_EN_OK;
}
