/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 stage5 platform-resolution diagnostics. Freestanding: no libc, no
 * IOKit, no MMIO, no allocation. See yudi_gmu31_diag.h for the contract. */
#include "yudi_gmu31_diag.h"

typedef struct {
    char *buffer;
    size_t capacity;
    size_t length;
    unsigned overflow;
} DiagWriter;

static void put_char(DiagWriter *w, char c)
{
    if (w->overflow) return;
    if (w->length + 1u >= w->capacity) {
        w->overflow = 1;
        return;
    }
    w->buffer[w->length++] = c;
}

static void put_text(DiagWriter *w, const char *text)
{
    if (!text) return;
    for (size_t i = 0; text[i]; ++i) put_char(w, text[i]);
}

static void put_u32(DiagWriter *w, uint32_t value)
{
    char digits[10];
    unsigned count = 0;

    if (!value) {
        put_char(w, '0');
        return;
    }
    while (value) {
        digits[count++] = (char)('0' + (unsigned)(value % 10u));
        value /= 10u;
    }
    while (count) put_char(w, digits[--count]);
}

static void put_hex8(DiagWriter *w, uint32_t value)
{
    static const char kHex[] = "0123456789abcdef";

    put_text(w, "0x");
    for (unsigned i = 0; i < 8u; ++i)
        put_char(w, kHex[(value >> ((7u - i) * 4u)) & 0xfu]);
}

/* An attribute is "seen" only when every node that carries it produced a
 * usable value. Split masks keep the two readers' observations separate. */
static uint32_t attr_seen_mask(const YudiGmu31Stage5Record *record)
{
    const uint32_t core = record->core.observed_mask;
    const uint32_t extra = record->observed_mask;
    const uint32_t windows = YUDI_GMU31_STAGE5_OBS_RSCC |
                             YUDI_GMU31_STAGE5_OBS_PDC |
                             YUDI_GMU31_STAGE5_OBS_AO;
    const uint32_t irqs = YUDI_GMU31_STAGE5_OBS_HFI_IRQ |
                          YUDI_GMU31_STAGE5_OBS_GPU_IRQ;
    uint32_t seen = 0;

    if ((core & (YUDI_GMU31_PLATFORM_OBS_GMU_WINDOW |
                 YUDI_GMU31_PLATFORM_OBS_GPU_WINDOW)) ==
            (YUDI_GMU31_PLATFORM_OBS_GMU_WINDOW |
             YUDI_GMU31_PLATFORM_OBS_GPU_WINDOW) &&
        (extra & windows) == windows)
        seen |= YUDI_GMU31_DIAG_ATTR_REG;
    if ((core & YUDI_GMU31_PLATFORM_OBS_IRQ) != 0u &&
        (extra & irqs) == irqs)
        seen |= YUDI_GMU31_DIAG_ATTR_INTERRUPTS;
    if ((core & YUDI_GMU31_PLATFORM_OBS_FIRMWARE) != 0u)
        seen |= YUDI_GMU31_DIAG_ATTR_FIRMWARE;
    if ((extra & YUDI_GMU31_STAGE5_OBS_CLOCK_NAMES) != 0u)
        seen |= YUDI_GMU31_DIAG_ATTR_CLOCK;
    if ((extra & YUDI_GMU31_STAGE5_OBS_POWER_NAMES) != 0u)
        seen |= YUDI_GMU31_DIAG_ATTR_POWER;
    return seen;
}

static void diag_zero(YudiGmu31Diag *diag)
{
    uint8_t *p = (uint8_t *)diag;

    for (size_t i = 0; i < sizeof(*diag); ++i) p[i] = 0;
}

int yudi_gmu31_diag_build(uint32_t node_seen,
                          const YudiGmu31Stage5Record *record,
                          const YudiGmu31Stage5Status *status,
                          unsigned stage31_wired, YudiGmu31Diag *out)
{
    uint32_t attr_seen;

    if (!out) return YUDI_GMU31_DIAG_ERR_INPUT;
    diag_zero(out);
    if (!record || !status) return YUDI_GMU31_DIAG_ERR_INPUT;
    if (record->struct_version != YUDI_GMU31_STAGE5_VERSION ||
        record->struct_size != (uint32_t)sizeof(*record))
        return YUDI_GMU31_DIAG_ERR_INPUT;
    if (status->struct_version != YUDI_GMU31_STAGE5_VERSION ||
        status->struct_size != (uint32_t)sizeof(*status))
        return YUDI_GMU31_DIAG_ERR_INPUT;

    attr_seen = attr_seen_mask(record);
    out->struct_version = YUDI_GMU31_DIAG_VERSION;
    out->struct_size = (uint32_t)sizeof(*out);
    out->error = status->error;
    out->core_error = status->core_error;
    out->node_seen = node_seen & YUDI_GMU31_DIAG_NODE_ALL;
    out->node_missing = YUDI_GMU31_DIAG_NODE_ALL & ~out->node_seen;
    out->attr_seen = attr_seen;
    out->attr_missing = YUDI_GMU31_DIAG_ATTR_ALL & ~attr_seen;
    out->ready_mask = status->ready_mask;
    out->ready_required = yudi_gmu31_stage5_required_ready();
    out->prepared = status->prepared ? 1u : 0u;
    out->stage31_wired = stage31_wired ? 1u : 0u;
    return YUDI_GMU31_DIAG_OK;
}

static int fail_clear(char *buffer, size_t capacity, int code)
{
    if (buffer) {
        for (size_t i = 0; i < capacity; ++i) buffer[i] = '\0';
    }
    return code;
}

int yudi_gmu31_diag_format(const YudiGmu31Diag *diag, char *buffer,
                           size_t capacity, size_t *out_len)
{
    DiagWriter w;

    if (out_len) *out_len = 0;
    if (!buffer || capacity < 2u)
        return fail_clear(buffer, capacity, YUDI_GMU31_DIAG_ERR_INPUT);
    if (!diag)
        return fail_clear(buffer, capacity, YUDI_GMU31_DIAG_ERR_INPUT);
    if (diag->struct_version != YUDI_GMU31_DIAG_VERSION ||
        diag->struct_size != (uint32_t)sizeof(*diag))
        return fail_clear(buffer, capacity, YUDI_GMU31_DIAG_ERR_INPUT);

    w.buffer = buffer;
    w.capacity = capacity;
    w.length = 0;
    w.overflow = 0;

    put_text(&w, "yudi-gmu31: diag prepared=");
    put_u32(&w, diag->prepared);
    put_text(&w, " error=");
    put_text(&w, yudi_gmu31_stage5_error_name(diag->error));
    put_text(&w, " core=");
    put_text(&w, yudi_gmu31_platform_error_name(diag->core_error));
    put_text(&w, " node_missing=");
    put_hex8(&w, diag->node_missing);
    put_text(&w, " attr_missing=");
    put_hex8(&w, diag->attr_missing);
    put_text(&w, " ready_mask=");
    put_u32(&w, diag->ready_mask);
    put_text(&w, " ready_required=");
    put_hex8(&w, diag->ready_required);
    put_text(&w, " stage31=");
    put_text(&w, diag->stage31_wired ? "wired" : "unwired");

    if (w.overflow) return fail_clear(buffer, capacity, YUDI_GMU31_DIAG_ERR_SPACE);
    buffer[w.length] = '\0';
    if (out_len) *out_len = w.length;
    return YUDI_GMU31_DIAG_OK;
}

int yudi_gmu31_diag_emit_once(const YudiGmu31Diag *diag, unsigned *state,
                              char *buffer, size_t capacity,
                              YudiGmu31DiagSink sink, void *context,
                              unsigned *out_emitted)
{
    if (out_emitted) *out_emitted = 0;
    /* Best effort only: a missing sink or state is a silent no-op, never a
     * diagnostic error the caller could mistake for a platform verdict. */
    if (!diag || !state || !buffer || !sink) return YUDI_GMU31_DIAG_OK;
    if (*state != 0u) return YUDI_GMU31_DIAG_OK;
    /* The attempt is consumed even when formatting fails: a short buffer must
     * not turn into a per-entry retry loop in the kernel log. */
    *state = 1u;
    if (yudi_gmu31_diag_format(diag, buffer, capacity, NULL) !=
        YUDI_GMU31_DIAG_OK)
        return YUDI_GMU31_DIAG_OK;
    sink(context, buffer);
    if (out_emitted) *out_emitted = 1u;
    return YUDI_GMU31_DIAG_OK;
}
