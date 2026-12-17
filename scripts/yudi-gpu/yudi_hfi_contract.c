/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host-only stage31/stage32 HFI contract checks.  Freestanding: no libc, no
 * MMIO, no queue access and no CM3/HFI register write. */
#include "yudi_hfi_contract.h"

static void zero_state(YudiHfiContract *state)
{
    unsigned char *bytes = (unsigned char *)state;
    for (size_t i = 0; i < sizeof(*state); ++i) bytes[i] = 0;
}

static int fail_state(YudiHfiContract *state, int code)
{
    if (code != YUDI_HFI_CONTRACT_ERR_ARGUMENT &&
        code != YUDI_HFI_CONTRACT_ERR_POISONED)
        state->poisoned = 1;
    return code;
}

static unsigned queue_priority(unsigned index)
{
    return index == 2u ? 40u : 10u;
}

int yudi_hfi_contract_init(YudiHfiContract *state, unsigned stage)
{
    if (!state) return YUDI_HFI_CONTRACT_ERR_ARGUMENT;
    if (stage != YUDI_HFI_CONTRACT_STAGE31 &&
        stage != YUDI_HFI_CONTRACT_STAGE32)
        return YUDI_HFI_CONTRACT_ERR_ARGUMENT;
    zero_state(state);
    state->stage = stage;
    return YUDI_HFI_CONTRACT_OK;
}

int yudi_hfi_contract_table(const YudiHfiTable *table, uint32_t table_iova,
                            size_t extent_bytes)
{
    if (!table) return YUDI_HFI_CONTRACT_ERR_ARGUMENT;
    if (!table_iova || (table_iova & 0xfffu))
        return YUDI_HFI_CONTRACT_ERR_BOUNDS;
    if (extent_bytes < YUDI_HFI_MEM_BYTES ||
        extent_bytes > 0x100000000ull - table_iova)
        return YUDI_HFI_CONTRACT_ERR_BOUNDS;
    if (table->version != 0 ||
        table->size != YUDI_HFI_TABLE_DWORDS ||
        table->qhdr0_offset != 6u ||
        table->qhdr_size != YUDI_HFI_QUEUE_HDR_DWORDS ||
        table->num_q != YUDI_HFI_QUEUE_COUNT ||
        table->num_active_q != YUDI_HFI_QUEUE_COUNT)
        return YUDI_HFI_CONTRACT_ERR_LAYOUT;

    for (unsigned i = 0; i < YUDI_HFI_QUEUE_HDR_MAX; ++i) {
        const YudiHfiQueueHeader *q = &table->qhdr[i];
        if (i >= YUDI_HFI_QUEUE_COUNT) {
            if (q->status || q->start_addr || q->type || q->queue_size ||
                q->msg_size || q->unused0 || q->unused1 || q->unused2 ||
                q->unused3 || q->unused4 || q->read_index || q->write_index)
                return YUDI_HFI_CONTRACT_ERR_LAYOUT;
            continue;
        }
        const uint64_t expected_start =
            (uint64_t)table_iova + YUDI_HFI_QUEUE0_OFFSET +
            (uint64_t)i * YUDI_HFI_QUEUE_SIZE;
        if (expected_start + YUDI_HFI_QUEUE_SIZE >
                (uint64_t)table_iova + extent_bytes ||
            expected_start > UINT32_MAX)
            return YUDI_HFI_CONTRACT_ERR_BOUNDS;
        const uint32_t expected_type =
            (queue_priority(i) << 8) | (i & 0xffu);
        if (q->status != 1u ||
            q->start_addr != (uint32_t)expected_start ||
            q->type != expected_type ||
            q->queue_size != YUDI_HFI_QUEUE_SIZE / 4u ||
            q->msg_size != 0 || q->unused0 || q->unused1 || q->unused2 ||
            q->unused3 || q->unused4)
            return YUDI_HFI_CONTRACT_ERR_LAYOUT;
        if (q->read_index >= q->queue_size ||
            q->write_index >= q->queue_size ||
            (q->read_index & 3u) || (q->write_index & 3u))
            return YUDI_HFI_CONTRACT_ERR_BOUNDS;
    }
    return YUDI_HFI_CONTRACT_OK;
}

int yudi_hfi_contract_stage31_check(unsigned cm3_release_attempted,
                                    uint32_t cm3_reset_readback,
                                    uint32_t fw_init_result,
                                    unsigned fw_init_ready,
                                    unsigned hfi_init_attempted,
                                    unsigned hfi_ready,
                                    unsigned hfi_status_valid,
                                    unsigned hfi_request_sent)
{
    if (!cm3_release_attempted || cm3_reset_readback != 0u)
        return YUDI_HFI_CONTRACT_ERR_STAGE;
    if (hfi_init_attempted || hfi_ready || hfi_status_valid ||
        hfi_request_sent)
        return YUDI_HFI_CONTRACT_ERR_STAGE;
    if (fw_init_result & 0xe00u) return YUDI_HFI_CONTRACT_ERR_FIRMWARE;
    if (!fw_init_ready || (fw_init_result & 0x1ffu) != 0x100u)
        return YUDI_HFI_CONTRACT_ERR_STATUS;
    return YUDI_HFI_CONTRACT_OK;
}

int yudi_hfi_contract_stage31_release(YudiHfiContract *state,
                                      uint32_t cm3_reset_readback,
                                      uint32_t fw_init_result)
{
    if (!state) return YUDI_HFI_CONTRACT_ERR_ARGUMENT;
    if (state->stage != YUDI_HFI_CONTRACT_STAGE31)
        return fail_state(state, YUDI_HFI_CONTRACT_ERR_STAGE);
    if (state->poisoned) return YUDI_HFI_CONTRACT_ERR_POISONED;
    if (state->cm3_release_attempted || state->fw_init_ready)
        return fail_state(state, YUDI_HFI_CONTRACT_ERR_STAGE);

    int rc = yudi_hfi_contract_stage31_check(
        1u, cm3_reset_readback, fw_init_result, 1u, 0u, 0u, 0u, 0u);
    if (rc != YUDI_HFI_CONTRACT_OK) return fail_state(state, rc);
    state->cm3_release_attempted = 1u;
    state->fw_init_ready = 1u;
    state->fw_init_result = fw_init_result;
    return YUDI_HFI_CONTRACT_OK;
}

int yudi_hfi_contract_stage32_init(YudiHfiContract *state, unsigned fw_ready,
                                   const YudiHfiTable *table,
                                   uint32_t table_iova, size_t extent_bytes,
                                   uint32_t hfi_status)
{
    if (!state) return YUDI_HFI_CONTRACT_ERR_ARGUMENT;
    if (state->stage != YUDI_HFI_CONTRACT_STAGE32)
        return fail_state(state, YUDI_HFI_CONTRACT_ERR_STAGE);
    if (state->poisoned) return YUDI_HFI_CONTRACT_ERR_POISONED;
    if (!fw_ready)
        return fail_state(state, YUDI_HFI_CONTRACT_ERR_STAGE);
    if (state->hfi_init_attempted || state->hfi_init_ready)
        return fail_state(state, YUDI_HFI_CONTRACT_ERR_STAGE);

    int rc = yudi_hfi_contract_table(table, table_iova, extent_bytes);
    if (rc != YUDI_HFI_CONTRACT_OK) return fail_state(state, rc);
    state->fw_init_ready = 1u;
    state->hfi_init_attempted = 1u;
    state->hfi_status = hfi_status;
    state->hfi_status_valid = 1u;
    if (!(hfi_status & 1u))
        return fail_state(state, YUDI_HFI_CONTRACT_ERR_STATUS);
    state->hfi_init_ready = 1u;
    return YUDI_HFI_CONTRACT_OK;
}

int yudi_hfi_contract_stage32_request(YudiHfiContract *state,
                                      uint32_t request_header)
{
    YudiHfiMessage message;

    if (!state) return YUDI_HFI_CONTRACT_ERR_ARGUMENT;
    if (state->stage != YUDI_HFI_CONTRACT_STAGE32)
        return fail_state(state, YUDI_HFI_CONTRACT_ERR_STAGE);
    if (state->poisoned) return YUDI_HFI_CONTRACT_ERR_POISONED;
    if (!state->fw_init_ready || !state->hfi_init_ready)
        return fail_state(state, YUDI_HFI_CONTRACT_ERR_STAGE);
    if (state->pending)
        return fail_state(state, YUDI_HFI_CONTRACT_ERR_BUSY);
    if (yudi_hfi_msg_parse(request_header, &message))
        return fail_state(state, YUDI_HFI_CONTRACT_ERR_ARGUMENT);
    if (message.type != YUDI_HFI_MSG_TYPE_CMD)
        return fail_state(state, YUDI_HFI_CONTRACT_ERR_ACK);
    if (message.sequence > YUDI_HFI_CONTRACT_MAX_SEQUENCE)
        return fail_state(state, YUDI_HFI_CONTRACT_ERR_SEQUENCE);

    if (!state->sequence_valid) {
        if (message.sequence == 0u)
            return fail_state(state, YUDI_HFI_CONTRACT_ERR_SEQUENCE);
    } else if (state->last_sequence == YUDI_HFI_CONTRACT_MAX_SEQUENCE) {
        if (message.sequence != 0u)
            return fail_state(state, YUDI_HFI_CONTRACT_ERR_SEQUENCE);
    } else if (message.sequence <= state->last_sequence) {
        return fail_state(state, YUDI_HFI_CONTRACT_ERR_SEQUENCE);
    }

    state->pending = 1u;
    state->pending_header = request_header;
    state->pending_sequence = message.sequence;
    state->sequence_valid = 1u;
    state->last_sequence = message.sequence;
    return YUDI_HFI_CONTRACT_OK;
}

int yudi_hfi_contract_stage32_ack(YudiHfiContract *state, const uint32_t *ack,
                                  unsigned dwords, YudiHfiGen7Ack *out)
{
    YudiHfiMessage request, response;
    YudiHfiGen7Ack parsed;
    int rc;

    if (!state || !out || !ack) return YUDI_HFI_CONTRACT_ERR_ARGUMENT;
    if (state->stage != YUDI_HFI_CONTRACT_STAGE32)
        return fail_state(state, YUDI_HFI_CONTRACT_ERR_STAGE);
    if (state->poisoned) return YUDI_HFI_CONTRACT_ERR_POISONED;
    if (!state->hfi_init_ready)
        return fail_state(state, YUDI_HFI_CONTRACT_ERR_STAGE);
    if (dwords < YUDI_HFI_CONTRACT_ACK_DWORDS ||
        dwords > YUDI_HFI_CONTRACT_MAX_ACK_DWORDS)
        return fail_state(state, YUDI_HFI_CONTRACT_ERR_BOUNDS);
    if (state->ack_valid && ack[0] == state->last_ack_header)
        return fail_state(state, YUDI_HFI_CONTRACT_ERR_DUPLICATE);
    if (!state->pending)
        return fail_state(state, YUDI_HFI_CONTRACT_ERR_ACK);
    if (yudi_hfi_msg_parse(state->pending_header, &request))
        return fail_state(state, YUDI_HFI_CONTRACT_ERR_STAGE);
    if (yudi_hfi_msg_parse(ack[0], &response) ||
        response.type != YUDI_HFI_MSG_TYPE_ACK ||
        response.id != request.id)
        return fail_state(state, YUDI_HFI_CONTRACT_ERR_ACK);

    rc = yudi_hfi_gen7_ack_parse(ack, dwords, state->pending_header, &parsed);
    switch (rc) {
    case YUDI_HFI_GEN7_ACK_OK:
        break;
    case YUDI_HFI_GEN7_ACK_TRUNCATED:
    case YUDI_HFI_GEN7_ACK_BAD_HEADER:
        return fail_state(state, YUDI_HFI_CONTRACT_ERR_BOUNDS);
    case YUDI_HFI_GEN7_ACK_SEQ_MISMATCH:
        return fail_state(state, YUDI_HFI_CONTRACT_ERR_SEQUENCE);
    default:
        return fail_state(state, YUDI_HFI_CONTRACT_ERR_ACK);
    }
    if (parsed.result != 0u)
        return fail_state(state, YUDI_HFI_CONTRACT_ERR_FIRMWARE);

    state->pending = 0u;
    state->pending_header = 0u;
    state->pending_sequence = 0u;
    state->ack_valid = 1u;
    state->last_ack_header = ack[0];
    ++state->ack_count;
    *out = parsed;
    return YUDI_HFI_CONTRACT_OK;
}
