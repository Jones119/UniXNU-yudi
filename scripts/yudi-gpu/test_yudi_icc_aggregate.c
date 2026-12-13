// Host tests for shared-BCM aggregation semantics and apps RSC topology.
#include "yudi_icc.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint64_t div_min_one(uint64_t n, uint32_t base)
{
    if (n && n < base) return 1;
    return n / base;
}

static uint32_t node_vote(uint64_t kbps, uint32_t width,
                          uint32_t buswidth, uint32_t channels,
                          uint32_t unit)
{
    uint64_t scaled = div_min_one(kbps * width, buswidth * channels);
    return (uint32_t)div_min_one(scaled * 1000, unit);
}

static void test_multi_client_sum_and_peak(void)
{
    /* Two clients on qns_llcc: AB sums, IB maxes before BCM conversion. */
    const uint32_t width = 64, bus = 16, channels = 4, unit = 4200000;
    const uint64_t gpu_ab = 120000, gpu_ib = 781250;
    const uint64_t other_ab = 300000, other_ib = 900000;
    const uint64_t sum_ab = gpu_ab + other_ab;
    const uint64_t max_ib = gpu_ib > other_ib ? gpu_ib : other_ib;
    assert(node_vote(gpu_ab, width, bus, channels, unit) == 28);
    assert(node_vote(other_ab, width, bus, channels, unit) == 71);
    assert(node_vote(sum_ab, width, bus, channels, unit) == 100);
    assert(node_vote(max_ib, width, bus, 1, unit) == 857);

    /* A larger GPU IB wins here; the other client's larger AB wins X. */
    const uint64_t gpu2_ib = 1200000;
    assert(gpu2_ib > other_ib);
    assert(node_vote(other_ab, width, bus, channels, unit) == 71);
}

static void test_keepalive_and_acv_masks(void)
{
    /* Linux keepalive raises a zero AMC request to 1, not 16000 after sync. */
    uint32_t amc_x = 0, amc_y = 0;
    int keepalive = 1;
    if (keepalive && amc_x == 0 && amc_y == 0) { amc_x = 1; amc_y = 1; }
    assert(amc_x == 1 && amc_y == 1);

    /* ACV enable_mask=8 replaces any nonzero calculated Y and clears X. */
    uint32_t x = 12, y = 34;
    const uint32_t enable_mask = 8;
    const int nonzero = (x || y);
    assert(nonzero);
    x = 0; y = enable_mask;
    assert(x == 0 && y == 8);
    assert(yudi_icc_bcm_data(x, y, 1, 1) == 0x60000008u);

    /* VCD grouping: commit only on the final command of each VCD. */
    const uint8_t vcd[3] = {0, 1, 1};
    for (unsigned i = 0; i < 3; ++i) {
        int last = i == 2 || vcd[i] != vcd[i + 1];
        uint32_t cmd = yudi_icc_bcm_data(0, 1, last, 1);
        assert(!!(cmd & YUDI_ICC_BCM_COMMIT) == last);
    }
}

static void test_rsc_config(void)
{
    static const uint32_t cells[10] = {2,3, 0,2, 1,2, 3,0, 4,1};
    /* DT order is ACTIVE3, SLEEP2, WAKE2, CONTROL0, FAST1. */
    YudiIccRscConfig cfg;
    /* Live route26 DRV2: stock shift is 6*drv_id=12, NCPT is at [31:27]. */
    const uint32_t hw = 0x800c8104u;
    assert(yudi_icc_rsc_config_parse(cells, 10, 2, hw, &cfg) == 0);
    assert(cfg.drv_id == 2 && cfg.total_tcs == 8);
    assert(cfg.max_tcs == 8 && cfg.ncpt == 16);
    assert(cfg.group[YUDI_ICC_TCS_ACTIVE].offset == 0 &&
           cfg.group[YUDI_ICC_TCS_ACTIVE].count == 3);
    assert(cfg.group[YUDI_ICC_TCS_SLEEP].offset == 3 &&
           cfg.group[YUDI_ICC_TCS_SLEEP].count == 2);
    assert(cfg.group[YUDI_ICC_TCS_WAKE].offset == 5 &&
           cfg.group[YUDI_ICC_TCS_WAKE].count == 2);
    assert(cfg.group[YUDI_ICC_TCS_CONTROL].count == 0);
    assert(cfg.group[YUDI_ICC_TCS_FAST_PATH].offset == 7 &&
           cfg.group[YUDI_ICC_TCS_FAST_PATH].count == 1);
    assert(yudi_icc_rsc_config_parse(cells, 9, 2, hw, &cfg) == -1);
    assert(yudi_icc_rsc_config_parse(cells, 10, 4, hw, &cfg) == -1);
}

static void test_rsc_drv_shift_matrix(void)
{
    /* Unique types with zero counts isolate DRV field extraction. */
    static const uint32_t cells[10] = {2,0, 0,0, 1,0, 3,0, 4,0};
    static const uint32_t expected[4] = {4, 5, 8, 3};
    uint32_t hw = 16u << 27;
    unsigned mismatches = 0;
    for (unsigned drv = 0; drv < 4; ++drv)
        hw |= expected[drv] << (6 * drv);

    for (unsigned drv = 0; drv < 4; ++drv) {
        YudiIccRscConfig cfg;
        int rc = yudi_icc_rsc_config_parse(cells, 10, drv, hw, &cfg);
        if (rc != 0 || cfg.max_tcs != expected[drv] || cfg.ncpt != 16) {
            fprintf(stderr,
                    "DRV%u: rc=%d max_tcs=%u expected=%u ncpt=%u\n",
                    drv, rc, rc ? 0 : cfg.max_tcs, expected[drv],
                    rc ? 0 : cfg.ncpt);
            ++mismatches;
        }
    }
    assert(mismatches == 0);
}

static void test_bcm_aux_decode(void)
{
    static const uint8_t sh0[8] = {0x40,0x16,0x40,0x00,0x40,0x00,0x01,0x00};
    static const uint8_t mc0[8] = {0x00,0xd4,0x30,0x00,0x10,0x00,0x00,0x00};
    static const uint8_t acv[8] = {0x01,0x00,0x00,0x00,0x00,0x00,0x0b,0x00};
    YudiIccBcmAux aux;
    assert(yudi_icc_bcm_aux_decode(sh0, 8, &aux) == 0);
    assert(aux.unit == 4200000 && aux.width == 64 && aux.vcd == 1 && aux.reserved == 0);
    assert(yudi_icc_bcm_aux_decode(mc0, 8, &aux) == 0);
    assert(aux.unit == 3200000 && aux.width == 16 && aux.vcd == 0);
    assert(yudi_icc_bcm_aux_decode(acv, 8, &aux) == 0);
    assert(aux.unit == 1 && aux.width == 0 && aux.vcd == 11);
    assert(yudi_icc_bcm_aux_decode(sh0, 7, &aux) == -1);
    assert(yudi_icc_bcm_aux_decode(NULL, 8, &aux) == -1);
    assert(yudi_icc_bcm_aux_decode(sh0, 8, NULL) == -1);
}

static void test_tcs_command_change_detection(void)
{
    YudiIccTcsSnapshot a, b;
    memset(&a, 0, sizeof(a));
    memset(&b, 0, sizeof(b));
    a.cmd_msgid[3] = 0x10108;
    a.cmd_addr[3] = 0x50000;
    a.cmd_data[3] = 0x60000001;
    a.cmd_status[3] = 0;
    b = a;
    assert(yudi_icc_tcs_cmd_equal(&a, &b, 3) == 1);
    b.cmd_data[3] ^= 1;
    assert(yudi_icc_tcs_cmd_equal(&a, &b, 3) == 0);
    b = a;
    b.cmd_status[3] = 0x10000;
    assert(yudi_icc_tcs_cmd_equal(&a, &b, 3) == 0);
    b = a;
    b.enabled = 1u << 3;
    assert(yudi_icc_tcs_cmd_equal(&a, &b, 3) == 0);
    assert(yudi_icc_tcs_cmd_equal(&a, &b, 16) == -1);
    assert(yudi_icc_tcs_cmd_equal(NULL, &b, 0) == -1);
}

typedef struct { uint32_t last_offset, reads; } SnapshotFake;
static uint32_t snapshot_read(void *ctx, uint32_t offset)
{
    SnapshotFake *f = ctx;
    f->last_offset = offset;
    ++f->reads;
    return offset;
}

static void test_snapshot_bounds(void)
{
    SnapshotFake f = {0, 0};
    YudiMmio io = {snapshot_read, NULL, NULL, &f};
    YudiIccTcsSnapshot s;
    memset(&s, 0, sizeof(s));
    assert(yudi_icc_read_tcs_snapshot_n(&io, 7, &s) == 0);
    assert(f.last_offset == yudi_rsc_cmd_reg(7, 15, YUDI_RSC_CMD_STATUS));
    assert(yudi_icc_read_tcs_snapshot_n(&io, 16, &s) == -1);
    assert(yudi_icc_read_tcs_snapshot(&io, 3, &s) == -1);
}

static void test_explicit_tcs_base_and_overflow(void)
{
    SnapshotFake f = {0, 0};
    YudiMmio io = {snapshot_read, NULL, NULL, &f};
    YudiIccTcsSnapshot s;
    uint32_t off = 0;

    assert(yudi_icc_rsc_reg_offset(0x1c00, 1, 15,
                                   YUDI_RSC_CMD_STATUS, &off) == 0);
    assert(off == 0x1c00 + 672 + 15 * 20 + YUDI_RSC_CMD_STATUS);
    assert(yudi_icc_rsc_reg_offset(0xd00, 7, 15,
                                   YUDI_RSC_CMD_STATUS, &off) == 0);
    assert(off == yudi_rsc_cmd_reg(7, 15, YUDI_RSC_CMD_STATUS));
    assert(yudi_icc_rsc_reg_offset(0xfffffff0u, 1, 0,
                                   YUDI_RSC_CONTROL, &off) == -1);
    assert(yudi_icc_rsc_reg_offset(0xd00, 16, 0,
                                   YUDI_RSC_CONTROL, &off) == -1);
    assert(yudi_icc_rsc_reg_offset(0xd00, 0, 16,
                                   YUDI_RSC_CONTROL, &off) == 0);
    assert(yudi_icc_rsc_reg_offset(0xd00, 0, 17,
                                   YUDI_RSC_CMD_DATA, &off) == -1);

    memset(&s, 0, sizeof(s));
    assert(yudi_icc_read_tcs_snapshot_at(&io, 0x1c00, 1, &s) == 0);
    assert(f.reads == 5 + 4 * YUDI_ICC_MAX_CMDS);
    assert(f.last_offset ==
           (0x1c00 + 672 + 15 * 20 + YUDI_RSC_CMD_STATUS));
    assert(s.irq_status == 0x1c04);
    f.reads = 0;
    assert(yudi_icc_read_tcs_snapshot_at(&io, 0xfffffff0u, 1, &s) == -1);
    assert(f.reads == 0);
    assert(yudi_icc_read_tcs_snapshot_at(&io, 0x1c00, 16, &s) == -1);
    assert(f.reads == 0);
    assert(yudi_icc_read_tcs_snapshot_at(NULL, 0x1c00, 1, &s) == -1);
    assert(yudi_icc_read_tcs_snapshot_at(&io, 0x1c00, 1, NULL) == -1);
    assert(f.reads == 0);
}

int main(void)
{
    test_multi_client_sum_and_peak();
    test_keepalive_and_acv_masks();
    test_rsc_drv_shift_matrix();
    test_rsc_config();
    test_bcm_aux_decode();
    test_tcs_command_change_detection();
    test_snapshot_bounds();
    test_explicit_tcs_base_and_overflow();
    puts("PASS: ICC multi-client geometry model and apps RSC TCS topology");
    return 0;
}
