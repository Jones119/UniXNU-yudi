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

static void make_input(YudiIccReleaseProviderInput *in,
                       const YudiIccTopology *topology, const uint8_t *cmd_db,
                       uint32_t cmd_db_len,
                       const YudiIccLeaseCommand *commands)
{
    memset(in, 0, sizeof(*in));
    in->struct_version = YUDI_IRP_PROVIDER_VERSION;
    in->struct_size = (uint32_t)sizeof(*in);
    memcpy(in->boot_session, kSession, YUDI_IRS_SESSION_BYTES);
    in->tcs = 1u;
    in->software_ledger_generation = 77u;
    in->topology = topology;
    in->cmd_db_bytes = cmd_db;
    in->cmd_db_bytes_len = cmd_db_len;
    in->commands = commands;
    in->command_count = 2u;
}

/* Authority binding: boot-session digest, topology/cmd-db hashes, monotonic
 * sequence, generation and poison latches. Every failure must be reported
 * with its own code and must leave the binding poisoned. */
static int authority_cases(const YudiIccTopology *topology, const uint8_t *cmd_db,
                           uint32_t cmd_db_len,
                           const YudiIccLeaseCommand *commands)
{
    YudiIccReleaseProviderInput in;
    YudiIccReleaseProviderInput bad;
    YudiIccReleaseAuthority a;
    YudiIccTopology changed;
    YudiIccLeaseCommand bad_commands[2];
    uint8_t digest[YUDI_IRS_HASH_BYTES];
    uint8_t topo_bytes[YUDI_IRP_TOPOLOGY_BYTES];

    make_input(&in, topology, cmd_db, cmd_db_len, commands);

    memset(&a, 0, sizeof(a));
    CHECK(yudi_irp_authority_arm(&a, &in, 1u) == YUDI_IRP_OK);
    CHECK(a.armed == 1u && a.poisoned == 0u && a.observations == 1u);
    CHECK(a.first_read_sequence == 1u && a.last_read_sequence == 1u);
    CHECK(a.software_ledger_generation == 77u);
    CHECK(memcmp(a.boot_session, kSession, YUDI_IRS_SESSION_BYTES) == 0);
    CHECK(yudi_irs_digest(kSession, YUDI_IRS_SESSION_BYTES, digest) ==
          YUDI_IRS_OK);
    CHECK(memcmp(a.session_digest, digest, YUDI_IRP_SESSION_DIGEST_BYTES) == 0);
    CHECK(yudi_irp_topology_serialize(topology, topo_bytes) == 0);
    CHECK(yudi_irs_digest(topo_bytes, sizeof(topo_bytes), digest) ==
          YUDI_IRS_OK);
    CHECK(memcmp(a.topology_hash, digest, YUDI_IRS_HASH_BYTES) == 0);
    CHECK(yudi_irs_digest(cmd_db, cmd_db_len, digest) == YUDI_IRS_OK);
    CHECK(memcmp(a.cmd_db_hash, digest, YUDI_IRS_HASH_BYTES) == 0);
    CHECK(yudi_irp_authority_poisoned(&a) == 0u);

    CHECK(yudi_irp_authority_observe(&a, &in, 2u) == YUDI_IRP_OK);
    CHECK(a.observations == 2u && a.last_read_sequence == 2u && !a.poisoned);
    /* Re-arm of an armed binding is a state error, not a new authority. */
    CHECK(yudi_irp_authority_arm(&a, &in, 3u) == YUDI_IRP_ERR_UNBOUND);
    CHECK(a.poisoned == 0u && a.observations == 2u);

    /* Replayed/decreasing read sequence: explicit replay code, then poison. */
    CHECK(yudi_irp_authority_observe(&a, &in, 2u) == YUDI_IRP_ERR_REPLAY);
    CHECK(a.poisoned == 1u && a.poison_reason == YUDI_IRP_ERR_REPLAY);
    CHECK(yudi_irp_authority_poisoned(&a) == 1u);
    CHECK(yudi_irp_authority_observe(&a, &in, 4u) == YUDI_IRP_ERR_POISONED);
    CHECK(yudi_irp_authority_arm(&a, &in, 9u) == YUDI_IRP_ERR_POISONED);

    /* Every missing/invalid input has its own reason and poisons. */
    memset(&a, 0, sizeof(a));
    bad = in;
    memset(bad.boot_session, 0, YUDI_IRS_SESSION_BYTES);
    CHECK(yudi_irp_authority_arm(&a, &bad, 1u) == YUDI_IRP_ERR_SESSION);
    CHECK(a.poisoned == 1u && a.poison_reason == YUDI_IRP_ERR_SESSION);

    memset(&a, 0, sizeof(a));
    bad = in;
    bad.software_ledger_generation = 0u;
    CHECK(yudi_irp_authority_arm(&a, &bad, 1u) == YUDI_IRP_ERR_GENERATION);
    CHECK(a.poisoned == 1u && a.poison_reason == YUDI_IRP_ERR_GENERATION);

    memset(&a, 0, sizeof(a));
    bad = in;
    bad.topology = NULL;
    CHECK(yudi_irp_authority_arm(&a, &bad, 1u) == YUDI_IRP_ERR_TOPOLOGY);
    CHECK(a.poisoned == 1u && a.poison_reason == YUDI_IRP_ERR_TOPOLOGY);

    memset(&a, 0, sizeof(a));
    bad = in;
    bad.cmd_db_bytes = NULL;
    CHECK(yudi_irp_authority_arm(&a, &bad, 1u) == YUDI_IRP_ERR_CMD_DB);
    CHECK(a.poisoned == 1u && a.poison_reason == YUDI_IRP_ERR_CMD_DB);

    memset(&a, 0, sizeof(a));
    bad = in;
    bad.cmd_db_bytes_len = cmd_db_len - 4u;
    CHECK(yudi_irp_authority_arm(&a, &bad, 1u) == YUDI_IRP_ERR_PARTIAL);
    CHECK(a.poisoned == 1u && a.poison_reason == YUDI_IRP_ERR_PARTIAL);

    memset(&a, 0, sizeof(a));
    CHECK(yudi_irp_authority_arm(&a, &in, 0u) == YUDI_IRP_ERR_REPLAY);
    CHECK(a.poisoned == 1u && a.poison_reason == YUDI_IRP_ERR_REPLAY);

    memset(&a, 0, sizeof(a));
    make_commands(bad_commands, 1u);
    bad_commands[1].slot = 1u;
    bad = in;
    bad.commands = bad_commands;
    CHECK(yudi_irp_authority_arm(&a, &bad, 1u) == YUDI_IRP_ERR_INPUT);
    CHECK(a.poisoned == 1u && a.poison_reason == YUDI_IRP_ERR_INPUT);

    memset(&a, 0, sizeof(a));
    bad = in;
    bad.tcs = YUDI_IL_TCS_COUNT;
    CHECK(yudi_irp_authority_arm(&a, &bad, 1u) == YUDI_IRP_ERR_INPUT);
    CHECK(a.poisoned == 1u);

    /* An unarmed binding refuses observation without poisoning. */
    memset(&a, 0, sizeof(a));
    CHECK(yudi_irp_authority_observe(&a, &in, 1u) == YUDI_IRP_ERR_UNBOUND);
    CHECK(a.poisoned == 0u);

    /* Post-arm content/generation drift: hash and generation poisons. */
    memset(&a, 0, sizeof(a));
    CHECK(yudi_irp_authority_arm(&a, &in, 1u) == YUDI_IRP_OK);
    changed = *topology;
    changed.tcs_offset = 0xe00u;
    bad = in;
    bad.topology = &changed;
    CHECK(yudi_irp_authority_observe(&a, &bad, 2u) == YUDI_IRP_ERR_HASH);
    CHECK(a.poisoned == 1u && a.poison_reason == YUDI_IRP_ERR_HASH);
    CHECK(yudi_irp_authority_observe(&a, &in, 3u) == YUDI_IRP_ERR_POISONED);

    memset(&a, 0, sizeof(a));
    CHECK(yudi_irp_authority_arm(&a, &in, 1u) == YUDI_IRP_OK);
    bad = in;
    bad.software_ledger_generation = 78u;
    CHECK(yudi_irp_authority_observe(&a, &bad, 2u) ==
          YUDI_IRP_ERR_GENERATION);
    CHECK(a.poisoned == 1u && a.poison_reason == YUDI_IRP_ERR_GENERATION);

    memset(&a, 0, sizeof(a));
    CHECK(yudi_irp_authority_arm(&a, &in, 1u) == YUDI_IRP_OK);
    bad = in;
    bad.boot_session[15] ^= 0xffu;
    CHECK(yudi_irp_authority_observe(&a, &bad, 2u) == YUDI_IRP_ERR_SESSION);
    CHECK(a.poisoned == 1u && a.poison_reason == YUDI_IRP_ERR_SESSION);

    memset(&a, 0, sizeof(a));
    CHECK(yudi_irp_authority_arm(&a, &in, 1u) == YUDI_IRP_OK);
    bad = in;
    bad.cmd_db_bytes_len = cmd_db_len - 4u;
    CHECK(yudi_irp_authority_observe(&a, &bad, 2u) == YUDI_IRP_ERR_PARTIAL);
    CHECK(a.poisoned == 1u && a.poison_reason == YUDI_IRP_ERR_PARTIAL);

    /* One mutated cmd-db byte after arm is a hash mismatch, not success. */
    memset(&a, 0, sizeof(a));
    CHECK(yudi_irp_authority_arm(&a, &in, 1u) == YUDI_IRP_OK);
    ((uint8_t *)cmd_db)[cmd_db_len - 1u] ^= 0x5au;
    CHECK(yudi_irp_authority_observe(&a, &in, 2u) == YUDI_IRP_ERR_HASH);
    CHECK(a.poisoned == 1u && a.poison_reason == YUDI_IRP_ERR_HASH);
    ((uint8_t *)cmd_db)[cmd_db_len - 1u] ^= 0x5au;

    /* Snapshot callback reports the same specific reasons. */
    {
        YudiIccReleaseProvider provider;
        YudiIccReleasePlanSource plan;

        bad = in;
        memset(bad.boot_session, 0, YUDI_IRS_SESSION_BYTES);
        CHECK(yudi_irp_provider_init(&provider, &bad) == YUDI_IRP_OK);
        CHECK(yudi_irp_provider_snapshot(&provider, &plan) ==
              YUDI_IRP_ERR_SESSION);
        bad = in;
        bad.cmd_db_bytes_len = cmd_db_len - 4u;
        CHECK(yudi_irp_provider_init(&provider, &bad) == YUDI_IRP_OK);
        CHECK(yudi_irp_provider_snapshot(&provider, &plan) == YUDI_IRP_OK);
        CHECK(yudi_irp_provider_init(&provider, &in) == YUDI_IRP_OK);
        CHECK(yudi_irp_provider_snapshot(&provider, &plan) == YUDI_IRP_OK);
        CHECK(yudi_irp_provider_snapshot(NULL, &plan) == YUDI_IRP_ERR_INPUT);
    }
    return 0;
}

int main(void)
{
    uint8_t cmd_db[0x200u];
    uint8_t authority_db[0x2000u];
    uint8_t topo_bytes[YUDI_IRP_TOPOLOGY_BYTES];
    YudiIccTopology topology;
    YudiIccTopology authority_topology;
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

    /* Authority binding uses the real ADT window size, so its cmd-db buffer and
     * topology carry a full-size window. */
    CHECK(make_cmd_db(authority_db, sizeof(authority_db)));
    authority_topology = topology;
    authority_topology.cmd_db_size = sizeof(authority_db);
    CHECK(yudi_irp_topology_serialize(&authority_topology, topo_bytes) == 0);
    CHECK(authority_cases(&authority_topology, authority_db,
                          sizeof(authority_db), commands) == 0);
    printf("PASS: icc release provider snapshot/hashes/owner_epoch/authority\n");
    return 0;
}
