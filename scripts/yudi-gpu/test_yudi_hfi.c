/* Host tests for the gen7 HFI queue table and message headers. */
#include "yudi_hfi.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(sizeof(YudiHfiQueueHeader) == 48, "queue header layout");
_Static_assert(sizeof(YudiHfiTable) == 840, "queue table layout");

static void test_table_init_and_validate(void)
{
    YudiHfiTable table;
    const uint32_t base = 0x10000000u;
    memset(&table, 0xa5, sizeof(table));

    assert(yudi_hfi_table_init(&table, base) == 0);
    assert(table.version == 0);
    assert(table.size == 210);
    assert(table.qhdr0_offset == 6);
    assert(table.qhdr_size == 12);
    assert(table.num_q == 3);
    assert(table.num_active_q == 3);

    static const struct {
        uint32_t start;
        uint32_t type;
    } expected[] = {
        {base + 848u, 0x0a00u},
        {base + 848u + 4096u, 0x0a01u},
        {base + 848u + 8192u, 0x2802u},
    };
    for (unsigned i = 0; i < 3; ++i) {
        const YudiHfiQueueHeader *q = &table.qhdr[i];
        assert(q->status == 1);
        assert(q->start_addr == expected[i].start);
        assert(q->type == expected[i].type);
        assert(q->queue_size == 1024);
        assert(q->msg_size == 0);
        assert(q->unused0 == 0 && q->unused1 == 0 && q->unused2 == 0);
        assert(q->unused3 == 0 && q->unused4 == 0);
        assert(q->read_index == 0 && q->write_index == 0);
        assert(yudi_hfi_queue_start(base, i) == expected[i].start);
    }
    for (unsigned i = 3; i < YUDI_HFI_QUEUE_HDR_MAX; ++i)
        assert(table.qhdr[i].status == 0 && table.qhdr[i].start_addr == 0);

    assert(yudi_hfi_table_validate(&table, base) == 0);

    YudiHfiTable bad = table;
    bad.version = 1;
    assert(yudi_hfi_table_validate(&bad, base) == -1);
    bad = table;
    bad.size = 209;
    assert(yudi_hfi_table_validate(&bad, base) == -1);
    bad = table;
    bad.num_active_q = 2;
    assert(yudi_hfi_table_validate(&bad, base) == -1);
    bad = table;
    bad.qhdr[1].status = 0;
    assert(yudi_hfi_table_validate(&bad, base) == -1);
    bad = table;
    bad.qhdr[2].type = 0x2803u;
    assert(yudi_hfi_table_validate(&bad, base) == -1);
    bad = table;
    bad.qhdr[0].queue_size = 512;
    assert(yudi_hfi_table_validate(&bad, base) == -1);
    bad = table;
    bad.qhdr[1].start_addr += 4;
    assert(yudi_hfi_table_validate(&bad, base) == -1);
    bad = table;
    bad.qhdr[2].read_index = 1;
    assert(yudi_hfi_table_validate(&bad, base) == -1);
}

static void test_message_header_roundtrip(void)
{
    uint32_t header = 0;
    YudiHfiMessage msg;

    assert(yudi_hfi_msg_header(5, 64, 0, 7, &header) == 0);
    assert(header == 0x00701005u);
    assert(yudi_hfi_msg_parse(header, &msg) == 0);
    assert(msg.id == 5 && msg.size_bytes == 64 && msg.type == 0 &&
           msg.sequence == 7);

    assert(yudi_hfi_msg_header(0xff, 1020, 0xf, 0xfff, &header) == 0);
    assert(yudi_hfi_msg_parse(header, &msg) == 0);
    assert(msg.id == 0xff && msg.size_bytes == 1020 && msg.type == 0xf &&
           msg.sequence == 0xfff);

    assert(yudi_hfi_msg_header(0, 0, 0, 0, &header) == -1);
    assert(yudi_hfi_msg_header(0, 6, 0, 0, &header) == -1);
    assert(yudi_hfi_msg_header(0, 1024, 0, 0, &header) == -1);
    assert(yudi_hfi_msg_header(256, 4, 0, 0, &header) == -1);
    assert(yudi_hfi_msg_header(0, 4, 16, 0, &header) == -1);
    assert(yudi_hfi_msg_header(0, 4, 0, 4096, &header) == -1);
    assert(yudi_hfi_msg_header(0, 4, 0, 0, NULL) == -1);
    assert(yudi_hfi_msg_parse(0, NULL) == -1);
    assert(yudi_hfi_table_init(NULL, 0x1000) == -1);
    assert(yudi_hfi_table_validate(NULL, 0x1000) == -1);
}

static void test_ack_matching(void)
{
    uint32_t request = 0, response = 0;

    assert(yudi_hfi_msg_header(5, 64, 0, 7, &request) == 0);
    assert(yudi_hfi_msg_header(5, 64, 1, 7, &response) == 0);
    assert(yudi_hfi_ack_matches(request, response, 1) == 1);
    assert(yudi_hfi_ack_matches(request, response, 2) == 0);

    assert(yudi_hfi_msg_header(5, 64, 2, 7, &response) == 0);
    assert(yudi_hfi_ack_matches(request, response, 2) == 1);
    assert(yudi_hfi_ack_matches(request, response, 1) == 0);

    assert(yudi_hfi_msg_header(6, 64, 1, 7, &response) == 0);
    assert(yudi_hfi_ack_matches(request, response, 1) == 0);
    assert(yudi_hfi_msg_header(5, 64, 1, 8, &response) == 0);
    assert(yudi_hfi_ack_matches(request, response, 1) == 0);
}

static void test_ring_write_read_wrap_and_full(void)
{
    uint32_t queue[8] = {0};
    YudiHfiQueueHeader hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.status = 1;
    hdr.queue_size = 8;

    uint32_t msg4[4] = {0, 0x11111111, 0x22222222, 0x33333333};
    uint32_t msg3[3] = {0, 0xaaaaaaaa, 0xbbbbbbbb};
    assert(yudi_hfi_msg_header(0, 16, 0, 1, &msg4[0]) == 0);
    assert(yudi_hfi_msg_header(1, 12, 0, 2, &msg3[0]) == 0);

    assert(yudi_hfi_ring_write(&hdr, queue, msg4, 4) == YUDI_HFI_RING_OK);
    assert(hdr.write_index == 4 && hdr.read_index == 0);
    assert(queue[0] == msg4[0] && queue[3] == msg4[3]);
    assert(yudi_hfi_ring_write(&hdr, queue, msg3, 3) == YUDI_HFI_RING_FULL);
    assert(hdr.write_index == 4);

    uint32_t out[8] = {0};
    unsigned dwords = 0;
    assert(yudi_hfi_ring_read(&hdr, queue, out, 8, &dwords) ==
           YUDI_HFI_RING_OK);
    assert(dwords == 4 && out[0] == msg4[0] && out[3] == msg4[3]);
    assert(hdr.read_index == 4);

    assert(yudi_hfi_ring_write(&hdr, queue, msg3, 3) == YUDI_HFI_RING_OK);
    assert(hdr.write_index == 0);
    assert(queue[4] == msg3[0] && queue[6] == msg3[2]);
    assert(queue[7] == YUDI_HFI_RING_PAD);

    memset(out, 0, sizeof(out));
    assert(yudi_hfi_ring_read(&hdr, queue, out, 8, &dwords) ==
           YUDI_HFI_RING_OK);
    assert(dwords == 3 && out[0] == msg3[0] && out[2] == msg3[2]);
    assert(hdr.read_index == 0);
    assert(yudi_hfi_ring_read(&hdr, queue, out, 8, &dwords) ==
           YUDI_HFI_RING_EMPTY);

    assert(yudi_hfi_ring_write(&hdr, queue, msg4, 4) == YUDI_HFI_RING_OK);
    unsigned before = hdr.read_index;
    assert(yudi_hfi_ring_read(&hdr, queue, out, 3, &dwords) ==
           YUDI_HFI_RING_TOO_BIG);
    assert(hdr.read_index == before);
    assert(yudi_hfi_ring_write(&hdr, queue, msg4, 3) ==
           YUDI_HFI_RING_INVALID);
    hdr.status = 0;
    assert(yudi_hfi_ring_write(&hdr, queue, msg4, 4) ==
           YUDI_HFI_RING_INVALID);
    hdr.status = 1;
    assert(yudi_hfi_ring_write(NULL, queue, msg4, 4) ==
           YUDI_HFI_RING_INVALID);
    assert(yudi_hfi_ring_read(&hdr, queue, NULL, 8, &dwords) ==
           YUDI_HFI_RING_INVALID);
    assert(yudi_hfi_ring_read(&hdr, queue, out, 8, NULL) ==
           YUDI_HFI_RING_INVALID);
}

static void test_ring_corrupt_state(void)
{
    uint32_t queue[8];
    uint32_t msg[4] = {0, 0x11111111, 0x22222222, 0x33333333};
    uint32_t out[8];
    unsigned dwords = 0;
    YudiHfiQueueHeader hdr;

    memset(queue, 0, sizeof(queue));
    memset(&hdr, 0, sizeof(hdr));
    hdr.status = 1;
    hdr.queue_size = 8;
    assert(yudi_hfi_msg_header(1, 16, 0, 1, &msg[0]) == 0);
    assert(yudi_hfi_ring_write(&hdr, queue, msg, 4) == YUDI_HFI_RING_OK);

    /* Producer index out of range. */
    hdr.write_index = 8;
    assert(yudi_hfi_ring_read(&hdr, queue, out, 8, &dwords) ==
           YUDI_HFI_RING_INVALID);
    assert(hdr.read_index == 0);

    /* Consumer index out of range. */
    hdr.write_index = 4;
    hdr.read_index = 8;
    assert(yudi_hfi_ring_read(&hdr, queue, out, 8, &dwords) ==
           YUDI_HFI_RING_INVALID);
    assert(hdr.read_index == 8);
    hdr.read_index = 0;

    /* Corrupted header claims more dwords than the producer published. */
    uint32_t claimed = 0;
    uint32_t saved = queue[0];
    assert(yudi_hfi_msg_header(1, 32, 0, 1, &claimed) == 0);
    queue[0] = claimed;
    assert(yudi_hfi_ring_read(&hdr, queue, out, 8, &dwords) ==
           YUDI_HFI_RING_INVALID);
    assert(hdr.read_index == 0);

    /* Zero dword count is not a message. */
    queue[0] = 1;
    assert(yudi_hfi_ring_read(&hdr, queue, out, 8, &dwords) ==
           YUDI_HFI_RING_INVALID);
    assert(hdr.read_index == 0);

    queue[0] = saved;
    assert(yudi_hfi_ring_read(&hdr, queue, out, 8, &dwords) ==
           YUDI_HFI_RING_OK);
    assert(dwords == 4 && out[0] == msg[0] && out[3] == msg[3]);
    assert(hdr.read_index == 4);
}

static void test_ring_dword_geometries(void)
{
    static const unsigned sizes[] = {1, 2, 3, 5, 7};
    static const unsigned capacities[] = {6, 12, 16, 1024};

    for (unsigned c = 0; c < sizeof(capacities) / sizeof(capacities[0]); ++c) {
        const unsigned capacity = capacities[c];
        uint32_t *queue = calloc(capacity, sizeof(*queue));
        assert(queue);
        for (unsigned s = 0; s < sizeof(sizes) / sizeof(sizes[0]); ++s) {
            const unsigned dwords = sizes[s];
            const unsigned padded = (dwords + 3u) & ~3u;
            const unsigned rounds = capacity * 8u;

            YudiHfiQueueHeader hdr;
            memset(&hdr, 0, sizeof(hdr));
            hdr.status = 1;
            hdr.queue_size = capacity;

            uint32_t msg[8];
            uint32_t out[8];
            memset(msg, 0, sizeof(msg));
            assert(yudi_hfi_msg_header(0x40 + dwords, dwords * 4, 0,
                                       s + 1, &msg[0]) == 0);
            for (unsigned i = 1; i < dwords; ++i)
                msg[i] = 0x1000u * dwords + i;

            /* Empty queue, then repeatedly cross the end and wrap. Keeping a
             * single outstanding message avoids full/empty policy here while
             * exercising every modular index for each dword count. */
            for (unsigned round = 0; round < rounds; ++round) {
                unsigned before_write = hdr.write_index;
                unsigned before_read = hdr.read_index;
                unsigned out_dwords = 0;
                if (padded >= capacity) {
                    /* Ring policy always leaves one slot free, so a message
                     * whose padded size reaches capacity cannot fit. */
                    assert(yudi_hfi_ring_write(&hdr, queue, msg, dwords) ==
                           YUDI_HFI_RING_FULL);
                    assert(hdr.write_index == before_write);
                    assert(hdr.read_index == before_read);
                    break;
                }
                assert(yudi_hfi_ring_write(&hdr, queue, msg, dwords) ==
                       YUDI_HFI_RING_OK);
                assert(hdr.write_index ==
                       (before_write + padded) % capacity);
                assert(hdr.read_index == before_read);

                assert(yudi_hfi_ring_read(&hdr, queue, out, 8,
                                           &out_dwords) == YUDI_HFI_RING_OK);
                assert(out_dwords == dwords);
                assert(memcmp(out, msg, dwords * sizeof(*out)) == 0);
                assert(hdr.read_index == hdr.write_index);
                assert(hdr.read_index ==
                       (before_read + padded) % capacity);
                assert(yudi_hfi_ring_read(&hdr, queue, out, 8,
                                          &out_dwords) ==
                       YUDI_HFI_RING_EMPTY);
            }
        }
        free(queue);
    }
}

static void test_ring_non_power_of_two_wrap_batch(void)
{
    enum { CAPACITY = 6, BATCH = 2 };
    uint32_t queue[CAPACITY] = {0};
    YudiHfiQueueHeader hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.status = 1;
    hdr.queue_size = CAPACITY;

    uint32_t msg3[3] = {0, 0xa1, 0xa2};
    uint32_t msg1[1] = {0};
    uint32_t out[BATCH][3];
    unsigned dwords = 0;
    assert(yudi_hfi_msg_header(3, 12, 0, 1, &msg3[0]) == 0);
    assert(yudi_hfi_msg_header(4, 4, 0, 2, &msg1[0]) == 0);

    /* 3 dwords pad to 4, so after one write/read both indices are 4 on a
     * 6-slot ring. The next 3-dword packet occupies 4,5,0 plus pad 1 and
     * exposes the difference between absolute alignment and start-relative
     * advancement. */
    for (unsigned round = 0; round < 12; ++round) {
        assert(yudi_hfi_ring_write(&hdr, queue, msg3, 3) ==
               YUDI_HFI_RING_OK);
        assert(yudi_hfi_ring_read(&hdr, queue, out[0], 3, &dwords) ==
               YUDI_HFI_RING_OK);
        assert(dwords == 3 && out[0][1] == 0xa1 && out[0][2] == 0xa2);

        assert(yudi_hfi_ring_write(&hdr, queue, msg1, 1) ==
               YUDI_HFI_RING_OK);
        assert(yudi_hfi_ring_read(&hdr, queue, out[1], 3, &dwords) ==
               YUDI_HFI_RING_OK);
        assert(dwords == 1 && out[1][0] == msg1[0]);
    }
    assert(hdr.read_index == hdr.write_index);
}

static void test_gen7_ack_transaction(void)
{
    uint32_t request = 0;
    uint32_t ack[4] = {0};
    YudiHfiGen7Ack parsed;

    assert(yudi_hfi_msg_header(YUDI_HFI_MSG_CORE_FW_START, 8,
                               YUDI_HFI_MSG_TYPE_CMD, 0x123, &request) == 0);
    ack[1] = request;
    ack[2] = 0;
    ack[3] = 0;
    assert(yudi_hfi_msg_header(YUDI_HFI_MSG_ACK, 16,
                               YUDI_HFI_MSG_TYPE_ACK, 0x123, &ack[0]) == 0);
    memset(&parsed, 0xa5, sizeof(parsed));
    assert(yudi_hfi_gen7_ack_parse(ack, 4, request, &parsed) == 0);
    assert(parsed.response_header == ack[0]);
    assert(parsed.request_header == request);
    assert(parsed.result == 0);
    assert(parsed.gmu_status == 0);
    assert(parsed.has_gmu_status == 1);
    assert(parsed.response_dwords == 4);

    /* The outer ACK ID is not the request ID in every firmware message. */
    ack[0] = (ack[0] & 0xffffff00u) | YUDI_HFI_MSG_CORE_FW_START;
    assert(yudi_hfi_gen7_ack_parse(ack, 4, request, &parsed) == 0);

    /* HFI API <= 4 uses the three-dword generic ACK result layout. */
    assert(yudi_hfi_msg_header(YUDI_HFI_MSG_ACK, 12,
                               YUDI_HFI_MSG_TYPE_ACK, 0x123, &ack[0]) == 0);
    assert(yudi_hfi_gen7_ack_parse(ack, 3, request, &parsed) == 0);
    assert(parsed.has_gmu_status == 0);
    assert(parsed.gmu_status == 0);

    /* Nonzero request and GMU results are returned, not mistaken for a
     * malformed envelope. The caller applies the API-version semantics. */
    ack[2] = 0x22;
    ack[3] = YUDI_HFI_GMU_ERROR_NO_ENTRY;
    assert(yudi_hfi_msg_header(YUDI_HFI_MSG_ACK, 16,
                               YUDI_HFI_MSG_TYPE_ACK, 0x123, &ack[0]) == 0);
    assert(yudi_hfi_gen7_ack_parse(ack, 4, request, &parsed) == 0);
    assert(parsed.result == 0x22);
    assert(parsed.gmu_status == YUDI_HFI_GMU_ERROR_NO_ENTRY);

    uint32_t bad[4];
    memcpy(bad, ack, sizeof(bad));
    assert(yudi_hfi_gen7_ack_parse(bad, 2, request, &parsed) ==
           YUDI_HFI_GEN7_ACK_TRUNCATED);
    assert(yudi_hfi_gen7_ack_parse(NULL, 4, request, &parsed) ==
           YUDI_HFI_GEN7_ACK_INVALID);
    assert(yudi_hfi_gen7_ack_parse(ack, 4, request, NULL) ==
           YUDI_HFI_GEN7_ACK_INVALID);
    assert(yudi_hfi_gen7_ack_parse(ack, 4, 0, &parsed) ==
           YUDI_HFI_GEN7_ACK_INVALID);

    memcpy(bad, ack, sizeof(bad));
    bad[0] = (bad[0] & ~0x000f0000u) | (YUDI_HFI_MSG_TYPE_CMD << 16);
    assert(yudi_hfi_gen7_ack_parse(bad, 4, request, &parsed) ==
           YUDI_HFI_GEN7_ACK_NOT_ACK);

    memcpy(bad, ack, sizeof(bad));
    assert(yudi_hfi_msg_header(YUDI_HFI_MSG_ACK, 12,
                               YUDI_HFI_MSG_TYPE_ACK, 0x123, &bad[0]) == 0);
    assert(yudi_hfi_gen7_ack_parse(bad, 4, request, &parsed) ==
           YUDI_HFI_GEN7_ACK_BAD_HEADER);

    /* Outer ack[0].seq is the GMU's independent F2H counter on real yudi
     * gmu_gen70000.bin (CB9C8A74: seq 0 for req seq 1; 679ECC3E: seq 1 for
     * req seq 2). Transaction binding is strictly via ack[1] == request. */
    memcpy(bad, ack, sizeof(bad));
    assert(yudi_hfi_msg_header(YUDI_HFI_MSG_ACK, 16,
                               YUDI_HFI_MSG_TYPE_ACK, 0x124, &bad[0]) == 0);
    assert(yudi_hfi_gen7_ack_parse(bad, 4, request, &parsed) ==
           YUDI_HFI_GEN7_ACK_OK);

    {
        const uint32_t hw_req1 = 0x0010040bu;
        const uint32_t hw_ack1[3] = {0x0001030bu, 0x0010040bu, 0x00000000u};
        assert(yudi_hfi_gen7_ack_parse(hw_ack1, 3, hw_req1, &parsed) ==
               YUDI_HFI_GEN7_ACK_OK);
        assert(parsed.result == YUDI_HFI_GMU_SUCCESS);
        assert(parsed.request_header == hw_req1);
        assert(parsed.has_gmu_status == 0);

        const uint32_t hw_req2 = 0x00203b04u;
        const uint32_t hw_ack2[3] = {0x00110304u, 0x00203b04u, 0x00000000u};
        assert(yudi_hfi_gen7_ack_parse(hw_ack2, 3, hw_req2, &parsed) ==
               YUDI_HFI_GEN7_ACK_OK);
        assert(parsed.result == YUDI_HFI_GMU_SUCCESS);
        assert(parsed.request_header == hw_req2);
        assert(parsed.has_gmu_status == 0);
    }

    memcpy(bad, ack, sizeof(bad));
    bad[1] ^= 1u << 20;
    assert(yudi_hfi_gen7_ack_parse(bad, 4, request, &parsed) ==
           YUDI_HFI_GEN7_ACK_SEQ_MISMATCH);

    memcpy(bad, ack, sizeof(bad));
    bad[1] ^= 1u;
    assert(yudi_hfi_gen7_ack_parse(bad, 4, request, &parsed) ==
           YUDI_HFI_GEN7_ACK_REQUEST_MISMATCH);

    memcpy(bad, ack, sizeof(bad));
    bad[1] ^= 1u << 8;
    assert(yudi_hfi_gen7_ack_parse(bad, 4, request, &parsed) ==
           YUDI_HFI_GEN7_ACK_REQUEST_MISMATCH);
}

static void test_get_value_reply_parse(void)
{
    uint32_t request[3] = {0};
    uint32_t ack[18];
    uint32_t payload[16];
    YudiHfiGetValueReply reply;

    assert(yudi_hfi_cmd_get_value(request, 3, 109, 0) == 0);
    request[0] = (request[0] & ~(0xfffu << 20)) | (0x321u << 20);

    static const unsigned valid_payloads[] = {1, 3, 4, 16};
    for (unsigned s = 0; s < sizeof(valid_payloads) / sizeof(valid_payloads[0]); ++s) {
        const unsigned n = valid_payloads[s];
        memset(ack, 0, sizeof(ack));
        ack[1] = request[0];
        for (unsigned i = 0; i < n; ++i) ack[2 + i] = 0xa5000000u + i;
        assert(yudi_hfi_msg_header(YUDI_HFI_MSG_ACK, (2 + n) * 4,
                                   YUDI_HFI_MSG_TYPE_ACK, 0x321, &ack[0]) == 0);
        memset(payload, 0x5a, sizeof(payload));
        memset(&reply, 0xa5, sizeof(reply));
        assert(yudi_hfi_get_value_reply_parse(ack, 2 + n, request[0],
                                              payload, 16, &reply) ==
               YUDI_HFI_GET_VALUE_OK);
        assert(reply.response_header == ack[0]);
        assert(reply.request_header == request[0]);
        assert(reply.payload_dwords == n);
        assert(reply.has_value == (n != 0));
        assert(reply.value == (n ? ack[2] : 0));
        for (unsigned i = 0; i < n; ++i) assert(payload[i] == ack[2 + i]);
    }

    /* The fixed accessor reads pending_ack.results[2], i.e. data[0], so a
     * reply without that word is a short/invalid property response even
     * though the generic ACK copy itself would accept its declared size. */
    memset(ack, 0, sizeof(ack));
    ack[1] = request[0];
    assert(yudi_hfi_msg_header(YUDI_HFI_MSG_ACK, 8,
                               YUDI_HFI_MSG_TYPE_ACK, 0x321, &ack[0]) == 0);
    memset(&reply, 0xa5, sizeof(reply));
    assert(yudi_hfi_get_value_reply_parse(ack, 2, request[0],
                                          payload, 16, &reply) ==
           YUDI_HFI_GET_VALUE_BAD_HEADER);
    assert(reply.payload_dwords == 0xa5a5a5a5u);

    /* One data word is the minimum property reply. */
    ack[2] = 109;
    ack[0] = (ack[0] & ~(0xffu << 8)) | (3u << 8);
    assert(yudi_hfi_get_value_reply_parse(ack, 3, request[0],
                                          payload, 16, &reply) ==
           YUDI_HFI_GET_VALUE_OK);
    assert(reply.has_value && reply.value == 109 && reply.payload_dwords == 1);

    /* Stock treats UINT_MAX in results[2] as an unsupported property and
     * returns zero; the parser still succeeds because this is reply data, not
     * a malformed message or a generic-ACK GMU status. */
    memset(ack, 0, sizeof(ack));
    ack[1] = request[0];
    ack[2] = UINT32_MAX;
    assert(yudi_hfi_msg_header(YUDI_HFI_MSG_ACK, 12,
                               YUDI_HFI_MSG_TYPE_ACK, 0x321, &ack[0]) == 0);
    assert(yudi_hfi_get_value_reply_parse(ack, 3, request[0],
                                          payload, 16, &reply) ==
           YUDI_HFI_GET_VALUE_OK);
    assert(reply.has_value && reply.value == UINT32_MAX && payload[0] == UINT32_MAX);

    /* Capacity is checked after the wire message is validated. */
    memset(ack, 0, sizeof(ack));
    ack[1] = request[0];
    ack[2] = 1; ack[3] = 2; ack[4] = 3; ack[5] = 4;
    assert(yudi_hfi_msg_header(YUDI_HFI_MSG_ACK, 24,
                               YUDI_HFI_MSG_TYPE_ACK, 0x321, &ack[0]) == 0);
    memset(payload, 0x5a, sizeof(payload));
    memset(&reply, 0xa5, sizeof(reply));
    assert(yudi_hfi_get_value_reply_parse(ack, 6, request[0],
                                          payload, 3, &reply) ==
           YUDI_HFI_GET_VALUE_NO_SPACE);
    for (unsigned i = 0; i < 16; ++i) assert(payload[i] == 0x5a5a5a5au);
    assert(reply.payload_dwords == 0xa5a5a5a5u);

    /* Input shorter than the declared message, including a missing req_hdr. */
    assert(yudi_hfi_get_value_reply_parse(ack, 5, request[0],
                                          payload, 16, &reply) ==
           YUDI_HFI_GET_VALUE_TRUNCATED);
    assert(yudi_hfi_get_value_reply_parse(ack, 1, request[0],
                                          payload, 16, &reply) ==
           YUDI_HFI_GET_VALUE_TRUNCATED);

    /* Extra trailing dwords are a framing error, not more payload. */
    assert(yudi_hfi_get_value_reply_parse(ack, 7, request[0],
                                          payload, 16, &reply) ==
           YUDI_HFI_GET_VALUE_EXTRA);

    /* Declared sizes outside the GET_VALUE layout are malformed/unsupported. */
    uint32_t bad[19];
    memcpy(bad, ack, sizeof(ack));
    bad[0] = (bad[0] & ~(0xffu << 8)) | (0u << 8);
    assert(yudi_hfi_get_value_reply_parse(bad, 2, request[0],
                                          payload, 16, &reply) ==
           YUDI_HFI_GET_VALUE_BAD_HEADER);
    bad[0] = (bad[0] & ~(0xffu << 8)) | (1u << 8);
    assert(yudi_hfi_get_value_reply_parse(bad, 2, request[0],
                                          payload, 16, &reply) ==
           YUDI_HFI_GET_VALUE_BAD_HEADER);
    bad[0] = (bad[0] & ~(0xffu << 8)) | (19u << 8);
    assert(yudi_hfi_get_value_reply_parse(bad, 19, request[0],
                                          payload, 16, &reply) ==
           YUDI_HFI_GET_VALUE_UNSUPPORTED);

    /* A command/error request is not a GET_VALUE ACK. */
    memcpy(bad, ack, sizeof(ack));
    bad[0] = (bad[0] & ~(0xfu << 16)) | (YUDI_HFI_MSG_TYPE_CMD << 16);
    bad[0] = (bad[0] & ~0xffu) | YUDI_HFI_MSG_ERR;
    assert(yudi_hfi_get_value_reply_parse(bad, 6, request[0],
                                          payload, 16, &reply) ==
           YUDI_HFI_GET_VALUE_NOT_ACK);

    memcpy(bad, ack, sizeof(ack));
    bad[1] ^= 1u << 20;
    assert(yudi_hfi_get_value_reply_parse(bad, 6, request[0],
                                          payload, 16, &reply) ==
           YUDI_HFI_GET_VALUE_SEQ_MISMATCH);

    memcpy(bad, ack, sizeof(ack));
    bad[1] ^= 1u;
    assert(yudi_hfi_get_value_reply_parse(bad, 6, request[0],
                                          payload, 16, &reply) ==
           YUDI_HFI_GET_VALUE_REQUEST_MISMATCH);

    assert(yudi_hfi_get_value_reply_parse(NULL, 6, request[0],
                                          payload, 16, &reply) ==
           YUDI_HFI_GET_VALUE_INVALID);
    assert(yudi_hfi_get_value_reply_parse(ack, 6, 0,
                                          payload, 16, &reply) ==
           YUDI_HFI_GET_VALUE_INVALID);
    assert(yudi_hfi_get_value_reply_parse(ack, 6, request[0] ^ 1u,
                                          payload, 16, &reply) ==
           YUDI_HFI_GET_VALUE_INVALID);
    assert(yudi_hfi_get_value_reply_parse(ack, 6, request[0],
                                          payload, 16, NULL) ==
           YUDI_HFI_GET_VALUE_INVALID);
    assert(yudi_hfi_get_value_reply_parse(ack, 6, request[0],
                                          NULL, 1, &reply) ==
           YUDI_HFI_GET_VALUE_INVALID);
}

static void test_get_value_command(void)
{
    uint32_t msg[3] = {0};
    YudiHfiMessage parsed;

    assert(yudi_hfi_cmd_get_value(msg, 3, 109, 0) == 0);
    assert(msg[0] == 0x0000030cu);
    assert(msg[1] == 109 && msg[2] == 0);
    assert(yudi_hfi_msg_parse(msg[0], &parsed) == 0);
    assert(parsed.id == YUDI_HFI_MSG_GET_VALUE);
    assert(parsed.size_bytes == 12 && parsed.type == YUDI_HFI_MSG_TYPE_CMD);

    assert(yudi_hfi_cmd_get_value(NULL, 3, 109, 0) == -1);
    assert(yudi_hfi_cmd_get_value(msg, 2, 109, 0) == -1);
    assert(yudi_hfi_cmd_get_value(msg, 4, 109, 0) == -1);
}

static void test_boot_commands(void)
{
    uint32_t msg[4] = {0};
    YudiHfiMessage parsed;

    assert(YUDI_HFI_MSG_FEATURE_CTRL == 11);
    assert(YUDI_HFI_MSG_SET_VALUE == 13);
    assert(YUDI_HFI_MSG_CORE_FW_START == 14);
    assert(YUDI_HFI_MSG_ACD_TBL == 7);
    assert(YUDI_HFI_FEATURE_LM == 7);
    assert(YUDI_HFI_FEATURE_IFPC == 9);
    assert(YUDI_HFI_FEATURE_BCL == 11);
    assert(YUDI_HFI_FEATURE_ACD == 12);
    assert(YUDI_HFI_ACD_DWORDS == 37);
    assert(YUDI_HFI_DCVS_DWORDS == 59);
    assert(YUDI_HFI_BW_DWORDS == 160);

    assert(yudi_hfi_cmd_feature_ctrl(msg, 4, YUDI_HFI_FEATURE_ACD, 1, 0) == 0);
    assert(msg[0] == 0x0000040bu);
    assert(msg[1] == 12 && msg[2] == 1 && msg[3] == 0);
    assert(yudi_hfi_msg_parse(msg[0], &parsed) == 0);
    assert(parsed.id == 11 && parsed.size_bytes == 16 && parsed.type == 0);

    assert(yudi_hfi_cmd_core_fw_start(msg, 2) == 0);
    assert(msg[0] == 0x0000020eu);
    assert(msg[1] == 0);

    assert(yudi_hfi_cmd_set_value(msg, 4, YUDI_HFI_VALUE_LOG_EVENT_ON, 44, 0) ==
           0);
    assert(msg[0] == 0x0000040du);
    assert(msg[1] == 112 && msg[2] == 44 && msg[3] == 0);

    assert(yudi_hfi_cmd_feature_ctrl(NULL, 4, 0, 0, 0) == -1);
    assert(yudi_hfi_cmd_feature_ctrl(msg, 3, 0, 0, 0) == -1);
    assert(yudi_hfi_cmd_core_fw_start(msg, 4) == -1);
    assert(yudi_hfi_cmd_set_value(msg, 5, 0, 0, 0) == -1);
}

int main(void)
{
    test_table_init_and_validate();
    test_message_header_roundtrip();
    test_ack_matching();
    test_gen7_ack_transaction();
    test_get_value_reply_parse();
    test_get_value_command();
    test_boot_commands();
    test_ring_write_read_wrap_and_full();
    test_ring_corrupt_state();
    test_ring_dword_geometries();
    test_ring_non_power_of_two_wrap_batch();
    puts("PASS: yudi HFI queue table, ring, headers, gen7 ACK and GET_VALUE");
    return 0;
}
