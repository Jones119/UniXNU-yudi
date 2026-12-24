/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_rpmh_transport.h"

#include <stddef.h>

static void clear_bytes(void *destination, size_t bytes)
{
    unsigned char *p = (unsigned char *)destination;
    for (size_t i = 0; i < bytes; ++i) p[i] = 0;
}

static int valid_ops(const YudiRpmhRegOps *ops)
{
    return ops && ops->read32 && ops->write32 && ops->barrier &&
           ops->now_us && ops->delay_us;
}

static int tcs_register(const YudiRpmhTcsDesc *tcs, uint32_t relative,
                        uint32_t *offset)
{
    uint64_t value = (uint64_t)tcs->tcs_base + relative;
    if (value > UINT32_MAX) return YUDI_RPMH_ERR_TCS;
    *offset = (uint32_t)value;
    return YUDI_RPMH_OK;
}

static int command_register(const YudiRpmhTcsDesc *tcs, unsigned slot,
                            uint32_t relative, uint32_t *offset)
{
    uint64_t value = (uint64_t)tcs->tcs_base + relative +
                     (uint64_t)slot * YUDI_RSC_CMD_STRIDE;
    if (value > UINT32_MAX) return YUDI_RPMH_ERR_TCS;
    *offset = (uint32_t)value;
    return YUDI_RPMH_OK;
}

static int validate_descriptor(const YudiRpmhTcsDesc *tcs)
{
    uint64_t end;
    if (tcs->tcs_id >= 32u) return YUDI_RPMH_ERR_TCS;
    if (tcs->tcs_bit != (1u << tcs->tcs_id)) return YUDI_RPMH_ERR_TCS;
    if ((tcs->tcs_base & 3u) || (tcs->drv_wait_clear & 3u) ||
        (tcs->drv_irq_status & 3u) || (tcs->drv_irq_clear & 3u))
        return YUDI_RPMH_ERR_TCS;
    if (tcs->drv_wait_clear > UINT32_MAX - 3u ||
        tcs->drv_irq_status > UINT32_MAX - 3u ||
        tcs->drv_irq_clear > UINT32_MAX - 3u)
        return YUDI_RPMH_ERR_TCS;
    if (!tcs->clear_timeout_us || !tcs->poll_interval_us)
        return YUDI_RPMH_ERR_INPUT;
    end = (uint64_t)tcs->tcs_base + YUDI_RSC_CMD_STATUS +
          (uint64_t)(YUDI_RPMH_MAX_COMMANDS - 1u) * YUDI_RSC_CMD_STRIDE;
    if (end > UINT32_MAX) return YUDI_RPMH_ERR_TCS;
    return YUDI_RPMH_OK;
}

static int validate_commands(const YudiRpmhCommand *commands, unsigned count,
                             uint32_t *wait_mask, uint32_t *enable_mask)
{
    uint32_t seen = 0, wait = 0;
    if (!commands || !count || count > YUDI_RPMH_MAX_COMMANDS)
        return YUDI_RPMH_ERR_INPUT;
    for (unsigned i = 0; i < count; ++i) {
        const YudiRpmhCommand *command = &commands[i];
        uint32_t bit;
        if (command->slot >= YUDI_RPMH_MAX_COMMANDS) return YUDI_RPMH_ERR_INPUT;
        bit = 1u << command->slot;
        if (seen & bit) return YUDI_RPMH_ERR_INPUT;
        if (!command->msgid || !command->address) return YUDI_RPMH_ERR_INPUT;
        if (command->wait_complete > 1u) return YUDI_RPMH_ERR_INPUT;
        seen |= bit;
        if (command->wait_complete) wait |= bit;
    }
    *wait_mask = wait;
    *enable_mask = seen;
    return YUDI_RPMH_OK;
}

static int read_register(const YudiRpmhRegOps *ops, uint32_t offset,
                         uint32_t *value)
{
    uint32_t observed = 0;
    if (ops->read32(ops->ctx, offset, &observed) != 0) return -1;
    *value = observed;
    return 0;
}

/* Mark the transaction as potentially written before the store is attempted:
 * a failed callback may still have reached hardware. */
static int write_register(const YudiRpmhRegOps *ops, uint32_t offset,
                          uint32_t value, YudiRpmhResult *result,
                          unsigned *started)
{
    *started = 1;
    ++result->writes;
    if (ops->write32(ops->ctx, offset, value) != 0) return -1;
    if (ops->barrier(ops->ctx) != 0) return -1;
    return 0;
}

static int read_time(const YudiRpmhRegOps *ops, uint64_t *now)
{
    uint64_t value = 0;
    if (ops->now_us(ops->ctx, &value) != 0) return -1;
    *now = value;
    return 0;
}

static int poll_register(const YudiRpmhRegOps *ops, uint32_t offset,
                         uint32_t mask, uint32_t wanted, uint32_t timeout_us,
                         uint32_t interval_us, uint32_t *last)
{
    uint64_t start = 0, previous = 0, now = 0;
    if (read_time(ops, &start)) return YUDI_RPMH_ERR_IO;
    previous = start;
    for (unsigned n = 0; n < YUDI_RPMH_MAX_POLLS; ++n) {
        uint32_t value = 0;
        if (read_register(ops, offset, &value)) return YUDI_RPMH_ERR_IO;
        if (last) *last = value;
        if ((value & mask) == wanted) return YUDI_RPMH_OK;
        if (ops->delay_us(ops->ctx, interval_us) != 0) return YUDI_RPMH_ERR_IO;
        if (read_time(ops, &now) || now < previous) return YUDI_RPMH_ERR_IO;
        previous = now;
        if (now - start >= timeout_us) return YUDI_RPMH_ERR_CLEAR_TIMEOUT;
    }
    return YUDI_RPMH_ERR_CLEAR_TIMEOUT;
}

static int poll_completion(const YudiRpmhRegOps *ops,
                           const YudiRpmhTcsDesc *tcs,
                           const YudiRpmhCommand *commands, unsigned count,
                           uint32_t timeout_us, YudiRpmhResult *result)
{
    uint64_t start = 0, previous = 0, now = 0;
    int last_all_done = 0, last_idle = 0;
    if (read_time(ops, &start)) return YUDI_RPMH_ERR_IO;
    previous = start;
    for (unsigned n = 0; n < YUDI_RPMH_MAX_POLLS; ++n) {
        uint32_t issued = 0, complete = 0, status_offset = 0;
        int all_done = 1;
        for (unsigned i = 0; i < count; ++i) {
            uint32_t offset = 0, status = 0, bit;
            int rc = command_register(tcs, commands[i].slot,
                                      YUDI_RSC_CMD_STATUS, &offset);
            if (rc) return rc;
            if (read_register(ops, offset, &status)) return YUDI_RPMH_ERR_IO;
            bit = 1u << commands[i].slot;
            if (status & YUDI_RPMH_CMD_STATUS_ISSUED) issued |= bit;
            if (status & YUDI_RPMH_CMD_STATUS_COMPL) complete |= bit;
            if ((status & YUDI_RPMH_CMD_STATUS_DONE_MASK) !=
                YUDI_RPMH_CMD_STATUS_DONE_MASK)
                all_done = 0;
        }
        result->issued_mask = issued;
        result->complete_mask = complete;
        if (tcs_register(tcs, YUDI_RSC_STATUS, &status_offset))
            return YUDI_RPMH_ERR_TCS;
        if (read_register(ops, status_offset, &result->last_status))
            return YUDI_RPMH_ERR_IO;
        if (read_register(ops, tcs->drv_irq_status, &result->last_irq_status))
            return YUDI_RPMH_ERR_IO;
        last_idle = result->last_status != 0;
        last_all_done = all_done;
        if (last_idle) result->idle_seen = 1;
        if (!all_done || !last_idle) result->progressed = 1;
        ++result->polls;
        if (all_done && last_idle &&
            (result->progressed || (result->last_irq_status & tcs->tcs_bit)))
            return YUDI_RPMH_OK;
        if (ops->delay_us(ops->ctx, tcs->poll_interval_us) != 0)
            return YUDI_RPMH_ERR_IO;
        if (read_time(ops, &now) || now < previous) return YUDI_RPMH_ERR_IO;
        previous = now;
        if (now - start >= timeout_us && result->polls >= 8u) break;
    }
    if (last_all_done && last_idle) return YUDI_RPMH_ERR_UNCONFIRMED;
    if (result->issued_mask || result->complete_mask)
        return YUDI_RPMH_ERR_PARTIAL;
    return YUDI_RPMH_ERR_TIMEOUT;
}

static int preclear_tcs(const YudiRpmhRegOps *ops, const YudiRpmhTcsDesc *tcs,
                        YudiRpmhResult *result, unsigned *started)
{
    uint32_t offset = 0, value = 0, control = 0, last = 0;
    int rc;
    if (read_register(ops, tcs->drv_wait_clear, &value))
        return YUDI_RPMH_ERR_IO;
    if (write_register(ops, tcs->drv_wait_clear, value & ~tcs->tcs_bit,
                       result, started))
        return YUDI_RPMH_ERR_IO;
    if (tcs_register(tcs, YUDI_RSC_CONTROL, &offset))
        return YUDI_RPMH_ERR_TCS;
    if (read_register(ops, offset, &value)) return YUDI_RPMH_ERR_IO;
    result->last_control = value;
    control = value & ~YUDI_RSC_TCS_TRIGGER;
    if (write_register(ops, offset, control, result, started))
        return YUDI_RPMH_ERR_IO;
    rc = poll_register(ops, offset, 0xffffffffu, control, tcs->clear_timeout_us,
                       tcs->poll_interval_us, &last);
    result->last_control = last;
    if (rc) return rc;
    control &= ~YUDI_RSC_TCS_AMC_ENABLE;
    if (write_register(ops, offset, control, result, started))
        return YUDI_RPMH_ERR_IO;
    rc = poll_register(ops, offset, 0xffffffffu, control, tcs->clear_timeout_us,
                       tcs->poll_interval_us, &last);
    result->last_control = last;
    if (rc) return rc;
    if (tcs_register(tcs, YUDI_RSC_CMD_ENABLE, &offset))
        return YUDI_RPMH_ERR_TCS;
    if (write_register(ops, offset, 0, result, started))
        return YUDI_RPMH_ERR_IO;
    if (write_register(ops, tcs->drv_irq_clear, tcs->tcs_bit, result, started))
        return YUDI_RPMH_ERR_IO;
    rc = poll_register(ops, tcs->drv_irq_status, tcs->tcs_bit, 0,
                       tcs->clear_timeout_us, tcs->poll_interval_us, &last);
    result->last_irq_status = last;
    return rc;
}

static int program_tcs(const YudiRpmhRegOps *ops, const YudiRpmhTcsDesc *tcs,
                       const YudiRpmhCommand *commands, unsigned count,
                       uint32_t wait_mask, uint32_t enable_mask,
                       YudiRpmhResult *result, unsigned *started)
{
    uint32_t offset = 0, last = 0;
    int rc;
    for (unsigned i = 0; i < count; ++i) {
        const YudiRpmhCommand *command = &commands[i];
        if (command_register(tcs, command->slot, YUDI_RSC_CMD_MSGID, &offset))
            return YUDI_RPMH_ERR_TCS;
        if (write_register(ops, offset, command->msgid, result, started))
            return YUDI_RPMH_ERR_IO;
        if (command_register(tcs, command->slot, YUDI_RSC_CMD_ADDR, &offset))
            return YUDI_RPMH_ERR_TCS;
        if (write_register(ops, offset, command->address, result, started))
            return YUDI_RPMH_ERR_IO;
        if (command_register(tcs, command->slot, YUDI_RSC_CMD_DATA, &offset))
            return YUDI_RPMH_ERR_TCS;
        if (write_register(ops, offset, command->data, result, started))
            return YUDI_RPMH_ERR_IO;
    }
    if (tcs_register(tcs, YUDI_RSC_WAIT_COMPLETE, &offset))
        return YUDI_RPMH_ERR_TCS;
    if (write_register(ops, offset, wait_mask, result, started))
        return YUDI_RPMH_ERR_IO;
    if (tcs_register(tcs, YUDI_RSC_CMD_ENABLE, &offset))
        return YUDI_RPMH_ERR_TCS;
    if (write_register(ops, offset, enable_mask, result, started))
        return YUDI_RPMH_ERR_IO;
    if (tcs_register(tcs, YUDI_RSC_CONTROL, &offset))
        return YUDI_RPMH_ERR_TCS;
    if (write_register(ops, offset, YUDI_RSC_TCS_AMC_ENABLE, result, started))
        return YUDI_RPMH_ERR_IO;
    rc = poll_register(ops, offset, 0xffffffffu, YUDI_RSC_TCS_AMC_ENABLE,
                       tcs->clear_timeout_us, tcs->poll_interval_us, &last);
    result->last_control = last;
    if (rc == YUDI_RPMH_ERR_CLEAR_TIMEOUT) return YUDI_RPMH_ERR_AMC_TIMEOUT;
    if (rc) return rc;
    if (write_register(ops, offset,
                       YUDI_RSC_TCS_AMC_ENABLE | YUDI_RSC_TCS_TRIGGER,
                       result, started))
        return YUDI_RPMH_ERR_IO;
    return YUDI_RPMH_OK;
}

static int cleanup_tcs(const YudiRpmhRegOps *ops, const YudiRpmhTcsDesc *tcs,
                       YudiRpmhResult *result, unsigned *started)
{
    uint32_t offset = 0, control = 0;
    if (tcs_register(tcs, YUDI_RSC_CMD_ENABLE, &offset))
        return YUDI_RPMH_ERR_TCS;
    if (write_register(ops, offset, 0, result, started))
        return YUDI_RPMH_ERR_CLEANUP;
    if (write_register(ops, tcs->drv_irq_clear, tcs->tcs_bit, result, started))
        return YUDI_RPMH_ERR_CLEANUP;
    if (tcs_register(tcs, YUDI_RSC_CONTROL, &offset))
        return YUDI_RPMH_ERR_TCS;
    if (read_register(ops, offset, &control)) return YUDI_RPMH_ERR_CLEANUP;
    result->last_control = control;
    if (write_register(ops, offset, control & ~YUDI_RSC_TCS_TRIGGER,
                       result, started))
        return YUDI_RPMH_ERR_CLEANUP;
    return YUDI_RPMH_OK;
}

int yudi_rpmh_transport_init(YudiRpmhTransport *transport)
{
    if (!transport) return YUDI_RPMH_ERR_INPUT;
    if (transport->magic == YUDI_RPMH_TRANSPORT_MAGIC &&
        transport->state == YUDI_RPMH_STATE_RETAINED)
        return YUDI_RPMH_ERR_RETAINED;
    clear_bytes(transport, sizeof(*transport));
    transport->magic = YUDI_RPMH_TRANSPORT_MAGIC;
    transport->version = YUDI_RPMH_TRANSPORT_VERSION;
    transport->state = YUDI_RPMH_STATE_IDLE;
    return YUDI_RPMH_OK;
}

int yudi_rpmh_transport_execute(YudiRpmhTransport *transport,
                                const YudiRpmhTcsDesc *tcs,
                                const YudiRpmhRegOps *ops,
                                const YudiRpmhCommand *commands,
                                unsigned count,
                                uint32_t timeout_us,
                                YudiRpmhResult *result)
{
    YudiRpmhResult local;
    uint32_t wait_mask = 0, enable_mask = 0, offset = 0;
    unsigned started = 0;
    int rc;

    if (!result) return YUDI_RPMH_ERR_INPUT;
    clear_bytes(result, sizeof(*result));
    clear_bytes(&local, sizeof(local));

    if (!transport || !tcs || !ops || !commands) {
        result->error = YUDI_RPMH_ERR_INPUT;
        return result->error;
    }
    if (transport->magic != YUDI_RPMH_TRANSPORT_MAGIC ||
        transport->version != YUDI_RPMH_TRANSPORT_VERSION ||
        transport->state == YUDI_RPMH_STATE_UNINIT) {
        result->error = YUDI_RPMH_ERR_STATE;
        return result->error;
    }
    if (transport->state == YUDI_RPMH_STATE_RETAINED) {
        result->error = YUDI_RPMH_ERR_RETAINED;
        return result->error;
    }
    if (transport->state != YUDI_RPMH_STATE_IDLE) {
        result->error = YUDI_RPMH_ERR_REENTRY;
        return result->error;
    }
    if (!valid_ops(ops) || !timeout_us) {
        result->error = YUDI_RPMH_ERR_INPUT;
        return result->error;
    }
    rc = validate_descriptor(tcs);
    if (rc) {
        result->error = rc;
        return rc;
    }
    rc = validate_commands(commands, count, &wait_mask, &enable_mask);
    if (rc) {
        result->error = rc;
        return rc;
    }
    local.tcs_id = tcs->tcs_id;
    local.command_count = count;
    local.wait_mask = wait_mask;
    local.enable_mask = enable_mask;

    /* Refuse re-entry for the whole I/O section. A nested call sees BUSY and
     * returns REENTRY before touching a register. */
    transport->state = YUDI_RPMH_STATE_BUSY;
    if (tcs_register(tcs, YUDI_RSC_STATUS, &offset)) {
        rc = YUDI_RPMH_ERR_TCS;
        goto finish;
    }
    if (read_register(ops, offset, &local.last_status)) {
        rc = YUDI_RPMH_ERR_IO;
        goto finish;
    }
    if (!local.last_status) {
        rc = YUDI_RPMH_ERR_TCS_BUSY;
        goto finish;
    }
    rc = preclear_tcs(ops, tcs, &local, &started);
    if (rc) goto finish;
    rc = program_tcs(ops, tcs, commands, count, wait_mask, enable_mask,
                     &local, &started);
    if (rc) goto finish;
    rc = poll_completion(ops, tcs, commands, count, timeout_us, &local);
    if (rc) goto finish;
    rc = cleanup_tcs(ops, tcs, &local, &started);
    if (rc) goto finish;

    local.cleanup_complete = 1;
    local.error = YUDI_RPMH_OK;
    transport->state = YUDI_RPMH_STATE_DONE;
    transport->last = local;
    *result = local;
    return YUDI_RPMH_OK;

finish:
    local.error = rc;
    if (started) {
        local.retained = 1;
        transport->state = YUDI_RPMH_STATE_RETAINED;
    } else {
        transport->state = YUDI_RPMH_STATE_IDLE;
    }
    transport->last = local;
    *result = local;
    return rc;
}
