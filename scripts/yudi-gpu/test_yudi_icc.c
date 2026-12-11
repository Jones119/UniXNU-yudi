// Host tests for waipio GPU ICC contribution encoding and batch AMC transport.
#include "yudi_icc.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void put16(uint8_t *p, unsigned v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

typedef struct {
    uint32_t regs[0x10000 / 4];
    uint32_t writes[256], values[256];
    unsigned write_count, polls, delays;
    unsigned complete_after, status_after;
    int fail_read, fail_write;
} Fake;

static uint32_t rd(void *ctx, uint32_t off)
{
    Fake *f = ctx;
    assert(!(off & 3) && off < sizeof(f->regs));
    if (f->fail_read == (int)off) return 0xffffffffu;
    if (off >= YUDI_RSC_TCS_OFFSET && f->complete_after &&
        f->delays >= f->complete_after) {
        unsigned tcs = (off - YUDI_RSC_TCS_OFFSET) / YUDI_RSC_TCS_STRIDE;
        uint32_t kind = (off - YUDI_RSC_TCS_OFFSET) % YUDI_RSC_TCS_STRIDE;
        if (kind >= 0x3c && kind < 0x3c + 16 * 20 &&
            (kind - 0x3c) % 20 == 0) {
            f->regs[off / 4] = YUDI_RSC_CMD_STATUS_COMPLETE;
        }
        if (kind == YUDI_RSC_STATUS && !f->status_after)
            f->regs[off / 4] = 1;
        (void)tcs;
    }
    if (off >= YUDI_RSC_TCS_OFFSET && f->status_after &&
        f->polls >= f->status_after &&
        (off - YUDI_RSC_TCS_OFFSET) % YUDI_RSC_TCS_STRIDE == YUDI_RSC_STATUS)
        f->regs[off / 4] = 1;
    return f->regs[off / 4];
}

static void wr(void *ctx, uint32_t off, uint32_t value)
{
    Fake *f = ctx;
    assert(!(off & 3) && off < sizeof(f->regs));
    assert(f->write_count < 256);
    if (f->fail_write == (int)off) return;
    f->writes[f->write_count] = off;
    f->values[f->write_count++] = value;
    f->regs[off / 4] = value;
}

static void udelay(void *ctx, uint32_t us)
{
    Fake *f = ctx;
    assert(us == YUDI_ICC_POLL_US);
    ++f->delays;
    ++f->polls;
}

static YudiMmio mmio(Fake *f)
{
    YudiMmio io = {rd, wr, udelay, f};
    return io;
}

static void test_path_and_real_aux(void)
{
    static const uint8_t sh0_aux[] = {0x40,0x16,0x40,0x00,0x40,0x00,0x01,0x00};
    static const uint8_t mc0_aux[] = {0x00,0xd4,0x30,0x00,0x10,0x00,0x00,0x00};
    static const uint8_t acv_aux[] = {0x01,0x00,0x00,0x00,0x00,0x00,0x0b,0x00};
    YudiCmdDbEntry entries[3];
    YudiIccPath p;
    memset(entries, 0, sizeof(entries));
    struct { const char *name; const uint8_t *aux; uint32_t addr; } e[] = {
        {"SH0", sh0_aux, 0x50004}, {"MC0", mc0_aux, 0x50000},
        {"ACV", acv_aux, 0x50058},
    };
    for (unsigned i = 0; i < 3; ++i) {
        memcpy(entries[i].name, e[i].name, 4);
        entries[i].aux = e[i].aux;
        entries[i].aux_bytes = 8;
        entries[i].address = e[i].addr;
    }
    assert(yudi_icc_path_init(&p, 0, 781250) == 0);
    assert(p.src_phandle == 0x49 && p.src_endpoint == 21);
    assert(p.dst_phandle == 0x46 && p.dst_endpoint == 512);
    assert(p.avg_kbps == 0 && p.peak_kbps == 781250);
    assert(yudi_icc_calculate_contributions(&p) == -1);
    assert(p.bcms[YUDI_ICC_BCM_SH0].valid == 0);
    for (unsigned i = 0; i < 3; ++i)
        assert(yudi_icc_bind_entry(&p, i, &entries[i]) == 0);
    for (unsigned i = 0; i < 3; ++i)
        assert(p.bcms[i].valid == 1);
    assert(yudi_icc_calculate_contributions(&p) == 0);
    assert(p.bcms[YUDI_ICC_BCM_SH0].vote_y == 744);
    assert(p.bcms[YUDI_ICC_BCM_MC0].vote_y == 976);
    assert(p.bcms[YUDI_ICC_BCM_ACV].vote_y == 8);
    assert(p.bcms[YUDI_ICC_BCM_SH0].vote_x == 0);
    assert(p.bcms[YUDI_ICC_BCM_MC0].vote_x == 0);
    assert(p.bcms[YUDI_ICC_BCM_ACV].vote_x == 0);

    assert(yudi_icc_bcm_data(0, 744, 1, 1) ==
           (YUDI_ICC_BCM_COMMIT | YUDI_ICC_BCM_VALID | (744u << 0)));
    assert(yudi_icc_bcm_data(0, 976, 0, 1) ==
           (YUDI_ICC_BCM_VALID | 976u));
    assert(yudi_icc_bcm_data(0, 8, 1, 1) ==
           (YUDI_ICC_BCM_COMMIT | YUDI_ICC_BCM_VALID | 8u));
    assert(yudi_icc_bcm_data(0, 0, 1, 1) == YUDI_ICC_BCM_COMMIT);
    assert(yudi_icc_bcm_data(0, 0, 0, 1) == 0);
    assert((yudi_icc_bcm_data(0x4001, 0, 0, 1) >> 14 &
            YUDI_ICC_BCM_VOTE_MASK) == YUDI_ICC_BCM_VOTE_MASK);
    assert(yudi_icc_bcm_data(0x4001, 0, 0, 1) & YUDI_ICC_BCM_VALID);
}

static void test_lookup_to_vote_with_synthetic_db(void)
{
    uint8_t db[1024];
    memset(db, 0, sizeof(db));
    put32(db + 0, 0x00010000);
    db[4] = 0xdb; db[5] = 0x30; db[6] = 0x03; db[7] = 0x0c;
    put16(db + 8 + 0, YUDI_CMD_DB_BCM);
    put16(db + 8 + 2, 192 - 144);
    put16(db + 8 + 4, 480 - 144);
    put16(db + 8 + 6, 3);
    static const char *names[3] = {"SH0", "MC0", "ACV"};
    static const uint32_t addrs[3] = {0x50004, 0x50000, 0x50058};
    static const uint8_t aux[3][8] = {
        {0x40,0x16,0x40,0x00,0x40,0x00,0x01,0x00},
        {0x00,0xd4,0x30,0x00,0x10,0x00,0x00,0x00},
        {0x01,0x00,0x00,0x00,0x00,0x00,0x0b,0x00},
    };
    for (unsigned i = 0; i < 3; ++i) {
        uint8_t *entry = db + 192 + i * 24;
        memcpy(entry, names[i], 4);
        put32(entry + 16, addrs[i]);
        put16(entry + 20, 8);
        put16(entry + 22, i * 8);
        memcpy(db + 480 + i * 8, aux[i], 8);
    }
    YudiCmdDb parser;
    YudiIccPath p;
    YudiIccBindResult result;
    assert(yudi_cmd_db_init(&parser, db, sizeof(db)) == 0);
    assert(yudi_icc_path_init(&p, 0, 781250) == 0);
    for (unsigned i = 0; i < 3; ++i) {
        memset(&result, 0xa5, sizeof(result));
        assert(yudi_icc_bind_one(&p, &parser, i, &result) == 0);
        assert(result.lookup_rc == 0 && result.name_match == 1);
        assert(result.address_match == 1 && result.aux_ok == 1);
        assert(strcmp(result.entry.name, names[i]) == 0);
    }
    assert(yudi_icc_calculate_contributions(&p) == 0);
    assert(p.bcms[0].vote_y == 744 && p.bcms[1].vote_y == 976);
    assert(p.bcms[2].vote_y == 8);
}

static void test_bind_failure_reasons_are_independent(void)
{
    static const uint8_t aux[8] = {0x40,0x16,0x40,0x00,0x40,0x00,0x01,0x00};
    YudiCmdDbEntry e;
    YudiIccPath p;
    memset(&e, 0, sizeof(e));
    memcpy(e.name, "SH0", 4);
    e.aux = aux; e.aux_bytes = 8; e.address = 0x50004; e.slave = 5;
    YudiIccBindResult br;
    assert(yudi_icc_path_init(&p, 0, 781250) == 0);
    assert(yudi_icc_bind_one(&p, NULL, 0, &br) == YUDI_ICC_BIND_LOOKUP);
    assert(br.lookup_rc == -2 && br.bind_rc == YUDI_ICC_BIND_LOOKUP);
    assert(yudi_icc_bind_entry(&p, 0, &e) == YUDI_ICC_BIND_OK);

    e.address = 0x50000;
    assert(yudi_icc_bind_entry(&p, 0, &e) == YUDI_ICC_BIND_ADDRESS);
    assert(p.bcms[0].valid == 0);
    e.address = 0x50004;
    e.aux_bytes = 4;
    assert(yudi_icc_bind_entry(&p, 0, &e) == YUDI_ICC_BIND_AUX);
    e.aux_bytes = 8;
    e.name[0] = 'X';
    assert(yudi_icc_bind_entry(&p, 0, &e) == YUDI_ICC_BIND_NAME);
    memcpy(e.name, "SH0", 4);
    uint8_t zero_unit[8] = {0};
    e.aux = zero_unit;
    assert(yudi_icc_bind_entry(&p, 0, &e) == YUDI_ICC_BIND_UNIT);
    assert(p.bcms[0].unit == 0 && p.bcms[0].valid == 0);

    /* A previous successful binding must not survive a failed rebind. */
    e.aux = aux;
    assert(yudi_icc_bind_entry(&p, 0, &e) == YUDI_ICC_BIND_OK);
    assert(p.bcms[0].valid == 1);
    e.aux_bytes = 0;
    assert(yudi_icc_bind_entry(&p, 0, &e) == YUDI_ICC_BIND_AUX);
    assert(p.bcms[0].valid == 0);
}

static void test_batch_success_and_rejects(void)
{
    Fake f;
    memset(&f, 0, sizeof(f));
    YudiMmio io = mmio(&f);
    uint32_t addr[3] = {0x50004, 0x50000, 0x50058};
    uint32_t data[3] = {0x600002e8, 0x200003d0, 0x60000008};
    uint8_t wait[3] = {0, 0, 1};
    unsigned polls = 99;
    f.complete_after = 1;
    assert(yudi_icc_send_batch(&io, 0, addr, data, wait, 3, &polls) == 0);
    assert(f.write_count > 0 && polls == 2 && f.delays == 1);
    unsigned enables = 0, waits = 0, triggers = 0, irq_clears = 0;
    int control_final_nontrigger = 0;
    for (unsigned i = 0; i < f.write_count; ++i) {
        uint32_t off = f.writes[i], v = f.values[i];
        if (off == yudi_rsc_tcs_reg(0, YUDI_RSC_CMD_ENABLE)) {
            assert(v == 7 || v == 0); ++enables;
        }
        if (off == yudi_rsc_tcs_reg(0, YUDI_RSC_WAIT_COMPLETE)) {
            assert(v == 4 || v == 0); ++waits;
        }
        if (off == yudi_rsc_tcs_reg(0, YUDI_RSC_CONTROL)) {
            if (v & YUDI_RSC_TCS_TRIGGER) ++triggers;
            control_final_nontrigger = !(v & YUDI_RSC_TCS_TRIGGER);
        }
        if (off == YUDI_RSC_TCS_OFFSET + YUDI_RSC_IRQ_CLEAR && v == 1)
            ++irq_clears;
    }
    assert(enables >= 2 && waits >= 2 && triggers == 1);
    assert(control_final_nontrigger && irq_clears == 1);
    assert(f.regs[yudi_rsc_tcs_reg(0, YUDI_RSC_CMD_ENABLE) / 4] == 0);
    assert(f.regs[yudi_rsc_tcs_reg(0, YUDI_RSC_WAIT_COMPLETE) / 4] == 0);

    f.write_count = 0;
    f.regs[yudi_rsc_tcs_reg(1, YUDI_RSC_CONTROL) / 4] = YUDI_RSC_TCS_TRIGGER;
    assert(yudi_icc_send_batch(&io, 1, addr, data, wait, 3, &polls) == -2);
    assert(f.write_count == 0);
    assert(yudi_icc_send_batch(&io, 3, addr, data, wait, 3, &polls) == -1);
    assert(yudi_icc_send_batch(&io, 0, addr, data, wait, 17, &polls) == -1);
    assert(yudi_icc_send_batch(NULL, 0, addr, data, wait, 3, &polls) == -1);
}

static void test_batch_complete_requires_tcs_idle(void)
{
    Fake f;
    memset(&f, 0, sizeof(f));
    YudiMmio io = mmio(&f);
    uint32_t addr = 0x50000, data = 0x200003d0;
    uint8_t wait = 1;
    unsigned polls = 0;
    f.complete_after = 1;
    f.status_after = YUDI_ICC_POLL_COUNT + 1;
    assert(yudi_icc_send_batch(&io, 0, &addr, &data, &wait, 1, &polls) == -5);
    assert(polls == YUDI_ICC_POLL_COUNT);
    assert(f.regs[yudi_rsc_tcs_reg(0, YUDI_RSC_CMD_ENABLE) / 4] == 1);
    assert(f.regs[yudi_rsc_tcs_reg(0, YUDI_RSC_WAIT_COMPLETE) / 4] == 1);
}

static void test_batch_timeout_leaves_registers(void)
{
    Fake f;
    memset(&f, 0, sizeof(f));
    YudiMmio io = mmio(&f);
    uint32_t addr = 0x50000, data = 0x200003d0;
    uint8_t wait = 1;
    unsigned polls = 0;
    assert(yudi_icc_send_batch(&io, 0, &addr, &data, &wait, 1, &polls) == -5);
    assert(polls == YUDI_ICC_POLL_COUNT);
    assert(f.regs[yudi_rsc_tcs_reg(0, YUDI_RSC_CMD_ENABLE) / 4] == 1);
    assert(f.regs[yudi_rsc_tcs_reg(0, YUDI_RSC_WAIT_COMPLETE) / 4] == 1);
    assert(f.regs[yudi_rsc_tcs_reg(0, YUDI_RSC_CONTROL) / 4] &
           YUDI_RSC_TCS_TRIGGER);
}

int main(void)
{
    test_path_and_real_aux();
    test_lookup_to_vote_with_synthetic_db();
    test_bind_failure_reasons_are_independent();
    test_batch_success_and_rejects();
    test_batch_complete_requires_tcs_idle();
    test_batch_timeout_leaves_registers();
    puts("PASS: yudi ICC path votes, BCM encoding and batch AMC completion gates");
    return 0;
}
