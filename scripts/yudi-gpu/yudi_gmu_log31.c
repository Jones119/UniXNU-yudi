/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Structured gmu31-v1 record printer.  Freestanding: no stdio, no allocation,
 * no MMIO.  See yudi_gmu_log31.h for the fixed encoding. */
#include "yudi_gmu_log31.h"

typedef struct {
    char *buffer;
    size_t capacity;
    size_t length;
    unsigned overflow;
} Writer;

static void put_char(Writer *w, char c)
{
    if (w->overflow) return;
    if (w->length + 1u >= w->capacity) {
        w->overflow = 1;
        return;
    }
    w->buffer[w->length++] = c;
}

static void put_text(Writer *w, const char *text)
{
    if (!text) return;
    for (size_t i = 0; text[i]; ++i) put_char(w, text[i]);
}

static void put_u64(Writer *w, uint64_t value)
{
    char digits[20];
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

static void put_i32(Writer *w, int32_t value)
{
    if (value < 0) {
        put_char(w, '-');
        put_u64(w, (uint64_t)(-(int64_t)value));
    } else {
        put_u64(w, (uint64_t)value);
    }
}

static void put_hex(Writer *w, uint64_t value, unsigned digits)
{
    static const char kHex[] = "0123456789abcdef";

    for (unsigned i = 0; i < digits; ++i) {
        unsigned shift = (digits - 1u - i) * 4u;
        put_char(w, kHex[(value >> shift) & 0xfu]);
    }
}

static void put_line(Writer *w, const char *body)
{
    put_text(w, "gmu31 ");
    put_text(w, body);
    put_char(w, '\n');
}

/* Opens a line without terminating it; the caller appends fields and '\n'. */
static void put_prefix(Writer *w, const char *body)
{
    put_text(w, "gmu31 ");
    put_text(w, body);
}

static const char *stage_name(YudiGmuStage stage)
{
    switch (stage) {
    case YUDI_GMU_STAGE_NONE: return "NONE";
    case YUDI_GMU_STAGE_PREREQUISITE: return "PREREQUISITE";
    case YUDI_GMU_STAGE_PREPARE: return "PREPARE";
    case YUDI_GMU_STAGE_FW_LOAD: return "FW_LOAD";
    case YUDI_GMU_STAGE_FW_INIT: return "FW_INIT";
    case YUDI_GMU_STAGE_HFI: return "HFI";
    case YUDI_GMU_STAGE_HFI_STATUS: return "HFI_STATUS";
    default: return "UNKNOWN";
    }
}

int yudi_gmu_log31_uuid(const uint8_t session[YUDI_GES_SESSION_BYTES],
                        char out[37])
{
    static const char kHex[] = "0123456789abcdef";
    unsigned write = 0;

    if (!session || !out) return YUDI_LOG31_ERR_INPUT;
    for (unsigned i = 0; i < YUDI_GES_SESSION_BYTES; ++i) {
        if (i == 4u || i == 6u || i == 8u || i == 10u) out[write++] = '-';
        out[write++] = kHex[session[i] >> 4];
        out[write++] = kHex[session[i] & 0xfu];
    }
    out[write] = '\0';
    return YUDI_LOG31_OK;
}

static int bytes_equal(const uint8_t *a, const uint8_t *b, size_t len)
{
    for (size_t i = 0; i < len; ++i)
        if (a[i] != b[i]) return 0;
    return 1;
}

/* Every failure leaves a zeroed destination so a partially written line set is
 * never parsed as a record. */
static int fail_clear(char *buffer, size_t capacity, int code)
{
    if (buffer) {
        for (size_t i = 0; i < capacity; ++i) buffer[i] = '\0';
    }
    return code;
}

int yudi_gmu_log31_emit(const YudiGmuLog31Record *record, char *buffer,
                        size_t capacity, size_t *out_len)
{
    Writer w;
    char session_text[37];
    char boot_text[37];
    unsigned session_match = 0;

    if (out_len) *out_len = 0;
    if (!buffer || capacity < 2u)
        return fail_clear(buffer, capacity, YUDI_LOG31_ERR_INPUT);
    for (size_t i = 0; i < capacity; ++i) buffer[i] = '\0';
    if (!record)
        return fail_clear(buffer, capacity, YUDI_LOG31_ERR_INPUT);
    if (record->mode != YUDI_LOG31_MODE_STAGE31 &&
        record->mode != YUDI_LOG31_MODE_STAGE32)
        return fail_clear(buffer, capacity, YUDI_LOG31_ERR_INPUT);
    if (!record->session_valid || !record->result)
        return fail_clear(buffer, capacity, YUDI_LOG31_ERR_INPUT);
    if (record->evidence &&
        (record->evidence->struct_version != YUDI_GMU_RELEASE_EVIDENCE_VERSION ||
         record->evidence->evidence_size != sizeof(*record->evidence)))
        return fail_clear(buffer, capacity, YUDI_LOG31_ERR_INPUT);
    if (yudi_gmu_log31_uuid(record->session, session_text) != YUDI_LOG31_OK)
        return fail_clear(buffer, capacity, YUDI_LOG31_ERR_INPUT);
    if (record->binding && record->binding->state != YUDI_GES_BINDING_BOUND)
        return fail_clear(buffer, capacity, YUDI_LOG31_ERR_STATE);
    /* boot_session comes from the independent expectation, never from the
     * same bytes as session. */
    if (record->expected_session_valid) {
        if (yudi_gmu_log31_uuid(record->expected_session, boot_text) !=
            YUDI_LOG31_OK)
            return fail_clear(buffer, capacity, YUDI_LOG31_ERR_INPUT);
    } else {
        boot_text[0] = '\0';
    }

    /* stage31 is CM3 release + FW_INIT only: no HFI readiness, no HFI status
     * and no HFI_CTRL_INIT=1 readback may be printed as a stage31 record. */
    if (record->mode == YUDI_LOG31_MODE_STAGE31) {
        if (record->hfi_ready || record->hfi_status_valid)
            return fail_clear(buffer, capacity, YUDI_LOG31_ERR_STAGE);
        if (record->preflight_valid && record->hfi_ctrl_init)
            return fail_clear(buffer, capacity, YUDI_LOG31_ERR_STAGE);
        if (record->result->stage == YUDI_GMU_STAGE_HFI ||
            record->result->stage == YUDI_GMU_STAGE_HFI_STATUS)
            return fail_clear(buffer, capacity, YUDI_LOG31_ERR_STAGE);
    }
    /* A contradictory outcome must not become evidence. */
    if (record->result->cm3_release_attempted && record->result->release_blocked)
        return fail_clear(buffer, capacity, YUDI_LOG31_ERR_STATE);
    if (record->result->release_blocked) {
        if (!record->result->release_reason)
            return fail_clear(buffer, capacity, YUDI_LOG31_ERR_STATE);
        if (record->status == YUDI_GMU_OK)
            return fail_clear(buffer, capacity, YUDI_LOG31_ERR_STATE);
    }

    if (record->expected && record->evidence) {
        session_match = record->expected_session_valid &&
                        bytes_equal(record->session, record->expected_session,
                                    YUDI_GES_SESSION_BYTES) &&
                        record->expected->session_id &&
                        record->expected->session_id == record->evidence->session_id &&
                        record->expected->boot_session_generation ==
                            record->evidence->boot_session_generation;
    }

    w.buffer = buffer;
    w.capacity = capacity;
    w.length = 0;
    w.overflow = 0;

    put_prefix(&w, "begin session=");
    put_text(&w, session_text);
    put_text(&w, " boot_session=");
    put_text(&w, record->expected_session_valid ? boot_text : "absent");
    put_text(&w, " schema=");
    put_text(&w, YUDI_LOG31_SCHEMA);
    put_text(&w, " boot_generation=");
    put_u64(&w, record->expected ? record->expected->boot_session_generation : 0);
    put_char(&w, '\n');

    if (record->binding) {
        put_prefix(&w, "bind boot=");
        put_hex(&w, record->binding->boot_digest, 16);
        put_text(&w, " ledger=");
        put_hex(&w, record->binding->ledger_digest, 16);
        put_text(&w, " topology=");
        put_hex(&w, record->binding->topology_digest, 16);
        put_text(&w, " lease=");
        put_hex(&w, record->binding->lease_id, 16);
        put_text(&w, " receipt=");
        put_hex(&w, record->binding->receipt, 16);
        put_text(&w, " sequence=");
        put_u64(&w, record->binding->sequence);
        put_char(&w, '\n');
    }

    if (record->evidence) {
        const YudiGmuReleaseEvidence *e = record->evidence;
        put_prefix(&w, "evidence session_match=");
        put_u64(&w, session_match);
        put_text(&w, " sequence=");
        put_u64(&w, e->read_sequence);
        put_text(&w, " min_sequence=");
        put_u64(&w, record->expected ? record->expected->minimum_read_sequence : 0);
        put_text(&w, " ledger_generation=");
        put_u64(&w, e->software_ledger_generation);
        put_text(&w, " observed_generation=");
        put_u64(&w, e->observed_software_generation);
        put_text(&w, " topology=");
        put_u64(&w, e->topology_revision);
        put_text(&w, " writer_registry=");
        put_u64(&w, e->writer_registry_state);
        put_text(&w, " tcs_lease=");
        put_u64(&w, e->tcs_lease_state);
        put_text(&w, " lease_id=");
        put_u64(&w, e->lease_id);
        put_char(&w, '\n');
    }

    if (record->commit && record->evidence) {
        const YudiGmuReleaseEvidence *e = record->evidence;
        const YudiGesCommit *k = record->commit;
        put_prefix(&w, "ddr_commit state=");
        put_u64(&w, e->ddr_state);
        put_text(&w, " transport=");
        put_u64(&w, e->transport_state);
        put_text(&w, " cleanup=");
        put_u64(&w, e->cleanup_state);
        put_text(&w, " generation_before=");
        put_u64(&w, e->generation_before);
        put_text(&w, " generation_after=");
        put_u64(&w, e->generation_after);
        put_text(&w, " sent=");
        put_u64(&w, k->submitted);
        put_text(&w, " complete=");
        put_u64(&w, k->completed);
        put_text(&w, " retained=");
        put_u64(&w, k->retained);
        put_text(&w, " transport_rc=");
        put_i32(&w, k->transport_rc);
        put_text(&w, " cleanup_rc=");
        put_i32(&w, k->cleanup_rc);
        put_char(&w, '\n');
    }

    if (record->preflight_valid) {
        put_prefix(&w, "preflight");
        if (record->evidence) {
            const YudiGmuReleaseEvidence *e = record->evidence;
            put_text(&w, " pdc_aop=");
            put_u64(&w, e->pdc_aop_state);
            put_text(&w, " gbif_halt=");
            put_u64(&w, e->gbif_halt_state);
            put_text(&w, " clock_reset=");
            put_u64(&w, e->clock_reset_state);
            put_text(&w, " smmu=");
            put_u64(&w, e->smmu_state);
            put_text(&w, " firmware_prealloc=");
            put_u64(&w, e->firmware_prealloc_state);
            put_text(&w, " memory_session=");
            put_u64(&w, e->memory_session_state);
        }
        put_text(&w, " cm3_reset=");
        put_hex(&w, record->cm3_reset, 8);
        put_text(&w, " fw_init=");
        put_hex(&w, record->result->fw_init_result, 8);
        put_text(&w, " hfi_ctrl_init=");
        put_hex(&w, record->hfi_ctrl_init, 8);
        put_char(&w, '\n');
    }

    put_prefix(&w, "release attempted=");
    put_u64(&w, record->result->cm3_release_attempted);
    put_text(&w, " blocked=");
    put_u64(&w, record->result->release_blocked);
    put_text(&w, " reason=");
    put_hex(&w, record->result->release_reason, 8);
    put_char(&w, '\n');

    put_prefix(&w, "fw_init rc=");
    put_i32(&w, record->status);
    put_text(&w, " result=");
    put_hex(&w, record->result->fw_init_result, 8);
    put_text(&w, " polls=");
    put_u64(&w, record->result->polls);
    put_text(&w, " poisoned=");
    put_u64(&w, record->poisoned);
    put_char(&w, '\n');

    if (record->poison_detail_valid) {
        put_prefix(&w, "poison_detail device_poisoned=");
        put_u64(&w, record->device_poisoned);
        put_text(&w, " collector_poisoned=");
        put_u64(&w, record->collector_poisoned);
        put_text(&w, " collector_poison_reason=");
        put_i32(&w, (int32_t)record->collector_poison_reason);
        put_text(&w, " tcs_index=");
        put_u64(&w, record->tcs_index);
        put_char(&w, '\n');
    }

    if (record->mode == YUDI_LOG31_MODE_STAGE31) {
        put_line(&w, "hfi_init state=not_attempted");
    } else if (record->hfi_status_valid) {
        put_prefix(&w, "hfi_init rc=");
        put_i32(&w, record->status);
        put_text(&w, " status=");
        put_hex(&w, record->hfi_status, 8);
        put_char(&w, '\n');
    } else {
        put_line(&w, "hfi_init state=not_attempted");
    }

    put_prefix(&w, "done rc=");
    put_i32(&w, record->status);
    put_text(&w, " stage=");
    put_text(&w, stage_name(record->result->stage));
    put_text(&w, " poisoned=");
    put_u64(&w, record->poisoned);
    put_text(&w, " fw_ready=");
    put_u64(&w, record->fw_ready);
    put_text(&w, " hfi_ready=");
    put_u64(&w, record->hfi_ready);
    put_char(&w, '\n');

    if (w.overflow) return fail_clear(buffer, capacity, YUDI_LOG31_ERR_SPACE);
    buffer[w.length] = '\0';
    if (out_len) *out_len = w.length;
    return YUDI_LOG31_OK;
}
