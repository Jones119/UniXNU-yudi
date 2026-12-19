/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_rpmh_adapter.h"

#if defined(YUDI_RPMH_ADAPTER_HOST_TEST)
#include "yudi_rpmh_adapter_test.h"
#endif

#include "yudi_cmd_db.h"
#include "yudi_icc.h"

static void adapter_zero(void *destination, size_t bytes)
{
    unsigned char *p = (unsigned char *)destination;
    for (size_t i = 0; i < bytes; ++i) p[i] = 0;
}

static uint16_t adapter_rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t adapter_rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t adapter_div_min_one(uint64_t num, uint32_t base)
{
    if (num && num < base) return 1;
    return num / base;
}

unsigned yudi_rpmh_adapter_real_mmio_available(void)
{
    return 0u;
}

#if defined(YUDI_RPMH_ADAPTER_HOST_TEST)
unsigned yudi_rpmh_adapter_test_backend_enabled(void)
{
    return 1u;
}
#endif

int yudi_rpmh_adapter_init(YudiRpmhAdapter *adapter)
{
    int rc;
    if (!adapter) return YUDI_RPMH_ADAPTER_ERR_INPUT;
    if (adapter->magic == YUDI_RPMH_ADAPTER_MAGIC &&
        (adapter->retained ||
         adapter->transport.state == YUDI_RPMH_STATE_RETAINED))
        return YUDI_RPMH_ADAPTER_ERR_RETAINED;
    if (adapter->magic == YUDI_RPMH_ADAPTER_MAGIC &&
        adapter->transport.state == YUDI_RPMH_STATE_BUSY)
        return YUDI_RPMH_ADAPTER_ERR_STATE;
    adapter_zero(adapter, sizeof(*adapter));
    rc = yudi_rpmh_transport_init(&adapter->transport);
    if (rc != YUDI_RPMH_OK) return rc;
    adapter->magic = YUDI_RPMH_ADAPTER_MAGIC;
    adapter->version = YUDI_RPMH_ADAPTER_VERSION;
    return YUDI_RPMH_ADAPTER_OK;
}

int yudi_rpmh_adapter_derive_tcs(const YudiRpmhTcsPlatform *platform,
                                 YudiRpmhTcsDesc *out)
{
    uint64_t base, end;
    if (!platform || !out) return YUDI_RPMH_ADAPTER_ERR_INPUT;
    adapter_zero(out, sizeof(*out));
    if (platform->tcs_id >= 32u) return YUDI_RPMH_ADAPTER_ERR_TCS;
    if (!platform->tcs_stride || (platform->tcs_stride & 3u))
        return YUDI_RPMH_ADAPTER_ERR_TCS;
    if ((platform->rsc_base & 3u) || (platform->tcs_offset & 3u) ||
        (platform->drv_wait_clear & 3u) ||
        (platform->drv_irq_status & 3u) ||
        (platform->drv_irq_clear & 3u))
        return YUDI_RPMH_ADAPTER_ERR_TCS;
    base = (uint64_t)platform->rsc_base + platform->tcs_offset +
           (uint64_t)platform->tcs_id * platform->tcs_stride;
    if (base > UINT32_MAX || (base & 3u))
        return YUDI_RPMH_ADAPTER_ERR_TCS;
    if (platform->drv_wait_clear > UINT32_MAX - 3u ||
        platform->drv_irq_status > UINT32_MAX - 3u ||
        platform->drv_irq_clear > UINT32_MAX - 3u)
        return YUDI_RPMH_ADAPTER_ERR_TCS;
    if (!platform->clear_timeout_us || !platform->poll_interval_us)
        return YUDI_RPMH_ADAPTER_ERR_INPUT;
    end = base + YUDI_RSC_CMD_STATUS +
          (uint64_t)(YUDI_RPMH_MAX_COMMANDS - 1u) * YUDI_RSC_CMD_STRIDE;
    if (end > UINT32_MAX) return YUDI_RPMH_ADAPTER_ERR_TCS;
    out->tcs_id = platform->tcs_id;
    out->tcs_bit = 1u << platform->tcs_id;
    out->tcs_base = (uint32_t)base;
    out->drv_wait_clear = platform->drv_wait_clear;
    out->drv_irq_status = platform->drv_irq_status;
    out->drv_irq_clear = platform->drv_irq_clear;
    out->clear_timeout_us = platform->clear_timeout_us;
    out->poll_interval_us = platform->poll_interval_us;
    return YUDI_RPMH_ADAPTER_OK;
}

int yudi_rpmh_bcm_vote_encode(uint32_t avg_kbps, uint32_t peak_kbps,
                              uint32_t unit, uint32_t width,
                              uint32_t channels, uint32_t buswidth,
                              uint32_t enable_mask, int commit, int valid,
                              uint32_t *out_data)
{
    uint64_t denom, avg, peak, vote_x, vote_y;
    uint32_t requested_x, requested_y, data = 0;
    if (!out_data) return YUDI_RPMH_ADAPTER_ERR_INPUT;
    *out_data = 0;
    if (!unit || !width || !channels || !buswidth ||
        enable_mask > YUDI_ICC_BCM_VOTE_MASK)
        return YUDI_RPMH_ADAPTER_ERR_VOTE;
    denom = (uint64_t)buswidth * channels;
    if (denom > UINT32_MAX) return YUDI_RPMH_ADAPTER_ERR_VOTE;
    avg = adapter_div_min_one((uint64_t)avg_kbps * width, (uint32_t)denom);
    peak = adapter_div_min_one((uint64_t)peak_kbps * width, buswidth);
    if (avg > UINT64_MAX / 1000u || peak > UINT64_MAX / 1000u)
        return YUDI_RPMH_ADAPTER_ERR_VOTE;
    vote_x = adapter_div_min_one(avg * 1000u, unit);
    vote_y = adapter_div_min_one(peak * 1000u, unit);
    if (enable_mask && (vote_x || vote_y)) {
        vote_x = 0;
        vote_y = enable_mask;
    }
    if (vote_x > YUDI_ICC_BCM_VOTE_MASK || vote_y > YUDI_ICC_BCM_VOTE_MASK)
        return YUDI_RPMH_ADAPTER_ERR_VOTE;
    requested_x = (uint32_t)vote_x;
    requested_y = (uint32_t)vote_y;
    if (commit) data |= YUDI_ICC_BCM_COMMIT;
    if (valid && (requested_x || requested_y)) data |= YUDI_ICC_BCM_VALID;
    data |= (requested_x & YUDI_ICC_BCM_VOTE_MASK) << 14;
    data |= requested_y & YUDI_ICC_BCM_VOTE_MASK;
    *out_data = data;
    return YUDI_RPMH_ADAPTER_OK;
}

static int adapter_build_commands(const YudiRpmhPlatformData *platform,
                                  const YudiRpmhBcmVoteSpec *votes,
                                  unsigned vote_count,
                                  YudiRpmhCommand commands[YUDI_RPMH_MAX_COMMANDS])
{
    YudiCmdDb db;
    if (!platform->cmd_db_bytes || !platform->cmd_db_bytes_len)
        return YUDI_RPMH_ADAPTER_ERR_CMD_DB;
    if (yudi_cmd_db_init(&db, platform->cmd_db_bytes,
                         platform->cmd_db_bytes_len) != 0)
        return YUDI_RPMH_ADAPTER_ERR_CMD_DB;
    for (unsigned i = 0; i < vote_count; ++i) {
        const YudiRpmhBcmVoteSpec *spec = &votes[i];
        YudiCmdDbEntry entry;
        uint32_t unit, width_raw, width, address, data;
        uint64_t address64;
        int lrc;
        adapter_zero(&entry, sizeof(entry));
        lrc = yudi_cmd_db_lookup(&db, spec->name, &entry);
        if (lrc != 0) return YUDI_RPMH_ADAPTER_ERR_CMD_DB;
        if (entry.slave != YUDI_CMD_DB_BCM) return YUDI_RPMH_ADAPTER_ERR_CMD_DB;
        if (entry.aux_bytes != 8u || !entry.aux)
            return YUDI_RPMH_ADAPTER_ERR_CMD_DB;
        unit = adapter_rd32(entry.aux);
        width_raw = adapter_rd16(entry.aux + 4);
        if (!width_raw) return YUDI_RPMH_ADAPTER_ERR_CMD_DB;
        width = width_raw;
        if (!unit) return YUDI_RPMH_ADAPTER_ERR_VOTE;
        if (!entry.address) return YUDI_RPMH_ADAPTER_ERR_CMD_DB;
        address64 = (uint64_t)entry.address + spec->address_delta;
        if (address64 > UINT32_MAX)
            return YUDI_RPMH_ADAPTER_ERR_INPUT;
        address = (uint32_t)address64;
        if (spec->wait_complete > 1u) return YUDI_RPMH_ADAPTER_ERR_INPUT;
        if (yudi_rpmh_bcm_vote_encode(spec->avg_kbps, spec->peak_kbps,
                                      unit, width, spec->channels,
                                      spec->buswidth, spec->enable_mask,
                                      1, 1, &data) !=
            YUDI_RPMH_ADAPTER_OK)
            return YUDI_RPMH_ADAPTER_ERR_VOTE;
        adapter_zero(&commands[i], sizeof(commands[i]));
        commands[i].slot = spec->slot;
        commands[i].msgid = spec->wait_complete
                                ? YUDI_RSC_MSGID_WRITE_WAIT
                                : YUDI_RPMH_ADAPTER_MSGID_WRITE;
        commands[i].address = address;
        commands[i].data = data;
        commands[i].wait_complete = spec->wait_complete;
    }
    return YUDI_RPMH_ADAPTER_OK;
}

static void adapter_classify(YudiRpmhAdapterResult *result, int rc)
{
    result->transport_rc = rc;
    result->retained = result->transport.retained != 0;
    result->started = result->transport.writes > 0u ||
                      result->transport.retained != 0;
    switch (rc) {
    case YUDI_RPMH_OK:
        result->outcome = YUDI_RPMH_OUTCOME_COMPLETE;
        result->complete = 1u;
        break;
    case YUDI_RPMH_ERR_TIMEOUT:
    case YUDI_RPMH_ERR_AMC_TIMEOUT:
    case YUDI_RPMH_ERR_CLEAR_TIMEOUT:
        result->outcome = YUDI_RPMH_OUTCOME_TIMEOUT;
        result->timed_out = 1u;
        break;
    case YUDI_RPMH_ERR_PARTIAL:
        result->outcome = YUDI_RPMH_OUTCOME_PARTIAL;
        result->partial = 1u;
        result->timed_out = 1u;
        break;
    case YUDI_RPMH_ERR_UNCONFIRMED:
        result->outcome = YUDI_RPMH_OUTCOME_UNCONFIRMED;
        result->stale_or_unconfirmed = 1u;
        break;
    case YUDI_RPMH_ERR_TCS_BUSY:
        result->outcome = YUDI_RPMH_OUTCOME_BUSY;
        break;
    case YUDI_RPMH_ERR_IO:
        result->outcome = YUDI_RPMH_OUTCOME_IO;
        break;
    case YUDI_RPMH_ERR_CLEANUP:
        result->outcome = YUDI_RPMH_OUTCOME_CLEANUP_FAILED;
        result->cleanup_failed = 1u;
        break;
    case YUDI_RPMH_ERR_RETAINED:
        result->outcome = YUDI_RPMH_OUTCOME_RETAINED;
        break;
    case YUDI_RPMH_ERR_REENTRY:
        result->outcome = YUDI_RPMH_OUTCOME_REENTRY;
        break;
    case YUDI_RPMH_ERR_INPUT:
    case YUDI_RPMH_ERR_TCS:
    case YUDI_RPMH_ERR_STATE:
        result->outcome = YUDI_RPMH_OUTCOME_INVALID;
        break;
    default:
        result->outcome = YUDI_RPMH_OUTCOME_IO;
        break;
    }
    /* Retained is tracked independently of the primary diagnostic outcome so a
     * timeout/partial/cleanup failure remains visible while still blocking
     * re-entry. */
}

int yudi_rpmh_adapter_execute(YudiRpmhAdapter *adapter,
                              const YudiRpmhPlatformData *platform,
                              const YudiRpmhAdapterOps *ops,
                              const YudiRpmhBcmVoteSpec *votes,
                              unsigned vote_count,
                              uint32_t timeout_us,
                              YudiRpmhAdapterResult *result)
{
    YudiRpmhTcsDesc desc;
    YudiRpmhCommand commands[YUDI_RPMH_MAX_COMMANDS];
    uint32_t seen_slots = 0;
    int rc;

    if (!result) return YUDI_RPMH_ADAPTER_ERR_INPUT;
    adapter_zero(result, sizeof(*result));
    result->struct_version = YUDI_RPMH_ADAPTER_VERSION;
    result->struct_size = sizeof(*result);
    if (!adapter || !platform || !ops || !votes || !vote_count ||
        vote_count > YUDI_RPMH_ADAPTER_MAX_BCMS || !timeout_us) {
        result->adapter_rc = YUDI_RPMH_ADAPTER_ERR_INPUT;
        result->outcome = YUDI_RPMH_OUTCOME_INVALID;
        return result->adapter_rc;
    }
    if (ops->struct_version != YUDI_RPMH_ADAPTER_VERSION ||
        ops->struct_size != (uint32_t)sizeof(*ops)) {
        result->adapter_rc = YUDI_RPMH_ADAPTER_ERR_INPUT;
        result->outcome = YUDI_RPMH_OUTCOME_INVALID;
        return result->adapter_rc;
    }
    result->backend = ops->backend;
    if (adapter->magic != YUDI_RPMH_ADAPTER_MAGIC ||
        adapter->version != YUDI_RPMH_ADAPTER_VERSION) {
        result->adapter_rc = YUDI_RPMH_ADAPTER_ERR_STATE;
        result->outcome = YUDI_RPMH_OUTCOME_INVALID;
        return result->adapter_rc;
    }
    if (adapter->retained ||
        adapter->transport.state == YUDI_RPMH_STATE_RETAINED) {
        result->adapter_rc = YUDI_RPMH_ADAPTER_ERR_RETAINED;
        result->outcome = YUDI_RPMH_OUTCOME_RETAINED;
        result->retained = 1u;
        return result->adapter_rc;
    }
    if (adapter->transport.state == YUDI_RPMH_STATE_BUSY) {
        result->adapter_rc = YUDI_RPMH_ADAPTER_ERR_REENTRY;
        result->outcome = YUDI_RPMH_OUTCOME_REENTRY;
        return result->adapter_rc;
    }
    /* Platform backend isolation: production has no usable real MMIO path. */
#if defined(YUDI_RPMH_ADAPTER_HOST_TEST)
    if (ops->backend != YUDI_RPMH_BACKEND_TEST_OPS &&
        ops->backend != YUDI_RPMH_BACKEND_PLATFORM) {
        result->adapter_rc = YUDI_RPMH_ADAPTER_ERR_BACKEND;
        result->outcome = YUDI_RPMH_OUTCOME_BLOCKED;
        return result->adapter_rc;
    }
    if (!ops->reg_ops) {
        result->adapter_rc = YUDI_RPMH_ADAPTER_ERR_INPUT;
        result->outcome = YUDI_RPMH_OUTCOME_INVALID;
        return result->adapter_rc;
    }
#else
    /* Production has no fake/test backend. The only usable backend is an
     * explicit platform-supplied reg_ops bundle (XNU binding); NONE/REAL_MMIO/
     * unknown backends remain blocked before any command or register work. */
    if (ops->backend != YUDI_RPMH_BACKEND_PLATFORM) {
        result->adapter_rc = YUDI_RPMH_ADAPTER_ERR_BACKEND;
        result->outcome = YUDI_RPMH_OUTCOME_BLOCKED;
        return result->adapter_rc;
    }
    if (!ops->reg_ops) {
        result->adapter_rc = YUDI_RPMH_ADAPTER_ERR_INPUT;
        result->outcome = YUDI_RPMH_OUTCOME_INVALID;
        return result->adapter_rc;
    }
#endif
    rc = yudi_rpmh_adapter_derive_tcs(&platform->tcs, &desc);
    if (rc != YUDI_RPMH_ADAPTER_OK) {
        result->adapter_rc = rc;
        result->outcome = YUDI_RPMH_OUTCOME_INVALID;
        return rc;
    }
    result->tcs_desc = desc;
    result->tcs_id = desc.tcs_id;
    for (unsigned i = 0; i < vote_count; ++i) {
        uint32_t bit;
        if (votes[i].slot >= YUDI_RPMH_MAX_COMMANDS) {
            result->adapter_rc = YUDI_RPMH_ADAPTER_ERR_INPUT;
            result->outcome = YUDI_RPMH_OUTCOME_INVALID;
            return result->adapter_rc;
        }
        bit = 1u << votes[i].slot;
        if (seen_slots & bit) {
            result->adapter_rc = YUDI_RPMH_ADAPTER_ERR_INPUT;
            result->outcome = YUDI_RPMH_OUTCOME_INVALID;
            return result->adapter_rc;
        }
        seen_slots |= bit;
    }
    rc = adapter_build_commands(platform, votes, vote_count, commands);
    if (rc != YUDI_RPMH_ADAPTER_OK) {
        result->adapter_rc = rc;
        result->outcome = YUDI_RPMH_OUTCOME_INVALID;
        return rc;
    }
    result->command_count = vote_count;
    result->bcm_count = vote_count;
    result->adapter_rc = YUDI_RPMH_ADAPTER_OK;
    rc = yudi_rpmh_transport_execute(&adapter->transport, &desc, ops->reg_ops,
                                     commands, vote_count, timeout_us,
                                     &result->transport);
    adapter_classify(result, rc);
    if (result->transport.retained) {
        adapter->retained = 1u;
    }
    return rc;
}
