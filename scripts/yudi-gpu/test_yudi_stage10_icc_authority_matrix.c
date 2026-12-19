/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stage 10 ICC release-authority error-injection matrix.
 *
 * Exercises yudi_irp_authority_arm()/observe() with synthetic platform data:
 * replay, ledger generation change, boot-session change, partial cmd-db,
 * changed cmd-db bytes (hash), and the sticky poison that must refuse every
 * later arm/observe. No MMIO, RPMh send, device or boot session is touched. */
#include "yudi_icc_release_provider.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static const uint8_t kSession[16] = {
    0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88,
    0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff, 0x01,
};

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

static uint8_t *make_cmd_db(void)
{
    uint8_t *bytes = calloc(1, 0x20000u);

    CHECK(bytes != NULL);
    bytes[4] = 0xdb;
    bytes[5] = 0x30;
    bytes[6] = 0x03;
    bytes[7] = 0x0c;
    return bytes;
}

static void make_commands(YudiIccLeaseCommand *u, uint32_t tcs)
{
    memset(u, 0, sizeof(*u) * 2u);
    u[0].tcs = tcs;
    u[0].slot = 0;
    u[0].msgid = 0x10108u;
    u[0].address = 0x12e00u;
    u[0].data = 0x180u;
    u[1].tcs = tcs;
    u[1].slot = 0;
    u[1].msgid = 0x10108u;
    u[1].address = 0x12e08u;
    u[1].data = 3u;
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

/* Each mismatch has its own reason and poisons the binding forever. The
 * binding is armed from the clean input; only the later observation is bad. */
static void expect_poison(const char *label, int expected,
                          const YudiIccReleaseProviderInput *clean,
                          const YudiIccReleaseProviderInput *bad,
                          uint64_t sequence)
{
    YudiIccReleaseAuthority a;

    memset(&a, 0, sizeof(a));
    CHECK(yudi_irp_authority_arm(&a, clean, 1u) == YUDI_IRP_OK);
    CHECK(yudi_irp_authority_observe(&a, clean, 2u) == YUDI_IRP_OK);
    CHECK(a.poisoned == 0u && a.observations == 2u);
    CHECK(yudi_irp_authority_observe(&a, bad, sequence) == expected);
    CHECK(a.poisoned == 1u);
    CHECK(a.poison_reason == expected);
    CHECK(yudi_irp_authority_poisoned(&a) == 1u);
    /* Poison is terminal: no re-arm, no further observe, same reason. */
    CHECK(yudi_irp_authority_observe(&a, bad, sequence + 1u) ==
          YUDI_IRP_ERR_POISONED);
    CHECK(yudi_irp_authority_arm(&a, bad, sequence + 2u) ==
          YUDI_IRP_ERR_POISONED);
    CHECK(a.poison_reason == expected);
    printf("PASS: stage10 authority %s -> %d (sticky)\n", label, expected);
}

int main(void)
{
    YudiIccTopology topology;
    YudiIccLeaseCommand commands[2];
    YudiIccReleaseProviderInput in;
    YudiIccReleaseAuthority a;
    uint8_t *cmd_db = make_cmd_db();
    uint8_t *cmd_db_copy = make_cmd_db();
    uint8_t saved_session[YUDI_IRS_SESSION_BYTES];

    make_topology(&topology);
    make_commands(commands, 1u);
    make_input(&in, &topology, cmd_db, topology.cmd_db_size, commands);

    /* A clean arm/observe pair proves the fixture is accepted. */
    memset(&a, 0, sizeof(a));
    CHECK(yudi_irp_authority_arm(&a, &in, 1u) == YUDI_IRP_OK);
    CHECK(yudi_irp_authority_observe(&a, &in, 2u) == YUDI_IRP_OK);
    CHECK(a.poisoned == 0u && a.observations == 2u);
    /* Re-arm of an armed binding is a state error, not a new authority. */
    CHECK(yudi_irp_authority_arm(&a, &in, 3u) == YUDI_IRP_ERR_UNBOUND);
    CHECK(a.poisoned == 0u);
    puts("PASS: stage10 authority clean arm/observe");

    /* Replayed / non-increasing read sequence. */
    expect_poison("replay", YUDI_IRP_ERR_REPLAY, &in, &in, 2u);

    /* Ledger generation change. */
    {
        YudiIccReleaseProviderInput bad = in;

        bad.software_ledger_generation = 78u;
        expect_poison("generation", YUDI_IRP_ERR_GENERATION, &in, &bad, 3u);
    }

    /* Boot session change (same length, different bytes). */
    {
        YudiIccReleaseProviderInput bad = in;

        memcpy(saved_session, bad.boot_session, sizeof(saved_session));
        bad.boot_session[0] ^= 0xffu;
        expect_poison("session", YUDI_IRP_ERR_SESSION, &in, &bad, 3u);
        memcpy(bad.boot_session, saved_session, sizeof(saved_session));
    }

    /* Partial cmd-db copy: length disagrees with the ADT window. */
    {
        YudiIccReleaseProviderInput bad = in;

        bad.cmd_db_bytes_len = topology.cmd_db_size - 0x1000u;
        expect_poison("partial", YUDI_IRP_ERR_PARTIAL, &in, &bad, 3u);
    }

    /* Byte-identical length but changed content: hash mismatch. */
    {
        YudiIccReleaseProviderInput bad = in;

        bad.cmd_db_bytes = cmd_db_copy;
        cmd_db_copy[0x100u] ^= 0x5au;
        expect_poison("cmd-db-hash", YUDI_IRP_ERR_HASH, &in, &bad, 3u);
        cmd_db_copy[0x100u] ^= 0x5au;
    }

    /* Topology change with a still-valid layout: serialized hash mismatch. */
    {
        YudiIccReleaseProviderInput bad = in;
        YudiIccTopology changed = topology;

        changed.wait_mask = 1u;
        bad.topology = &changed;
        expect_poison("topology-hash", YUDI_IRP_ERR_HASH, &in, &bad, 3u);
    }

    /* A failed first arm also poisons, and a later good arm stays refused. */
    {
        YudiIccReleaseProviderInput bad = in;

        memset(&a, 0, sizeof(a));
        bad.cmd_db_bytes_len = 0u;
        CHECK(yudi_irp_authority_arm(&a, &bad, 1u) == YUDI_IRP_ERR_CMD_DB);
        CHECK(a.poisoned == 1u && a.armed == 0u);
        CHECK(yudi_irp_authority_arm(&a, &in, 2u) == YUDI_IRP_ERR_POISONED);
        puts("PASS: stage10 authority failed first arm stays poisoned");
    }

    free(cmd_db);
    free(cmd_db_copy);
    puts("PASS: stage10 ICC release-authority error-injection matrix "
         "(host-only)");
    return 0;
}
