#include "yudi_hfi.h"

#include <stddef.h>

static const struct {
    unsigned id;
    unsigned priority;
} kQueues[YUDI_HFI_QUEUE_COUNT] = {
    {0, 10}, /* CMD */
    {1, 10}, /* MSG */
    {2, 40}, /* DBG */
};

uint32_t yudi_hfi_queue_start(uint32_t table_iova, unsigned index)
{
    return table_iova + YUDI_HFI_QUEUE0_OFFSET + index * YUDI_HFI_QUEUE_SIZE;
}

int yudi_hfi_table_init(YudiHfiTable *table, uint32_t table_iova)
{
    if (!table) return -1;
    unsigned char *bytes = (unsigned char *)table;
    for (size_t i = 0; i < sizeof(*table); ++i) bytes[i] = 0;
    table->version = 0;
    table->size = YUDI_HFI_TABLE_DWORDS;
    table->qhdr0_offset = 6;
    table->qhdr_size = YUDI_HFI_QUEUE_HDR_DWORDS;
    table->num_q = YUDI_HFI_QUEUE_COUNT;
    table->num_active_q = YUDI_HFI_QUEUE_COUNT;
    for (unsigned i = 0; i < YUDI_HFI_QUEUE_COUNT; ++i) {
        YudiHfiQueueHeader *q = &table->qhdr[i];
        q->status = 1;
        q->start_addr = yudi_hfi_queue_start(table_iova, i);
        q->type = (kQueues[i].id & 0xffu) |
                  ((kQueues[i].priority & 0xffu) << 8);
        q->queue_size = YUDI_HFI_QUEUE_SIZE / 4;
    }
    return 0;
}

int yudi_hfi_table_validate(const YudiHfiTable *table, uint32_t table_iova)
{
    if (!table) return -1;
    if (table->version != 0 ||
        table->size != YUDI_HFI_TABLE_DWORDS ||
        table->qhdr0_offset != 6 ||
        table->qhdr_size != YUDI_HFI_QUEUE_HDR_DWORDS ||
        table->num_q != YUDI_HFI_QUEUE_COUNT ||
        table->num_active_q != YUDI_HFI_QUEUE_COUNT)
        return -1;
    for (unsigned i = 0; i < YUDI_HFI_QUEUE_HDR_MAX; ++i) {
        const YudiHfiQueueHeader *q = &table->qhdr[i];
        if (i >= YUDI_HFI_QUEUE_COUNT) {
            if (q->status || q->start_addr || q->type || q->queue_size ||
                q->msg_size || q->unused0 || q->unused1 || q->unused2 ||
                q->unused3 || q->unused4 || q->read_index || q->write_index)
                return -1;
            continue;
        }
        if (q->status != 1 ||
            q->start_addr != yudi_hfi_queue_start(table_iova, i) ||
            q->type != ((kQueues[i].id & 0xffu) |
                        ((kQueues[i].priority & 0xffu) << 8)) ||
            q->queue_size != YUDI_HFI_QUEUE_SIZE / 4 ||
            q->msg_size != 0 ||
            q->unused0 || q->unused1 || q->unused2 ||
            q->unused3 || q->unused4 ||
            q->read_index || q->write_index)
            return -1;
    }
    return 0;
}

int yudi_hfi_msg_header(unsigned id, unsigned size_bytes, unsigned type,
                        unsigned sequence, uint32_t *header)
{
    if (!header || id > 0xffu || type > 0xfu || sequence > 0xfffu)
        return -1;
    if (!size_bytes || size_bytes > 1020u || (size_bytes & 3u)) return -1;
    *header = ((sequence & 0xfffu) << 20) |
              ((type & 0xfu) << 16) |
              (((size_bytes >> 2) & 0xffu) << 8) |
              (id & 0xffu);
    return 0;
}

int yudi_hfi_gen7_ack_parse(const uint32_t *ack, unsigned dwords,
                            uint32_t request, YudiHfiGen7Ack *out)
{
    YudiHfiMessage response;
    unsigned expected_dwords;

    if (!ack || !out || !request) return YUDI_HFI_GEN7_ACK_INVALID;
    if (dwords < 3) return YUDI_HFI_GEN7_ACK_TRUNCATED;
    if (yudi_hfi_msg_parse(ack[0], &response))
        return YUDI_HFI_GEN7_ACK_BAD_HEADER;
    if (response.type != YUDI_HFI_MSG_TYPE_ACK)
        return YUDI_HFI_GEN7_ACK_NOT_ACK;
    if (response.size_bytes != 12 && response.size_bytes != 16)
        return YUDI_HFI_GEN7_ACK_BAD_HEADER;
    expected_dwords = response.size_bytes / 4;
    if (dwords != expected_dwords)
        return YUDI_HFI_GEN7_ACK_BAD_HEADER;
    /* Real yudi gmu_gen70000.bin (session CB9C8A74, core=0x40000007,
     * hfi=0x20010000) sets outer ack[0].seq=0 while echoing the full request
     * header (including sequence) in ack[1]. Accept outer seq==0 or matching
     * seq; reject any other nonzero outer sequence and any ack[1] mismatch. */
    if (response.sequence != 0u &&
        response.sequence != ((request >> 20) & 0xfffu))
        return YUDI_HFI_GEN7_ACK_SEQ_MISMATCH;
    if (((ack[1] ^ request) >> 20) & 0xfff)
        return YUDI_HFI_GEN7_ACK_SEQ_MISMATCH;
    if (ack[1] != request)
        return YUDI_HFI_GEN7_ACK_REQUEST_MISMATCH;

    out->response_header = ack[0];
    out->request_header = ack[1];
    out->result = ack[2];
    out->response_dwords = dwords;
    out->has_gmu_status = expected_dwords == 4;
    out->gmu_status = out->has_gmu_status ? ack[3] : 0;
    return YUDI_HFI_GEN7_ACK_OK;
}

int yudi_hfi_get_value_reply_parse(const uint32_t *reply, unsigned dwords,
                                   uint32_t request, uint32_t *payload,
                                   unsigned capacity_dwords,
                                   YudiHfiGetValueReply *out)
{
    YudiHfiMessage response, request_message;
    unsigned expected, payload_dwords;

    if (!reply || !out || !request || !payload || !capacity_dwords)
        return YUDI_HFI_GET_VALUE_INVALID;
    if (yudi_hfi_msg_parse(request, &request_message) ||
        request_message.id != YUDI_HFI_MSG_GET_VALUE ||
        request_message.type != YUDI_HFI_MSG_TYPE_CMD)
        return YUDI_HFI_GET_VALUE_INVALID;
    if (dwords < 2)
        return YUDI_HFI_GET_VALUE_TRUNCATED;
    if (yudi_hfi_msg_parse(reply[0], &response))
        return YUDI_HFI_GET_VALUE_BAD_HEADER;
    if (response.type != YUDI_HFI_MSG_TYPE_ACK)
        return YUDI_HFI_GET_VALUE_NOT_ACK;
    if (response.size_bytes < 12)
        return YUDI_HFI_GET_VALUE_BAD_HEADER;

    payload_dwords = response.size_bytes / 4 - 2;
    if (payload_dwords > YUDI_HFI_GET_VALUE_MAX_DWORDS)
        return YUDI_HFI_GET_VALUE_UNSUPPORTED;
    expected = payload_dwords + 2;
    if (dwords < expected)
        return YUDI_HFI_GET_VALUE_TRUNCATED;
    if (dwords > expected)
        return YUDI_HFI_GET_VALUE_EXTRA;

    if (((reply[1] ^ request) >> 20) & 0xfff)
        return YUDI_HFI_GET_VALUE_SEQ_MISMATCH;
    if (reply[1] != request)
        return YUDI_HFI_GET_VALUE_REQUEST_MISMATCH;
    if (payload_dwords > capacity_dwords)
        return YUDI_HFI_GET_VALUE_NO_SPACE;

    /* Commit outputs only after every validation succeeds. */
    for (unsigned i = 0; i < payload_dwords; ++i)
        payload[i] = reply[2 + i];
    out->response_header = reply[0];
    out->request_header = reply[1];
    out->payload_dwords = payload_dwords;
    out->has_value = payload_dwords != 0;
    out->value = payload_dwords ? reply[2] : 0;
    return YUDI_HFI_GET_VALUE_OK;
}

int yudi_hfi_msg_parse(uint32_t header, YudiHfiMessage *out)
{
    if (!out) return -1;
    out->id = header & 0xffu;
    out->size_bytes = ((header >> 8) & 0xffu) * 4;
    out->type = (header >> 16) & 0xfu;
    out->sequence = (header >> 20) & 0xfffu;
    return out->size_bytes ? 0 : -1;
}

int yudi_hfi_ack_matches(uint32_t request, uint32_t response, unsigned ack_type)
{
    if (ack_type != 1 && ack_type != 2) return 0;
    if ((request & 0xffu) != (response & 0xffu)) return 0;
    if (((request >> 20) & 0xfffu) != ((response >> 20) & 0xfffu)) return 0;
    return ((response >> 16) & 0xfu) == ack_type;
}

int yudi_hfi_cmd_feature_ctrl(uint32_t *msg, unsigned dwords,
                              unsigned feature, unsigned enable,
                              unsigned data)
{
    if (!msg || dwords != 4) return -1;
    if (yudi_hfi_msg_header(YUDI_HFI_MSG_FEATURE_CTRL, 16,
                            YUDI_HFI_MSG_TYPE_CMD, 0, &msg[0]))
        return -1;
    msg[1] = feature;
    msg[2] = enable;
    msg[3] = data;
    return 0;
}

int yudi_hfi_cmd_core_fw_start(uint32_t *msg, unsigned dwords)
{
    if (!msg || dwords != 2) return -1;
    if (yudi_hfi_msg_header(YUDI_HFI_MSG_CORE_FW_START, 8,
                            YUDI_HFI_MSG_TYPE_CMD, 0, &msg[0]))
        return -1;
    msg[1] = 0; /* handle */
    return 0;
}

int yudi_hfi_cmd_set_value(uint32_t *msg, unsigned dwords, unsigned type,
                           unsigned subtype, unsigned data)
{
    if (!msg || dwords != 4) return -1;
    if (yudi_hfi_msg_header(YUDI_HFI_MSG_SET_VALUE, 16,
                            YUDI_HFI_MSG_TYPE_CMD, 0, &msg[0]))
        return -1;
    msg[1] = type;
    msg[2] = subtype;
    msg[3] = data;
    return 0;
}

int yudi_hfi_cmd_get_value(uint32_t *msg, unsigned dwords, unsigned type,
                           unsigned subtype)
{
    if (!msg || dwords != 3) return -1;
    if (yudi_hfi_msg_header(YUDI_HFI_MSG_GET_VALUE, 12,
                            YUDI_HFI_MSG_TYPE_CMD, 0, &msg[0]))
        return -1;
    msg[1] = type;
    msg[2] = subtype;
    return 0;
}


int yudi_hfi_ring_write(YudiHfiQueueHeader *hdr, uint32_t *queue,
                        const uint32_t *msg, unsigned dwords)
{
    YudiHfiMessage message;
    unsigned write, read, empty, aligned;

    if (!hdr || !queue || !msg || !dwords || !hdr->queue_size ||
        hdr->status == 0)
        return YUDI_HFI_RING_INVALID;
    if (yudi_hfi_msg_parse(msg[0], &message) ||
        message.size_bytes / 4 != dwords)
        return YUDI_HFI_RING_INVALID;
    aligned = (dwords + 3u) & ~3u;
    write = hdr->write_index;
    read = hdr->read_index;
    if (write >= hdr->queue_size || read >= hdr->queue_size)
        return YUDI_HFI_RING_INVALID;
    empty = (write >= read) ? (hdr->queue_size - (write - read))
                            : (read - write);
    if (empty <= aligned) return YUDI_HFI_RING_FULL;

    for (unsigned i = 0; i < dwords; ++i) {
        queue[write] = msg[i];
        write = (write + 1) % hdr->queue_size;
    }
    for (unsigned i = dwords; i < aligned; ++i) {
        queue[write] = YUDI_HFI_RING_PAD;
        write = (write + 1) % hdr->queue_size;
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    hdr->write_index = write;
    return YUDI_HFI_RING_OK;
}

int yudi_hfi_ring_read(YudiHfiQueueHeader *hdr, const uint32_t *queue,
                       uint32_t *out, unsigned max_dwords,
                       unsigned *out_dwords)
{
    YudiHfiMessage message;
    unsigned read, available, aligned;

    if (!hdr || !queue || !out || !max_dwords || !out_dwords ||
        !hdr->queue_size || hdr->status == 0)
        return YUDI_HFI_RING_INVALID;
    read = hdr->read_index;
    if (read >= hdr->queue_size || hdr->write_index >= hdr->queue_size)
        return YUDI_HFI_RING_INVALID;
    if (read == hdr->write_index)
        return YUDI_HFI_RING_EMPTY;
    if (yudi_hfi_msg_parse(queue[read], &message))
        return YUDI_HFI_RING_INVALID;
    unsigned size = message.size_bytes / 4;
    if (size > max_dwords) return YUDI_HFI_RING_TOO_BIG;
    /* Reject a corrupted header that claims more dwords than the producer has
     * published; otherwise the read would consume stale ring contents. */
    aligned = (size + 3u) & ~3u;
    /* Modular distance from read to write, without write+queue_size overflow. */
    available = hdr->write_index >= read
                    ? hdr->write_index - read
                    : hdr->queue_size - (read - hdr->write_index);
    if (aligned > available)
        return YUDI_HFI_RING_INVALID;

    unsigned index = read;
    for (unsigned i = 0; i < size; ++i) {
        out[i] = queue[index];
        index = (index + 1) % hdr->queue_size;
    }
    /* Advance by the same padded dword count as the writer, relative to the
     * message start. Rounding an absolute index is wrong for queue sizes that
     * are not multiples of four (for example 6): after a wrap the start may
     * no longer be 4-dword aligned. */
    index = (read + aligned) % hdr->queue_size;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    hdr->read_index = index;
    *out_dwords = size;
    return YUDI_HFI_RING_OK;
}
