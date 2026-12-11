// Host tests for the bounded yudi A1 GPLL0_DIV/GMU/HUB/AHB transaction.
#include "yudi_gpu_a1.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GPUCC_WORDS (0xa000u / 4)
#define GCC_WORDS (0x82000u / 4)
#define MAX_WRITES 256

typedef struct {
    uint32_t *regs;
    size_t words;
    uint32_t offsets[MAX_WRITES];
    uint32_t values[MAX_WRITES];
    unsigned writes;
    unsigned delays;
    int hold_update;
    uint32_t hold_update_addr;
    unsigned stuck_update_reads;
    int root_off_stuck;
    int root_off_after_gmu_target;
    int ahb_sticks;
} Fake;

static uint32_t rd(void *ctx, uint32_t off)
{
    Fake *f = (Fake *)ctx;
    assert(off % 4 == 0 && off / 4 < f->words);
    if ((off == 0x9318 || off == 0x93ec) &&
        (f->regs[off / 4] & YUDI_RCG_CMD_UPDATE)) {
        if (f->hold_update &&
            (f->hold_update_addr == 0 || f->hold_update_addr == off)) {
            /* UPDATE remains stuck, including rollback. */
        } else if (f->stuck_update_reads &&
            (f->hold_update_addr == 0 || f->hold_update_addr == off)) {
            --f->stuck_update_reads;
        } else {
            f->regs[off / 4] &= ~1u;
        }
    }
    return f->regs[off / 4];
}

static void wr(void *ctx, uint32_t off, uint32_t value)
{
    Fake *f = (Fake *)ctx;
    assert(off % 4 == 0 && off / 4 < f->words);
    assert(f->writes < MAX_WRITES);
    f->offsets[f->writes] = off;
    f->values[f->writes] = value;
    ++f->writes;
    f->regs[off / 4] = value;
    if ((off == 0x9318 || off == 0x93ec) && (value & 2)) {
        if (f->root_off_stuck)
            f->regs[off / 4] |= YUDI_RCG_CMD_ROOT_OFF;
        else
            f->regs[off / 4] &= ~YUDI_RCG_CMD_ROOT_OFF;
    }
    if (off == 0x931c && value == YUDI_A1_GMU_CFG &&
        f->root_off_after_gmu_target)
        f->root_off_stuck = 1;
    if (off == YUDI_A1_GPUCC_AHB && (value & 1) && !f->ahb_sticks)
        f->regs[off / 4] &= ~1u;
}

static void delay_fn(void *ctx, uint32_t us)
{
    Fake *f = (Fake *)ctx;
    assert(us == 1 || us == 10);
    ++f->delays;
}

static YudiMmio io(Fake *f)
{
    YudiMmio m;
    memset(&m, 0, sizeof(m));
    m.read = rd; m.write = wr; m.udelay = delay_fn; m.ctx = f;
    return m;
}

static Fake *fake(size_t words)
{
    Fake *f = calloc(1, sizeof(*f));
    assert(f);
    f->regs = calloc(words, sizeof(uint32_t));
    assert(f->regs);
    f->words = words;
    f->ahb_sticks = 1;
    return f;
}

static void free_fake(Fake *f)
{
    free(f->regs);
    free(f);
}

typedef struct {
    unsigned phases[16];
    unsigned count;
} Observer;

static void observe(void *ctx, unsigned phase)
{
    Observer *o = (Observer *)ctx;
    assert(o->count < 16);
    o->phases[o->count++] = phase;
}

static void set_stage3b_prerequisites(Fake *gcc)
{
    gcc->regs[0x00000 / 4] = 0xe0000005u;
    gcc->regs[0x00004 / 4] = 0;
    gcc->regs[0x00010 / 4] = 0x4444001fu;
    gcc->regs[0x00014 / 4] = 0x00004000u;
    gcc->regs[0x00018 / 4] = 0x02000403u;
    gcc->regs[0x62018 / 4] = 0x00000001u;
    gcc->regs[0x62000 / 4] = 0x00e0257fu;
    gcc->regs[0x81154 / 4] = 0x00300001u;
    gcc->regs[0x81010 / 4] = 1;
    gcc->regs[0x81018 / 4] = 1;
    gcc->regs[0x81004 / 4] = 1;
}

typedef struct {
    Fake *cc;
    Fake *gcc;
    YudiMmio cc_io;
    YudiMmio gcc_io;
    Observer observer;
    YudiGpuA1Result result;
} Harness;

static void setup(Harness *h)
{
    memset(h, 0, sizeof(*h));
    h->cc = fake(GPUCC_WORDS);
    h->gcc = fake(GCC_WORDS);
    h->cc_io = io(h->cc);
    h->gcc_io = io(h->gcc);
    set_stage3b_prerequisites(h->gcc);
    h->cc->regs[0x913c / 4] = 0x2221;
    h->cc->regs[0x9144 / 4] = 1;
    h->cc->regs[0x9148 / 4] = 1;
    h->cc->regs[0x93e8 / 4] = 1;
}

static void teardown(Harness *h)
{
    free_fake(h->cc);
    free_fake(h->gcc);
}

static unsigned writes_at(Fake *f, uint32_t off)
{
    unsigned i, n = 0;
    for (i = 0; i < f->writes; ++i)
        if (f->offsets[i] == off)
            ++n;
    return n;
}

static void test_observed_state_transaction_and_rollback(void)
{
    Harness h;
    setup(&h);
    h.cc->regs[0x913c / 4] = 0x2221;
    h.cc->regs[0x9144 / 4] = 1;
    h.cc->regs[0x9148 / 4] = 1;
    h.cc->regs[0x93e8 / 4] = 1;

    int run_rc = yudi_gpu_a1_run(&h.cc_io, &h.gcc_io, observe, &h.observer,
                                 &h.result);
    if (run_rc != 0)
        fprintf(stderr, "a1 rc=%d phase=%d rollback=%d gcc=%u ahb=%u/%u "
                "gmu=%u hub=%u ahb_read=%08x\n", run_rc, h.result.phase,
                h.result.rollback_rc, h.result.gcc_created,
                h.result.ahb_created, h.result.ahb_held,
                h.result.gmu_programmed, h.result.hub_programmed,
                h.result.ahb_readback);
    assert(run_rc == 0);
    assert(h.result.gcc_created == 1);
    assert(h.result.ahb_created == 1);
    assert(h.result.gmu_attempted == 1);
    assert(h.result.hub_attempted == 1);
    assert(h.result.gmu_programmed == 0); /* cleared after successful rollback */
    assert(h.result.hub_programmed == 0);
    assert(h.result.ahb_held == 1);
    assert(h.result.rollback_rc == 0);

    /* GPLL0 itself is never programmed. */
    assert(writes_at(h.gcc, 0x00000) == 0);
    assert(writes_at(h.gcc, 0x00004) == 0);
    assert(writes_at(h.gcc, 0x00010) == 0);
    assert(writes_at(h.gcc, 0x00014) == 0);
    assert(writes_at(h.gcc, 0x00018) == 0);
    assert(writes_at(h.gcc, 0x62018) == 0);
    assert(writes_at(h.gcc, 0x81154) == 0);
    /* Only the missing GCC div request is written once and retained. */
    assert(writes_at(h.gcc, 0x62000) == 1);
    assert((h.gcc->regs[0x62000 / 4] & (1u << 16)) != 0);
    assert((h.gcc->regs[0x62000 / 4] & (1u << 15)) == 0);

    /* GMU/HUB use the exact GPLL0_DIV rows, then UPDATE the original zero
     * CFG during rollback (target + restore). */
    assert(writes_at(h.cc, 0x931c) == 2);
    assert(writes_at(h.cc, 0x93f0) == 2);
    assert(h.cc->regs[0x931c / 4] == 0);
    assert(h.cc->regs[0x93f0 / 4] == 0);
    assert(h.cc->regs[0x9318 / 4] == 0);
    assert(h.cc->regs[0x93ec / 4] == 0);
    /* CXO RCG and already-enabled branches are not rewritten. */
    assert(writes_at(h.cc, 0x9010) == 0);
    assert(writes_at(h.cc, 0x9014) == 0);
    assert(writes_at(h.cc, 0x913c) == 0);
    assert(writes_at(h.cc, 0x9144) == 0);
    assert(writes_at(h.cc, 0x9148) == 0);
    assert(writes_at(h.cc, 0x93e8) == 0);
    assert(writes_at(h.cc, 0x7000) == 0);
    assert(writes_at(h.cc, 0x911c) == 1);
    assert((h.cc->regs[0x911c / 4] & 1) != 0);
    assert(h.result.retained == 3);
    assert(h.result.fatal == 0 && h.result.keep_cx == 0);

    assert(h.observer.count == 6);
    assert(h.observer.phases[0] == YUDI_A1_OBS_BEFORE);
    assert(h.observer.phases[1] == YUDI_A1_OBS_GCC_REQUEST);
    assert(h.observer.phases[2] == YUDI_A1_OBS_GMU_CONFIGURED);
    assert(h.observer.phases[3] == YUDI_A1_OBS_HUB_CONFIGURED);
    assert(h.observer.phases[4] == YUDI_A1_OBS_AHB_SAMPLED);
    assert(h.observer.phases[5] == YUDI_A1_OBS_ROLLBACK_DONE);
    teardown(&h);
}

static void test_prerequisite_failures_have_no_writes(void)
{
    Harness h;
    setup(&h);
    h.gcc->regs[0x00000 / 4] = 0x60000005u; /* lock clear */
    assert(yudi_gpu_a1_run(&h.cc_io, &h.gcc_io, NULL, NULL,
                           &h.result) == -5);
    assert(h.cc->writes == 0 && h.gcc->writes == 0);
    assert(h.result.phase == YUDI_A1_PHASE_PREREQUISITE);
    teardown(&h);

    setup(&h);
    h.gcc->regs[0x62018 / 4] = 0; /* no existing vote: A1 does not vote */
    assert(yudi_gpu_a1_run(&h.cc_io, &h.gcc_io, NULL, NULL,
                           &h.result) == -5);
    assert(h.cc->writes == 0 && h.gcc->writes == 0);
    teardown(&h);

    setup(&h);
    h.gcc->regs[0x00014 / 4] = 0; /* not the measured 600 MHz ALPHA */
    assert(yudi_gpu_a1_run(&h.cc_io, &h.gcc_io, NULL, NULL,
                           &h.result) == -5);
    assert(h.cc->writes == 0 && h.gcc->writes == 0);
    teardown(&h);

    setup(&h);
    h.cc->regs[0x931c / 4] = 0x00100602u; /* within the CFG update mask */
    assert(yudi_gpu_a1_run(&h.cc_io, &h.gcc_io, NULL, NULL,
                           &h.result) == -5);
    assert(h.cc->writes == 0 && h.gcc->writes == 0);
    teardown(&h);
}

static void test_gmu_root_on_timeout_rolls_back_gcc_only(void)
{
    Harness h;
    setup(&h);
    h.cc->root_off_stuck = 1;
    h.cc->regs[0x9318 / 4] = YUDI_RCG_CMD_ROOT_OFF;

    int rc = yudi_gpu_a1_run(&h.cc_io, &h.gcc_io, NULL, NULL,
                             &h.result);
    if (rc != -16)
        fprintf(stderr, "root-off case rc=%d phase=%d rollback=%d cmd=%08x\n",
                rc, h.result.phase, h.result.rollback_rc,
                h.cc->regs[0x9318 / 4]);
    assert(rc == -16);
    assert(h.result.gmu_programmed == 0);
    assert(h.result.gmu_attempted == 1);
    assert(writes_at(h.cc, 0x931c) == 0);
    assert(writes_at(h.cc, 0x93f0) == 0);
    assert(writes_at(h.cc, 0x911c) == 0);
    assert((h.cc->regs[0x9318 / 4] & YUDI_RCG_CMD_ROOT_EN) == 0);
    assert((h.gcc->regs[0x62000 / 4] & (1u << 16)) != 0);
    assert(h.result.rollback_rc == 0);
    assert(h.result.keep_cx == 0);
    teardown(&h);
}

static void test_gmu_update_timeout_clears_force_and_restores_cfg(void)
{
    Harness h;
    setup(&h);
    h.cc->hold_update_addr = 0x9318u;
    h.cc->stuck_update_reads = YUDI_RCG_UPDATE_POLLS;

    assert(yudi_gpu_a1_run(&h.cc_io, &h.gcc_io, NULL, NULL,
                           &h.result) == -16);
    assert(h.result.error_phase == YUDI_A1_PHASE_GMU);
    assert(h.result.gmu_attempted == 1);
    assert(writes_at(h.cc, 0x931c) >= 2); /* target then zero restore */
    assert((h.cc->regs[0x9318 / 4] & YUDI_RCG_CMD_ROOT_EN) == 0);
    assert(h.cc->regs[0x931c / 4] == 0);
    assert((h.cc->regs[0x9318 / 4] & YUDI_RCG_CMD_ROOT_EN) == 0);
    assert((h.gcc->regs[0x62000 / 4] & (1u << 16)) != 0);
    assert(h.result.rollback_rc == 0 && h.result.keep_cx == 0);
    teardown(&h);
}

static void test_hub_update_timeout_restores_gmu_and_gcc(void)
{
    Harness h;
    setup(&h);
    h.cc->hold_update_addr = 0x93ecu;
    h.cc->stuck_update_reads = YUDI_RCG_UPDATE_POLLS;
    assert(yudi_gpu_a1_run(&h.cc_io, &h.gcc_io, NULL, NULL,
                           &h.result) == -16);
    if (h.result.error_phase != YUDI_A1_PHASE_HUB)
        fprintf(stderr, "hub-timeout error_phase=%d phase=%d gmu_att=%u "
                "hub_att=%u gmu_prog=%u hub_prog=%u rollback=%d\n",
                h.result.error_phase, h.result.phase,
                h.result.gmu_attempted, h.result.hub_attempted,
                h.result.gmu_programmed, h.result.hub_programmed,
                h.result.rollback_rc);
    assert(h.result.error_phase == YUDI_A1_PHASE_HUB);
    assert(writes_at(h.cc, 0x93f0) >= 1);
    assert(writes_at(h.cc, 0x911c) == 0);
    assert(h.cc->regs[0x931c / 4] == 0); /* GMU restored after HUB failure */
    assert(h.gcc->regs[0x62000 / 4] & (1u << 16));
    assert(h.result.keep_cx == 0);
    teardown(&h);
}

static void test_ahb_not_held_aborts_and_rolls_back_both_rcgs(void)
{
    Harness h;
    setup(&h);
    h.cc->ahb_sticks = 0;

    assert(yudi_gpu_a1_run(&h.cc_io, &h.gcc_io, NULL, NULL,
                           &h.result) == -5);
    assert(h.result.error_phase == YUDI_A1_PHASE_AHB);
    assert(h.result.gmu_attempted == 1);
    assert(h.result.hub_attempted == 1);
    assert(h.result.gmu_programmed == 0);
    assert(h.result.hub_programmed == 0);
    assert(h.result.ahb_created == 1);
    assert(h.result.ahb_held == 0);
    assert(h.cc->regs[0x931c / 4] == 0);
    assert(h.cc->regs[0x93f0 / 4] == 0);
    assert((h.gcc->regs[0x62000 / 4] & (1u << 16)) != 0);
    assert(h.result.rollback_rc == 0);
    assert(h.result.keep_cx == 0);
    teardown(&h);
}

static void test_restore_update_failure_keeps_force_and_cx(void)
{
    Harness h;
    setup(&h);
    h.cc->hold_update = 1;
    h.cc->hold_update_addr = 0x93ecu;

    /* HUB target fails and HUB restore also fails; GMU was configured and is
     * restored before HUB. The HUB ROOT_EN must remain and CX collapse skip. */
    assert(yudi_gpu_a1_run(&h.cc_io, &h.gcc_io, NULL, NULL,
                           &h.result) == -16);
    assert(h.result.rollback_rc == -16);
    assert(h.result.fatal == 1 && h.result.keep_cx == 1);
    assert(h.cc->regs[0x93ec / 4] & YUDI_RCG_CMD_ROOT_EN);
    assert(h.gcc->regs[0x62000 / 4] & (1u << 16));
    teardown(&h);
}

static void test_restore_root_on_failure_keeps_cx(void)
{
    Harness h;
    setup(&h);
    h.cc->root_off_after_gmu_target = 1;

    assert(yudi_gpu_a1_run(&h.cc_io, &h.gcc_io, NULL, NULL,
                           &h.result) == -16);
    assert(h.result.fatal == 1 && h.result.keep_cx == 1);
    assert(writes_at(h.cc, 0x931c) == 1); /* no restore CFG write */
    assert(h.cc->regs[0x9318 / 4] & YUDI_RCG_CMD_ROOT_EN);
    teardown(&h);
}

static void test_divider_or_branch_not_ready_blocks_all_writes(void)
{
    Harness h;
    setup(&h);
    h.cc->regs[0x9430 / 4] = 1; /* /2, not the measured /1 */
    assert(yudi_gpu_a1_run(&h.cc_io, &h.gcc_io, NULL, NULL,
                           &h.result) == -5);
    assert(h.cc->writes == 0 && h.gcc->writes == 0);
    teardown(&h);

    setup(&h);
    h.cc->regs[0x9148 / 4] = 0x80000001u; /* CLK_OFF while enabled */
    assert(yudi_gpu_a1_run(&h.cc_io, &h.gcc_io, NULL, NULL,
                           &h.result) == -5);
    assert(h.cc->writes == 0 && h.gcc->writes == 0);
    teardown(&h);
}

static void test_preexisting_requests_are_never_cleared(void)
{
    Harness h;
    setup(&h);
    h.gcc->regs[0x62000 / 4] |= 1u << 16;
    h.cc->regs[0x911c / 4] = 1;

    assert(yudi_gpu_a1_run(&h.cc_io, &h.gcc_io, NULL, NULL,
                           &h.result) == 0);
    assert(h.result.gcc_created == 0);
    assert(h.result.ahb_created == 0);
    assert(writes_at(h.gcc, 0x62000) == 0);
    assert(writes_at(h.cc, 0x911c) == 0);
    assert(h.gcc->regs[0x62000 / 4] & (1u << 16));
    assert(h.cc->regs[0x911c / 4] == 1);
    assert(h.cc->regs[0x931c / 4] == 0);
    assert(h.cc->regs[0x93f0 / 4] == 0);
    teardown(&h);
}

static void test_nonzero_rcg_cfg_is_rejected_without_writes(void)
{
    Harness h;
    setup(&h);
    h.cc->regs[0x931c / 4] = 0x00080000u; /* any nonzero CFG means unknown owner */

    assert(yudi_gpu_a1_run(&h.cc_io, &h.gcc_io, NULL, NULL,
                           &h.result) == -5);
    assert(h.result.error_phase == YUDI_A1_PHASE_PREREQUISITE);
    assert(h.cc->writes == 0 && h.gcc->writes == 0);
    teardown(&h);
}

static void test_invalid_arguments(void)
{
    Harness h;
    setup(&h);
    assert(yudi_gpu_a1_run(NULL, &h.gcc_io, NULL, NULL,
                           &h.result) == -1);
    assert(yudi_gpu_a1_run(&h.cc_io, NULL, NULL, NULL,
                           &h.result) == -1);
    assert(yudi_gpu_a1_run(&h.cc_io, &h.gcc_io, NULL, NULL,
                           NULL) == -1);
    assert(h.cc->writes == 0 && h.gcc->writes == 0);
    teardown(&h);
}

int main(void)
{
    test_observed_state_transaction_and_rollback();
    test_prerequisite_failures_have_no_writes();
    test_gmu_root_on_timeout_rolls_back_gcc_only();
    test_gmu_update_timeout_clears_force_and_restores_cfg();
    test_hub_update_timeout_restores_gmu_and_gcc();
    test_restore_update_failure_keeps_force_and_cx();
    test_restore_root_on_failure_keeps_cx();
    test_divider_or_branch_not_ready_blocks_all_writes();
    test_ahb_not_held_aborts_and_rolls_back_both_rcgs();
    test_preexisting_requests_are_never_cleared();
    test_nonzero_rcg_cfg_is_rejected_without_writes();
    test_invalid_arguments();
    puts("PASS: yudi A1 prerequisites, exact writes, timeout rollback and ownership");
    return 0;
}
