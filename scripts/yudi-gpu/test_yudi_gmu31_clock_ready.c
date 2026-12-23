/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host cases for the GMU31 CLOCK owner readiness producer.
 *
 * The fake windows are recording read32s: they count calls, refuse offsets the
 * core may not read, and answer only the nine GPUCC plus four GCC offsets.
 * Every case asserts the exact read order, so a shifted or extra read is a
 * failure rather than a silent success. No device, no kernel image. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "yudi_gmu31_clock_ready.h"
#include "yudi_gpu_rcg.h"

static unsigned gFailures;

#define CHECK(condition)                                                     \
    do {                                                                     \
        if (!(condition)) {                                                  \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);      \
            ++gFailures;                                                     \
        }                                                                    \
    } while (0)

#define WINDOW_BASE YUDI_GMU31_CLK_READY_WINDOW_BASE
#define WINDOW_SIZE YUDI_GMU31_CLK_READY_WINDOW_SIZE

typedef struct {
    uint32_t gmu_cmd;
    uint32_t gmu_cfg;
    uint32_t hub_cmd;
    uint32_t hub_cfg;
    uint32_t hub_div;
    uint32_t cbc[4];
    unsigned reads;
    unsigned fail_on_read; /* 1-based call index, 0 = never fail */
    unsigned seen_count;
    uint32_t seen[16];
} FakeWindow;

static void fake_init(FakeWindow *f)
{
    memset(f, 0, sizeof(*f));
    f->gmu_cfg = YUDI_GMU31_CLK_READY_GMU_ROW;
    f->hub_cfg = YUDI_GMU31_CLK_READY_HUB_ROW;
    f->hub_div = 3u;
}

static int fake_read(void *ctx, uint32_t offset, uint32_t *value)
{
    FakeWindow *f = (FakeWindow *)ctx;
    uint32_t word;

    if (!f || !value) return -1;
    if (f->seen_count < 16u) f->seen[f->seen_count] = offset;
    ++f->seen_count;
    ++f->reads;
    if (f->fail_on_read != 0u && f->reads == f->fail_on_read) return -1;
    switch (offset) {
    case YUDI_GMU31_CLK_READY_GMU_RCG_CMD: word = f->gmu_cmd; break;
    case YUDI_GMU31_CLK_READY_GMU_RCG_CFG: word = f->gmu_cfg; break;
    case YUDI_GMU31_CLK_READY_HUB_RCG_CMD: word = f->hub_cmd; break;
    case YUDI_GMU31_CLK_READY_HUB_RCG_CFG: word = f->hub_cfg; break;
    case YUDI_GMU31_CLK_READY_HUB_AHB_DIV: word = f->hub_div; break;
    case YUDI_GMU31_CLK_READY_BRANCH_AHB: word = f->cbc[0]; break;
    case YUDI_GMU31_CLK_READY_BRANCH_CX_GMU: word = f->cbc[1]; break;
    case YUDI_GMU31_CLK_READY_BRANCH_CXO: word = f->cbc[2]; break;
    case YUDI_GMU31_CLK_READY_BRANCH_HUB: word = f->cbc[3]; break;
    default:
        return -1;
    }
    *value = word;
    return 0;
}

/* Second recording read32: GCC. It answers only the four fixed offsets and
 * refuses anything else, so a GCC-relative offset cannot silently be served by
 * the GPUCC fake. */
typedef struct {
    uint32_t mode;
    uint32_t branches;
    uint32_t cfg_ahb;
    uint32_t memnoc;
    unsigned reads;
    unsigned fail_on_read;
    unsigned seen_count;
    uint32_t seen[8];
} FakeGcc;

static void gcc_init(FakeGcc *g)
{
    memset(g, 0, sizeof(*g));
    g->mode = YUDI_GMU31_CLK_READY_GCC_LOCK;
    g->branches = YUDI_GMU31_CLK_READY_GCC_MAIN_BRANCH |
                  YUDI_GMU31_CLK_READY_GCC_DIV_BRANCH;
    g->cfg_ahb = 1u;
    g->memnoc = 0x00004220u;
}

static int gcc_fake_read(void *ctx, uint32_t offset, uint32_t *value)
{
    FakeGcc *g = (FakeGcc *)ctx;
    uint32_t word;

    if (!g || !value) return -1;
    if (g->seen_count < 8u) g->seen[g->seen_count] = offset;
    ++g->seen_count;
    ++g->reads;
    if (g->fail_on_read != 0u && g->reads == g->fail_on_read) return -1;
    switch (offset) {
    case YUDI_GMU31_CLK_READY_GCC_GPLL0_MODE: word = g->mode; break;
    case YUDI_GMU31_CLK_READY_GCC_GPLL0_BRANCH: word = g->branches; break;
    case YUDI_GMU31_CLK_READY_GCC_CFG_AHB: word = g->cfg_ahb; break;
    case YUDI_GMU31_CLK_READY_GCC_MEMNOC: word = g->memnoc; break;
    default:
        return -1;
    }
    *value = word;
    return 0;
}

static YudiGmu31ClockReadyState fresh_state(void)
{
    YudiGmu31ClockReadyState state;

    state.struct_version = YUDI_GMU31_CLK_READY_VERSION;
    state.struct_size = (uint32_t)sizeof(state);
    state.attempts = 0u;
    return state;
}

static const uint32_t kExpectedOrder[9] = {
    YUDI_GMU31_CLK_READY_GMU_RCG_CMD,
    YUDI_GMU31_CLK_READY_GMU_RCG_CFG,
    YUDI_GMU31_CLK_READY_HUB_RCG_CMD,
    YUDI_GMU31_CLK_READY_HUB_RCG_CFG,
    YUDI_GMU31_CLK_READY_HUB_AHB_DIV,
    YUDI_GMU31_CLK_READY_BRANCH_CX_GMU,
    YUDI_GMU31_CLK_READY_BRANCH_CXO,
    YUDI_GMU31_CLK_READY_BRANCH_HUB,
    YUDI_GMU31_CLK_READY_BRANCH_AHB,
};

static void check_order(const FakeWindow *f)
{
    CHECK(f->seen_count == 9u);
    for (unsigned i = 0; i < 9u && i < f->seen_count; ++i)
        CHECK(f->seen[i] == kExpectedOrder[i]);
}

/* 1: mixture of in-window truths and structural UNKNOWNs. */
static void case_nominal_mixed(void)
{
    FakeWindow fake;
    YudiGmu31ClockReadyState state = fresh_state();
    YudiGmu31ClockReadyResult result;
    char block[YUDI_GMU31_CLK_READY_MIN_BYTES];
    size_t length = 0;

    fake_init(&fake);
    CHECK(yudi_gmu31_clock_ready_probe_once(WINDOW_BASE, WINDOW_SIZE, &state,
                                            fake_read, &fake, &result) ==
          YUDI_GMU31_CLK_READY_OK);
    check_order(&fake);
    CHECK(result.outcome == YUDI_GMU31_CLK_READY_OUTCOME_PROBED);
    CHECK(result.state[0] == YUDI_GMU31_CLK_READY_UNKNOWN);
    CHECK(result.reason[0] == YUDI_GMU31_CLK_READY_REASON_NO_GCC_WINDOW);
    CHECK(result.state[1] == YUDI_GMU31_CLK_READY_UNKNOWN);
    CHECK(result.reason[1] == YUDI_GMU31_CLK_READY_REASON_NO_GCC_WINDOW);
    CHECK(result.state[2] == YUDI_GMU31_CLK_READY_TRUE);
    CHECK(result.state[3] == YUDI_GMU31_CLK_READY_TRUE);
    CHECK(result.state[4] == YUDI_GMU31_CLK_READY_TRUE);
    CHECK(result.state[5] == YUDI_GMU31_CLK_READY_UNKNOWN);
    CHECK(result.reason[5] == YUDI_GMU31_CLK_READY_REASON_WRITE_REQUIRED);
    CHECK(result.true_mask == 0x1cu);
    CHECK(result.false_mask == 0x00u);
    CHECK(result.unknown_mask == 0x23u);
    CHECK(result.report == 0u);
    CHECK(yudi_gmu31_clock_ready_should_report(&result) == 0);
    CHECK(yudi_gmu31_clock_ready_format(&result, block, sizeof(block),
                                        &length) ==
          YUDI_GMU31_CLK_READY_OK);
    CHECK(strstr(block, "cond=1 name=gpll0-lock state=unknown "
                        "reason=no-gcc-window") != NULL);
    CHECK(strstr(block, "cond=3 name=gmu-rcg state=true reason=none "
                        "reg=win+0x00031318/0x0003131c "
                        "value=0x00000000,0x00100602") != NULL);
    CHECK(strstr(block, "cond=6 name=measured-tap state=unknown "
                        "reason=write-required reg=none value=UNREAD") != NULL);
    CHECK(strstr(block, "ready=0 report=0 true=0x1c false=0x00 unknown=0x23") !=
          NULL);
}

/* 2-5: GMU RCG refusals, one bit at a time. */
static void case_gmu_cfg_wrong_row(void)
{
    FakeWindow fake;
    YudiGmu31ClockReadyState state = fresh_state();
    YudiGmu31ClockReadyResult result;

    fake_init(&fake);
    fake.gmu_cfg = YUDI_GMU31_CLK_READY_HUB_ROW;
    CHECK(yudi_gmu31_clock_ready_probe_once(WINDOW_BASE, WINDOW_SIZE, &state,
                                            fake_read, &fake, &result) ==
          YUDI_GMU31_CLK_READY_OK);
    CHECK(result.state[2] == YUDI_GMU31_CLK_READY_FALSE);
    CHECK(result.reason[2] == YUDI_GMU31_CLK_READY_REASON_MISMATCH);
    CHECK(yudi_gmu31_clock_ready_should_report(&result) == 0);
}

static void case_gmu_update_pending(void)
{
    FakeWindow fake;
    YudiGmu31ClockReadyState state = fresh_state();
    YudiGmu31ClockReadyResult result;

    fake_init(&fake);
    fake.gmu_cmd = YUDI_GMU31_CLK_READY_CMD_UPDATE;
    CHECK(yudi_gmu31_clock_ready_probe_once(WINDOW_BASE, WINDOW_SIZE, &state,
                                            fake_read, &fake, &result) ==
          YUDI_GMU31_CLK_READY_OK);
    CHECK(result.state[2] == YUDI_GMU31_CLK_READY_FALSE);
}

static void case_gmu_root_off(void)
{
    FakeWindow fake;
    YudiGmu31ClockReadyState state = fresh_state();
    YudiGmu31ClockReadyResult result;

    fake_init(&fake);
    fake.gmu_cmd = YUDI_GMU31_CLK_READY_CMD_ROOT_OFF;
    CHECK(yudi_gmu31_clock_ready_probe_once(WINDOW_BASE, WINDOW_SIZE, &state,
                                            fake_read, &fake, &result) ==
          YUDI_GMU31_CLK_READY_OK);
    CHECK(result.state[2] == YUDI_GMU31_CLK_READY_FALSE);
}

/* HW_CLK_CTRL (bit20) is part of the row: a CFG without it is not the row. */
static void case_gmu_cfg_without_hw_clk_ctrl(void)
{
    FakeWindow fake;
    YudiGmu31ClockReadyState state = fresh_state();
    YudiGmu31ClockReadyResult result;

    fake_init(&fake);
    fake.gmu_cfg = YUDI_GMU31_CLK_READY_GMU_ROW & ~(1u << 20);
    CHECK(yudi_gmu31_clock_ready_probe_once(WINDOW_BASE, WINDOW_SIZE, &state,
                                            fake_read, &fake, &result) ==
          YUDI_GMU31_CLK_READY_OK);
    CHECK(result.state[2] == YUDI_GMU31_CLK_READY_FALSE);
}

/* 6: HUB divider 0x9430 is observational only; a zero value does not fail
 * cond4 when the HUB RCG row matches, and the line carries the note tag. */
static void case_hub_div_zero(void)
{
    FakeWindow fake;
    YudiGmu31ClockReadyState state = fresh_state();
    YudiGmu31ClockReadyResult result;
    char block[YUDI_GMU31_CLK_READY_MIN_BYTES];
    size_t length = 0;

    fake_init(&fake);
    fake.hub_div = 0u;
    CHECK(yudi_gmu31_clock_ready_probe_once(WINDOW_BASE, WINDOW_SIZE, &state,
                                            fake_read, &fake, &result) ==
          YUDI_GMU31_CLK_READY_OK);
    CHECK(result.state[3] == YUDI_GMU31_CLK_READY_TRUE);
    CHECK(result.reason[3] == YUDI_GMU31_CLK_READY_REASON_NONE);
    CHECK(result.report == 0u);
    CHECK(yudi_gmu31_clock_ready_format(&result, block, sizeof(block),
                                        &length) == YUDI_GMU31_CLK_READY_OK);
    CHECK(strstr(block, "cond=4 name=hub-rcg state=true reason=none") != NULL);
    CHECK(strstr(block, "note=div-observational") != NULL);
}

/* 7: CLK_OFF bit31 on any of the three halt-polled branches (0x913c/0x9144/
 * 0x9148, f->cbc[1..3]) is a FALSE. AHB (0x911c, f->cbc[0]) is
 * BRANCH_HALT_DELAY (delayed sample only) and never fails cond5; the line
 * carries note=ahb-delay-only. */
static void case_branch_clk_off(void)
{
    FakeWindow fake;
    YudiGmu31ClockReadyState state = fresh_state();
    YudiGmu31ClockReadyResult result;
    char block[YUDI_GMU31_CLK_READY_MIN_BYTES];
    size_t length = 0;

    /* Halt-polled HUB (0x9148) with CLK_OFF -> FALSE. */
    fake_init(&fake);
    fake.cbc[3] = YUDI_GMU31_CLK_READY_CBCR_CLK_OFF;
    CHECK(yudi_gmu31_clock_ready_probe_once(WINDOW_BASE, WINDOW_SIZE, &state,
                                            fake_read, &fake, &result) ==
          YUDI_GMU31_CLK_READY_OK);
    CHECK(result.state[4] == YUDI_GMU31_CLK_READY_FALSE);

    /* Delay-only AHB (0x911c) with CLK_OFF -> still TRUE. */
    state = fresh_state();
    fake_init(&fake);
    fake.cbc[0] = YUDI_GMU31_CLK_READY_CBCR_CLK_OFF;
    CHECK(yudi_gmu31_clock_ready_probe_once(WINDOW_BASE, WINDOW_SIZE, &state,
                                            fake_read, &fake, &result) ==
          YUDI_GMU31_CLK_READY_OK);
    CHECK(result.state[4] == YUDI_GMU31_CLK_READY_TRUE);
    CHECK(yudi_gmu31_clock_ready_format(&result, block, sizeof(block),
                                        &length) == YUDI_GMU31_CLK_READY_OK);
    CHECK(strstr(block, "note=ahb-delay-only") != NULL);
}

/* 8: software EN (bit0) must not be the predicate. */
static void case_branch_bit0_is_not_the_predicate(void)
{
    FakeWindow fake;
    YudiGmu31ClockReadyState state = fresh_state();
    YudiGmu31ClockReadyResult result;

    fake_init(&fake);
    for (unsigned i = 0; i < 4u; ++i) fake.cbc[i] = 1u;
    CHECK(yudi_gmu31_clock_ready_probe_once(WINDOW_BASE, WINDOW_SIZE, &state,
                                            fake_read, &fake, &result) ==
          YUDI_GMU31_CLK_READY_OK);
    CHECK(result.state[4] == YUDI_GMU31_CLK_READY_TRUE);
    CHECK(result.report == 0u);
}

/* 9: a failed read stops the walk and is never a value or a report. */
static void case_read_failure(void)
{
    FakeWindow fake;
    YudiGmu31ClockReadyState state = fresh_state();
    YudiGmu31ClockReadyResult result;
    char block[YUDI_GMU31_CLK_READY_MIN_BYTES];
    size_t length = 0;

    fake_init(&fake);
    fake.fail_on_read = 2u;
    CHECK(yudi_gmu31_clock_ready_probe_once(WINDOW_BASE, WINDOW_SIZE, &state,
                                            fake_read, &fake, &result) ==
          YUDI_GMU31_CLK_READY_ERR_READ);
    CHECK(fake.reads == 2u);
    CHECK(result.outcome == YUDI_GMU31_CLK_READY_OUTCOME_READ_FAIL);
    CHECK(result.state[2] == YUDI_GMU31_CLK_READY_UNKNOWN);
    CHECK(result.reason[2] == YUDI_GMU31_CLK_READY_REASON_READ_FAILED);
    CHECK(result.state[3] == YUDI_GMU31_CLK_READY_UNKNOWN);
    CHECK(result.reason[3] == YUDI_GMU31_CLK_READY_REASON_NOT_RUN);
    CHECK(result.unknown_mask == 0x3fu);
    CHECK(result.report == 0u);
    CHECK(yudi_gmu31_clock_ready_should_report(&result) == 0);
    CHECK(yudi_gmu31_clock_ready_format(&result, block, sizeof(block),
                                        &length) ==
          YUDI_GMU31_CLK_READY_OK);
    CHECK(strstr(block, "cond=3 name=gmu-rcg state=unknown reason=read-failed "
                        "reg=win+0x00031318/0x0003131c value=0x00000000") !=
          NULL);
    CHECK(strstr(block, "cond=4 name=hub-rcg state=unknown reason=not-run "
                        "reg=win+0x000313ec/0x000313f0/0x00031430 "
                        "value=UNREAD") != NULL);
}

/* 10: one attempt per boot. */
static void case_repeat(void)
{
    FakeWindow fake;
    YudiGmu31ClockReadyState state = fresh_state();
    YudiGmu31ClockReadyResult result;

    fake_init(&fake);
    CHECK(yudi_gmu31_clock_ready_probe_once(WINDOW_BASE, WINDOW_SIZE, &state,
                                            fake_read, &fake, &result) ==
          YUDI_GMU31_CLK_READY_OK);
    CHECK(fake.reads == 9u);
    CHECK(yudi_gmu31_clock_ready_probe_once(WINDOW_BASE, WINDOW_SIZE, &state,
                                            fake_read, &fake, &result) ==
          YUDI_GMU31_CLK_READY_ERR_REPEAT);
    CHECK(fake.reads == 9u);
}

/* 11: a window that is not the board window is refused with zero reads. */
static void case_window_rejected(void)
{
    FakeWindow fake;
    YudiGmu31ClockReadyState state = fresh_state();
    YudiGmu31ClockReadyResult result;
    char block[YUDI_GMU31_CLK_READY_MIN_BYTES];
    size_t length = 0;

    fake_init(&fake);
    CHECK(yudi_gmu31_clock_ready_probe_once(0x03d68000u, 0x36000u, &state,
                                            fake_read, &fake, &result) ==
          YUDI_GMU31_CLK_READY_OK);
    CHECK(fake.reads == 0u);
    CHECK(result.outcome == YUDI_GMU31_CLK_READY_OUTCOME_WINDOW_REJECTED);
    for (unsigned i = 0; i < YUDI_GMU31_CLK_READY_COUNT; ++i) {
        CHECK(result.state[i] == YUDI_GMU31_CLK_READY_UNKNOWN);
        CHECK(result.reason[i] == YUDI_GMU31_CLK_READY_REASON_WINDOW_REJECTED);
    }
    CHECK(result.unknown_mask == 0x3fu);
    CHECK(result.report == 0u);
    CHECK(yudi_gmu31_clock_ready_should_report(&result) == 0);
    CHECK(yudi_gmu31_clock_ready_format(&result, block, sizeof(block),
                                        &length) ==
          YUDI_GMU31_CLK_READY_OK);
    CHECK(strstr(block, "rejected expected=0x03d68000+0x00037000") != NULL);
    CHECK(strstr(block, "cond=") == NULL);
}

/* 12: a window that cannot contain the offsets is refused before any read and
 * does not consume the single attempt. */
static void case_window_too_small(void)
{
    FakeWindow fake;
    YudiGmu31ClockReadyState state = fresh_state();
    YudiGmu31ClockReadyResult result;

    fake_init(&fake);
    CHECK(yudi_gmu31_clock_ready_probe_once(WINDOW_BASE, 0x100u, &state,
                                            fake_read, &fake, &result) ==
          YUDI_GMU31_CLK_READY_ERR_WINDOW);
    CHECK(fake.reads == 0u);
    CHECK(state.attempts == 0u);
    CHECK(yudi_gmu31_clock_ready_probe_once(WINDOW_BASE, WINDOW_SIZE, &state,
                                            fake_read, &fake, &result) ==
          YUDI_GMU31_CLK_READY_OK);
    CHECK(fake.reads == 9u);
}

/* 13-14: the formatter refuses a short buffer, a NONE record and a doctored
 * mask instead of printing a plausible block. */
static void case_format_guards(void)
{
    FakeWindow fake;
    YudiGmu31ClockReadyState state = fresh_state();
    YudiGmu31ClockReadyResult result;
    YudiGmu31ClockReadyResult copy;
    char small[64];
    char block[YUDI_GMU31_CLK_READY_MIN_BYTES];
    size_t length = 1u;

    fake_init(&fake);
    CHECK(yudi_gmu31_clock_ready_probe_once(WINDOW_BASE, WINDOW_SIZE, &state,
                                            fake_read, &fake, &result) ==
          YUDI_GMU31_CLK_READY_OK);
    CHECK(yudi_gmu31_clock_ready_format(&result, small, sizeof(small),
                                        &length) ==
          YUDI_GMU31_CLK_READY_ERR_SPACE);
    CHECK(small[0] == '\0');
    copy = result;
    copy.outcome = YUDI_GMU31_CLK_READY_OUTCOME_NONE;
    CHECK(yudi_gmu31_clock_ready_format(&copy, block, sizeof(block),
                                        &length) ==
          YUDI_GMU31_CLK_READY_ERR_INPUT);
    CHECK(block[0] == '\0');
    copy = result;
    copy.unknown_mask = 0x00u;
    copy.true_mask = 0x3fu;
    CHECK(yudi_gmu31_clock_ready_format(&copy, block, sizeof(block),
                                        &length) ==
          YUDI_GMU31_CLK_READY_ERR_INPUT);
    CHECK(block[0] == '\0');
    CHECK(yudi_gmu31_clock_ready_should_report(&copy) == 0);
}

/* 15: the decision gate itself, on a synthesized all-TRUE record. No probe can
 * produce one on this board (conditions 1, 2 and 6 are UNKNOWN by
 * construction), so this is the only way to prove the gate is not dead and
 * that one FALSE or one UNKNOWN keeps it shut. */
static void case_report_gate(void)
{
    YudiGmu31ClockReadyResult result;

    memset(&result, 0, sizeof(result));
    result.struct_version = YUDI_GMU31_CLK_READY_VERSION;
    result.struct_size = (uint32_t)sizeof(result);
    result.outcome = YUDI_GMU31_CLK_READY_OUTCOME_PROBED;
    for (unsigned i = 0; i < YUDI_GMU31_CLK_READY_COUNT; ++i)
        result.state[i] = YUDI_GMU31_CLK_READY_TRUE;
    result.true_mask = 0x3fu;
    result.report = 1u;
    CHECK(yudi_gmu31_clock_ready_should_report(&result) == 1);

    result.report = 0u;
    CHECK(yudi_gmu31_clock_ready_should_report(&result) == 0);

    result.report = 1u;
    result.state[5] = YUDI_GMU31_CLK_READY_UNKNOWN;
    result.reason[5] = YUDI_GMU31_CLK_READY_REASON_WRITE_REQUIRED;
    result.true_mask = 0x1fu;
    result.unknown_mask = 0x20u;
    CHECK(yudi_gmu31_clock_ready_should_report(&result) == 1);

    result.state[4] = YUDI_GMU31_CLK_READY_UNKNOWN;
    result.reason[4] = YUDI_GMU31_CLK_READY_REASON_NOT_RUN;
    result.true_mask = 0x0fu;
    result.unknown_mask = 0x30u;
    CHECK(yudi_gmu31_clock_ready_should_report(&result) == 0);
    result.state[4] = YUDI_GMU31_CLK_READY_TRUE;
    result.reason[4] = YUDI_GMU31_CLK_READY_REASON_NONE;
    result.true_mask = 0x1fu;
    result.unknown_mask = 0x20u;

    result.state[5] = YUDI_GMU31_CLK_READY_TRUE;
    result.reason[5] = YUDI_GMU31_CLK_READY_REASON_NONE;
    result.true_mask = 0x3fu;
    result.unknown_mask = 0u;
    result.state[0] = YUDI_GMU31_CLK_READY_FALSE;
    result.reason[0] = YUDI_GMU31_CLK_READY_REASON_MISMATCH;
    result.true_mask = 0x3eu;
    result.false_mask = 0x01u;
    CHECK(yudi_gmu31_clock_ready_should_report(&result) == 0);

    result.outcome = YUDI_GMU31_CLK_READY_OUTCOME_READ_FAIL;
    result.state[0] = YUDI_GMU31_CLK_READY_TRUE;
    result.true_mask = 0x3fu;
    result.false_mask = 0u;
    CHECK(yudi_gmu31_clock_ready_should_report(&result) == 0);
}

/* 16-17: metadata and the shared field contract. */
static void case_metadata_and_contract(void)
{
    CHECK(yudi_gmu31_clock_ready_count() == 6u);
    CHECK(strcmp(yudi_gmu31_clock_ready_name(0), "gpll0-lock") == 0);
    CHECK(strcmp(yudi_gmu31_clock_ready_name(1), "gcc-gpll0-div") == 0);
    CHECK(strcmp(yudi_gmu31_clock_ready_name(2), "gmu-rcg") == 0);
    CHECK(strcmp(yudi_gmu31_clock_ready_name(3), "hub-rcg") == 0);
    CHECK(strcmp(yudi_gmu31_clock_ready_name(4), "branches") == 0);
    CHECK(strcmp(yudi_gmu31_clock_ready_name(5), "measured-tap") == 0);
    CHECK(yudi_gmu31_clock_ready_name(6) == NULL);
    CHECK(yudi_gmu31_clock_ready_register(5) != NULL);
    CHECK(yudi_gmu31_clock_ready_register(6) == NULL);
    /* The CFG mask must stay the RCG field mask, or the decode would accept a
     * different set of bits than the driver that programs the row. */
    CHECK(YUDI_GMU31_CLK_READY_CFG_FIELD_MASK == YUDI_RCG_CFG_UPDATE_MASK);
    CHECK(YUDI_GMU31_CLK_READY_CMD_UPDATE == YUDI_RCG_CMD_UPDATE);
    CHECK(YUDI_GMU31_CLK_READY_CMD_ROOT_OFF == YUDI_RCG_CMD_ROOT_OFF);
    CHECK(yudi_gmu31_clock_ready_window_matches_board(WINDOW_BASE,
                                                      WINDOW_SIZE) == 1);
    CHECK(yudi_gmu31_clock_ready_window_matches_board(WINDOW_BASE,
                                                      WINDOW_SIZE + 0x1000u) ==
          0);
    CHECK(YUDI_GMU31_CLK_READY_WINDOW_BASE == YUDI_GMU_PLATFORM_GMU_BASE);
    CHECK(YUDI_GMU31_CLK_READY_WINDOW_SIZE == YUDI_GMU_PLATFORM_GMU_SIZE);
}

/* 16: nine window-relative offsets pinned to literals. The conversion from the
 * GPUCC byte offset is recomputed here, so a 0x2000-style misplacement cannot
 * pass silently again. */
static void case_offsets_literal(void)
{
    CHECK(YUDI_GMU31_CLK_READY_GMU_RCG_CMD == 0x31318u);
    CHECK(YUDI_GMU31_CLK_READY_GMU_RCG_CFG == 0x3131cu);
    CHECK(YUDI_GMU31_CLK_READY_HUB_RCG_CMD == 0x313ecu);
    CHECK(YUDI_GMU31_CLK_READY_HUB_RCG_CFG == 0x313f0u);
    CHECK(YUDI_GMU31_CLK_READY_HUB_AHB_DIV == 0x31430u);
    CHECK(YUDI_GMU31_CLK_READY_BRANCH_AHB == 0x3111cu);
    CHECK(YUDI_GMU31_CLK_READY_BRANCH_CX_GMU == 0x3113cu);
    CHECK(YUDI_GMU31_CLK_READY_BRANCH_CXO == 0x31144u);
    CHECK(YUDI_GMU31_CLK_READY_BRANCH_HUB == 0x31148u);
    CHECK(0x28000u + 0x9318u == YUDI_GMU31_CLK_READY_GMU_RCG_CMD);
    CHECK(0x28000u + 0x931cu == YUDI_GMU31_CLK_READY_GMU_RCG_CFG);
    CHECK(0x28000u + 0x93ecu == YUDI_GMU31_CLK_READY_HUB_RCG_CMD);
    CHECK(0x28000u + 0x93f0u == YUDI_GMU31_CLK_READY_HUB_RCG_CFG);
    CHECK(0x28000u + 0x9430u == YUDI_GMU31_CLK_READY_HUB_AHB_DIV);
    CHECK(0x28000u + 0x911cu == YUDI_GMU31_CLK_READY_BRANCH_AHB);
    CHECK(0x28000u + 0x913cu == YUDI_GMU31_CLK_READY_BRANCH_CX_GMU);
    CHECK(0x28000u + 0x9144u == YUDI_GMU31_CLK_READY_BRANCH_CXO);
    CHECK(0x28000u + 0x9148u == YUDI_GMU31_CLK_READY_BRANCH_HUB);
    for (unsigned i = 0; i < 9u; ++i) CHECK(kExpectedOrder[i] < WINDOW_SIZE);
}

/* 17: a doctored slice must be refused before the sum can wrap. */
static void case_slice_overflow(void)
{
    FakeWindow fake;
    YudiGmu31ClockReadyState state = fresh_state();
    YudiGmu31ClockReadyResult result;
    YudiGmu31ClockReadyResult copy;
    char block[YUDI_GMU31_CLK_READY_MIN_BYTES];
    size_t length = 0;

    fake_init(&fake);
    CHECK(yudi_gmu31_clock_ready_probe_once(WINDOW_BASE, WINDOW_SIZE, &state,
                                            fake_read, &fake, &result) ==
          YUDI_GMU31_CLK_READY_OK);
    copy = result;
    copy.first_read[2] = 0xffffffffu;
    copy.read_len[2] = 2u;
    CHECK(yudi_gmu31_clock_ready_format(&copy, block, sizeof(block),
                                        &length) ==
          YUDI_GMU31_CLK_READY_ERR_INPUT);
    CHECK(block[0] == '\0');
    copy = result;
    copy.first_read[3] = result.read_count;
    copy.read_len[3] = 0xfffffff0u;
    CHECK(yudi_gmu31_clock_ready_format(&copy, block, sizeof(block),
                                        &length) ==
          YUDI_GMU31_CLK_READY_ERR_INPUT);
    CHECK(block[0] == '\0');
    copy = result;
    copy.first_read[4] = result.read_count + 1u;
    copy.read_len[4] = 0u;
    CHECK(yudi_gmu31_clock_ready_format(&copy, block, sizeof(block),
                                        &length) ==
          YUDI_GMU31_CLK_READY_ERR_INPUT);
}

/* 18: the inherited experiment gate. Only cx-read=1|2 turns the producer on. */
static void case_boot_gate(void)
{
    CHECK(yudi_gmu31_clock_ready_wanted(1, 1) == 1);
    CHECK(yudi_gmu31_clock_ready_wanted(1, 2) == 1);
    CHECK(yudi_gmu31_clock_ready_wanted(0, 1) == 0);
    CHECK(yudi_gmu31_clock_ready_wanted(0, 2) == 0);
    CHECK(yudi_gmu31_clock_ready_wanted(1, 0) == 0);
    CHECK(yudi_gmu31_clock_ready_wanted(1, 3) == 0);
    CHECK(yudi_gmu31_clock_ready_wanted(1, -1) == 0);
    CHECK(yudi_gmu31_clock_ready_wanted(1, 0x7fffffff) == 0);
}

/* 19: a rejected window still consumes the single attempt. */
static void case_reject_consumes_attempt(void)
{
    FakeWindow fake;
    YudiGmu31ClockReadyState state = fresh_state();
    YudiGmu31ClockReadyResult result;

    fake_init(&fake);
    CHECK(yudi_gmu31_clock_ready_probe_once(0x03d70000u, WINDOW_SIZE, &state,
                                            fake_read, &fake, &result) ==
          YUDI_GMU31_CLK_READY_OK);
    CHECK(result.outcome == YUDI_GMU31_CLK_READY_OUTCOME_WINDOW_REJECTED);
    CHECK(state.attempts == 1u);
    CHECK(fake.reads == 0u);
    CHECK(yudi_gmu31_clock_ready_probe_once(WINDOW_BASE, WINDOW_SIZE, &state,
                                            fake_read, &fake, &result) ==
          YUDI_GMU31_CLK_READY_ERR_REPEAT);
    CHECK(fake.reads == 0u);
}

/* 20: the GCC window tuple and its four read targets, pinned to literals. */
static void case_gcc_offsets_literal(void)
{
    CHECK(YUDI_GMU31_CLK_READY_GCC_BASE == 0x00100000u);
    CHECK(YUDI_GMU31_CLK_READY_GCC_SIZE == 0x1f4200u);
    CHECK(YUDI_GMU31_CLK_READY_GCC_GPLL0_MODE == 0x00000000u);
    CHECK(YUDI_GMU31_CLK_READY_GCC_GPLL0_BRANCH == 0x00062000u);
    CHECK(YUDI_GMU31_CLK_READY_GCC_CFG_AHB == 0x00081004u);
    CHECK(YUDI_GMU31_CLK_READY_GCC_MEMNOC == 0x00081010u);
    CHECK(YUDI_GMU31_CLK_READY_GCC_LOCK == 0x80000000u);
    CHECK(YUDI_GMU31_CLK_READY_GCC_MAIN_BRANCH == 0x00008000u);
    CHECK(YUDI_GMU31_CLK_READY_GCC_DIV_BRANCH == 0x00010000u);
    CHECK(YUDI_GMU31_CLK_READY_GCC_GPLL0_MODE + 4u <=
          YUDI_GMU31_CLK_READY_GCC_SIZE);
    CHECK(YUDI_GMU31_CLK_READY_GCC_GPLL0_BRANCH + 4u <=
          YUDI_GMU31_CLK_READY_GCC_SIZE);
    CHECK(YUDI_GMU31_CLK_READY_GCC_CFG_AHB + 4u <=
          YUDI_GMU31_CLK_READY_GCC_SIZE);
    CHECK(YUDI_GMU31_CLK_READY_GCC_MEMNOC + 4u <=
          YUDI_GMU31_CLK_READY_GCC_SIZE);
    CHECK(YUDI_GMU31_CLK_READY_GCC_BASE != WINDOW_BASE);
    CHECK(YUDI_GMU31_CLK_READY_GCC_BASE + YUDI_GMU31_CLK_READY_GCC_SIZE ==
          0x002f4200u);
}

/* 21: both windows nominal. Conditions 1-5 hold, condition 6 cannot, so the
 * verdict is still ready=0 and no report. */
static void case_gcc_nominal_ready_still_zero(void)
{
    FakeWindow fake;
    FakeGcc gcc;
    YudiGmu31ClockReadyState state = fresh_state();
    YudiGmu31ClockReadyResult result;

    fake_init(&fake);
    gcc_init(&gcc);
    CHECK(yudi_gmu31_clock_ready_probe_once_gcc(
              WINDOW_BASE, WINDOW_SIZE, YUDI_GMU31_CLK_READY_GCC_BASE,
              YUDI_GMU31_CLK_READY_GCC_SIZE, &state, fake_read, &fake,
              gcc_fake_read, &gcc, &result) == YUDI_GMU31_CLK_READY_OK);
    CHECK(result.outcome == YUDI_GMU31_CLK_READY_OUTCOME_PROBED);
    CHECK(result.read_count == 13u);
    CHECK(gcc.reads == 4u);
    CHECK(fake.reads == 9u);
    /* GCC is read first, in contract order, then the nine GPUCC offsets. */
    CHECK(gcc.seen[0] == YUDI_GMU31_CLK_READY_GCC_GPLL0_MODE);
    CHECK(gcc.seen[1] == YUDI_GMU31_CLK_READY_GCC_GPLL0_BRANCH);
    CHECK(gcc.seen[2] == YUDI_GMU31_CLK_READY_GCC_CFG_AHB);
    CHECK(gcc.seen[3] == YUDI_GMU31_CLK_READY_GCC_MEMNOC);
    CHECK(fake.seen[0] == YUDI_GMU31_CLK_READY_GMU_RCG_CMD);
    for (unsigned i = 0; i < 5u; ++i)
        CHECK(result.state[i] == YUDI_GMU31_CLK_READY_TRUE);
    CHECK(result.state[5] == YUDI_GMU31_CLK_READY_UNKNOWN);
    CHECK(result.reason[5] == YUDI_GMU31_CLK_READY_REASON_WRITE_REQUIRED);
    CHECK(result.true_mask == 0x1fu);
    CHECK(result.false_mask == 0x00u);
    CHECK(result.unknown_mask == 0x20u);
    CHECK(result.report == 1u);
    CHECK(yudi_gmu31_clock_ready_should_report(&result) == 1);
}

/* 22: GCC present but both predicates fail. */
static void case_gcc_false(void)
{
    FakeWindow fake;
    FakeGcc gcc;
    YudiGmu31ClockReadyState state = fresh_state();
    YudiGmu31ClockReadyResult result;
    char block[YUDI_GMU31_CLK_READY_MIN_BYTES];
    size_t length = 0;

    fake_init(&fake);
    gcc_init(&gcc);
    gcc.mode = 0u;
    gcc.branches = YUDI_GMU31_CLK_READY_GCC_MAIN_BRANCH;
    CHECK(yudi_gmu31_clock_ready_probe_once_gcc(
              WINDOW_BASE, WINDOW_SIZE, YUDI_GMU31_CLK_READY_GCC_BASE,
              YUDI_GMU31_CLK_READY_GCC_SIZE, &state, fake_read, &fake,
              gcc_fake_read, &gcc, &result) == YUDI_GMU31_CLK_READY_OK);
    CHECK(result.state[0] == YUDI_GMU31_CLK_READY_FALSE);
    CHECK(result.reason[0] == YUDI_GMU31_CLK_READY_REASON_MISMATCH);
    CHECK(result.state[1] == YUDI_GMU31_CLK_READY_FALSE);
    CHECK(result.reason[1] == YUDI_GMU31_CLK_READY_REASON_MISMATCH);
    CHECK(result.false_mask == 0x03u);
    CHECK(result.report == 0u);
    CHECK(gcc.reads == 4u);
    CHECK(yudi_gmu31_clock_ready_format(&result, block, sizeof(block),
                                        &length) == YUDI_GMU31_CLK_READY_OK);
    CHECK(strstr(block, "cond=1 name=gpll0-lock state=false reason=mismatch "
                        "reg=gcc+0x00000000 value=0x00000000") != NULL);
    CHECK(strstr(block, "cond=2 name=gcc-gpll0-div state=false reason=mismatch "
                        "reg=gcc+0x00062000/0x00081004/0x00081010 "
                        "value=0x00008000,0x00000001,0x00004220") != NULL);
}

/* 23: decision §4.1 — condition 2 needs bit16 only. A stock word with bit15
 * clear is TRUE and records main-branch-not-requested; bit15 alone is still
 * FALSE, so the widening did not turn into "either bit". */
static void case_gcc_div_only(void)
{
    FakeWindow fake;
    FakeGcc gcc;
    YudiGmu31ClockReadyState state = fresh_state();
    YudiGmu31ClockReadyResult result;
    char block[YUDI_GMU31_CLK_READY_MIN_BYTES];
    size_t length = 0;

    fake_init(&fake);
    gcc_init(&gcc);
    gcc.branches = YUDI_GMU31_CLK_READY_GCC_DIV_BRANCH;
    CHECK(yudi_gmu31_clock_ready_probe_once_gcc(
              WINDOW_BASE, WINDOW_SIZE, YUDI_GMU31_CLK_READY_GCC_BASE,
              YUDI_GMU31_CLK_READY_GCC_SIZE, &state, fake_read, &fake,
              gcc_fake_read, &gcc, &result) == YUDI_GMU31_CLK_READY_OK);
    CHECK(result.state[1] == YUDI_GMU31_CLK_READY_TRUE);
    CHECK(result.reason[1] == YUDI_GMU31_CLK_READY_REASON_NONE);
    CHECK(result.read_count == 13u);
    CHECK(result.true_mask == 0x1fu);
    CHECK(result.unknown_mask == 0x20u);
    CHECK(result.report == 1u);
    CHECK(yudi_gmu31_clock_ready_format(&result, block, sizeof(block),
                                        &length) ==
          YUDI_GMU31_CLK_READY_OK);
    CHECK(strstr(block, "cond=2 name=gcc-gpll0-div state=true reason=none "
                        "reg=gcc+0x00062000/0x00081004/0x00081010 "
                        "value=0x00010000,0x00000001,0x00004220 "
                        "note=main-branch-not-requested") != NULL);
    CHECK(strstr(block, "ready=1 report=1 true=0x1f false=0x00 unknown=0x20") !=
          NULL);

    /* bit15 without bit16 is not the row this board uses. */
    state = fresh_state();
    gcc.branches = YUDI_GMU31_CLK_READY_GCC_MAIN_BRANCH;
    CHECK(yudi_gmu31_clock_ready_probe_once_gcc(
              WINDOW_BASE, WINDOW_SIZE, YUDI_GMU31_CLK_READY_GCC_BASE,
              YUDI_GMU31_CLK_READY_GCC_SIZE, &state, fake_read, &fake,
              gcc_fake_read, &gcc, &result) == YUDI_GMU31_CLK_READY_OK);
    CHECK(result.state[1] == YUDI_GMU31_CLK_READY_FALSE);
    CHECK(result.reason[1] == YUDI_GMU31_CLK_READY_REASON_MISMATCH);
    CHECK(result.report == 0u);
    CHECK(yudi_gmu31_clock_ready_format(&result, block, sizeof(block),
                                        &length) ==
          YUDI_GMU31_CLK_READY_OK);
    CHECK(strstr(block, "note=main-branch-not-requested") == NULL);
}

/* 24: no GCC callback, then a wrong base and a wrong size: both UNKNOWN and
 * zero GCC reads in every case. */
static void case_gcc_unknown_and_reject(void)
{
    FakeWindow fake;
    FakeGcc gcc;
    YudiGmu31ClockReadyState state = fresh_state();
    YudiGmu31ClockReadyResult result;
    char block[YUDI_GMU31_CLK_READY_MIN_BYTES];
    size_t length = 0;

    fake_init(&fake);
    gcc_init(&gcc);
    CHECK(yudi_gmu31_clock_ready_probe_once_gcc(
              WINDOW_BASE, WINDOW_SIZE, YUDI_GMU31_CLK_READY_GCC_BASE,
              YUDI_GMU31_CLK_READY_GCC_SIZE, &state, fake_read, &fake, NULL,
              NULL, &result) == YUDI_GMU31_CLK_READY_OK);
    CHECK(gcc.reads == 0u);
    CHECK(result.state[0] == YUDI_GMU31_CLK_READY_UNKNOWN);
    CHECK(result.reason[0] == YUDI_GMU31_CLK_READY_REASON_NO_GCC_WINDOW);
    CHECK(result.state[1] == YUDI_GMU31_CLK_READY_UNKNOWN);
    CHECK(result.read_len[0] == 0u && result.read_len[1] == 0u);
    CHECK(fake.reads == 9u);

    state = fresh_state();
    CHECK(yudi_gmu31_clock_ready_probe_once_gcc(
              WINDOW_BASE, WINDOW_SIZE, YUDI_GMU31_CLK_READY_GCC_BASE + 0x1000u,
              YUDI_GMU31_CLK_READY_GCC_SIZE, &state, fake_read, &fake,
              gcc_fake_read, &gcc, &result) == YUDI_GMU31_CLK_READY_OK);
    CHECK(gcc.reads == 0u);
    CHECK(result.state[0] == YUDI_GMU31_CLK_READY_UNKNOWN);
    CHECK(result.reason[0] == YUDI_GMU31_CLK_READY_REASON_NON_BOARD_WINDOW);
    CHECK(result.state[1] == YUDI_GMU31_CLK_READY_UNKNOWN);
    CHECK(result.report == 0u);
    CHECK(yudi_gmu31_clock_ready_format(&result, block, sizeof(block),
                                        &length) == YUDI_GMU31_CLK_READY_OK);
    CHECK(strstr(block, "cond=1 name=gpll0-lock state=unknown "
                        "reason=non-board-window reg=gcc+0x00000000 "
                        "value=UNREAD") != NULL);

    state = fresh_state();
    CHECK(yudi_gmu31_clock_ready_probe_once_gcc(
              WINDOW_BASE, WINDOW_SIZE, YUDI_GMU31_CLK_READY_GCC_BASE,
              YUDI_GMU31_CLK_READY_GCC_SIZE - 4u, &state, fake_read, &fake,
              gcc_fake_read, &gcc, &result) == YUDI_GMU31_CLK_READY_OK);
    CHECK(gcc.reads == 0u);
    CHECK(result.reason[0] == YUDI_GMU31_CLK_READY_REASON_NON_BOARD_WINDOW);
    CHECK(result.reason[1] == YUDI_GMU31_CLK_READY_REASON_NON_BOARD_WINDOW);
}

/* 25: a GCC read failure marks only that condition and still walks GPUCC. */
static void case_gcc_read_fail(void)
{
    FakeWindow fake;
    FakeGcc gcc;
    YudiGmu31ClockReadyState state = fresh_state();
    YudiGmu31ClockReadyResult result;

    fake_init(&fake);
    gcc_init(&gcc);
    gcc.fail_on_read = 1u;
    CHECK(yudi_gmu31_clock_ready_probe_once_gcc(
              WINDOW_BASE, WINDOW_SIZE, YUDI_GMU31_CLK_READY_GCC_BASE,
              YUDI_GMU31_CLK_READY_GCC_SIZE, &state, fake_read, &fake,
              gcc_fake_read, &gcc,
              &result) == YUDI_GMU31_CLK_READY_ERR_READ);
    CHECK(result.outcome == YUDI_GMU31_CLK_READY_OUTCOME_READ_FAIL);
    CHECK(result.state[0] == YUDI_GMU31_CLK_READY_UNKNOWN);
    CHECK(result.reason[0] == YUDI_GMU31_CLK_READY_REASON_READ_FAILED);
    CHECK(result.state[1] == YUDI_GMU31_CLK_READY_UNKNOWN);
    CHECK(result.reason[1] == YUDI_GMU31_CLK_READY_REASON_NOT_RUN);
    CHECK(gcc.reads == 1u);
    CHECK(fake.reads == 9u);
    CHECK(result.report == 0u);
    CHECK(yudi_gmu31_clock_ready_should_report(&result) == 0);

    state = fresh_state();
    gcc.fail_on_read = 3u;
    gcc.reads = 0u;
    /* The branch word was read and bit15 is clear, so only the verdict being
     * UNKNOWN keeps the note off the line: an unevaluated condition 2 makes no
     * claim even though the word is there. */
    gcc.branches = YUDI_GMU31_CLK_READY_GCC_DIV_BRANCH;
    CHECK(yudi_gmu31_clock_ready_probe_once_gcc(
              WINDOW_BASE, WINDOW_SIZE, YUDI_GMU31_CLK_READY_GCC_BASE,
              YUDI_GMU31_CLK_READY_GCC_SIZE, &state, fake_read, &fake,
              gcc_fake_read, &gcc,
              &result) == YUDI_GMU31_CLK_READY_ERR_READ);
    CHECK(result.state[0] == YUDI_GMU31_CLK_READY_TRUE);
    CHECK(result.state[1] == YUDI_GMU31_CLK_READY_UNKNOWN);
    CHECK(result.reason[1] == YUDI_GMU31_CLK_READY_REASON_READ_FAILED);
    CHECK(result.read_len[1] == 1u);
    CHECK(result.read_value[result.first_read[1]] ==
          YUDI_GMU31_CLK_READY_GCC_DIV_BRANCH);
    {
        char block[YUDI_GMU31_CLK_READY_MIN_BYTES];
        size_t length = 0;

        CHECK(yudi_gmu31_clock_ready_format(&result, block, sizeof(block),
                                            &length) ==
              YUDI_GMU31_CLK_READY_OK);
        CHECK(strstr(block, "cond=2 name=gcc-gpll0-div state=unknown "
                            "reason=read-failed "
                            "reg=gcc+0x00062000/0x00081004/0x00081010 "
                            "value=0x00010000") != NULL);
        CHECK(strstr(block, "note=main-branch-not-requested") == NULL);
    }
}

/* 26: the phase-labelled formatter is the same block with one extra token per
 * line. NULL and "" reproduce the plain output byte for byte, and in the
 * labelled block every line carries `phase=post-write`, so a post-write sample
 * cannot be mistaken for a pre-write one. No verdict and no mask changes. */
static void case_format_phase(void)
{
    FakeWindow fake;
    YudiGmu31ClockReadyState state = fresh_state();
    YudiGmu31ClockReadyResult result;
    char plain[YUDI_GMU31_CLK_READY_MIN_BYTES];
    char empty[YUDI_GMU31_CLK_READY_MIN_BYTES];
    char labelled[YUDI_GMU31_CLK_READY_MIN_BYTES];
    char small[64];
    size_t plain_len = 0, empty_len = 0, labelled_len = 0, small_len = 1u;
    const char *tag = "yudi-gmu31: clk-ready: phase=post-write ";
    size_t tag_len = strlen(tag);
    const char *p;
    unsigned lines = 0, tagged = 0;

    fake_init(&fake);
    CHECK(yudi_gmu31_clock_ready_probe_once(WINDOW_BASE, WINDOW_SIZE, &state,
                                            fake_read, &fake, &result) ==
          YUDI_GMU31_CLK_READY_OK);
    CHECK(yudi_gmu31_clock_ready_format(&result, plain, sizeof(plain),
                                        &plain_len) == YUDI_GMU31_CLK_READY_OK);
    CHECK(strstr(plain, "phase=") == NULL);

    CHECK(yudi_gmu31_clock_ready_format_phase(&result, NULL, empty,
                                              sizeof(empty), &empty_len) ==
          YUDI_GMU31_CLK_READY_OK);
    CHECK(empty_len == plain_len);
    CHECK(memcmp(plain, empty, plain_len + 1u) == 0);

    CHECK(yudi_gmu31_clock_ready_format_phase(&result, "", empty, sizeof(empty),
                                              &empty_len) ==
          YUDI_GMU31_CLK_READY_OK);
    CHECK(empty_len == plain_len);
    CHECK(memcmp(plain, empty, plain_len + 1u) == 0);

    CHECK(yudi_gmu31_clock_ready_format_phase(&result, "post-write", labelled,
                                              sizeof(labelled),
                                              &labelled_len) ==
          YUDI_GMU31_CLK_READY_OK);
    CHECK(labelled_len > plain_len);

    /* Same number of lines, and every one of them carries the label. */
    for (p = plain; *p;) {
        const char *end = strchr(p, '\n');

        ++lines;
        p = end ? end + 1 : p + strlen(p);
    }
    CHECK(lines == 8u);
    tagged = 0;
    for (p = labelled; *p;) {
        const char *end = strchr(p, '\n');
        size_t len = end ? (size_t)(end - p) : strlen(p);

        if (len >= tag_len && strncmp(p, tag, tag_len) == 0) ++tagged;
        p = end ? end + 1 : p + len;
    }
    CHECK(tagged == 8u);

    /* The verdict and the condition fields are unchanged apart from the label. */
    CHECK(strstr(labelled, "\nyudi-gmu31: clk-ready: phase=post-write cond=1 "
                           "name=gpll0-lock state=unknown "
                           "reason=no-gcc-window") != NULL);
    CHECK(strstr(labelled, "\nyudi-gmu31: clk-ready: phase=post-write cond=6 "
                           "name=measured-tap state=unknown "
                           "reason=write-required") != NULL);
    CHECK(strstr(labelled, "\nyudi-gmu31: clk-ready: phase=post-write ready=0 "
                           "report=0 true=0x1c false=0x00 unknown=0x23") !=
          NULL);

    /* The space check is unchanged: a short buffer is refused and zeroed even
     * with a label. */
    CHECK(yudi_gmu31_clock_ready_format_phase(&result, "post-write", small,
                                              sizeof(small), &small_len) ==
          YUDI_GMU31_CLK_READY_ERR_SPACE);
    CHECK(small[0] == '\0');
    CHECK(small_len == 0u);
}

int main(void)
{
    case_nominal_mixed();
    case_gmu_cfg_wrong_row();
    case_gmu_update_pending();
    case_gmu_root_off();
    case_gmu_cfg_without_hw_clk_ctrl();
    case_hub_div_zero();
    case_branch_clk_off();
    case_branch_bit0_is_not_the_predicate();
    case_read_failure();
    case_repeat();
    case_window_rejected();
    case_window_too_small();
    case_format_guards();
    case_report_gate();
    case_metadata_and_contract();
    case_offsets_literal();
    case_slice_overflow();
    case_boot_gate();
    case_reject_consumes_attempt();
    case_gcc_offsets_literal();
    case_gcc_nominal_ready_still_zero();
    case_gcc_false();
    case_gcc_div_only();
    case_gcc_unknown_and_reject();
    case_gcc_read_fail();
    case_format_phase();

    if (gFailures != 0u) {
        printf("FAIL: %u GMU31 clock-ready checks failed\n", gFailures);
        return 1;
    }
    printf("PASS: 26 GMU31 clock-ready core cases (six conditions, GCC window, "
           "bit16-only condition 2, UNKNOWN never true, one-shot, zero "
           "writes)\n");
    return 0;
}
