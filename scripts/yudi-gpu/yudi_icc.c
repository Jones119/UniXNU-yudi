/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_icc.h"
#include <stddef.h>

#define ICC_CMD_MSGID_WRITE_WAIT (8u | (1u << 8) | (1u << 16))
#define ICC_CMD_MSGID_WRITE (8u | (1u << 16))
#define ICC_CMD_STATUS_COMPLETE (1u << 16)

int yudi_icc_bcm_aux_decode(const uint8_t *aux, unsigned bytes,
                            YudiIccBcmAux *out)
{
    if (!aux || !out || bytes != 8) return -1;
    out->unit = (uint32_t)aux[0] | ((uint32_t)aux[1] << 8) |
                ((uint32_t)aux[2] << 16) | ((uint32_t)aux[3] << 24);
    out->width = (uint16_t)((uint16_t)aux[4] | ((uint16_t)aux[5] << 8));
    out->vcd = aux[6];
    out->reserved = aux[7];
    return 0;
}

static uint64_t div_min_one(uint64_t num, uint32_t base)
{
    if (num && num < base) return 1;
    return num / base;
}

int yudi_icc_path_init(YudiIccPath *p, uint32_t avg_kbps, uint32_t peak_kbps)
{
    static const struct {
        const char *name;
        uint32_t address, node, channels, buswidth, enable;
    } fixed[YUDI_ICC_BCM_COUNT] = {
        {"SH0", 0x50004, 565, 4, 16, 0},
        {"MC0", 0x50000, 512, 4, 4, 0},
        {"ACV", 0x50058, 512, 4, 4, 8},
    };
    if (!p) return -1;
    p->src_phandle = YUDI_ICC_GEM_NOC_PHANDLE;
    p->src_endpoint = YUDI_ICC_GPU_MASTER;
    p->dst_phandle = YUDI_ICC_MC_VIRT_PHANDLE;
    p->dst_endpoint = YUDI_ICC_EBI_SLAVE;
    p->avg_kbps = avg_kbps;
    p->peak_kbps = peak_kbps;
    for (unsigned i = 0; i < YUDI_ICC_BCM_COUNT; ++i) {
        YudiIccBcm *b = &p->bcms[i];
        b->name = fixed[i].name;
        b->address = fixed[i].address;
        b->node_id = fixed[i].node;
        b->channels = (uint16_t)fixed[i].channels;
        b->buswidth = (uint16_t)fixed[i].buswidth;
        b->enable_mask = fixed[i].enable;
        b->unit = 0;
        b->width = 0;
        b->vcd = 0;
        b->valid = 0;
        b->vote_x = b->vote_y = 0;
    }
    return 0;
}

int yudi_icc_bind_entry(YudiIccPath *p, unsigned index,
                        const YudiCmdDbEntry *e)
{
    static const uint32_t expected[YUDI_ICC_BCM_COUNT] = {
        0x50004, 0x50000, 0x50058
    };
    uint32_t unit, width;
    YudiIccBcm *b;
    if (!p || index >= YUDI_ICC_BCM_COUNT) return YUDI_ICC_BIND_INPUT;
    b = &p->bcms[index];
    b->valid = 0;
    b->unit = b->width = b->vcd = 0;
    b->vote_x = b->vote_y = 0;
    if (!e) return YUDI_ICC_BIND_INPUT;
    for (unsigned i = 0; i < 4; ++i)
        if (e->name[i] != b->name[i]) return YUDI_ICC_BIND_NAME;
    if (e->address != expected[index]) return YUDI_ICC_BIND_ADDRESS;
    if (e->aux_bytes != 8 || !e->aux) return YUDI_ICC_BIND_AUX;
    unit = (uint32_t)e->aux[0] | ((uint32_t)e->aux[1] << 8) |
           ((uint32_t)e->aux[2] << 16) | ((uint32_t)e->aux[3] << 24);
    width = (uint32_t)e->aux[4] | ((uint32_t)e->aux[5] << 8);
    if (!unit) return YUDI_ICC_BIND_UNIT;
    b->unit = unit;
    b->width = (uint16_t)(width ? width : 1);
    b->vcd = e->aux[6];
    b->valid = 1;
    return YUDI_ICC_BIND_OK;
}

int yudi_icc_bind_one(YudiIccPath *p, const YudiCmdDb *db, unsigned index,
                      YudiIccBindResult *result)
{
    YudiCmdDbEntry e;
    int lookup_rc;
    if (result) {
        result->lookup_rc = result->bind_rc = YUDI_ICC_BIND_INPUT;
        result->name_match = result->address_match = result->aux_ok = 0;
    }
    if (!p || index >= YUDI_ICC_BCM_COUNT) return YUDI_ICC_BIND_INPUT;
    lookup_rc = yudi_cmd_db_lookup(db, p->bcms[index].name, &e);
    if (result) result->lookup_rc = lookup_rc;
    if (lookup_rc) {
        p->bcms[index].valid = 0;
        p->bcms[index].unit = p->bcms[index].width = p->bcms[index].vcd = 0;
        if (result) result->bind_rc = YUDI_ICC_BIND_LOOKUP;
        return YUDI_ICC_BIND_LOOKUP;
    }
    unsigned matching_name_bytes = 0;
    for (unsigned i = 0; i < 4; ++i)
        matching_name_bytes += e.name[i] == p->bcms[index].name[i];
    if (result) {
        result->name_match = matching_name_bytes == 4;
        result->address_match = e.address == p->bcms[index].address;
        result->aux_ok = e.aux_bytes == 8 && e.aux != NULL;
        result->entry = e;
    }
    int bind_rc = yudi_icc_bind_entry(p, index, &e);
    if (result) result->bind_rc = bind_rc;
    return bind_rc;
}

int yudi_icc_bind_cmd_db(YudiIccPath *p, const YudiCmdDb *db)
{
    int first_error = 0;
    if (!p || !db) return YUDI_ICC_BIND_INPUT;
    for (unsigned i = 0; i < YUDI_ICC_BCM_COUNT; ++i) {
        int rc = yudi_icc_bind_one(p, db, i, NULL);
        if (rc && !first_error) first_error = rc;
    }
    return first_error;
}

int yudi_icc_calculate_contributions(YudiIccPath *p)
{
    if (!p) return -1;
    for (unsigned i = 0; i < YUDI_ICC_BCM_COUNT; ++i) {
        YudiIccBcm *b = &p->bcms[i];
        uint64_t avg, peak;
        if (!b->unit || !b->width || !b->channels || !b->buswidth) return -1;
        avg = div_min_one((uint64_t)p->avg_kbps * b->width,
                          (uint32_t)b->buswidth * b->channels);
        peak = div_min_one((uint64_t)p->peak_kbps * b->width,
                           b->buswidth);
        b->vote_x = (uint32_t)div_min_one(avg * 1000, b->unit);
        b->vote_y = (uint32_t)div_min_one(peak * 1000, b->unit);
        if (b->enable_mask && (b->vote_x || b->vote_y)) {
            b->vote_x = 0;
            b->vote_y = b->enable_mask;
        }
    }
    return 0;
}

uint32_t yudi_icc_bcm_data(uint32_t x, uint32_t y, int commit, int valid)
{
    uint32_t data = 0;
    const uint32_t requested_x = x, requested_y = y;
    if (x > YUDI_ICC_BCM_VOTE_MASK) x = YUDI_ICC_BCM_VOTE_MASK;
    if (y > YUDI_ICC_BCM_VOTE_MASK) y = YUDI_ICC_BCM_VOTE_MASK;
    if (commit) data |= YUDI_ICC_BCM_COMMIT;
    /* Linux decides validity before clamping, using the original votes. */
    if (valid && (requested_x || requested_y)) data |= YUDI_ICC_BCM_VALID;
    data |= (x & YUDI_ICC_BCM_VOTE_MASK) << 14;
    data |= (y & YUDI_ICC_BCM_VOTE_MASK);
    return data;
}

int yudi_icc_rsc_config_parse(const uint32_t *cells, unsigned count,
                              unsigned drv_id, uint32_t hardware_config,
                              YudiIccRscConfig *cfg)
{
    unsigned st = 0;
    if (!cells || !cfg || count != 2 * YUDI_ICC_TCS_TYPES || drv_id > 3)
        return -1;
    unsigned seen_types = 0;
    for (unsigned i = 0; i < YUDI_ICC_TCS_TYPES; ++i) {
        uint32_t type = cells[i * 2], n = cells[i * 2 + 1];
        if (type >= YUDI_ICC_TCS_TYPES || n > 16 ||
            (seen_types & (1u << type))) return -1;
        seen_types |= 1u << type;
        cfg->group[type].offset = 0;
        cfg->group[type].count = 0;
    }
    cfg->drv_id = drv_id;
    /* Linux DRV_NUM_TCS_SHIFT is 6, indexed by qcom,drv-id (not id+1). */
    cfg->max_tcs = (hardware_config >> (6 * drv_id)) & 0x3f;
    cfg->ncpt = (hardware_config >> 27) & 0x1f;
    for (unsigned i = 0; i < YUDI_ICC_TCS_TYPES; ++i) {
        uint32_t type = cells[i * 2], n = cells[i * 2 + 1];
        if (!n) continue;
        if (st + n > cfg->max_tcs || st + n >= 64) return -1;
        cfg->group[type].offset = st;
        cfg->group[type].count = n;
        st += n;
    }
    cfg->total_tcs = st;
    return 0;
}

int yudi_icc_rsc_reg_offset(uint32_t tcs_base, unsigned tcs,
                            unsigned command, uint32_t reg, uint32_t *out)
{
    uint64_t value;
    if (!out || tcs >= 16 || command > YUDI_ICC_MAX_CMDS) return -1;
    value = (uint64_t)tcs_base + (uint64_t)tcs * YUDI_RSC_TCS_STRIDE + reg;
    if (command < YUDI_ICC_MAX_CMDS)
        value += (uint64_t)command * YUDI_RSC_CMD_STRIDE;
    if (value > UINT32_MAX) return -1;
    *out = (uint32_t)value;
    return 0;
}

int yudi_icc_read_tcs_snapshot_at(const YudiMmio *io, uint32_t tcs_base,
                                  unsigned tcs, YudiIccTcsSnapshot *s)
{
    uint32_t off, irq_off;
    uint64_t irq_offset;

    if (!io || !io->read || !s || tcs >= 16) return -1;

    /* Preflight every fixed register range before the first MMIO read. */
    if (yudi_icc_rsc_reg_offset(tcs_base, tcs, YUDI_ICC_MAX_CMDS,
                                YUDI_RSC_CONTROL, &off) ||
        yudi_icc_rsc_reg_offset(tcs_base, tcs, YUDI_ICC_MAX_CMDS,
                                YUDI_RSC_STATUS, &off) ||
        yudi_icc_rsc_reg_offset(tcs_base, tcs, YUDI_ICC_MAX_CMDS,
                                YUDI_RSC_CMD_ENABLE, &off) ||
        yudi_icc_rsc_reg_offset(tcs_base, tcs, YUDI_ICC_MAX_CMDS,
                                YUDI_RSC_WAIT_COMPLETE, &off))
        return -1;
    irq_offset = (uint64_t)tcs_base + 0x04u;
    if (irq_offset > UINT32_MAX) return -1;
    irq_off = (uint32_t)irq_offset;
    /* Slot 15 CMD_STATUS is the highest command offset, so this final check
     * proves that all command MSGID/ADDR/DATA/STATUS offsets are in range. */
    if (yudi_icc_rsc_reg_offset(tcs_base, tcs, YUDI_ICC_MAX_CMDS - 1,
                                YUDI_RSC_CMD_STATUS, &off))
        return -1;

    if (yudi_icc_rsc_reg_offset(tcs_base, tcs, YUDI_ICC_MAX_CMDS,
                                YUDI_RSC_CONTROL, &off)) return -1;
    s->control = io->read(io->ctx, off);
    if (yudi_icc_rsc_reg_offset(tcs_base, tcs, YUDI_ICC_MAX_CMDS,
                                YUDI_RSC_STATUS, &off)) return -1;
    s->status = io->read(io->ctx, off);
    if (yudi_icc_rsc_reg_offset(tcs_base, tcs, YUDI_ICC_MAX_CMDS,
                                YUDI_RSC_CMD_ENABLE, &off)) return -1;
    s->enabled = io->read(io->ctx, off);
    if (yudi_icc_rsc_reg_offset(tcs_base, tcs, YUDI_ICC_MAX_CMDS,
                                YUDI_RSC_WAIT_COMPLETE, &off)) return -1;
    s->wait_mask = io->read(io->ctx, off);
    /* Compatibility only: this is DRV IRQ_STATUS, not a per-TCS register. */
    s->irq_status = io->read(io->ctx, irq_off);
    for (unsigned i = 0; i < YUDI_ICC_MAX_CMDS; ++i) {
        uint32_t msgid_off, addr_off, data_off, status_off;

        if (yudi_icc_rsc_reg_offset(tcs_base, tcs, i,
                                    YUDI_RSC_CMD_MSGID, &msgid_off) ||
            yudi_icc_rsc_reg_offset(tcs_base, tcs, i,
                                    YUDI_RSC_CMD_ADDR, &addr_off) ||
            yudi_icc_rsc_reg_offset(tcs_base, tcs, i,
                                    YUDI_RSC_CMD_DATA, &data_off) ||
            yudi_icc_rsc_reg_offset(tcs_base, tcs, i,
                                    YUDI_RSC_CMD_STATUS, &status_off))
            return -1;
        s->cmd_msgid[i] = io->read(io->ctx, msgid_off);
        s->cmd_addr[i] = io->read(io->ctx, addr_off);
        s->cmd_data[i] = io->read(io->ctx, data_off);
        s->cmd_status[i] = io->read(io->ctx, status_off);
    }
    return 0;
}

int yudi_icc_read_tcs_snapshot_n(const YudiMmio *io, unsigned tcs,
                                 YudiIccTcsSnapshot *s)
{
    return yudi_icc_read_tcs_snapshot_at(io, YUDI_RSC_TCS_OFFSET, tcs, s);
}

int yudi_icc_read_tcs_snapshot(const YudiMmio *io, unsigned tcs,
                               YudiIccTcsSnapshot *s)
{
    if (tcs >= 3) return -1;
    return yudi_icc_read_tcs_snapshot_n(io, tcs, s);
}

int yudi_icc_tcs_cmd_equal(const YudiIccTcsSnapshot *a,
                           const YudiIccTcsSnapshot *b, unsigned cmd)
{
    if (!a || !b || cmd >= YUDI_ICC_MAX_CMDS) return -1;
    return a->cmd_msgid[cmd] == b->cmd_msgid[cmd] &&
           a->cmd_addr[cmd] == b->cmd_addr[cmd] &&
           a->cmd_data[cmd] == b->cmd_data[cmd] &&
           a->cmd_status[cmd] == b->cmd_status[cmd] &&
           ((a->enabled >> cmd) & 1u) == ((b->enabled >> cmd) & 1u);
}

int yudi_icc_send_batch(const YudiMmio *io, unsigned tcs,
                        const uint32_t addresses[], const uint32_t data[],
                        const uint8_t wait[], unsigned count, unsigned *polls)
{
    uint32_t wait_mask = 0, enable_mask = 0;
    unsigned i;
    if (polls) *polls = 0;
    if (!io || !io->read || !io->write || !io->udelay || !addresses ||
        !data || !wait || !count || count > YUDI_ICC_MAX_CMDS || tcs >= 3)
        return -1;
    if ((io->read(io->ctx, yudi_rsc_tcs_reg(tcs, YUDI_RSC_CONTROL)) &
         (YUDI_RSC_TCS_TRIGGER | YUDI_RSC_TCS_AMC_ENABLE)) ||
        io->read(io->ctx, yudi_rsc_tcs_reg(tcs, YUDI_RSC_CMD_ENABLE)))
        return -2;

    for (i = 0; i < count; ++i) {
        if (!addresses[i]) return -3;
        if (wait[i]) wait_mask |= 1u << i;
        enable_mask |= 1u << i;
        io->write(io->ctx, yudi_rsc_cmd_reg(tcs, i, YUDI_RSC_CMD_MSGID),
                  wait[i] ? ICC_CMD_MSGID_WRITE_WAIT : ICC_CMD_MSGID_WRITE);
        io->write(io->ctx, yudi_rsc_cmd_reg(tcs, i, YUDI_RSC_CMD_ADDR),
                  addresses[i]);
        io->write(io->ctx, yudi_rsc_cmd_reg(tcs, i, YUDI_RSC_CMD_DATA), data[i]);
    }
    io->write(io->ctx, yudi_rsc_tcs_reg(tcs, YUDI_RSC_WAIT_COMPLETE), wait_mask);
    io->write(io->ctx, yudi_rsc_tcs_reg(tcs, YUDI_RSC_CMD_ENABLE), enable_mask);
    io->write(io->ctx, yudi_rsc_tcs_reg(tcs, YUDI_RSC_CONTROL),
              YUDI_RSC_TCS_AMC_ENABLE);
    io->write(io->ctx, yudi_rsc_tcs_reg(tcs, YUDI_RSC_CONTROL),
              YUDI_RSC_TCS_AMC_ENABLE | YUDI_RSC_TCS_TRIGGER);

    for (i = 0; i < YUDI_ICC_POLL_COUNT; ++i) {
        unsigned complete = 0;
        for (unsigned j = 0; j < count; ++j) {
            uint32_t status = io->read(io->ctx,
                yudi_rsc_cmd_reg(tcs, j, YUDI_RSC_CMD_STATUS));
            if (status & ICC_CMD_STATUS_COMPLETE) ++complete;
        }
        uint32_t status = io->read(io->ctx,
            yudi_rsc_tcs_reg(tcs, YUDI_RSC_STATUS));
        if (polls) *polls = i + 1;
        if (complete == count && status) {
            io->write(io->ctx, yudi_rsc_tcs_reg(tcs, YUDI_RSC_CMD_ENABLE), 0);
            io->write(io->ctx, yudi_rsc_tcs_reg(tcs, YUDI_RSC_WAIT_COMPLETE), 0);
            io->write(io->ctx, YUDI_RSC_TCS_OFFSET + YUDI_RSC_IRQ_CLEAR,
                      1u << tcs);
            io->write(io->ctx, yudi_rsc_tcs_reg(tcs, YUDI_RSC_CONTROL), 0);
            return 0;
        }
        io->udelay(io->ctx, YUDI_ICC_POLL_US);
    }
    return -5;
}
