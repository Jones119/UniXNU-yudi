/* Host tests for the stage31/stage32 HFI contract.  No hardware, no MMIO and
 * no real CM3 release or HFI INIT. */
#include "yudi_hfi_contract.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

#define TABLE_IOVA 0x10000000u
#define REQUEST_ID 12u

static const uint8_t kSession[YUDI_HFI_CONTRACT_SESSION_BYTES] = {
    0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
    0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f
};
static const uint8_t kOtherSession[YUDI_HFI_CONTRACT_SESSION_BYTES] = {
    0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27,
    0x28, 0x29, 0x2a, 0x2b, 0x2c, 0x2d, 0x2e, 0x2f
};

static void make_table(YudiHfiTable *table, uint32_t base)
{
    memset(table, 0xa5, sizeof(*table));
    CHECK(yudi_hfi_table_init(table, base) == 0);
}

static uint32_t make_request(unsigned id, unsigned dwords, unsigned sequence)
{
    uint32_t header = 0;
    CHECK(yudi_hfi_msg_header(id, dwords * 4u, YUDI_HFI_MSG_TYPE_CMD,
                              sequence, &header) == 0);
    return header;
}

static void make_ack(uint32_t ack[3], unsigned id, uint32_t request,
                     unsigned sequence, uint32_t result)
{
    CHECK(yudi_hfi_msg_header(id, 12, YUDI_HFI_MSG_TYPE_ACK, sequence,
                              &ack[0]) == 0);
    ack[1] = request;
    ack[2] = result;
}

static uint64_t stage31_digest_for(
    const uint8_t session[YUDI_HFI_CONTRACT_SESSION_BYTES])
{
    YudiHfiContract released;
    uint64_t digest = 0;

    CHECK(yudi_hfi_contract_init(&released, YUDI_HFI_CONTRACT_STAGE31) ==
          YUDI_HFI_CONTRACT_OK);
    CHECK(yudi_hfi_contract_bind_session(&released, session) ==
          YUDI_HFI_CONTRACT_OK);
    CHECK(yudi_hfi_contract_stage31_release(&released, 0u, 0x100u) ==
          YUDI_HFI_CONTRACT_OK);
    CHECK(yudi_hfi_contract_stage31_digest(&released, &digest) ==
          YUDI_HFI_CONTRACT_OK);
    CHECK(digest != 0u);
    return digest;
}

static void bind32(YudiHfiContract *state)
{
    CHECK(yudi_hfi_contract_bind_session(state, kSession) ==
          YUDI_HFI_CONTRACT_OK);
}

static void ready32(YudiHfiContract *state, YudiHfiTable *table)
{
    uint64_t digest = stage31_digest_for(kSession);

    make_table(table, TABLE_IOVA);
    CHECK(yudi_hfi_contract_init(state, YUDI_HFI_CONTRACT_STAGE32) ==
          YUDI_HFI_CONTRACT_OK);
    bind32(state);
    CHECK(yudi_hfi_contract_stage32_init(state, 1u, kSession, digest, table,
                                         TABLE_IOVA, YUDI_HFI_MEM_BYTES, 1u) ==
          YUDI_HFI_CONTRACT_OK);
}

static void stage31_init_bound(YudiHfiContract *state)
{
    CHECK(yudi_hfi_contract_init(state, YUDI_HFI_CONTRACT_STAGE31) ==
          YUDI_HFI_CONTRACT_OK);
    CHECK(yudi_hfi_contract_bind_session(state, kSession) ==
          YUDI_HFI_CONTRACT_OK);
}

static void test_table_layout_and_bounds(void)
{
    YudiHfiTable table;
    YudiHfiTable bad;

    make_table(&table, TABLE_IOVA);
    CHECK(yudi_hfi_contract_table(&table, TABLE_IOVA,
                                  YUDI_HFI_MEM_BYTES) ==
          YUDI_HFI_CONTRACT_OK);
    CHECK(yudi_hfi_contract_table(&table, TABLE_IOVA, 0x4000u) ==
          YUDI_HFI_CONTRACT_OK);
    CHECK(yudi_hfi_contract_table(NULL, TABLE_IOVA, YUDI_HFI_MEM_BYTES) ==
          YUDI_HFI_CONTRACT_ERR_ARGUMENT);
    CHECK(yudi_hfi_contract_table(&table, TABLE_IOVA,
                                  YUDI_HFI_MEM_BYTES - 1u) ==
          YUDI_HFI_CONTRACT_ERR_BOUNDS);
    CHECK(yudi_hfi_contract_table(&table, 0u, YUDI_HFI_MEM_BYTES) ==
          YUDI_HFI_CONTRACT_ERR_BOUNDS);
    CHECK(yudi_hfi_contract_table(&table, TABLE_IOVA + 4u,
                                  YUDI_HFI_MEM_BYTES) ==
          YUDI_HFI_CONTRACT_ERR_BOUNDS);
    CHECK(yudi_hfi_contract_table(&table, 0xfffff000u, 0x4000u) ==
          YUDI_HFI_CONTRACT_ERR_BOUNDS);

    /* Runtime indices may advance after initialization, but must stay inside
     * the 1024-dword queue and remain 4-dword aligned. */
    table.qhdr[0].read_index = 4u;
    table.qhdr[0].write_index = 8u;
    CHECK(yudi_hfi_contract_table(&table, TABLE_IOVA,
                                  YUDI_HFI_MEM_BYTES) ==
          YUDI_HFI_CONTRACT_OK);
    table.qhdr[0].read_index = 1024u;
    CHECK(yudi_hfi_contract_table(&table, TABLE_IOVA,
                                  YUDI_HFI_MEM_BYTES) ==
          YUDI_HFI_CONTRACT_ERR_BOUNDS);
    table.qhdr[0].read_index = 2u;
    CHECK(yudi_hfi_contract_table(&table, TABLE_IOVA,
                                  YUDI_HFI_MEM_BYTES) ==
          YUDI_HFI_CONTRACT_ERR_BOUNDS);
    table.qhdr[0].read_index = 0u;
    table.qhdr[0].write_index = 1024u;
    CHECK(yudi_hfi_contract_table(&table, TABLE_IOVA,
                                  YUDI_HFI_MEM_BYTES) ==
          YUDI_HFI_CONTRACT_ERR_BOUNDS);

    make_table(&table, TABLE_IOVA);
    bad = table;
    bad.version = 1u;
    CHECK(yudi_hfi_contract_table(&bad, TABLE_IOVA, YUDI_HFI_MEM_BYTES) ==
          YUDI_HFI_CONTRACT_ERR_LAYOUT);
    bad = table;
    bad.size = 209u;
    CHECK(yudi_hfi_contract_table(&bad, TABLE_IOVA, YUDI_HFI_MEM_BYTES) ==
          YUDI_HFI_CONTRACT_ERR_LAYOUT);
    bad = table;
    bad.qhdr0_offset = 5u;
    CHECK(yudi_hfi_contract_table(&bad, TABLE_IOVA, YUDI_HFI_MEM_BYTES) ==
          YUDI_HFI_CONTRACT_ERR_LAYOUT);
    bad = table;
    bad.qhdr_size = 11u;
    CHECK(yudi_hfi_contract_table(&bad, TABLE_IOVA, YUDI_HFI_MEM_BYTES) ==
          YUDI_HFI_CONTRACT_ERR_LAYOUT);
    bad = table;
    bad.num_q = 2u;
    CHECK(yudi_hfi_contract_table(&bad, TABLE_IOVA, YUDI_HFI_MEM_BYTES) ==
          YUDI_HFI_CONTRACT_ERR_LAYOUT);
    bad = table;
    bad.num_active_q = 2u;
    CHECK(yudi_hfi_contract_table(&bad, TABLE_IOVA, YUDI_HFI_MEM_BYTES) ==
          YUDI_HFI_CONTRACT_ERR_LAYOUT);

    bad = table;
    bad.qhdr[0].status = 0u;
    CHECK(yudi_hfi_contract_table(&bad, TABLE_IOVA, YUDI_HFI_MEM_BYTES) ==
          YUDI_HFI_CONTRACT_ERR_LAYOUT);
    bad = table;
    bad.qhdr[0].queue_size = 512u;
    CHECK(yudi_hfi_contract_table(&bad, TABLE_IOVA, YUDI_HFI_MEM_BYTES) ==
          YUDI_HFI_CONTRACT_ERR_LAYOUT);
    bad = table;
    bad.qhdr[1].start_addr += 4u;
    CHECK(yudi_hfi_contract_table(&bad, TABLE_IOVA, YUDI_HFI_MEM_BYTES) ==
          YUDI_HFI_CONTRACT_ERR_LAYOUT);
    bad = table;
    bad.qhdr[2].type = 0x0a02u;
    CHECK(yudi_hfi_contract_table(&bad, TABLE_IOVA, YUDI_HFI_MEM_BYTES) ==
          YUDI_HFI_CONTRACT_ERR_LAYOUT);
    bad = table;
    bad.qhdr[2].type = 0x2803u;
    CHECK(yudi_hfi_contract_table(&bad, TABLE_IOVA, YUDI_HFI_MEM_BYTES) ==
          YUDI_HFI_CONTRACT_ERR_LAYOUT);
    bad = table;
    bad.qhdr[0].msg_size = 1u;
    CHECK(yudi_hfi_contract_table(&bad, TABLE_IOVA, YUDI_HFI_MEM_BYTES) ==
          YUDI_HFI_CONTRACT_ERR_LAYOUT);
    bad = table;
    bad.qhdr[0].unused0 = 1u;
    CHECK(yudi_hfi_contract_table(&bad, TABLE_IOVA, YUDI_HFI_MEM_BYTES) ==
          YUDI_HFI_CONTRACT_ERR_LAYOUT);
    bad = table;
    bad.qhdr[3].status = 1u;
    CHECK(yudi_hfi_contract_table(&bad, TABLE_IOVA, YUDI_HFI_MEM_BYTES) ==
          YUDI_HFI_CONTRACT_ERR_LAYOUT);
}

static int stage31_tamper_rejected(int field)
{
    YudiHfiContract state;

    stage31_init_bound(&state);
    switch (field) {
    case 0: state.hfi_init_attempted = 1u; break;
    case 1: state.hfi_init_ready = 1u; break;
    case 2: state.hfi_status = 1u; break;
    case 3: state.hfi_status_valid = 1u; break;
    case 4: state.pending = 1u; break;
    case 5: state.pending_header = 1u; break;
    case 6: state.pending_sequence = 1u; break;
    case 7: state.sequence_valid = 1u; break;
    case 8: state.last_sequence = 1u; break;
    case 9: state.ack_valid = 1u; break;
    case 10: state.last_ack_header = 1u; break;
    case 11: state.ack_count = 1u; break;
    default: return 0;
    }
    if (yudi_hfi_contract_stage31_release(&state, 0u, 0x100u) !=
        YUDI_HFI_CONTRACT_ERR_STAGE)
        return 0;
    return state.poisoned == 1u && state.cm3_release_attempted == 0u &&
           state.fw_init_ready == 0u && state.stage31_digest_valid == 0u;
}

static void test_stage31_only_release_and_fw_init(void)
{
    YudiHfiContract state;
    YudiHfiTable table;
    uint64_t digest = 0;

    CHECK(yudi_hfi_contract_init(NULL, YUDI_HFI_CONTRACT_STAGE31) ==
          YUDI_HFI_CONTRACT_ERR_ARGUMENT);
    CHECK(yudi_hfi_contract_init(&state, 30u) ==
          YUDI_HFI_CONTRACT_ERR_ARGUMENT);
    CHECK(yudi_hfi_contract_init(&state, YUDI_HFI_CONTRACT_STAGE31) ==
          YUDI_HFI_CONTRACT_OK);

    CHECK(yudi_hfi_contract_stage31_check(1u, 0u, 0x100u, 1u,
                                          0u, 0u, 0u, 0u) ==
          YUDI_HFI_CONTRACT_OK);
    CHECK(yudi_hfi_contract_stage31_check(0u, 0u, 0x100u, 1u,
                                          0u, 0u, 0u, 0u) ==
          YUDI_HFI_CONTRACT_ERR_STAGE);
    CHECK(yudi_hfi_contract_stage31_check(1u, 1u, 0x100u, 1u,
                                          0u, 0u, 0u, 0u) ==
          YUDI_HFI_CONTRACT_ERR_STAGE);
    CHECK(yudi_hfi_contract_stage31_check(1u, 0u, 0x100u, 1u,
                                          1u, 0u, 0u, 0u) ==
          YUDI_HFI_CONTRACT_ERR_STAGE);
    CHECK(yudi_hfi_contract_stage31_check(1u, 0u, 0x100u, 1u,
                                          0u, 1u, 0u, 0u) ==
          YUDI_HFI_CONTRACT_ERR_STAGE);
    CHECK(yudi_hfi_contract_stage31_check(1u, 0u, 0x100u, 1u,
                                          0u, 0u, 1u, 0u) ==
          YUDI_HFI_CONTRACT_ERR_STAGE);
    CHECK(yudi_hfi_contract_stage31_check(1u, 0u, 0x100u, 1u,
                                          0u, 0u, 0u, 1u) ==
          YUDI_HFI_CONTRACT_ERR_STAGE);
    CHECK(yudi_hfi_contract_stage31_check(1u, 0u, 0x100u, 0u,
                                          0u, 0u, 0u, 0u) ==
          YUDI_HFI_CONTRACT_ERR_STATUS);
    CHECK(yudi_hfi_contract_stage31_check(1u, 0u, 0x000u, 1u,
                                          0u, 0u, 0u, 0u) ==
          YUDI_HFI_CONTRACT_ERR_STATUS);
    CHECK(yudi_hfi_contract_stage31_check(1u, 0u, 0x101u, 1u,
                                          0u, 0u, 0u, 0u) ==
          YUDI_HFI_CONTRACT_ERR_STATUS);
    CHECK(yudi_hfi_contract_stage31_check(1u, 0u, 0x200u, 1u,
                                          0u, 0u, 0u, 0u) ==
          YUDI_HFI_CONTRACT_ERR_FIRMWARE);
    CHECK(yudi_hfi_contract_stage31_check(1u, 0u, 0x500u, 1u,
                                          0u, 0u, 0u, 0u) ==
          YUDI_HFI_CONTRACT_ERR_FIRMWARE);

    /* Session binding is mandatory, nonzero and one-shot. */
    uint8_t zero_session[YUDI_HFI_CONTRACT_SESSION_BYTES] = {0};
    CHECK(yudi_hfi_contract_bind_session(NULL, kSession) ==
          YUDI_HFI_CONTRACT_ERR_ARGUMENT);
    CHECK(yudi_hfi_contract_bind_session(&state, NULL) ==
          YUDI_HFI_CONTRACT_ERR_ARGUMENT);
    CHECK(yudi_hfi_contract_bind_session(&state, zero_session) ==
          YUDI_HFI_CONTRACT_ERR_ARGUMENT);
    CHECK(state.session_bound == 0u && state.poisoned == 0u);
    CHECK(yudi_hfi_contract_stage31_release(&state, 0u, 0x100u) ==
          YUDI_HFI_CONTRACT_ERR_SESSION);
    CHECK(state.poisoned == 1u);
    CHECK(yudi_hfi_contract_stage31_digest(&state, &digest) ==
          YUDI_HFI_CONTRACT_ERR_POISONED);

    stage31_init_bound(&state);
    CHECK(yudi_hfi_contract_bind_session(&state, kSession) ==
          YUDI_HFI_CONTRACT_ERR_SESSION);
    CHECK(state.poisoned == 1u);

    stage31_init_bound(&state);
    CHECK(yudi_hfi_contract_stage31_release(&state, 0u, 0x100u) ==
          YUDI_HFI_CONTRACT_OK);
    CHECK(state.cm3_release_attempted == 1u && state.fw_init_ready == 1u);
    CHECK(state.fw_init_result == 0x100u && state.hfi_init_attempted == 0u);
    CHECK(state.stage31_digest_valid == 1u);
    CHECK(yudi_hfi_contract_stage31_digest(&state, &digest) ==
          YUDI_HFI_CONTRACT_OK && digest != 0u);
    CHECK(yudi_hfi_contract_stage31_digest(NULL, &digest) ==
          YUDI_HFI_CONTRACT_ERR_ARGUMENT);
    CHECK(yudi_hfi_contract_stage31_digest(&state, NULL) ==
          YUDI_HFI_CONTRACT_ERR_ARGUMENT);
    CHECK(yudi_hfi_contract_stage31_release(&state, 0u, 0x100u) ==
          YUDI_HFI_CONTRACT_ERR_STAGE);
    CHECK(state.poisoned == 1u);

    stage31_init_bound(&state);
    CHECK(yudi_hfi_contract_stage31_release(&state, 1u, 0x100u) ==
          YUDI_HFI_CONTRACT_ERR_STAGE);
    CHECK(state.poisoned == 1u);
    stage31_init_bound(&state);
    CHECK(yudi_hfi_contract_stage31_release(&state, 0u, 0x200u) ==
          YUDI_HFI_CONTRACT_ERR_FIRMWARE);
    CHECK(state.poisoned == 1u);

    /* stage31_release must inspect HFI fields stored in the state itself, not
     * only the hardcoded stage31_check call (previously unreachable via API). */
    for (int field = 0; field < 12; ++field)
        CHECK(stage31_tamper_rejected(field));

    /* Stage31 must refuse HFI INIT, requests and ACKs without changing HFI
     * state. */
    CHECK(yudi_hfi_contract_init(&state, YUDI_HFI_CONTRACT_STAGE31) ==
          YUDI_HFI_CONTRACT_OK);
    make_table(&table, TABLE_IOVA);
    uint64_t stage31_digest = stage31_digest_for(kSession);
    CHECK(yudi_hfi_contract_stage32_init(&state, 1u, kSession,
                                         stage31_digest, &table, TABLE_IOVA,
                                         YUDI_HFI_MEM_BYTES, 1u) ==
          YUDI_HFI_CONTRACT_ERR_STAGE);
    CHECK(state.hfi_init_attempted == 0u && state.hfi_init_ready == 0u);
    CHECK(state.hfi_status_valid == 0u && state.poisoned == 1u);

    CHECK(yudi_hfi_contract_init(&state, YUDI_HFI_CONTRACT_STAGE31) ==
          YUDI_HFI_CONTRACT_OK);
    CHECK(yudi_hfi_contract_stage32_request(
              &state, make_request(REQUEST_ID, 3u, 1u)) ==
          YUDI_HFI_CONTRACT_ERR_STAGE);
    CHECK(state.pending == 0u && state.hfi_init_ready == 0u);
    CHECK(yudi_hfi_contract_init(&state, YUDI_HFI_CONTRACT_STAGE31) ==
          YUDI_HFI_CONTRACT_OK);
    uint32_t ack[3];
    make_ack(ack, REQUEST_ID, make_request(REQUEST_ID, 3u, 1u), 1u, 0u);
    YudiHfiGen7Ack parsed;
    CHECK(yudi_hfi_contract_stage32_ack(&state, ack, 3u, &parsed) ==
          YUDI_HFI_CONTRACT_ERR_STAGE);
    CHECK(state.ack_count == 0u);

    CHECK(yudi_hfi_contract_init(&state, YUDI_HFI_CONTRACT_STAGE32) ==
          YUDI_HFI_CONTRACT_OK);
    CHECK(yudi_hfi_contract_stage31_release(&state, 0u, 0x100u) ==
          YUDI_HFI_CONTRACT_ERR_STAGE);
}

static void test_stage32_init_and_request(void)
{
    YudiHfiContract state;
    YudiHfiTable table;
    uint64_t digest = stage31_digest_for(kSession);

    make_table(&table, TABLE_IOVA);
    CHECK(yudi_hfi_contract_init(&state, YUDI_HFI_CONTRACT_STAGE32) ==
          YUDI_HFI_CONTRACT_OK);
    bind32(&state);
    CHECK(yudi_hfi_contract_stage32_init(&state, 0u, kSession, digest, &table,
                                         TABLE_IOVA, YUDI_HFI_MEM_BYTES, 1u) ==
          YUDI_HFI_CONTRACT_ERR_STAGE);
    CHECK(state.poisoned == 1u && state.hfi_init_attempted == 0u);

    /* fw_ready is not trusted alone: session/digest binding is mandatory. */
    CHECK(yudi_hfi_contract_init(&state, YUDI_HFI_CONTRACT_STAGE32) ==
          YUDI_HFI_CONTRACT_OK);
    CHECK(yudi_hfi_contract_stage32_init(&state, 1u, kSession, digest, &table,
                                         TABLE_IOVA, YUDI_HFI_MEM_BYTES, 1u) ==
          YUDI_HFI_CONTRACT_ERR_SESSION);
    CHECK(state.poisoned == 1u && state.hfi_init_attempted == 0u);

    CHECK(yudi_hfi_contract_init(&state, YUDI_HFI_CONTRACT_STAGE32) ==
          YUDI_HFI_CONTRACT_OK);
    bind32(&state);
    CHECK(yudi_hfi_contract_stage32_init(&state, 1u, NULL, digest, &table,
                                         TABLE_IOVA, YUDI_HFI_MEM_BYTES, 1u) ==
          YUDI_HFI_CONTRACT_ERR_SESSION);
    CHECK(yudi_hfi_contract_init(&state, YUDI_HFI_CONTRACT_STAGE32) ==
          YUDI_HFI_CONTRACT_OK);
    bind32(&state);
    CHECK(yudi_hfi_contract_stage32_init(&state, 1u, kOtherSession, digest,
                                         &table, TABLE_IOVA,
                                         YUDI_HFI_MEM_BYTES, 1u) ==
          YUDI_HFI_CONTRACT_ERR_SESSION);
    CHECK(yudi_hfi_contract_init(&state, YUDI_HFI_CONTRACT_STAGE32) ==
          YUDI_HFI_CONTRACT_OK);
    bind32(&state);
    CHECK(yudi_hfi_contract_stage32_init(&state, 1u, kSession, 0u, &table,
                                         TABLE_IOVA, YUDI_HFI_MEM_BYTES, 1u) ==
          YUDI_HFI_CONTRACT_ERR_SESSION);
    CHECK(yudi_hfi_contract_init(&state, YUDI_HFI_CONTRACT_STAGE32) ==
          YUDI_HFI_CONTRACT_OK);
    bind32(&state);
    uint64_t other_digest = stage31_digest_for(kOtherSession);
    CHECK(other_digest != digest);
    CHECK(yudi_hfi_contract_stage32_init(&state, 1u, kSession, other_digest,
                                         &table, TABLE_IOVA,
                                         YUDI_HFI_MEM_BYTES, 1u) ==
          YUDI_HFI_CONTRACT_ERR_SESSION);
    CHECK(yudi_hfi_contract_init(&state, YUDI_HFI_CONTRACT_STAGE32) ==
          YUDI_HFI_CONTRACT_OK);
    bind32(&state);
    CHECK(yudi_hfi_contract_stage32_init(&state, 1u, kSession, digest + 1u,
                                         &table, TABLE_IOVA,
                                         YUDI_HFI_MEM_BYTES, 1u) ==
          YUDI_HFI_CONTRACT_ERR_SESSION);

    CHECK(yudi_hfi_contract_init(&state, YUDI_HFI_CONTRACT_STAGE32) ==
          YUDI_HFI_CONTRACT_OK);
    bind32(&state);
    CHECK(yudi_hfi_contract_stage32_init(&state, 1u, kSession, digest, &table,
                                         TABLE_IOVA, YUDI_HFI_MEM_BYTES, 0u) ==
          YUDI_HFI_CONTRACT_ERR_STATUS);
    CHECK(state.hfi_init_attempted == 1u && state.hfi_init_ready == 0u);
    CHECK(state.hfi_status_valid == 1u && state.poisoned == 1u);

    CHECK(yudi_hfi_contract_init(&state, YUDI_HFI_CONTRACT_STAGE32) ==
          YUDI_HFI_CONTRACT_OK);
    bind32(&state);
    CHECK(yudi_hfi_contract_stage32_init(&state, 1u, kSession, digest, &table,
                                         TABLE_IOVA, YUDI_HFI_MEM_BYTES, 2u) ==
          YUDI_HFI_CONTRACT_ERR_STATUS);
    CHECK(yudi_hfi_contract_init(&state, YUDI_HFI_CONTRACT_STAGE32) ==
          YUDI_HFI_CONTRACT_OK);
    bind32(&state);
    CHECK(yudi_hfi_contract_stage32_init(&state, 1u, kSession, digest, &table,
                                         TABLE_IOVA, YUDI_HFI_MEM_BYTES, 3u) ==
          YUDI_HFI_CONTRACT_OK);
    CHECK(state.hfi_init_ready == 1u && state.fw_init_ready == 1u);
    CHECK(state.stage31_digest == digest && state.stage31_digest_valid == 1u);

    CHECK(yudi_hfi_contract_init(&state, YUDI_HFI_CONTRACT_STAGE32) ==
          YUDI_HFI_CONTRACT_OK);
    bind32(&state);
    YudiHfiTable bad = table;
    bad.size = 209u;
    CHECK(yudi_hfi_contract_stage32_init(&state, 1u, kSession, digest, &bad,
                                         TABLE_IOVA, YUDI_HFI_MEM_BYTES, 1u) ==
          YUDI_HFI_CONTRACT_ERR_LAYOUT);
    CHECK(state.poisoned == 1u && state.hfi_init_attempted == 0u);

    CHECK(yudi_hfi_contract_init(&state, YUDI_HFI_CONTRACT_STAGE32) ==
          YUDI_HFI_CONTRACT_OK);
    bind32(&state);
    CHECK(yudi_hfi_contract_stage32_init(&state, 1u, kSession, digest, &table,
                                         TABLE_IOVA, YUDI_HFI_MEM_BYTES - 1u,
                                         1u) == YUDI_HFI_CONTRACT_ERR_BOUNDS);

    ready32(&state, &table);
    CHECK(yudi_hfi_contract_stage32_init(&state, 1u, kSession, digest, &table,
                                         TABLE_IOVA, YUDI_HFI_MEM_BYTES, 1u) ==
          YUDI_HFI_CONTRACT_ERR_STAGE);
    CHECK(state.poisoned == 1u);

    CHECK(yudi_hfi_contract_init(&state, YUDI_HFI_CONTRACT_STAGE32) ==
          YUDI_HFI_CONTRACT_OK);
    CHECK(yudi_hfi_contract_stage32_request(
              &state, make_request(REQUEST_ID, 3u, 1u)) ==
          YUDI_HFI_CONTRACT_ERR_STAGE);
    CHECK(state.poisoned == 1u && state.pending == 0u);

    ready32(&state, &table);
    CHECK(yudi_hfi_contract_stage32_request(&state, 12u) ==
          YUDI_HFI_CONTRACT_ERR_ARGUMENT);
    CHECK(state.poisoned == 0u);
    uint32_t wrong_type = 0;
    CHECK(yudi_hfi_msg_header(REQUEST_ID, 12, YUDI_HFI_MSG_TYPE_ACK, 1u,
                              &wrong_type) == 0);
    CHECK(yudi_hfi_contract_stage32_request(&state, wrong_type) ==
          YUDI_HFI_CONTRACT_ERR_TYPE);
    CHECK(state.poisoned == 1u);

    ready32(&state, &table);
    CHECK(yudi_hfi_msg_header(REQUEST_ID, 12, YUDI_HFI_MSG_TYPE_V1_ACK, 1u,
                              &wrong_type) == 0);
    CHECK(yudi_hfi_contract_stage32_request(&state, wrong_type) ==
          YUDI_HFI_CONTRACT_ERR_TYPE);
    CHECK(state.poisoned == 1u);
    ready32(&state, &table);
    CHECK(yudi_hfi_msg_header(REQUEST_ID, 12, 0xfu, 1u, &wrong_type) == 0);
    CHECK(yudi_hfi_contract_stage32_request(&state, wrong_type) ==
          YUDI_HFI_CONTRACT_ERR_TYPE);

    ready32(&state, &table);
    CHECK(yudi_hfi_contract_stage32_request(
              &state, make_request(REQUEST_ID, 3u, 4095u)) ==
          YUDI_HFI_CONTRACT_ERR_SEQUENCE);
    CHECK(yudi_hfi_contract_init(&state, YUDI_HFI_CONTRACT_STAGE32) ==
          YUDI_HFI_CONTRACT_OK);
    bind32(&state);
    CHECK(yudi_hfi_contract_stage32_init(&state, 1u, kSession, digest, &table,
                                         TABLE_IOVA, YUDI_HFI_MEM_BYTES, 1u) ==
          YUDI_HFI_CONTRACT_OK);
    CHECK(yudi_hfi_contract_stage32_request(
              &state, make_request(REQUEST_ID, 3u, 0u)) ==
          YUDI_HFI_CONTRACT_ERR_SEQUENCE);

    ready32(&state, &table);
    CHECK(yudi_hfi_contract_stage32_request(
              &state, make_request(REQUEST_ID, 3u, 1u)) ==
          YUDI_HFI_CONTRACT_OK);
    CHECK(state.pending == 1u && state.pending_sequence == 1u);
    CHECK(yudi_hfi_contract_stage32_request(
              &state, make_request(REQUEST_ID, 3u, 2u)) ==
          YUDI_HFI_CONTRACT_ERR_BUSY);
    CHECK(state.poisoned == 1u);
}

static void test_stage32_ack_matching_and_negatives(void)
{
    YudiHfiContract state;
    YudiHfiTable table;
    YudiHfiGen7Ack parsed;
    uint32_t ack[4];

    ready32(&state, &table);
    uint32_t req = make_request(REQUEST_ID, 3u, 1u);
    CHECK(yudi_hfi_contract_stage32_request(&state, req) ==
          YUDI_HFI_CONTRACT_OK);
    make_ack(ack, REQUEST_ID, req, 1u, 0u);
    memset(&parsed, 0x5a, sizeof(parsed));
    CHECK(yudi_hfi_contract_stage32_ack(&state, ack, 3u, &parsed) ==
          YUDI_HFI_CONTRACT_OK);
    CHECK(parsed.response_header == ack[0] && parsed.request_header == req);
    CHECK(parsed.result == 0u && parsed.response_dwords == 3u);
    CHECK(parsed.has_gmu_status == 0u);
    CHECK(state.pending == 0u && state.ack_count == 1u);
    CHECK(state.ack_valid == 1u && state.last_ack_header == ack[0]);

    /* Repeated ACK is rejected and poisons the state. */
    CHECK(yudi_hfi_contract_stage32_ack(&state, ack, 3u, &parsed) ==
          YUDI_HFI_CONTRACT_ERR_DUPLICATE);
    CHECK(state.poisoned == 1u);

    /* Wrong ACK id. */
    ready32(&state, &table);
    req = make_request(REQUEST_ID, 3u, 1u);
    CHECK(yudi_hfi_contract_stage32_request(&state, req) ==
          YUDI_HFI_CONTRACT_OK);
    make_ack(ack, REQUEST_ID + 1u, req, 1u, 0u);
    CHECK(yudi_hfi_contract_stage32_ack(&state, ack, 3u, &parsed) ==
          YUDI_HFI_CONTRACT_ERR_ACK);

    /* Wrong ACK type. */
    ready32(&state, &table);
    req = make_request(REQUEST_ID, 3u, 1u);
    CHECK(yudi_hfi_contract_stage32_request(&state, req) ==
          YUDI_HFI_CONTRACT_OK);
    CHECK(yudi_hfi_msg_header(REQUEST_ID, 12, YUDI_HFI_MSG_TYPE_V1_ACK, 1u,
                              &ack[0]) == 0);
    ack[1] = req;
    ack[2] = 0u;
    CHECK(yudi_hfi_contract_stage32_ack(&state, ack, 3u, &parsed) ==
          YUDI_HFI_CONTRACT_ERR_ACK);

    /* ACK echoes a different request header with the same sequence. */
    ready32(&state, &table);
    req = make_request(REQUEST_ID, 3u, 1u);
    CHECK(yudi_hfi_contract_stage32_request(&state, req) ==
          YUDI_HFI_CONTRACT_OK);
    make_ack(ack, REQUEST_ID, make_request(REQUEST_ID + 1u, 3u, 1u), 1u, 0u);
    CHECK(yudi_hfi_contract_stage32_ack(&state, ack, 3u, &parsed) ==
          YUDI_HFI_CONTRACT_ERR_ACK);

    /* ACK sequence rolls back to an earlier request. */
    ready32(&state, &table);
    req = make_request(REQUEST_ID, 3u, 2u);
    CHECK(yudi_hfi_contract_stage32_request(&state, req) ==
          YUDI_HFI_CONTRACT_OK);
    make_ack(ack, REQUEST_ID, make_request(REQUEST_ID, 3u, 1u), 1u, 0u);
    CHECK(yudi_hfi_contract_stage32_ack(&state, ack, 3u, &parsed) ==
          YUDI_HFI_CONTRACT_ERR_SEQUENCE);

    /* Nonzero firmware result is not an ACK success and leaves output alone. */
    ready32(&state, &table);
    req = make_request(REQUEST_ID, 3u, 1u);
    CHECK(yudi_hfi_contract_stage32_request(&state, req) ==
          YUDI_HFI_CONTRACT_OK);
    make_ack(ack, REQUEST_ID, req, 1u, 1u);
    memset(&parsed, 0x5a, sizeof(parsed));
    YudiHfiGen7Ack sentinel = parsed;
    CHECK(yudi_hfi_contract_stage32_ack(&state, ack, 3u, &parsed) ==
          YUDI_HFI_CONTRACT_ERR_FIRMWARE);
    CHECK(memcmp(&parsed, &sentinel, sizeof(parsed)) == 0);
    CHECK(state.poisoned == 1u);

    /* Length boundaries: too short, too long, or header/dword mismatch. */
    ready32(&state, &table);
    req = make_request(REQUEST_ID, 3u, 1u);
    CHECK(yudi_hfi_contract_stage32_request(&state, req) ==
          YUDI_HFI_CONTRACT_OK);
    make_ack(ack, REQUEST_ID, req, 1u, 0u);
    CHECK(yudi_hfi_contract_stage32_ack(&state, ack, 2u, &parsed) ==
          YUDI_HFI_CONTRACT_ERR_BOUNDS);

    ready32(&state, &table);
    req = make_request(REQUEST_ID, 3u, 1u);
    CHECK(yudi_hfi_contract_stage32_request(&state, req) ==
          YUDI_HFI_CONTRACT_OK);
    make_ack(ack, REQUEST_ID, req, 1u, 0u);
    CHECK(yudi_hfi_contract_stage32_ack(&state, ack, 5u, &parsed) ==
          YUDI_HFI_CONTRACT_ERR_BOUNDS);

    ready32(&state, &table);
    req = make_request(REQUEST_ID, 3u, 1u);
    CHECK(yudi_hfi_contract_stage32_request(&state, req) ==
          YUDI_HFI_CONTRACT_OK);
    CHECK(yudi_hfi_msg_header(REQUEST_ID, 16, YUDI_HFI_MSG_TYPE_ACK, 1u,
                              &ack[0]) == 0);
    ack[1] = req;
    ack[2] = 0u;
    CHECK(yudi_hfi_contract_stage32_ack(&state, ack, 3u, &parsed) ==
          YUDI_HFI_CONTRACT_ERR_BOUNDS);

    ready32(&state, &table);
    req = make_request(REQUEST_ID, 3u, 1u);
    CHECK(yudi_hfi_contract_stage32_request(&state, req) ==
          YUDI_HFI_CONTRACT_OK);
    make_ack(ack, REQUEST_ID, req, 1u, 0u);
    CHECK(yudi_hfi_contract_stage32_ack(&state, ack, 4u, &parsed) ==
          YUDI_HFI_CONTRACT_ERR_BOUNDS);

    /* ACK before any request. */
    ready32(&state, &table);
    req = make_request(REQUEST_ID, 3u, 1u);
    make_ack(ack, REQUEST_ID, req, 1u, 0u);
    CHECK(yudi_hfi_contract_stage32_ack(&state, ack, 3u, &parsed) ==
          YUDI_HFI_CONTRACT_ERR_ACK);

    /* Four-dword ACK carries a GMU status and is accepted. */
    ready32(&state, &table);
    req = make_request(REQUEST_ID, 3u, 1u);
    CHECK(yudi_hfi_contract_stage32_request(&state, req) ==
          YUDI_HFI_CONTRACT_OK);
    CHECK(yudi_hfi_msg_header(REQUEST_ID, 16, YUDI_HFI_MSG_TYPE_ACK, 1u,
                              &ack[0]) == 0);
    ack[1] = req;
    ack[2] = 0u;
    ack[3] = 7u;
    CHECK(yudi_hfi_contract_stage32_ack(&state, ack, 4u, &parsed) ==
          YUDI_HFI_CONTRACT_OK);
    CHECK(parsed.response_dwords == 4u && parsed.has_gmu_status == 1u);
    CHECK(parsed.gmu_status == 7u && parsed.result == 0u);

    /* Request sequence rollback after a completed exchange. */
    ready32(&state, &table);
    req = make_request(REQUEST_ID, 3u, 7u);
    CHECK(yudi_hfi_contract_stage32_request(&state, req) ==
          YUDI_HFI_CONTRACT_OK);
    make_ack(ack, REQUEST_ID, req, 7u, 0u);
    CHECK(yudi_hfi_contract_stage32_ack(&state, ack, 3u, &parsed) ==
          YUDI_HFI_CONTRACT_OK);
    CHECK(yudi_hfi_contract_stage32_request(
              &state, make_request(REQUEST_ID, 3u, 6u)) ==
          YUDI_HFI_CONTRACT_ERR_SEQUENCE);
    CHECK(state.poisoned == 1u);

    /* Modulo-4095 wrap: 4094 -> 0 -> 1 is accepted. */
    ready32(&state, &table);
    req = make_request(REQUEST_ID, 3u, 4094u);
    CHECK(yudi_hfi_contract_stage32_request(&state, req) ==
          YUDI_HFI_CONTRACT_OK);
    make_ack(ack, REQUEST_ID, req, 4094u, 0u);
    CHECK(yudi_hfi_contract_stage32_ack(&state, ack, 3u, &parsed) ==
          YUDI_HFI_CONTRACT_OK);
    req = make_request(REQUEST_ID, 3u, 0u);
    CHECK(yudi_hfi_contract_stage32_request(&state, req) ==
          YUDI_HFI_CONTRACT_OK);
    make_ack(ack, REQUEST_ID, req, 0u, 0u);
    CHECK(yudi_hfi_contract_stage32_ack(&state, ack, 3u, &parsed) ==
          YUDI_HFI_CONTRACT_OK);
    req = make_request(REQUEST_ID, 3u, 1u);
    CHECK(yudi_hfi_contract_stage32_request(&state, req) ==
          YUDI_HFI_CONTRACT_OK);

    /* Replaying the previous ACK while a new request is pending. */
    ready32(&state, &table);
    uint32_t req1 = make_request(REQUEST_ID, 3u, 1u);
    CHECK(yudi_hfi_contract_stage32_request(&state, req1) ==
          YUDI_HFI_CONTRACT_OK);
    uint32_t ack1[3];
    make_ack(ack1, REQUEST_ID, req1, 1u, 0u);
    CHECK(yudi_hfi_contract_stage32_ack(&state, ack1, 3u, &parsed) ==
          YUDI_HFI_CONTRACT_OK);
    CHECK(yudi_hfi_contract_stage32_request(
              &state, make_request(REQUEST_ID, 3u, 2u)) ==
          YUDI_HFI_CONTRACT_OK);
    CHECK(yudi_hfi_contract_stage32_ack(&state, ack1, 3u, &parsed) ==
          YUDI_HFI_CONTRACT_ERR_DUPLICATE);

    /* Outer ACK header sequence must match the pending request sequence even
     * when the echoed request dword matches. */
    ready32(&state, &table);
    req = make_request(REQUEST_ID, 3u, 1u);
    CHECK(yudi_hfi_contract_stage32_request(&state, req) ==
          YUDI_HFI_CONTRACT_OK);
    make_ack(ack, REQUEST_ID, req, 2u, 0u);
    CHECK(yudi_hfi_contract_stage32_ack(&state, ack, 3u, &parsed) ==
          YUDI_HFI_CONTRACT_ERR_SEQUENCE);
    CHECK(state.poisoned == 1u);

    /* Replay of an old ACK after the full 4095-sequence space wraps to the same
     * request/ACK header: only a per-sequence history bitmap rejects it. */
    ready32(&state, &table);
    uint32_t old_req = make_request(REQUEST_ID, 3u, 1u);
    uint32_t old_ack[3];
    make_ack(old_ack, REQUEST_ID, old_req, 1u, 0u);
    for (unsigned seq = 1u; seq <= 4094u; ++seq) {
        uint32_t seq_req = make_request(REQUEST_ID, 3u, seq);
        uint32_t seq_ack[3];
        CHECK(yudi_hfi_contract_stage32_request(&state, seq_req) ==
              YUDI_HFI_CONTRACT_OK);
        make_ack(seq_ack, REQUEST_ID, seq_req, seq, 0u);
        CHECK(yudi_hfi_contract_stage32_ack(&state, seq_ack, 3u, &parsed) ==
              YUDI_HFI_CONTRACT_OK);
    }
    uint32_t zero_req = make_request(REQUEST_ID, 3u, 0u);
    CHECK(yudi_hfi_contract_stage32_request(&state, zero_req) ==
          YUDI_HFI_CONTRACT_OK);
    make_ack(ack, REQUEST_ID, zero_req, 0u, 0u);
    CHECK(yudi_hfi_contract_stage32_ack(&state, ack, 3u, &parsed) ==
          YUDI_HFI_CONTRACT_OK);
    CHECK(state.ack_count == 4095u);
    CHECK(yudi_hfi_contract_stage32_request(&state, old_req) ==
          YUDI_HFI_CONTRACT_OK);
    CHECK(yudi_hfi_contract_stage32_ack(&state, old_ack, 3u, &parsed) ==
          YUDI_HFI_CONTRACT_ERR_DUPLICATE);
    CHECK(state.poisoned == 1u);

    CHECK(yudi_hfi_contract_stage32_ack(&state, NULL, 3u, &parsed) ==
          YUDI_HFI_CONTRACT_ERR_ARGUMENT);
    CHECK(yudi_hfi_contract_init(&state, YUDI_HFI_CONTRACT_STAGE32) ==
          YUDI_HFI_CONTRACT_OK);
    CHECK(yudi_hfi_contract_stage32_ack(&state, NULL, 3u, &parsed) ==
          YUDI_HFI_CONTRACT_ERR_ARGUMENT);
    CHECK(yudi_hfi_contract_stage32_ack(&state, ack1, 3u, NULL) ==
          YUDI_HFI_CONTRACT_ERR_ARGUMENT);
}

int main(void)
{
    test_table_layout_and_bounds();
    test_stage31_only_release_and_fw_init();
    test_stage32_init_and_request();
    test_stage32_ack_matching_and_negatives();
    puts("PASS: yudi HFI contract host tests");
    return 0;
}
