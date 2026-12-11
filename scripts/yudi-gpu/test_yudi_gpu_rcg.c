// Host tests for the pinned GPUCC RCG update primitive (no hardware access).
#include "yudi_gpu_rcg.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    uint32_t regs[0xa000 / 4];
    uint32_t offsets[32];
    uint32_t values[32];
    unsigned writes;
    unsigned reads;
    unsigned delays;
    int hold_update;
    int root_off_stuck;
    uint32_t keep_root_en;
} Fake;

static uint32_t rd(void *ctx, uint32_t off)
{
    Fake *f = (Fake *)ctx;
    assert(off % 4 == 0 && off < sizeof(f->regs));
    ++f->reads;
    return f->regs[off / 4];
}

static void wr(void *ctx, uint32_t off, uint32_t value)
{
    Fake *f = (Fake *)ctx;
    assert(off % 4 == 0 && off < sizeof(f->regs));
    assert(f->writes < 32);
    f->offsets[f->writes] = off;
    f->values[f->writes] = value;
    ++f->writes;
    f->regs[off / 4] = value;
    if (off == 0x9318 && (value & 1) && !f->hold_update)
        f->regs[off / 4] &= ~1u;
}

static void delay_fn(void *ctx, uint32_t us)
{
    Fake *f = (Fake *)ctx;
    assert(us == 1);
    ++f->delays;
}

static YudiMmio io(Fake *f)
{
    YudiMmio m;
    memset(&m, 0, sizeof(m));
    m.read = rd; m.write = wr; m.udelay = delay_fn; m.ctx = f;
    return m;
}

static YudiGpuRcg gmu(void)
{
    YudiGpuRcg r = {0x9318, 5};
    return r;
}

static void test_gmu_cfg_and_root_en_lifecycle(void)
{
    Fake f;
    memset(&f, 0, sizeof(f));
    f.regs[0x931c / 4] = 0x00080000u; /* outside the update mask */
    YudiMmio m = io(&f);

    assert(yudi_gpu_rcg_configure(&m, gmu(), 2, 6, 1) == 0);
    /* clk_rcg2_configure is CFG RMW + UPDATE; ROOT_EN belongs to caller. */
    assert(f.writes == 2);
    assert(f.offsets[0] == 0x931c && f.values[0] == 0x00180602u);
    assert(f.offsets[1] == 0x9318 && f.values[1] == 1);
    assert(f.delays == 0); /* UPDATE cleared on first read */

    f.writes = 0;
    assert(yudi_gpu_rcg_force_root(&m, gmu(), true) == 0);
    assert(f.writes == 1 && f.values[0] == 2);
    assert(yudi_gpu_rcg_force_root(&m, gmu(), false) == 0);
    assert(f.writes == 2 && f.values[1] == 0);
}

static void test_cmd_rmw_preserves_root_en_on_update(void)
{
    Fake f;
    memset(&f, 0, sizeof(f));
    f.regs[0x9318 / 4] = 2;
    YudiMmio m = io(&f);

    assert(yudi_gpu_rcg_configure(&m, gmu(), 3, 6, 1) == 0);
    assert(f.writes == 2); /* CFG and UPDATE only */
    assert(f.values[1] == 3);
    assert(f.regs[0x9318 / 4] == 2);
}

static void test_update_timeout_does_not_touch_root_en(void)
{
    Fake f;
    memset(&f, 0, sizeof(f));
    f.hold_update = 1;
    YudiMmio m = io(&f);

    assert(yudi_gpu_rcg_configure(&m, gmu(), 2, 6, 1) == -16);
    assert(f.delays == 500);
    /* Primitive does not clear caller-owned ROOT_EN on timeout. */
    assert(f.writes == 2);
    assert(f.offsets[1] == 0x9318 && f.values[1] == 1);
}

static void test_safe_enable_and_disable_sequence(void)
{
    Fake f;
    memset(&f, 0, sizeof(f));
    f.regs[0x931c / 4] = 0x00080000u; /* outside the update mask */
    YudiMmio m = io(&f);

    assert(yudi_gpu_rcg_safe_enable(&m, gmu(), 2, 6) == 0);
    assert(f.writes == 4); /* force, CFG, UPDATE, clear force */
    assert(f.offsets[0] == 0x9318 && f.values[0] == 2);
    assert(f.offsets[1] == 0x931c);
    assert(f.offsets[2] == 0x9318 && f.values[2] == 3);
    assert(f.offsets[3] == 0x9318 && f.values[3] == 0);
    /* Fake clears UPDATE after its first read; clearing ROOT_EN leaves CMD=0. */
    assert(f.regs[0x9318 / 4] == 0);

    f.writes = 0;
    assert(yudi_gpu_rcg_safe_disable(&m, gmu()) == 0);
    assert(f.writes == 4);
    assert(f.values[0] == 2);
    /* CXO src0/raw1/HW_CLK_CTRL plus preserved bit19 from the initial CFG. */
    assert(f.values[1] == 0x00180001u);
    assert((f.values[1] & YUDI_RCG_CFG_UPDATE_MASK) == 0x00100001u);
    assert(f.values[2] == 3); /* ROOT_EN preserved while UPDATE is set. */
    assert(f.values[3] == 0);
    assert(f.regs[0x931c / 4] == 0x00180001u);
}

static void test_safe_timeout_still_clears_force(void)
{
    Fake f;
    memset(&f, 0, sizeof(f));
    f.hold_update = 1;
    YudiMmio m = io(&f);

    assert(yudi_gpu_rcg_safe_enable(&m, gmu(), 2, 6) == -16);
    assert(f.writes == 4);
    assert(f.offsets[3] == 0x9318 && (f.values[3] & 2) == 0);
    assert(f.values[3] & 1); /* do not accidentally clear UPDATE bit */
}

static void test_root_on_poll_boundary(void)
{
    Fake f;
    memset(&f, 0, sizeof(f));
    YudiMmio m = io(&f);

    /* ROOT_OFF clear is sampled before the first delay. */
    f.regs[0x9318 / 4] = YUDI_RCG_CMD_ROOT_EN;
    assert(yudi_gpu_rcg_wait_root_on(&m, gmu()) == 0);
    assert(f.delays == 0);

    f.delays = 0;
    f.regs[0x9318 / 4] = YUDI_RCG_CMD_ROOT_OFF | YUDI_RCG_CMD_ROOT_EN;
    f.root_off_stuck = 1;
    assert(yudi_gpu_rcg_wait_root_on(&m, gmu()) == -16);
    assert(f.delays == YUDI_RCG_UPDATE_POLLS);

    f.root_off_stuck = 0;
    f.delays = 0;
    f.regs[0x9318 / 4] = YUDI_RCG_CMD_ROOT_EN;
    assert(yudi_gpu_rcg_wait_root_on(&m, gmu()) == 0);
    assert(f.delays == 0);
    assert(yudi_gpu_rcg_wait_root_on(NULL, gmu()) == -1);
}

static void test_invalid_arguments(void)
{
    Fake f;
    memset(&f, 0, sizeof(f));
    YudiMmio m = io(&f);
    YudiGpuRcg r = gmu();

    assert(yudi_gpu_rcg_configure(NULL, r, 2, 6, 1) == -1);
    assert(yudi_gpu_rcg_configure(&m, r, 32, 6, 1) == -22);
    assert(yudi_gpu_rcg_configure(&m, r, 2, 8, 1) == -22);
    assert(yudi_gpu_rcg_configure(&m, r, 2, 6, 2) == -22);
    assert(yudi_gpu_rcg_safe_enable(&m, r, 32, 6) == -22);
    assert(yudi_gpu_rcg_safe_enable(&m, r, 2, 8) == -22);
    assert(yudi_gpu_rcg_safe_disable(NULL, r) == -1);
    r.cmd = 0;
    assert(yudi_gpu_rcg_configure(&m, r, 2, 6, 1) == -22);
    m.udelay = NULL;
    assert(yudi_gpu_rcg_configure(&m, gmu(), 2, 6, 1) == -1);
    assert(f.writes == 0);
}

int main(void)
{
    test_gmu_cfg_and_root_en_lifecycle();
    test_cmd_rmw_preserves_root_en_on_update();
    test_update_timeout_does_not_touch_root_en();
    test_safe_enable_and_disable_sequence();
    test_safe_timeout_still_clears_force();
    test_root_on_poll_boundary();
    test_invalid_arguments();
    puts("PASS: GPUCC RCG CFG/UPDATE/ROOT_EN primitive and negative cases");
    return 0;
}
