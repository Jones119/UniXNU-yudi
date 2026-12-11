/* Host tests for the gen7 HFI queue table and message headers. */
#include "yudi_hfi.h"

#include <assert.h>
#include <stdio.h>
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
    test_boot_commands();
    test_ring_write_read_wrap_and_full();
    puts("PASS: yudi HFI queue table, ring, message header and ACK matching");
    return 0;
}
