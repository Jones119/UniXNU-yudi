/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host tests for the stage31/stage32 board archive entry adapter. No device,
 * no MMIO, no real CM3/HFI/DDR/SMMU operation and no kernel build. */
#define _POSIX_C_SOURCE 200809L
#include "yudi_gmu31_board_archive.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

#define TABLE_IOVA 0x10000000u
#define REQUEST_ID 12u

static const uint8_t kSession[YUDI_GMU31_ARCHIVE_SESSION_BYTES] = {
    0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
    0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f
};
static const uint8_t kOtherSession[YUDI_GMU31_ARCHIVE_SESSION_BYTES] = {
    0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27,
    0x28, 0x29, 0x2a, 0x2b, 0x2c, 0x2d, 0x2e, 0x2f
};

typedef struct {
    int boot_arg;
    int prepared;
    int request_rc;
    int inputs_rc;
    int request_null;
    int inputs_null;
    int reenter_boot_arg;
    int reenter_prepared;
    int reenter_boot_arg_rc31;
    int reenter_boot_arg_rc32;
    int reenter_prepared_rc31;
    int reenter_prepared_rc32;
    unsigned boot_arg_calls;
    unsigned prepared_calls;
    unsigned request_calls;
    unsigned inputs_calls;

    YudiIccReleaseExpected expected;
    YudiGmu31GateRequest request;
    YudiGmu31ArchiveStage32Input input;

    int prepare_rc;
    int check_rc;
    int start_rc;
    uint32_t start_fw_init_result;
    unsigned prepare_calls;
    unsigned check_calls;
    unsigned start_calls;
    unsigned bad_request_args;

    YudiGmu31ArchiveBackend backend;
    YudiGmu31ArchiveGateOps gate_ops;
} Fake;

static Fake *g_fake;

static uint64_t expected_digest(const uint8_t session[YUDI_GMU31_ARCHIVE_SESSION_BYTES],
                                uint32_t fw_result)
{
    YudiHfiContract hfi;
    uint64_t digest = 0;

    CHECK(yudi_hfi_contract_init(&hfi, YUDI_HFI_CONTRACT_STAGE31) ==
          YUDI_HFI_CONTRACT_OK);
    CHECK(yudi_hfi_contract_bind_session(&hfi, session) ==
          YUDI_HFI_CONTRACT_OK);
    CHECK(yudi_hfi_contract_stage31_release(&hfi, 0u, fw_result) ==
          YUDI_HFI_CONTRACT_OK);
    CHECK(yudi_hfi_contract_stage31_digest(&hfi, &digest) ==
          YUDI_HFI_CONTRACT_OK);
    CHECK(digest != 0u);
    return digest;
}

static void expect_hfi_calls(unsigned init_calls, unsigned request_calls,
                             unsigned ack_calls)
{
    unsigned init = 0u, request = 0u, ack = 0u;

    CHECK(yudi_gmu31_archive_test_hfi_calls(&init, &request, &ack) ==
          YUDI_GMU31_ARCHIVE_OK);
    CHECK(init == init_calls);
    CHECK(request == request_calls);
    CHECK(ack == ack_calls);
}

static int cb_boot_arg(void *cookie)
{
    Fake *fake = (Fake *)cookie;
    ++fake->boot_arg_calls;
    if (fake->reenter_boot_arg) {
        fake->reenter_boot_arg_rc31 = yudi_gmu31_xnu_stage31();
        fake->reenter_boot_arg_rc32 = yudi_gmu31_xnu_stage32();
    }
    return fake->boot_arg;
}

static int cb_prepared(void *cookie)
{
    Fake *fake = (Fake *)cookie;
    ++fake->prepared_calls;
    if (fake->reenter_prepared) {
        fake->reenter_prepared_rc31 = yudi_gmu31_xnu_stage31();
        fake->reenter_prepared_rc32 = yudi_gmu31_xnu_stage32();
    }
    return fake->prepared;
}

static int cb_stage31_request(void *cookie,
                              const YudiGmu31GateRequest **out_request)
{
    Fake *fake = (Fake *)cookie;
    ++fake->request_calls;
    if (fake->request_rc) return fake->request_rc;
    if (!out_request) return -1;
    *out_request = fake->request_null ? NULL : &fake->request;
    return 0;
}

static int cb_stage32_inputs(void *cookie,
                             YudiGmu31ArchiveStage32Input *out_inputs)
{
    Fake *fake = (Fake *)cookie;
    ++fake->inputs_calls;
    if (fake->inputs_rc) return fake->inputs_rc;
    if (!out_inputs) return -1;
    if (!fake->inputs_null) *out_inputs = fake->input;
    return 0;
}

static int fake_prepare(const YudiGmu31GateRequest *request,
                        YudiGmu31ReleaseTicket *ticket,
                        YudiGmuResult *result)
{
    CHECK(g_fake != NULL);
    ++g_fake->prepare_calls;
    if (request != &g_fake->request || !ticket || !result)
        ++g_fake->bad_request_args;
    memset(ticket, 0, sizeof(*ticket));
    memset(result, 0, sizeof(*result));
    if (g_fake->prepare_rc != YUDI_GMU31_GATE_OK) return g_fake->prepare_rc;
    ticket->magic = YUDI_GMU31_TICKET_MAGIC;
    ticket->version = YUDI_GMU31_TICKET_VERSION;
    ticket->state = YUDI_GMU31_TICKET_CHECKED;
    return YUDI_GMU31_GATE_OK;
}

static int fake_check(YudiGmu31ReleaseTicket *ticket,
                      const YudiGmu31GateRequest *request,
                      YudiGmuResult *result)
{
    CHECK(g_fake != NULL);
    ++g_fake->check_calls;
    if (request != &g_fake->request || !ticket || !result ||
        ticket->state != YUDI_GMU31_TICKET_CHECKED)
        ++g_fake->bad_request_args;
    memset(result, 0, sizeof(*result));
    return g_fake->check_rc;
}

static int fake_start(YudiGmu31ReleaseTicket *ticket,
                      const YudiGmu31GateRequest *request,
                      YudiGmuResult *result)
{
    CHECK(g_fake != NULL);
    ++g_fake->start_calls;
    if (request != &g_fake->request || !ticket || !result ||
        ticket->state != YUDI_GMU31_TICKET_CHECKED)
        ++g_fake->bad_request_args;
    memset(result, 0, sizeof(*result));
    if (g_fake->start_rc != YUDI_GMU31_GATE_OK) return g_fake->start_rc;
    ticket->state = YUDI_GMU31_TICKET_CONSUMED;
    result->stage = YUDI_GMU_STAGE_FW_INIT;
    result->cm3_release_attempted = 1u;
    result->release_blocked = 0u;
    result->release_reason = YUDI_GMU_BLOCK_NONE;
    result->fw_init_result = g_fake->start_fw_init_result;
    return YUDI_GMU31_GATE_OK;
}

static void fake_init(Fake *fake)
{
    memset(fake, 0, sizeof(*fake));
    fake->boot_arg = 1;
    fake->prepared = 1;
    fake->start_fw_init_result = 0x100u;

    memcpy(fake->expected.boot_session, kSession, sizeof(kSession));
    fake->request.struct_version = YUDI_GMU31_GATE_VERSION;
    fake->request.struct_size = (uint32_t)sizeof(fake->request);
    fake->request.icc_expected = &fake->expected;

    fake->input.struct_version = YUDI_GMU31_ARCHIVE_INPUT_VERSION;
    fake->input.struct_size = (uint32_t)sizeof(fake->input);
    memcpy(fake->input.session, kSession, sizeof(kSession));
    fake->input.stage31_digest = expected_digest(kSession, 0x100u);
    CHECK(yudi_hfi_table_init(&fake->input.table, TABLE_IOVA) == 0);
    fake->input.table_iova = TABLE_IOVA;
    fake->input.extent_bytes = YUDI_HFI_MEM_BYTES;
    fake->input.hfi_status = 1u;
    CHECK(yudi_hfi_msg_header(REQUEST_ID, 12u, YUDI_HFI_MSG_TYPE_CMD, 1u,
                              &fake->input.request_header) == 0);
    CHECK(yudi_hfi_msg_header(REQUEST_ID, 12u, YUDI_HFI_MSG_TYPE_ACK, 1u,
                              &fake->input.ack[0]) == 0);
    fake->input.ack[1] = fake->input.request_header;
    fake->input.ack[2] = 0u;
    fake->input.ack[3] = 0u;
    fake->input.ack_dwords = 3u;
    memcpy(fake->input.firmware, YUDI_GMU31_HFI_PREP_FIRMWARE,
           sizeof(YUDI_GMU31_HFI_PREP_FIRMWARE));
    fake->input.firmware_len =
        (uint32_t)(sizeof(YUDI_GMU31_HFI_PREP_FIRMWARE) - 1u);

    fake->backend.struct_version = YUDI_GMU31_ARCHIVE_BACKEND_VERSION;
    fake->backend.struct_size = (uint32_t)sizeof(fake->backend);
    fake->backend.cookie = fake;
    fake->backend.boot_arg_enabled = cb_boot_arg;
    fake->backend.platform_prepared = cb_prepared;
    fake->backend.stage31_request = cb_stage31_request;
    fake->backend.stage32_inputs = cb_stage32_inputs;

    fake->gate_ops.ticket_prepare = fake_prepare;
    fake->gate_ops.ticket_check = fake_check;
    fake->gate_ops.start_checked = fake_start;
}

static void install_fake(Fake *fake, int use_fake_gate)
{
    fake_init(fake);
    g_fake = fake;
    CHECK(yudi_gmu31_archive_test_register(
              &fake->backend, use_fake_gate ? &fake->gate_ops : NULL) ==
          YUDI_GMU31_ARCHIVE_OK);
}

static void stage31_ok(Fake *fake)
{
    install_fake(fake, 1);
    CHECK(yudi_gmu31_xnu_stage31() == YUDI_GMU31_ARCHIVE_OK);
    CHECK(fake->prepare_calls == 1u && fake->check_calls == 1u &&
          fake->start_calls == 1u);
    CHECK(fake->bad_request_args == 0u);
}

static void test_boot_arg_off(void)
{
    Fake fake;

    install_fake(&fake, 1);
    fake.boot_arg = 0;
    CHECK(yudi_gmu31_xnu_stage31() == YUDI_GMU31_ARCHIVE_ERR_DISABLED);
    CHECK(fake.boot_arg_calls == 1u);
    CHECK(fake.prepared_calls == 0u && fake.request_calls == 0u);
    CHECK(fake.prepare_calls == 0u && fake.check_calls == 0u &&
          fake.start_calls == 0u);
    CHECK(yudi_gmu31_xnu_stage31() == YUDI_GMU31_ARCHIVE_ERR_DISABLED);
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_DISABLED);
    CHECK(fake.prepared_calls == 0u && fake.request_calls == 0u &&
          fake.inputs_calls == 0u);
    CHECK(fake.boot_arg_calls == 1u);

    /* Only exact 1 enables entry; cached disabled never probes again. */
    fake.boot_arg = 2;
    CHECK(yudi_gmu31_xnu_stage31() == YUDI_GMU31_ARCHIVE_ERR_DISABLED);
    CHECK(fake.boot_arg_calls == 1u && fake.prepare_calls == 0u);

    install_fake(&fake, 1);
    fake.boot_arg = 2;
    CHECK(yudi_gmu31_xnu_stage31() == YUDI_GMU31_ARCHIVE_ERR_DISABLED);
    CHECK(fake.boot_arg_calls == 1u && fake.prepared_calls == 0u &&
          fake.prepare_calls == 0u);
    CHECK(yudi_gmu31_xnu_stage31() == YUDI_GMU31_ARCHIVE_ERR_DISABLED);
    CHECK(fake.boot_arg_calls == 1u);
}

static void test_not_prepared(void)
{
    Fake fake;

    install_fake(&fake, 1);
    fake.prepared = 0;
    CHECK(yudi_gmu31_xnu_stage31() ==
          YUDI_GMU31_ARCHIVE_ERR_NOT_PREPARED);
    CHECK(fake.prepared_calls == 1u && fake.request_calls == 0u);
    CHECK(fake.prepare_calls == 0u && fake.start_calls == 0u);
    CHECK(yudi_gmu31_xnu_stage31() == YUDI_GMU31_ARCHIVE_ERR_RETAINED);
    CHECK(fake.boot_arg_calls == 1u && fake.prepared_calls == 1u &&
          fake.prepare_calls == 0u);
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_RETAINED);
    CHECK(fake.boot_arg_calls == 1u && fake.prepared_calls == 1u);
}

static void test_gate_rejects_and_maps_fixed_codes(void)
{
    static const struct {
        int gate_rc;
        int archive_rc;
    } map[] = {
        { YUDI_GMU31_GATE_ERR_INPUT, YUDI_GMU31_ARCHIVE_ERR_GATE_INPUT },
        { YUDI_GMU31_GATE_ERR_TICKET, YUDI_GMU31_ARCHIVE_ERR_GATE_TICKET },
        { YUDI_GMU31_GATE_ERR_ICC_SEAL,
          YUDI_GMU31_ARCHIVE_ERR_GATE_ICC_SEAL },
        { YUDI_GMU31_GATE_ERR_ICC_NOT_READY,
          YUDI_GMU31_ARCHIVE_ERR_GATE_ICC_NOT_READY },
        { YUDI_GMU31_GATE_ERR_MAPPING,
          YUDI_GMU31_ARCHIVE_ERR_GATE_MAPPING },
        { YUDI_GMU31_GATE_ERR_LOCAL, YUDI_GMU31_ARCHIVE_ERR_GATE_LOCAL },
        { YUDI_GMU31_GATE_ERR_BLOCKED,
          YUDI_GMU31_ARCHIVE_ERR_GATE_BLOCKED },
        { 5, YUDI_GMU31_ARCHIVE_ERR_GATE_UNKNOWN },
    };

    for (unsigned i = 0; i < sizeof(map) / sizeof(map[0]); ++i) {
        Fake fake;
        install_fake(&fake, 1);
        fake.prepare_rc = map[i].gate_rc;
        CHECK(yudi_gmu31_xnu_stage31() == map[i].archive_rc);
        CHECK(fake.request_calls == 1u && fake.prepare_calls == 1u &&
              fake.check_calls == 0u && fake.start_calls == 0u);
        CHECK(yudi_gmu31_xnu_stage31() ==
              YUDI_GMU31_ARCHIVE_ERR_RETAINED);
        CHECK(fake.prepare_calls == 1u && fake.check_calls == 0u &&
              fake.start_calls == 0u);
        CHECK(fake.boot_arg_calls == 1u && fake.prepared_calls == 1u);
    }

    /* ticket_check failure after a successful prepare. */
    {
        Fake fake;
        install_fake(&fake, 1);
        fake.check_rc = YUDI_GMU31_GATE_ERR_TICKET;
        CHECK(yudi_gmu31_xnu_stage31() ==
              YUDI_GMU31_ARCHIVE_ERR_GATE_TICKET);
        CHECK(fake.prepare_calls == 1u && fake.check_calls == 1u &&
              fake.start_calls == 0u);
        CHECK(yudi_gmu31_xnu_stage31() ==
              YUDI_GMU31_ARCHIVE_ERR_RETAINED);
        CHECK(fake.prepare_calls == 1u && fake.check_calls == 1u &&
              fake.start_calls == 0u);
        CHECK(fake.boot_arg_calls == 1u && fake.prepared_calls == 1u);
    }

    /* start_checked failure after prepare/check; no retry and no stage32.
     * start_checked is the single CM3 release / FW_INIT_RESULT attempt. */
    {
        Fake fake;
        install_fake(&fake, 1);
        fake.start_rc = YUDI_GMU31_GATE_ERR_BLOCKED;
        CHECK(yudi_gmu31_xnu_stage31() ==
              YUDI_GMU31_ARCHIVE_ERR_GATE_BLOCKED);
        CHECK(fake.request_calls == 1u && fake.prepare_calls == 1u &&
              fake.check_calls == 1u && fake.start_calls == 1u &&
              fake.inputs_calls == 0u);
        CHECK(yudi_gmu31_xnu_stage31() ==
              YUDI_GMU31_ARCHIVE_ERR_RETAINED);
        CHECK(yudi_gmu31_xnu_stage32() ==
              YUDI_GMU31_ARCHIVE_ERR_RETAINED);
        CHECK(fake.request_calls == 1u && fake.prepare_calls == 1u &&
              fake.check_calls == 1u && fake.start_calls == 1u &&
              fake.inputs_calls == 0u);
        CHECK(fake.boot_arg_calls == 1u && fake.prepared_calls == 1u);
    }
}

static void test_real_gate_rejects_unprepared_request(void)
{
    Fake fake;

    install_fake(&fake, 0);
    fake.request.struct_version = 0u;
    CHECK(yudi_gmu31_xnu_stage31() == YUDI_GMU31_ARCHIVE_ERR_GATE_INPUT);
    CHECK(fake.request_calls == 1u);
    CHECK(yudi_gmu31_xnu_stage31() == YUDI_GMU31_ARCHIVE_ERR_RETAINED);
    CHECK(fake.request_calls == 1u && fake.boot_arg_calls == 1u &&
          fake.prepared_calls == 1u);
}

static void test_stage31_result_must_make_token(void)
{
    Fake fake;

    /* Gate says OK but FW_INIT result cannot produce a stage31 token. */
    install_fake(&fake, 1);
    fake.start_fw_init_result = 0u;
    CHECK(yudi_gmu31_xnu_stage31() == YUDI_GMU31_ARCHIVE_ERR_RESULT);
    CHECK(fake.start_calls == 1u);
    CHECK(yudi_gmu31_xnu_stage31() == YUDI_GMU31_ARCHIVE_ERR_RETAINED);
    CHECK(fake.start_calls == 1u);

    /* Missing expected session pointer is also retained. */
    install_fake(&fake, 1);
    fake.request.icc_expected = NULL;
    CHECK(yudi_gmu31_xnu_stage31() == YUDI_GMU31_ARCHIVE_ERR_RESULT);
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_RETAINED);

    /* All-zero boot session is rejected, never treated as a wildcard. */
    install_fake(&fake, 1);
    memset(fake.expected.boot_session, 0, sizeof(fake.expected.boot_session));
    CHECK(yudi_gmu31_xnu_stage31() == YUDI_GMU31_ARCHIVE_ERR_SESSION);
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_RETAINED);
}

static void test_stage32_before_stage31(void)
{
    Fake fake;

    install_fake(&fake, 1);
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_ORDER);
    CHECK(fake.boot_arg_calls == 1u);
    CHECK(fake.inputs_calls == 0u && fake.prepare_calls == 0u &&
          fake.start_calls == 0u);
    CHECK(yudi_gmu31_xnu_stage31() == YUDI_GMU31_ARCHIVE_ERR_RETAINED);
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_RETAINED);
    CHECK(fake.boot_arg_calls == 1u && fake.prepared_calls == 0u &&
          fake.prepare_calls == 0u && fake.inputs_calls == 0u);
}

static void test_session_digest_mismatch_and_retained(void)
{
    Fake fake;

    /* Wrong session at stage32. */
    stage31_ok(&fake);
    memcpy(fake.input.session, kOtherSession, sizeof(kOtherSession));
    fake.input.stage31_digest = expected_digest(kOtherSession, 0x100u);
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_SESSION);
    CHECK(fake.inputs_calls == 1u);
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_RETAINED);
    CHECK(yudi_gmu31_xnu_stage31() == YUDI_GMU31_ARCHIVE_ERR_RETAINED);
    CHECK(fake.inputs_calls == 1u && fake.prepare_calls == 1u);

    /* Same session but wrong stage31 digest. */
    stage31_ok(&fake);
    fake.input.stage31_digest ^= 1u;
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_DIGEST);
    CHECK(fake.inputs_calls == 1u);
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_RETAINED);
    CHECK(fake.inputs_calls == 1u);

    /* Zero digest is not a wildcard. */
    stage31_ok(&fake);
    fake.input.stage31_digest = 0u;
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_DIGEST);
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_RETAINED);
    CHECK(fake.boot_arg_calls == 1u && fake.prepared_calls == 2u &&
          fake.inputs_calls == 1u);

    /* Platform prepared dropping after stage31 must still fail closed. */
    stage31_ok(&fake);
    CHECK(fake.prepared_calls == 1u);
    fake.prepared = 0;
    CHECK(yudi_gmu31_xnu_stage32() ==
          YUDI_GMU31_ARCHIVE_ERR_NOT_PREPARED);
    CHECK(fake.prepared_calls == 2u && fake.inputs_calls == 0u);
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_RETAINED);
    CHECK(yudi_gmu31_xnu_stage31() == YUDI_GMU31_ARCHIVE_ERR_RETAINED);
    CHECK(fake.prepared_calls == 2u && fake.inputs_calls == 0u &&
          fake.boot_arg_calls == 1u && fake.prepare_calls == 1u &&
          fake.start_calls == 1u);
}

static void test_success_host_fake_and_repeat(void)
{
    Fake fake;

    stage31_ok(&fake);
    CHECK(fake.boot_arg_calls == 1u && fake.prepared_calls == 1u &&
          fake.request_calls == 1u && fake.inputs_calls == 0u);

    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_OK);
    CHECK(fake.inputs_calls == 1u && fake.prepared_calls == 2u &&
          fake.boot_arg_calls == 1u);
    CHECK(fake.prepare_calls == 1u && fake.check_calls == 1u &&
          fake.start_calls == 1u);

    /* Repeats report REPEAT and never re-enter callbacks/gate/HFI. */
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_REPEAT);
    CHECK(yudi_gmu31_xnu_stage31() == YUDI_GMU31_ARCHIVE_ERR_REPEAT);
    CHECK(fake.inputs_calls == 1u && fake.request_calls == 1u &&
          fake.prepare_calls == 1u && fake.start_calls == 1u &&
          fake.check_calls == 1u && fake.boot_arg_calls == 1u &&
          fake.prepared_calls == 2u);
}

static void test_stage32_hfi_failure_retained(void)
{
    Fake fake;

    stage31_ok(&fake);
    fake.input.hfi_status = 0u;
    CHECK(yudi_gmu31_xnu_stage32() ==
          YUDI_GMU31_ARCHIVE_ERR_STAGE32_HFI);
    CHECK(fake.inputs_calls == 1u);
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_RETAINED);
    CHECK(fake.inputs_calls == 1u);

    stage31_ok(&fake);
    fake.input.request_header = 0u;
    CHECK(yudi_gmu31_xnu_stage32() ==
          YUDI_GMU31_ARCHIVE_ERR_STAGE32_HFI);
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_RETAINED);

    stage31_ok(&fake);
    fake.input.ack[2] = 1u;
    CHECK(yudi_gmu31_xnu_stage32() ==
          YUDI_GMU31_ARCHIVE_ERR_STAGE32_HFI);
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_RETAINED);

    stage31_ok(&fake);
    fake.input.extent_bytes = YUDI_HFI_MEM_BYTES - 1u;
    CHECK(yudi_gmu31_xnu_stage32() ==
          YUDI_GMU31_ARCHIVE_ERR_STAGE32_PREP);
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_RETAINED);
}

/* Every queue/firmware preparation failure is one fixed code, is retained for
 * the boot and never reaches the HFI INIT record. */
static void test_stage32_prep_rejects_and_retained(void)
{
    Fake fake;

    /* Firmware name is not the recorded gen7 name. */
    stage31_ok(&fake);
    memcpy(fake.input.firmware, "c500_gmu.bin", 12u);
    fake.input.firmware[12] = '\0';
    fake.input.firmware_len = 12u;
    CHECK(yudi_gmu31_xnu_stage32() ==
          YUDI_GMU31_ARCHIVE_ERR_STAGE32_PREP);
    CHECK(fake.inputs_calls == 1u);
    expect_hfi_calls(0u, 0u, 0u);
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_RETAINED);
    CHECK(fake.inputs_calls == 1u);
    expect_hfi_calls(0u, 0u, 0u);

    /* Empty firmware name is not a wildcard. */
    stage31_ok(&fake);
    fake.input.firmware_len = 0u;
    fake.input.firmware[0] = '\0';
    CHECK(yudi_gmu31_xnu_stage32() ==
          YUDI_GMU31_ARCHIVE_ERR_STAGE32_PREP);
    expect_hfi_calls(0u, 0u, 0u);
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_RETAINED);

    /* A queue that already advanced is a live ring, not an empty one. */
    stage31_ok(&fake);
    fake.input.table.qhdr[1].write_index = 4u;
    CHECK(yudi_gmu31_xnu_stage32() ==
          YUDI_GMU31_ARCHIVE_ERR_STAGE32_PREP);
    expect_hfi_calls(0u, 0u, 0u);
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_RETAINED);
    expect_hfi_calls(0u, 0u, 0u);

    /* Table IOVA no longer matches the snapshot table. */
    stage31_ok(&fake);
    fake.input.table_iova = TABLE_IOVA + 0x100u;
    CHECK(yudi_gmu31_xnu_stage32() ==
          YUDI_GMU31_ARCHIVE_ERR_STAGE32_PREP);
    expect_hfi_calls(0u, 0u, 0u);
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_RETAINED);

    /* Broken table layout. */
    stage31_ok(&fake);
    fake.input.table.num_q = 2u;
    CHECK(yudi_gmu31_xnu_stage32() ==
          YUDI_GMU31_ARCHIVE_ERR_STAGE32_PREP);
    expect_hfi_calls(0u, 0u, 0u);
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_RETAINED);

    /* An extent that does not fit the 32-bit prep field is rejected, never
     * silently narrowed. */
    stage31_ok(&fake);
    fake.input.extent_bytes = (size_t)UINT32_MAX + 1u;
    CHECK(yudi_gmu31_xnu_stage32() ==
          YUDI_GMU31_ARCHIVE_ERR_STAGE32_PREP);
    expect_hfi_calls(0u, 0u, 0u);
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_RETAINED);

    /* The same tree succeeds once the preparation input is valid, so the
     * rejection above is the prep gate and not a generic stage32 failure. */
    stage31_ok(&fake);
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_OK);
    CHECK(fake.inputs_calls == 1u);
    expect_hfi_calls(1u, 1u, 1u);
}

static void test_backend_missing_or_malformed(void)
{
    Fake fake;

    yudi_gmu31_archive_test_reset();
    CHECK(yudi_gmu31_xnu_stage31() == YUDI_GMU31_ARCHIVE_ERR_UNSUPPORTED);
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_UNSUPPORTED);
    CHECK(yudi_gmu31_xnu_stage31() == YUDI_GMU31_ARCHIVE_ERR_UNSUPPORTED);

    fake_init(&fake);
    CHECK(yudi_gmu31_archive_test_register(NULL, &fake.gate_ops) ==
          YUDI_GMU31_ARCHIVE_ERR_BACKEND);

    fake_init(&fake);
    fake.backend.struct_version = 0u;
    CHECK(yudi_gmu31_archive_test_register(&fake.backend, &fake.gate_ops) ==
          YUDI_GMU31_ARCHIVE_ERR_BACKEND);

    fake_init(&fake);
    fake.backend.struct_size = 0u;
    CHECK(yudi_gmu31_archive_test_register(&fake.backend, &fake.gate_ops) ==
          YUDI_GMU31_ARCHIVE_ERR_BACKEND);

    fake_init(&fake);
    fake.backend.stage32_inputs = NULL;
    CHECK(yudi_gmu31_archive_test_register(&fake.backend, &fake.gate_ops) ==
          YUDI_GMU31_ARCHIVE_ERR_BACKEND);

    fake_init(&fake);
    fake.gate_ops.start_checked = NULL;
    CHECK(yudi_gmu31_archive_test_register(&fake.backend, &fake.gate_ops) ==
          YUDI_GMU31_ARCHIVE_ERR_BACKEND);

    /* Backend callback failures retain the session without retry. */
    install_fake(&fake, 1);
    fake.request_rc = -1;
    CHECK(yudi_gmu31_xnu_stage31() == YUDI_GMU31_ARCHIVE_ERR_BACKEND);
    CHECK(fake.request_calls == 1u && fake.prepare_calls == 0u);
    CHECK(yudi_gmu31_xnu_stage31() == YUDI_GMU31_ARCHIVE_ERR_RETAINED);
    CHECK(fake.request_calls == 1u && fake.prepare_calls == 0u &&
          fake.boot_arg_calls == 1u && fake.prepared_calls == 1u);

    /* Callback success with NULL request pointer is also a backend error. */
    install_fake(&fake, 1);
    fake.request_null = 1;
    CHECK(yudi_gmu31_xnu_stage31() == YUDI_GMU31_ARCHIVE_ERR_BACKEND);
    CHECK(fake.request_calls == 1u && fake.prepare_calls == 0u);
    CHECK(yudi_gmu31_xnu_stage31() == YUDI_GMU31_ARCHIVE_ERR_RETAINED);
    CHECK(fake.request_calls == 1u && fake.prepare_calls == 0u);
    CHECK(fake.boot_arg_calls == 1u && fake.prepared_calls == 1u);

    stage31_ok(&fake);
    fake.inputs_rc = -1;
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_BACKEND);
    CHECK(fake.inputs_calls == 1u);
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_RETAINED);
    CHECK(fake.inputs_calls == 1u);

    stage31_ok(&fake);
    fake.input.struct_version = 0u;
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_BACKEND);
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_RETAINED);
    CHECK(fake.inputs_calls == 1u);

    /* Older input version (v1 had no firmware fields) is rejected. */
    stage31_ok(&fake);
    fake.input.struct_version = 1u;
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_BACKEND);
    expect_hfi_calls(0u, 0u, 0u);
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_RETAINED);

    stage31_ok(&fake);
    fake.input.struct_size = 0u;
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_BACKEND);
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_RETAINED);

    /* Success with untouched zeroed input is rejected as malformed backend. */
    stage31_ok(&fake);
    fake.inputs_null = 1;
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_BACKEND);
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_RETAINED);
    CHECK(fake.inputs_calls == 1u);
}

static void test_reentry_one_shot_counts(void)
{
    Fake fake;

    /* Re-entry from platform_prepared must not recurse into prepared/gate. */
    install_fake(&fake, 1);
    fake.reenter_prepared = 1;
    CHECK(yudi_gmu31_xnu_stage31() == YUDI_GMU31_ARCHIVE_OK);
    CHECK(fake.boot_arg_calls == 1u && fake.prepared_calls == 1u &&
          fake.prepare_calls == 1u && fake.check_calls == 1u &&
          fake.start_calls == 1u && fake.inputs_calls == 0u);
    CHECK(fake.reenter_prepared_rc31 == YUDI_GMU31_ARCHIVE_ERR_RETAINED);
    CHECK(fake.reenter_prepared_rc32 == YUDI_GMU31_ARCHIVE_ERR_RETAINED);
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_OK);
    CHECK(fake.boot_arg_calls == 1u && fake.prepared_calls == 2u &&
          fake.prepare_calls == 1u && fake.check_calls == 1u &&
          fake.start_calls == 1u && fake.inputs_calls == 1u);
    CHECK(fake.reenter_prepared_rc31 == YUDI_GMU31_ARCHIVE_ERR_RETAINED);
    CHECK(fake.reenter_prepared_rc32 == YUDI_GMU31_ARCHIVE_ERR_RETAINED);
    CHECK(yudi_gmu31_xnu_stage31() == YUDI_GMU31_ARCHIVE_ERR_REPEAT);
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_REPEAT);
    CHECK(fake.boot_arg_calls == 1u && fake.prepared_calls == 2u &&
          fake.prepare_calls == 1u && fake.check_calls == 1u &&
          fake.start_calls == 1u && fake.inputs_calls == 1u);

    /* Re-entry from platform_prepared on a failing gate stays retained. */
    install_fake(&fake, 1);
    fake.reenter_prepared = 1;
    fake.prepare_rc = YUDI_GMU31_GATE_ERR_MAPPING;
    CHECK(yudi_gmu31_xnu_stage31() ==
          YUDI_GMU31_ARCHIVE_ERR_GATE_MAPPING);
    CHECK(fake.boot_arg_calls == 1u && fake.prepared_calls == 1u &&
          fake.prepare_calls == 1u && fake.check_calls == 0u &&
          fake.start_calls == 0u && fake.inputs_calls == 0u);
    CHECK(fake.reenter_prepared_rc31 == YUDI_GMU31_ARCHIVE_ERR_RETAINED);
    CHECK(fake.reenter_prepared_rc32 == YUDI_GMU31_ARCHIVE_ERR_RETAINED);
    fake.boot_arg = 0; /* Must not be re-read after entry was consumed. */
    CHECK(yudi_gmu31_xnu_stage31() == YUDI_GMU31_ARCHIVE_ERR_RETAINED);
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_RETAINED);
    CHECK(fake.boot_arg_calls == 1u && fake.prepared_calls == 1u &&
          fake.prepare_calls == 1u && fake.check_calls == 0u &&
          fake.start_calls == 0u && fake.inputs_calls == 0u);

    /* Re-entry from boot_arg_enabled cannot recurse or duplicate entry. */
    install_fake(&fake, 1);
    fake.reenter_boot_arg = 1;
    CHECK(yudi_gmu31_xnu_stage31() == YUDI_GMU31_ARCHIVE_OK);
    CHECK(fake.boot_arg_calls == 1u && fake.prepared_calls == 1u &&
          fake.prepare_calls == 1u && fake.check_calls == 1u &&
          fake.start_calls == 1u);
    CHECK(fake.reenter_boot_arg_rc31 == YUDI_GMU31_ARCHIVE_ERR_RETAINED);
    CHECK(fake.reenter_boot_arg_rc32 == YUDI_GMU31_ARCHIVE_ERR_RETAINED);
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_OK);
    CHECK(fake.prepared_calls == 2u && fake.inputs_calls == 1u);
    CHECK(yudi_gmu31_xnu_stage31() == YUDI_GMU31_ARCHIVE_ERR_REPEAT);
    CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_REPEAT);
    CHECK(fake.boot_arg_calls == 1u && fake.prepared_calls == 2u &&
          fake.prepare_calls == 1u && fake.check_calls == 1u &&
          fake.start_calls == 1u && fake.inputs_calls == 1u);
}

/* Link-time stubs so the real S0 gate object cannot reach hardware paths in
 * this host test even if a fake gate bypass were removed. */
YudiGmuStatus yudi_gmu_start_stage31(YudiGmuDevice *d, const YudiGmuOps *ops,
                                     const YudiGmuReleaseExpected *want,
                                     const YudiGmuReleaseEvidence *ev,
                                     unsigned poll_count, YudiGmuResult *r)
{
    (void)d; (void)ops; (void)want; (void)ev; (void)poll_count;
    if (r) memset(r, 0, sizeof(*r));
    return YUDI_GMU_IO;
}

uint32_t yudi_gmu_release_evidence_check(const YudiGmuReleaseExpected *want,
                                         const YudiGmuReleaseEvidence *ev,
                                         YudiGmuStatus *out_status)
{
    (void)want; (void)ev;
    if (out_status) *out_status = YUDI_GMU_PREREQUISITE;
    return YUDI_GMU_BLOCK_TRANSPORT;
}

typedef void (*TestFn)(void);

static int run_test(const char *name, TestFn fn)
{
    yudi_gmu31_archive_test_reset();
    g_fake = NULL;
    fn();
    printf("PASS: %s\n", name);
    return 0;
}

int main(void)
{
    int failed = 0;
    failed += run_test("boot-arg-off", test_boot_arg_off);
    failed += run_test("not-prepared", test_not_prepared);
    failed += run_test("gate-rejects-fixed-map",
                       test_gate_rejects_and_maps_fixed_codes);
    failed += run_test("real-gate-rejects",
                       test_real_gate_rejects_unprepared_request);
    failed += run_test("stage31-result-token",
                       test_stage31_result_must_make_token);
    failed += run_test("stage32-before-stage31",
                       test_stage32_before_stage31);
    failed += run_test("session-digest-mismatch-retained",
                       test_session_digest_mismatch_and_retained);
    failed += run_test("success-host-fake-repeat",
                       test_success_host_fake_and_repeat);
    failed += run_test("stage32-hfi-failure-retained",
                       test_stage32_hfi_failure_retained);
    failed += run_test("stage32-prep-rejects-retained",
                       test_stage32_prep_rejects_and_retained);
    failed += run_test("backend-missing-malformed",
                       test_backend_missing_or_malformed);
    failed += run_test("reentry-one-shot-counts",
                       test_reentry_one_shot_counts);
    if (failed) {
        fprintf(stderr, "FAIL: %d test group(s)\n", failed);
        return 1;
    }
    return 0;
}
