/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host tests for the ICC release snapshot provider core and its integration
 * with the trusted release source (plan install, hashes, read observation and
 * owner_epoch producer). Uses synthetic platform data only; no MMIO/device. */
#include "yudi_icc_release_provider.h"

#include <stdio.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)

static const uint8_t kSession[16] = {
    0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88,
    0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff, 0x01,
};

static uint8_t make_cmd_db(uint8_t *bytes, uint32_t len)
{
    memset(bytes, 0, len);
    if (len < 144u) return 0;
    bytes[4] = 0xdb;
    bytes[5] = 0x30;
    bytes[6] = 0x03;
    bytes[7] = 0x0c;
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

static void make_commands(YudiIccLeaseCommand *u, uint32_t tcs)
{
    memset(u, 0, sizeof(*u) * 2u);
    u[0].tcs = tcs; u[0].slot = 0; u[0].msgid = 0x10108u;
    u[0].address = 0x12e00u; u[0].data = 0x180u;
    u[1].tcs = tcs; u[1].slot = 0; u[1].msgid = 0x10108u;
    u[1].address = 0x12e08u; u[1].data = 3u;
}

int main(void)
{
    uint8_t cmd_db[0x200u];
    uint8_t topo_bytes[YUDI_IRP_TOPOLOGY_BYTES];
    YudiIccTopology topology;
    YudiIccReleaseProviderInput input;
    YudiIccReleaseProvider provider;
    YudiIccReleasePlanSource plan;
    YudiIccReleaseSource source;
    YudiIccReleaseSnapshotOps ops;
    YudiIccReleaseExpected expected;
    YudiIccReleaseDiagnostics diag;
    uint8_t topo_hash[YUDI_IRS_HASH_BYTES];
    uint8_t cmd_hash[YUDI_IRS_HASH_BYTES];
    YudiIccLeaseCommand commands[2];
    YudiIccLeaseCommand bad_commands[2];
    YudiIccRuntime runtime;
    YudiRscRegistrySnapshot writers;
    uint64_t transaction = 0, epoch = 0, epoch2 = 0;

    CHECK(make_cmd_db(cmd_db, sizeof(cmd_db)));
    make_topology(&topology);
    make_commands(commands, 1u);

    /* Serialization is canonical and rejects malformed topology fields. */
    CHECK(yudi_irp_topology_serialize(&topology, topo_bytes) == 0);
    CHECK(topo_bytes[0] == 0x50 && topo_bytes[1] == 0x4f &&
          topo_bytes[2] == 0x54 && topo_bytes[3] == 0x59);
    {
        YudiIccTopology bad = topology;
        bad.tcs_config[1] = 6;
        bad.total_tcs = 10;
        CHECK(yudi_irp_topology_serialize(&bad, topo_bytes) != 0);
        bad = topology;
        bad.cmd_db_base = 0x17a00000u;
        CHECK(yudi_irp_topology_serialize(&bad, topo_bytes) != 0);
        bad = topology;
        bad.tcs_offset = 0xd02;
        CHECK(yudi_irp_topology_serialize(&bad, topo_bytes) != 0);
    }
    CHECK(yudi_irp_topology_serialize(&topology, topo_bytes) == 0);

    memset(&input, 0, sizeof(input));
    input.struct_version = YUDI_IRP_PROVIDER_VERSION;
    input.struct_size = (uint32_t)sizeof(input);
    memcpy(input.boot_session, kSession, sizeof(input.boot_session));
    input.tcs = 1u;
    input.software_ledger_generation = 77u;
    input.topology = &topology;
    input.cmd_db_bytes = cmd_db;
    input.cmd_db_bytes_len = sizeof(cmd_db);
    input.commands = commands;
    input.command_count = 2u;
    CHECK(yudi_irp_provider_init(&provider, &input) == 0);
    CHECK(yudi_irp_provider_snapshot(&provider, &plan) == 0);
    CHECK(memcmp(plan.boot_session, kSession, 16) == 0);
    CHECK(plan.domain == YUDI_IRS_DOMAIN_APPS && plan.drv == YUDI_RSC_DRV_APPS);
    CHECK(plan.tcs == 1u && plan.command_count == 2u);
    CHECK(plan.topology_revision == YUDI_IRP_TOPOLOGY_VERSION);
    CHECK(plan.cmd_db_revision == YUDI_IRP_CMD_DB_REVISION);
    CHECK(plan.topology_snapshot == provider.topology_snapshot);
    CHECK(plan.topology_bytes == YUDI_IRP_TOPOLOGY_BYTES);
    CHECK(plan.cmd_db_snapshot == cmd_db && plan.cmd_db_bytes == sizeof(cmd_db));
    CHECK(plan.software_ledger_generation == 77u);

    /* Invalid snapshot inputs fail closed. */
    {
        YudiIccReleaseProviderInput bad = input;
        bad.boot_session[0] = 0;
        memset(bad.boot_session, 0, 16);
        CHECK(yudi_irp_provider_init(&provider, &bad) == 0);
        CHECK(yudi_irp_provider_snapshot(&provider, &plan) != 0);
        bad = input;
        bad.software_ledger_generation = 0;
        CHECK(yudi_irp_provider_init(&provider, &bad) == 0);
        CHECK(yudi_irp_provider_snapshot(&provider, &plan) != 0);
        bad = input;
        bad.tcs = 3u;
        CHECK(yudi_irp_provider_init(&provider, &bad) == 0);
        CHECK(yudi_irp_provider_snapshot(&provider, &plan) != 0);
        bad = input;
        cmd_db[4] = 0;
        CHECK(yudi_irp_provider_init(&provider, &bad) == 0);
        CHECK(yudi_irp_provider_snapshot(&provider, &plan) != 0);
        cmd_db[4] = 0xdb;
        bad = input;
        make_commands(bad_commands, 2u);
        bad.commands = bad_commands;
        CHECK(yudi_irp_provider_init(&provider, &bad) == 0);
        CHECK(yudi_irp_provider_snapshot(&provider, &plan) != 0);
        make_commands(bad_commands, 1u);
        bad_commands[1].slot = 1u;
        bad = input;
        bad.commands = bad_commands;
        CHECK(yudi_irp_provider_init(&provider, &bad) == 0);
        CHECK(yudi_irp_provider_snapshot(&provider, &plan) != 0);
        bad = input;
        bad.command_count = 0u;
        CHECK(yudi_irp_provider_init(&provider, &bad) == 0);
        CHECK(yudi_irp_provider_snapshot(&provider, &plan) != 0);
    }

    /* Integration with trusted release source: install plan, hashes, expected,
     * read observation and owner_epoch producer. */
    CHECK(yudi_irp_provider_init(&provider, &input) == 0);
    memset(&source, 0, sizeof(source));
    CHECK(yudi_irs_begin(&source) == YUDI_IRS_OK);
    memset(&ops, 0, sizeof(ops));
    ops.snapshot = yudi_irp_provider_snapshot;
    ops.ctx = &provider;
    CHECK(yudi_irs_attach_snapshot_source(&source, &ops) == YUDI_IRS_OK);
    CHECK(yudi_irs_install_plan(&source) == YUDI_IRS_OK);
    CHECK(yudi_irs_diagnostics(&source, &diag) == YUDI_IRS_OK);
    CHECK(diag.domain == YUDI_IRS_DOMAIN_APPS && diag.drv == YUDI_RSC_DRV_APPS);
    CHECK(diag.tcs == 1u && diag.topology_revision == YUDI_IRP_TOPOLOGY_VERSION);
    CHECK(diag.cmd_db_revision == YUDI_IRP_CMD_DB_REVISION);
    CHECK(yudi_irs_digest(provider.topology_snapshot, YUDI_IRP_TOPOLOGY_BYTES,
                          topo_hash) == YUDI_IRS_OK);
    CHECK(yudi_irs_digest(cmd_db, sizeof(cmd_db), cmd_hash) == YUDI_IRS_OK);
    CHECK(memcmp(diag.topology_hash, topo_hash, 32) == 0);
    CHECK(memcmp(diag.cmd_db_hash, cmd_hash, 32) == 0);
    CHECK(yudi_irs_observe_read(&source, 1u, 77u, 77u) == YUDI_IRS_OK);
    CHECK(yudi_irs_expected(&source, &expected) == YUDI_IRS_OK);
    CHECK(yudi_irs_expected_validate(&source, &expected) == YUDI_IRS_OK);
    CHECK(memcmp(expected.boot_session, kSession, 16) == 0);
    CHECK(expected.minimum_read_sequence == 1u);
    CHECK(expected.software_ledger_generation == 77u);

    memset(&runtime, 0, sizeof(runtime));
    runtime.initialized = 1u;
    runtime.purpose = YUDI_IL_PURPOSE_ICC_TRANSPORT_EVIDENCE;
    runtime.lock_domain = YUDI_RSC_LOCK_DOMAIN_APPS;
    runtime.drv = YUDI_RSC_DRV_APPS;
    runtime.state = YUDI_IL_LEASE_HELD;
    runtime.lease_id = 5u;
    runtime.owner_id = 7u;
    runtime.tcs = 1u;
    memcpy(runtime.session, kSession, 16);
    runtime.software_generation = 77u;
    runtime.expires_at = 10000u;
    CHECK(yudi_irs_transaction_hash(&source, 5u, &transaction) == YUDI_IRS_OK);
    runtime.transaction_hash = transaction;
    memset(&writers, 0, sizeof(writers));
    writers.init_state = YUDI_RSC_RUNTIME_READY;
    writers.unregistered_known_writers = 0u;
    for (unsigned i = 0; i < 3u; ++i) {
        writers.writers[i].registered = 1u;
        writers.writers[i].same_lock = 1u;
        writers.writers[i].drv = YUDI_RSC_DRV_APPS;
    }
    CHECK(yudi_irs_owner_epoch_produce(&source, &runtime, &writers, &epoch) ==
          YUDI_IRS_OK);
    CHECK(epoch != 0u);
    CHECK(yudi_irs_owner_epoch_recompute(&source, &runtime, &writers,
                                         &epoch2) == YUDI_IRS_OK);
    CHECK(epoch2 == epoch);
    printf("PASS: icc release provider snapshot/hashes/owner_epoch\n");
    return 0;
}
