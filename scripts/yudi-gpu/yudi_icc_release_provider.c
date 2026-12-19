/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_icc_release_provider.h"

#include "yudi_cmd_db.h"
#include "yudi_cx_power.h"

static void irp_zero(void *destination, size_t bytes)
{
    uint8_t *p = (uint8_t *)destination;
    for (size_t i = 0; i < bytes; ++i) p[i] = 0;
}

static void irp_copy(void *destination, const void *source, size_t bytes)
{
    uint8_t *d = (uint8_t *)destination;
    const uint8_t *s = (const uint8_t *)source;
    for (size_t i = 0; i < bytes; ++i) d[i] = s[i];
}

static int irp_any_nonzero(const void *bytes, size_t length)
{
    const uint8_t *p = (const uint8_t *)bytes;
    uint8_t bits = 0;
    for (size_t i = 0; i < length; ++i) bits |= p[i];
    return bits != 0;
}

static int irp_bytes_equal(const void *a, const void *b, size_t length)
{
    const uint8_t *x = (const uint8_t *)a;
    const uint8_t *y = (const uint8_t *)b;
    for (size_t i = 0; i < length; ++i)
        if (x[i] != y[i]) return 0;
    return 1;
}

static void put_le32(uint8_t *out, uint32_t value)
{
    out[0] = (uint8_t)(value & 0xffu);
    out[1] = (uint8_t)((value >> 8) & 0xffu);
    out[2] = (uint8_t)((value >> 16) & 0xffu);
    out[3] = (uint8_t)((value >> 24) & 0xffu);
}

static int ranges_overlap(uint32_t a_base, uint32_t a_size,
                          uint32_t b_base, uint32_t b_size)
{
    uint64_t a0 = a_base, a1 = a0 + a_size;
    uint64_t b0 = b_base, b1 = b0 + b_size;
    return a0 < b1 && b0 < a1;
}

static int tcs_config_valid(const YudiIccTopology *topology)
{
    uint32_t seen = 0, sum = 0;

    if (!topology->total_tcs || topology->total_tcs > 16u) return 0;
    for (unsigned i = 0; i < 5u; ++i) {
        uint32_t type = topology->tcs_config[i * 2u];
        uint32_t count = topology->tcs_config[i * 2u + 1u];
        if (type >= 5u || count > 16u || (seen & (1u << type))) return 0;
        seen |= 1u << type;
        sum += count;
    }
    return sum == topology->total_tcs;
}

static int topology_valid(const YudiIccTopology *topology)
{
    uint64_t last = 0;

    if (!topology) return 0;
    if (topology->drv_id > 3u || topology->wait_mask > 7u) return 0;
    if (!topology->controller_base || topology->controller_size < 0x1000u ||
        (topology->controller_base & 0xfffu) ||
        (topology->controller_size & 0xfffu))
        return 0;
    if (!topology->drv_window_base || topology->drv_window_size < 0x1000u ||
        (topology->drv_window_base & 0xfffu) ||
        (topology->drv_window_size & 0xfffu))
        return 0;
    if (topology->drv_window_base < topology->controller_base ||
        (uint64_t)topology->drv_window_base +
                topology->drv_window_size >
            (uint64_t)topology->controller_base + topology->controller_size)
        return 0;
    if (!topology->cmd_db_base || topology->cmd_db_size < 0x1000u ||
        topology->cmd_db_size > YUDI_IRP_MAX_CMD_DB_BYTES ||
        (topology->cmd_db_base & 0xfffu) ||
        (topology->cmd_db_size & 0xfffu))
        return 0;
    if ((uint64_t)topology->cmd_db_base + topology->cmd_db_size >
        0x100000000ull)
        return 0;
    if (ranges_overlap(topology->controller_base, topology->controller_size,
                       topology->cmd_db_base, topology->cmd_db_size))
        return 0;
    if ((topology->tcs_offset & 3u) ||
        topology->tcs_offset >= topology->drv_window_size ||
        !tcs_config_valid(topology))
        return 0;
    last = (uint64_t)topology->tcs_offset +
           (uint64_t)(topology->total_tcs - 1u) * YUDI_RSC_TCS_STRIDE +
           (uint64_t)(16u - 1u) * YUDI_RSC_CMD_STRIDE +
           YUDI_RSC_CMD_STATUS;
    return last + 4u <= topology->drv_window_size;
}

int yudi_irp_topology_serialize(const YudiIccTopology *topology,
                                uint8_t out[YUDI_IRP_TOPOLOGY_BYTES])
{
    uint32_t fields[12];
    uint32_t offset = 0;

    if (!out || !topology_valid(topology)) return -1;
    fields[0] = YUDI_IRP_TOPOLOGY_MAGIC;
    fields[1] = YUDI_IRP_TOPOLOGY_VERSION;
    fields[2] = topology->controller_base;
    fields[3] = topology->controller_size;
    fields[4] = topology->drv_window_base;
    fields[5] = topology->drv_window_size;
    fields[6] = topology->cmd_db_base;
    fields[7] = topology->cmd_db_size;
    fields[8] = topology->drv_id;
    fields[9] = topology->tcs_offset;
    fields[10] = topology->wait_mask;
    fields[11] = topology->total_tcs;
    for (unsigned i = 0; i < 12u; ++i) {
        put_le32(out + offset, fields[i]);
        offset += 4u;
    }
    for (unsigned i = 0; i < YUDI_IRP_TCS_CONFIG_CELLS; ++i) {
        put_le32(out + offset, topology->tcs_config[i]);
        offset += 4u;
    }
    return 0;
}

/* Return 0 when every provider input is real and usable, otherwise the
 * specific fail-closed reason. Shared by the snapshot callback and the
 * authority binding so both report the same code for the same defect. */
static int provider_input_reason(const YudiIccReleaseProviderInput *input)
{
    YudiCmdDb db;

    if (!input || input->struct_version != YUDI_IRP_PROVIDER_VERSION ||
        input->struct_size != (uint32_t)sizeof(*input))
        return YUDI_IRP_ERR_INPUT;
    if (!irp_any_nonzero(input->boot_session, YUDI_IRS_SESSION_BYTES))
        return YUDI_IRP_ERR_SESSION;
    if (input->tcs >= YUDI_IL_TCS_COUNT) return YUDI_IRP_ERR_INPUT;
    if (!input->software_ledger_generation) return YUDI_IRP_ERR_GENERATION;
    if (!input->topology || !topology_valid(input->topology))
        return YUDI_IRP_ERR_TOPOLOGY;
    if (!input->cmd_db_bytes || !input->cmd_db_bytes_len)
        return YUDI_IRP_ERR_CMD_DB;
    if (input->cmd_db_bytes_len > YUDI_IRP_MAX_CMD_DB_BYTES)
        return YUDI_IRP_ERR_CMD_DB;
    if (yudi_cmd_db_init(&db, input->cmd_db_bytes,
                         input->cmd_db_bytes_len) != 0)
        return YUDI_IRP_ERR_CMD_DB;
    if (!input->commands || input->command_count == 0u ||
        input->command_count > YUDI_IRP_MAX_COMMANDS)
        return YUDI_IRP_ERR_INPUT;
    for (uint32_t i = 0; i < input->command_count; ++i) {
        const YudiIccLeaseCommand *cmd = &input->commands[i];
        if (cmd->tcs != input->tcs || cmd->slot != 0u)
            return YUDI_IRP_ERR_INPUT;
        if (!(cmd->msgid | cmd->address | cmd->data))
            return YUDI_IRP_ERR_INPUT;
    }
    return 0;
}

/* A cmd-db copy shorter or longer than the ADT window is a partial read. */
static int authority_snapshot_reason(
    const YudiIccReleaseProviderInput *input,
    uint8_t topology_bytes[YUDI_IRP_TOPOLOGY_BYTES],
    uint8_t session_digest[YUDI_IRP_SESSION_DIGEST_BYTES],
    uint8_t topology_hash[YUDI_IRS_HASH_BYTES],
    uint8_t cmd_db_hash[YUDI_IRS_HASH_BYTES])
{
    int reason = provider_input_reason(input);

    if (reason) return reason;
    if (input->cmd_db_bytes_len != input->topology->cmd_db_size)
        return YUDI_IRP_ERR_PARTIAL;
    if (yudi_irp_topology_serialize(input->topology, topology_bytes) != 0)
        return YUDI_IRP_ERR_TOPOLOGY;
    if (yudi_irs_digest(input->boot_session, YUDI_IRS_SESSION_BYTES,
                        session_digest) != YUDI_IRS_OK)
        return YUDI_IRP_ERR_SESSION;
    if (yudi_irs_digest(topology_bytes, YUDI_IRP_TOPOLOGY_BYTES,
                        topology_hash) != YUDI_IRS_OK)
        return YUDI_IRP_ERR_HASH;
    if (yudi_irs_digest(input->cmd_db_bytes, input->cmd_db_bytes_len,
                        cmd_db_hash) != YUDI_IRS_OK)
        return YUDI_IRP_ERR_HASH;
    return 0;
}

int yudi_irp_authority_poison(YudiIccReleaseAuthority *authority, int reason)
{
    if (!authority) return YUDI_IRP_ERR_INPUT;
    if (!authority->poisoned) {
        authority->poisoned = 1u;
        authority->poison_reason = reason;
    } else if (authority->poison_reason == 0) {
        authority->poison_reason = reason;
    }
    return reason ? reason : YUDI_IRP_ERR_POISONED;
}

unsigned yudi_irp_authority_poisoned(const YudiIccReleaseAuthority *authority)
{
    return authority && authority->poisoned ? 1u : 0u;
}

int yudi_irp_authority_arm(YudiIccReleaseAuthority *authority,
                           const YudiIccReleaseProviderInput *input,
                           uint64_t read_sequence)
{
    uint8_t topology_bytes[YUDI_IRP_TOPOLOGY_BYTES];
    uint8_t session_digest[YUDI_IRP_SESSION_DIGEST_BYTES];
    uint8_t topology_hash[YUDI_IRS_HASH_BYTES];
    uint8_t cmd_db_hash[YUDI_IRS_HASH_BYTES];
    int reason;

    if (!authority) return YUDI_IRP_ERR_INPUT;
    if (authority->poisoned) return YUDI_IRP_ERR_POISONED;
    if (authority->armed) return YUDI_IRP_ERR_UNBOUND;
    reason = authority_snapshot_reason(input, topology_bytes, session_digest,
                                       topology_hash, cmd_db_hash);
    if (reason) return yudi_irp_authority_poison(authority, reason);
    if (!read_sequence)
        return yudi_irp_authority_poison(authority, YUDI_IRP_ERR_REPLAY);
    irp_zero(authority, sizeof(*authority));
    authority->armed = 1u;
    authority->observations = 1u;
    authority->first_read_sequence = read_sequence;
    authority->last_read_sequence = read_sequence;
    authority->software_ledger_generation = input->software_ledger_generation;
    irp_copy(authority->boot_session, input->boot_session,
             YUDI_IRS_SESSION_BYTES);
    irp_copy(authority->session_digest, session_digest,
             YUDI_IRP_SESSION_DIGEST_BYTES);
    irp_copy(authority->topology_hash, topology_hash, YUDI_IRS_HASH_BYTES);
    irp_copy(authority->cmd_db_hash, cmd_db_hash, YUDI_IRS_HASH_BYTES);
    return 0;
}

int yudi_irp_authority_observe(YudiIccReleaseAuthority *authority,
                               const YudiIccReleaseProviderInput *input,
                               uint64_t read_sequence)
{
    uint8_t topology_bytes[YUDI_IRP_TOPOLOGY_BYTES];
    uint8_t session_digest[YUDI_IRP_SESSION_DIGEST_BYTES];
    uint8_t topology_hash[YUDI_IRS_HASH_BYTES];
    uint8_t cmd_db_hash[YUDI_IRS_HASH_BYTES];
    int reason;

    if (!authority) return YUDI_IRP_ERR_INPUT;
    if (authority->poisoned) return YUDI_IRP_ERR_POISONED;
    if (!authority->armed) return YUDI_IRP_ERR_UNBOUND;
    /* A repeated or decreasing sequence is a replayed read. */
    if (!read_sequence || read_sequence <= authority->last_read_sequence)
        return yudi_irp_authority_poison(authority, YUDI_IRP_ERR_REPLAY);
    reason = authority_snapshot_reason(input, topology_bytes, session_digest,
                                       topology_hash, cmd_db_hash);
    if (reason) return yudi_irp_authority_poison(authority, reason);
    if (!irp_bytes_equal(input->boot_session, authority->boot_session,
                         YUDI_IRS_SESSION_BYTES))
        return yudi_irp_authority_poison(authority, YUDI_IRP_ERR_SESSION);
    if (input->software_ledger_generation !=
        authority->software_ledger_generation)
        return yudi_irp_authority_poison(authority, YUDI_IRP_ERR_GENERATION);
    if (!irp_bytes_equal(session_digest, authority->session_digest,
                         YUDI_IRP_SESSION_DIGEST_BYTES))
        return yudi_irp_authority_poison(authority, YUDI_IRP_ERR_SESSION);
    if (!irp_bytes_equal(topology_hash, authority->topology_hash,
                         YUDI_IRS_HASH_BYTES) ||
        !irp_bytes_equal(cmd_db_hash, authority->cmd_db_hash,
                         YUDI_IRS_HASH_BYTES))
        return yudi_irp_authority_poison(authority, YUDI_IRP_ERR_HASH);
    authority->last_read_sequence = read_sequence;
    ++authority->observations;
    return 0;
}

int yudi_irp_provider_init(YudiIccReleaseProvider *provider,
                           const YudiIccReleaseProviderInput *input)
{
    if (!provider || !input) return YUDI_IRP_ERR_INPUT;
    irp_zero(provider, sizeof(*provider));
    provider->input = *input;
    return 0;
}

int yudi_irp_provider_snapshot(void *ctx, YudiIccReleasePlanSource *out)
{
    YudiIccReleaseProvider *provider = (YudiIccReleaseProvider *)ctx;
    int reason;

    if (!provider || !out) return YUDI_IRP_ERR_INPUT;
    reason = provider_input_reason(&provider->input);
    if (reason) return reason;
    if (yudi_irp_topology_serialize(provider->input.topology,
                                    provider->topology_snapshot) != 0)
        return YUDI_IRP_ERR_TOPOLOGY;
    irp_zero(out, sizeof(*out));
    irp_copy(out->boot_session, provider->input.boot_session,
             YUDI_IRS_SESSION_BYTES);
    out->domain = YUDI_IRS_DOMAIN_APPS;
    out->drv = YUDI_RSC_DRV_APPS;
    out->tcs = provider->input.tcs;
    out->topology_revision = YUDI_IRP_TOPOLOGY_VERSION;
    out->cmd_db_revision = YUDI_IRP_CMD_DB_REVISION;
    out->topology_snapshot = provider->topology_snapshot;
    out->topology_bytes = YUDI_IRP_TOPOLOGY_BYTES;
    out->cmd_db_snapshot = provider->input.cmd_db_bytes;
    out->cmd_db_bytes = provider->input.cmd_db_bytes_len;
    out->software_ledger_generation =
        provider->input.software_ledger_generation;
    out->command_count = provider->input.command_count;
    for (uint32_t i = 0; i < provider->input.command_count; ++i)
        out->commands[i] = provider->input.commands[i];
    return 0;
}
