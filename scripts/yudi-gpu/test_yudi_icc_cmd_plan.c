/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test: real GPU-path voter model -> ICC lease command plan -> provider
 * install. Uses the real yudi apps-path values recorded in the topology data
 * (SH0/MC0/ACV addresses/units and EBI bandwidth); no device/MMIO. */
#include "yudi_icc_cmd_plan.h"

#include "yudi_icc_release_provider.h"
#include "yudi_rpmh_adapter.h"

#include <stdio.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)

static const uint8_t kSession[16] = {
    0x10, 0x21, 0x32, 0x43, 0x54, 0x65, 0x76, 0x87,
    0x98, 0xa9, 0xba, 0xcb, 0xdc, 0xed, 0xfe, 0x0f,
};

static uint8_t make_cmd_db(uint8_t *bytes, uint32_t len)
{
    memset(bytes, 0, len);
    if (len < 144u) return 0;
    bytes[4] = 0xdb; bytes[5] = 0x30; bytes[6] = 0x03; bytes[7] = 0x0c;
    return 1;
}

static void make_topology(YudiIccTopology *t)
{
    static const uint32_t cells[10] = {2, 3, 0, 2, 1, 2, 3, 0, 4, 1};
    memset(t, 0, sizeof(*t));
    t->drv_id = 2;
    t->tcs_offset = 0xd00;
    t->wait_mask = 3;
    t->controller_base = 0x17a00000u;
    t->controller_size = 0x40000u;
    t->drv_window_base = 0x17a20000u;
    t->drv_window_size = 0x10000u;
    t->cmd_db_base = 0x80860000u;
    t->cmd_db_size = 0x20000u;
    for (unsigned i = 0; i < 10u; ++i) t->tcs_config[i] = cells[i];
    t->total_tcs = 8;
}

static int make_real_gpu_model(YudiVmModel *m)
{
    uint32_t llcc[1] = {21}, ebi[1] = {512};
    if (yudi_vm_init(m) != 0) return 0;
    if (yudi_vm_add_node(m, 21, 4, 16, 0, 0) != 0) return 0;
    if (yudi_vm_add_node(m, 512, 4, 4, 0, 0) != 0) return 0;
    if (yudi_vm_add_bcm(m, "SH0", 0x50004, 4200000, 64, 1,
                        0, 0, 0, 0, llcc, 1) != 0) return 0;
    if (yudi_vm_add_bcm(m, "MC0", 0x50000, 3200000, 16, 0,
                        0, 0, 0, 0, ebi, 1) != 0) return 0;
    if (yudi_vm_add_bcm(m, "ACV", 0x50058, 1, 0, 11,
                        8, 16, 0, 0, ebi, 1) != 0) return 0;
    if (yudi_vm_request(m, 0, 21, 1, YUDI_VM_TAG_ACTIVE_ONLY,
                        0, 781250) != 0) return 0;
    if (yudi_vm_request(m, 0, 512, 1, YUDI_VM_TAG_ACTIVE_ONLY,
                        0, 781250) != 0) return 0;
    if (yudi_vm_touch_node(m, 21) != 0) return 0;
    if (yudi_vm_touch_node(m, 512) != 0) return 0;
    if (yudi_vm_recompute(m, 0) != 0) return 0;
    return 1;
}

int main(void)
{
    YudiVmModel model;
    YudiIccLeaseCommand cmds[YUDI_ICCP_MAX_COMMANDS];
    uint32_t count = 0;
    YudiIccReleaseProviderInput input;
    YudiIccReleaseProvider provider;
    YudiIccReleasePlanSource plan;
    YudiIccReleaseSource source;
    YudiIccReleaseSnapshotOps ops;
    uint8_t cmd_db[0x200];
    YudiIccTopology topology;

    CHECK(make_cmd_db(cmd_db, sizeof(cmd_db)));
    CHECK(make_real_gpu_model(&model));
    CHECK(yudi_iccp_build_from_model(&model, 0u, YUDI_VM_TAG_ACTIVE_ONLY,
                                     1u, cmds, &count) == YUDI_ICCP_OK);
    CHECK(count == 3u);
    CHECK(cmds[0].tcs == 1u && cmds[0].slot == 0u &&
          cmds[0].address == 0x50000u && cmds[0].data != 0u);
    CHECK(cmds[1].address == 0x50004u && cmds[2].address == 0x50058u);
    for (uint32_t i = 0; i < count; ++i) {
        CHECK(cmds[i].slot == 0u && cmds[i].msgid != 0u &&
              cmds[i].address != 0u && cmds[i].data != 0u);
        CHECK(cmds[i].msgid == YUDI_RSC_MSGID_WRITE_WAIT ||
              cmds[i].msgid == YUDI_RPMH_ADAPTER_MSGID_WRITE);
    }
    CHECK(yudi_iccp_build_from_model(&model, 0u, YUDI_VM_TAG_ACTIVE_ONLY,
                                     3u, cmds, &count) ==
          YUDI_ICCP_ERR_INPUT);
    CHECK(yudi_iccp_build_from_model(&model, 99u, YUDI_VM_TAG_ACTIVE_ONLY,
                                     1u, cmds, &count) ==
          YUDI_ICCP_ERR_INPUT);
    {
        YudiVmModel empty;
        CHECK(yudi_vm_init(&empty) == 0);
        CHECK(yudi_iccp_build_from_model(&empty, 0u, 1u, 1u, cmds, &count) !=
              YUDI_ICCP_OK);
    }

    CHECK(yudi_iccp_build_from_model(&model, 0u, YUDI_VM_TAG_ACTIVE_ONLY,
                                     1u, cmds, &count) == YUDI_ICCP_OK);
    make_topology(&topology);
    memset(&input, 0, sizeof(input));
    input.struct_version = YUDI_IRP_PROVIDER_VERSION;
    input.struct_size = (uint32_t)sizeof(input);
    memcpy(input.boot_session, kSession, sizeof(input.boot_session));
    input.tcs = 1u;
    input.software_ledger_generation = 77u;
    input.topology = &topology;
    input.cmd_db_bytes = cmd_db;
    input.cmd_db_bytes_len = sizeof(cmd_db);
    input.commands = cmds;
    input.command_count = count;
    CHECK(yudi_irp_provider_init(&provider, &input) == 0);
    CHECK(yudi_irp_provider_snapshot(&provider, &plan) == 0);
    memset(&source, 0, sizeof(source));
    CHECK(yudi_irs_begin(&source) == YUDI_IRS_OK);
    memset(&ops, 0, sizeof(ops));
    ops.snapshot = yudi_irp_provider_snapshot;
    ops.ctx = &provider;
    CHECK(yudi_irs_attach_snapshot_source(&source, &ops) == YUDI_IRS_OK);
    CHECK(yudi_irs_install_plan(&source) == YUDI_IRS_OK);
    printf("PASS: ICC command plan from real GPU path model -> provider\n");
    return 0;
}
