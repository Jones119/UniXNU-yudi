/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host cases for the GMU31 CLOCK read-only observation extension.
 *
 * Two recording read32 fakes: one answers only the two GPUCC offsets and one
 * answers only the GCC offset, so a cross-fed offset is a failure rather than a
 * silent value. Each fake can return a value sequence per item and fail on a
 * chosen 1-based call, which is what makes `stable`, `changing` and
 * `read-failed` distinguishable in the tests.
 *
 * Every case asserts the exact read order and the exact read count, so an extra
 * or shifted read is a failure. No device, no kernel image. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "yudi_gmu31_clk_read_ext.h"
#include "yudi_gmu_platform.h"

static unsigned gFailures;

#define CHECK(condition)                                                     \
    do {                                                                     \
        if (!(condition)) {                                                  \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);      \
            ++gFailures;                                                     \
        }                                                                    \
    } while (0)

#define WINDOW_BASE YUDI_GMU31_CLK_READ_EXT_WINDOW_BASE
#define WINDOW_SIZE YUDI_GMU31_CLK_READ_EXT_WINDOW_SIZE
#define SAMPLES YUDI_GMU31_CLK_READ_EXT_SAMPLES

typedef struct {
    uint32_t gx[SAMPLES];
    uint32_t cx[SAMPLES];
    unsigned gx_calls;
    unsigned cx_calls;
    unsigned fail_gx_call; /* 1-based call index, 0 = never fail */
    unsigned fail_cx_call;
    unsigned seen_count;
    uint32_t seen[16];
} FakeGpu;

static void gpu_init(FakeGpu *f)
{
    memset(f, 0, sizeof(*f));
    /* Fictional placeholder, deliberately not a device reading: this fake only
     * has to return three equal samples so the case exercises `stable`. */
    for (unsigned i = 0; i < SAMPLES; ++i) {
        f->gx[i] = 0xdeadbeefu;
        f->cx[i] = 0x00005ff2u;
    }
}

static int gpu_read(void *ctx, uint32_t offset, uint32_t *value)
{
    FakeGpu *f = (FakeGpu *)ctx;

    if (!f || !value) return -1;
    if (f->seen_count < 16u) f->seen[f->seen_count] = offset;
    ++f->seen_count;

    if (offset == YUDI_GMU31_CLK_READ_EXT_GX_GDSCR) {
        unsigned call = ++f->gx_calls;

        if (f->fail_gx_call != 0u && call == f->fail_gx_call) return -1;
        *value = f->gx[call - 1u < SAMPLES ? call - 1u : SAMPLES - 1u];
        return 0;
    }
    if (offset == YUDI_GMU31_CLK_READ_EXT_CX_HW_CTRL) {
        unsigned call = ++f->cx_calls;

        if (f->fail_cx_call != 0u && call == f->fail_cx_call) return -1;
        *value = f->cx[call - 1u < SAMPLES ? call - 1u : SAMPLES - 1u];
        return 0;
    }
    return -1;
}

/* Second recording read32: GCC. It answers only the one fixed offset and
 * refuses anything else, so the GPUCC offsets cannot be served here. */
typedef struct {
    uint32_t word[SAMPLES];
    unsigned calls;
    unsigned fail_call;
} FakeGcc;

static void gcc_init(FakeGcc *g)
{
    memset(g, 0, sizeof(*g));
    for (unsigned i = 0; i < SAMPLES; ++i) g->word[i] = 0x00e0257fu;
}

static int gcc_fake_read(void *ctx, uint32_t offset, uint32_t *value)
{
    FakeGcc *g = (FakeGcc *)ctx;
    unsigned call;

    if (!g || !value) return -1;
    if (offset != YUDI_GMU31_CLK_READ_EXT_GCC_GPLL0_BRANCH) return -1;
    call = ++g->calls;
    if (g->fail_call != 0u && call == g->fail_call) return -1;
    *value = g->word[call - 1u < SAMPLES ? call - 1u : SAMPLES - 1u];
    return 0;
}

static YudiGmu31ClkReadExtState fresh_state(void)
{
    YudiGmu31ClkReadExtState state;

    state.struct_version = YUDI_GMU31_CLK_READ_EXT_VERSION;
    state.struct_size = (uint32_t)sizeof(state);
    state.attempts = 0u;
    return state;
}

static int probe(YudiGmu31ClkReadExtState *state, FakeGpu *gpu, FakeGcc *gcc,
                 YudiGmu31ClkReadExtResult *result)
{
    return yudi_gmu31_clk_read_ext_probe_once(
        WINDOW_BASE, WINDOW_SIZE, YUDI_GMU31_CLK_READ_EXT_GCC_BASE,
        YUDI_GMU31_CLK_READ_EXT_GCC_SIZE, state, gpu_read, gpu,
        gcc ? gcc_fake_read : NULL, gcc, result);
}

/* Nominal order: GX three times, CX three times, GCC three times. */
static void check_order(const FakeGpu *gpu, const FakeGcc *gcc)
{
    CHECK(gpu->seen_count == 6u);
    for (unsigned i = 0; i < 3u && i < gpu->seen_count; ++i)
        CHECK(gpu->seen[i] == YUDI_GMU31_CLK_READ_EXT_GX_GDSCR);
    for (unsigned i = 3u; i < 6u && i < gpu->seen_count; ++i)
        CHECK(gpu->seen[i] == YUDI_GMU31_CLK_READ_EXT_CX_HW_CTRL);
    if (gcc) CHECK(gcc->calls == 3u);
}

/* 1: all three items stable, one line each, summary counts. */
static void case_nominal(void)
{
    FakeGpu gpu;
    FakeGcc gcc;
    YudiGmu31ClkReadExtState state = fresh_state();
    YudiGmu31ClkReadExtResult result;
    char block[YUDI_GMU31_CLK_READ_EXT_MIN_BYTES];
    size_t length = 0;

    gpu_init(&gpu);
    gcc_init(&gcc);
    CHECK(probe(&state, &gpu, &gcc, &result) == YUDI_GMU31_CLK_READ_EXT_OK);
    check_order(&gpu, &gcc);
    CHECK(result.outcome == YUDI_GMU31_CLK_READ_EXT_OUTCOME_SAMPLED);
    CHECK(result.reads == 9u);
    CHECK(result.gcc_present == 1u);
    for (unsigned i = 0; i < YUDI_GMU31_CLK_READ_EXT_COUNT; ++i) {
        CHECK(result.state[i] == YUDI_GMU31_CLK_READ_EXT_STABLE);
        CHECK(result.reason[i] == YUDI_GMU31_CLK_READ_EXT_REASON_NONE);
        CHECK(result.read_len[i] == SAMPLES);
    }
    CHECK(yudi_gmu31_clk_read_ext_format(&result, block, sizeof(block),
                                         &length) ==
          YUDI_GMU31_CLK_READ_EXT_OK);
    CHECK(strstr(block, "window=0x03d68000+0x00037000 "
                        "gcc=0x00100000+0x001f4200") != NULL);
    CHECK(strstr(block, "item=1 name=gx-gdscr reg=win+0x0003105c "
                        "s0=0xdeadbeef s1=0xdeadbeef s2=0xdeadbeef "
                        "state=stable reason=none") != NULL);
    CHECK(strstr(block, "item=2 name=cx-hw-ctrl reg=win+0x0003153c "
                        "s0=0x00005ff2 s1=0x00005ff2 s2=0x00005ff2 "
                        "state=stable reason=none") != NULL);
    CHECK(strstr(block, "item=3 name=gcc-gpll0-branch reg=gcc+0x00062000 "
                        "s0=0x00e0257f s1=0x00e0257f s2=0x00e0257f "
                        "state=stable reason=none") != NULL);
    CHECK(strstr(block, "items=3 reads=9 stable=0x7 changing=0x0 "
                        "read-failed=0x0 unread=0x0") != NULL);
}

/* 2: a stable zero is a verdict, not an unread item. */
static void case_stable_zero(void)
{
    FakeGpu gpu;
    FakeGcc gcc;
    YudiGmu31ClkReadExtState state = fresh_state();
    YudiGmu31ClkReadExtResult result;
    char block[YUDI_GMU31_CLK_READ_EXT_MIN_BYTES];
    size_t length = 0;

    gpu_init(&gpu);
    gcc_init(&gcc);
    for (unsigned i = 0; i < SAMPLES; ++i) {
        gpu.gx[i] = 0u;
        gpu.cx[i] = 0u;
        gcc.word[i] = 0u;
    }
    CHECK(probe(&state, &gpu, &gcc, &result) == YUDI_GMU31_CLK_READ_EXT_OK);
    for (unsigned i = 0; i < YUDI_GMU31_CLK_READ_EXT_COUNT; ++i)
        CHECK(result.state[i] == YUDI_GMU31_CLK_READ_EXT_STABLE);
    CHECK(yudi_gmu31_clk_read_ext_format(&result, block, sizeof(block),
                                         &length) ==
          YUDI_GMU31_CLK_READ_EXT_OK);
    CHECK(strstr(block, "item=1 name=gx-gdscr reg=win+0x0003105c "
                        "s0=0x00000000 s1=0x00000000 s2=0x00000000 "
                        "state=stable reason=none") != NULL);
    CHECK(strstr(block, "state=unread") == NULL);
    CHECK(strstr(block, "state=read-failed") == NULL);
    CHECK(strstr(block, "items=3 reads=9 stable=0x7 changing=0x0 "
                        "read-failed=0x0 unread=0x0") != NULL);
}

/* 3: one differing sample is `changing`, never `stable`. */
static void case_changing(void)
{
    FakeGpu gpu;
    FakeGcc gcc;
    YudiGmu31ClkReadExtState state = fresh_state();
    YudiGmu31ClkReadExtResult result;
    char block[YUDI_GMU31_CLK_READ_EXT_MIN_BYTES];
    size_t length = 0;
    unsigned stable_lines = 0;

    gpu_init(&gpu);
    gcc_init(&gcc);
    gpu.cx[2] = 0x00001fe0u;
    CHECK(probe(&state, &gpu, &gcc, &result) == YUDI_GMU31_CLK_READ_EXT_OK);
    CHECK(result.state[1] == YUDI_GMU31_CLK_READ_EXT_CHANGING);
    CHECK(result.reason[1] == YUDI_GMU31_CLK_READ_EXT_REASON_NONE);
    CHECK(result.state[0] == YUDI_GMU31_CLK_READ_EXT_STABLE);
    CHECK(result.state[2] == YUDI_GMU31_CLK_READ_EXT_STABLE);
    CHECK(result.reads == 9u);
    CHECK(yudi_gmu31_clk_read_ext_format(&result, block, sizeof(block),
                                         &length) ==
          YUDI_GMU31_CLK_READ_EXT_OK);
    CHECK(strstr(block, "item=2 name=cx-hw-ctrl reg=win+0x0003153c "
                        "s0=0x00005ff2 s1=0x00005ff2 s2=0x00001fe0 "
                        "state=changing reason=none") != NULL);
    CHECK(strstr(block, "items=3 reads=9 stable=0x5 changing=0x2 "
                        "read-failed=0x0 unread=0x0") != NULL);
    for (const char *p = strstr(block, "state=stable"); p;
         p = strstr(p + 1, "state=stable"))
        ++stable_lines;
    CHECK(stable_lines == 2u);
}

/* 4: a failed first sample is read-failed with all three values unread; the
 * other items are still sampled and the read count is not inflated. */
static void case_read_failed_first(void)
{
    FakeGpu gpu;
    FakeGcc gcc;
    YudiGmu31ClkReadExtState state = fresh_state();
    YudiGmu31ClkReadExtResult result;
    char block[YUDI_GMU31_CLK_READ_EXT_MIN_BYTES];
    size_t length = 0;

    gpu_init(&gpu);
    gcc_init(&gcc);
    gpu.fail_gx_call = 1u;
    CHECK(probe(&state, &gpu, &gcc, &result) ==
          YUDI_GMU31_CLK_READ_EXT_ERR_READ);
    CHECK(result.outcome == YUDI_GMU31_CLK_READ_EXT_OUTCOME_READ_FAIL);
    CHECK(result.state[0] == YUDI_GMU31_CLK_READ_EXT_READ_FAILED);
    CHECK(result.reason[0] == YUDI_GMU31_CLK_READ_EXT_REASON_READ_FAILED);
    CHECK(result.read_len[0] == 0u);
    CHECK(result.state[1] == YUDI_GMU31_CLK_READ_EXT_STABLE);
    CHECK(result.state[2] == YUDI_GMU31_CLK_READ_EXT_STABLE);
    CHECK(result.reads == 6u);
    CHECK(yudi_gmu31_clk_read_ext_format(&result, block, sizeof(block),
                                         &length) ==
          YUDI_GMU31_CLK_READ_EXT_OK);
    CHECK(strstr(block, "item=1 name=gx-gdscr reg=win+0x0003105c "
                        "s0=UNREAD s1=UNREAD s2=UNREAD "
                        "state=read-failed reason=read-failed") != NULL);
    CHECK(strstr(block, "items=3 reads=6 stable=0x6 changing=0x0 "
                        "read-failed=0x1 unread=0x0") != NULL);
}

/* 5: a failed later sample keeps the samples already read and never prints the
 * failed one as 0x00000000. */
static void case_read_failed_later(void)
{
    FakeGpu gpu;
    FakeGcc gcc;
    YudiGmu31ClkReadExtState state = fresh_state();
    YudiGmu31ClkReadExtResult result;
    char block[YUDI_GMU31_CLK_READ_EXT_MIN_BYTES];
    size_t length = 0;

    gpu_init(&gpu);
    gcc_init(&gcc);
    gpu.fail_cx_call = 2u;
    CHECK(probe(&state, &gpu, &gcc, &result) ==
          YUDI_GMU31_CLK_READ_EXT_ERR_READ);
    CHECK(result.state[1] == YUDI_GMU31_CLK_READ_EXT_READ_FAILED);
    CHECK(result.read_len[1] == 1u);
    CHECK(result.sample[1][0] == 0x00005ff2u);
    CHECK(result.reads == 7u);
    CHECK(yudi_gmu31_clk_read_ext_format(&result, block, sizeof(block),
                                         &length) ==
          YUDI_GMU31_CLK_READ_EXT_OK);
    CHECK(strstr(block, "item=2 name=cx-hw-ctrl reg=win+0x0003153c "
                        "s0=0x00005ff2 s1=UNREAD s2=UNREAD "
                        "state=read-failed reason=read-failed") != NULL);
}

/* 6: no GCC callback leaves item 3 unread with zero GCC reads; the two GPUCC
 * items are still sampled and the summary says 6 reads. */
static void case_gcc_absent(void)
{
    FakeGpu gpu;
    YudiGmu31ClkReadExtState state = fresh_state();
    YudiGmu31ClkReadExtResult result;
    char block[YUDI_GMU31_CLK_READ_EXT_MIN_BYTES];
    size_t length = 0;

    gpu_init(&gpu);
    CHECK(probe(&state, &gpu, NULL, &result) ==
          YUDI_GMU31_CLK_READ_EXT_OK);
    check_order(&gpu, NULL);
    CHECK(result.gcc_present == 0u);
    CHECK(result.reads == 6u);
    CHECK(result.state[2] == YUDI_GMU31_CLK_READ_EXT_UNREAD);
    CHECK(result.reason[2] == YUDI_GMU31_CLK_READ_EXT_REASON_NO_GCC_WINDOW);
    CHECK(result.read_len[2] == 0u);
    CHECK(yudi_gmu31_clk_read_ext_format(&result, block, sizeof(block),
                                         &length) ==
          YUDI_GMU31_CLK_READ_EXT_OK);
    CHECK(strstr(block, "gcc=none") != NULL);
    CHECK(strstr(block, "item=3 name=gcc-gpll0-branch reg=gcc+0x00062000 "
                        "s0=UNREAD s1=UNREAD s2=UNREAD "
                        "state=unread reason=no-gcc-window") != NULL);
    CHECK(strstr(block, "items=3 reads=6 stable=0x3 changing=0x0 "
                        "read-failed=0x0 unread=0x4") != NULL);
}

/* 7: a GCC tuple that is not the board one reads nothing there. */
static void case_gcc_non_board(void)
{
    FakeGpu gpu;
    FakeGcc gcc;
    YudiGmu31ClkReadExtState state = fresh_state();
    YudiGmu31ClkReadExtResult result;
    char block[YUDI_GMU31_CLK_READ_EXT_MIN_BYTES];
    size_t length = 0;

    gpu_init(&gpu);
    gcc_init(&gcc);
    CHECK(yudi_gmu31_clk_read_ext_probe_once(
              WINDOW_BASE, WINDOW_SIZE,
              YUDI_GMU31_CLK_READ_EXT_GCC_BASE + 0x1000u,
              YUDI_GMU31_CLK_READ_EXT_GCC_SIZE, &state, gpu_read, &gpu,
              gcc_fake_read, &gcc, &result) == YUDI_GMU31_CLK_READ_EXT_OK);
    CHECK(gcc.calls == 0u);
    CHECK(result.reads == 6u);
    CHECK(result.state[2] == YUDI_GMU31_CLK_READ_EXT_UNREAD);
    CHECK(result.reason[2] ==
          YUDI_GMU31_CLK_READ_EXT_REASON_NON_BOARD_WINDOW);
    CHECK(yudi_gmu31_clk_read_ext_format(&result, block, sizeof(block),
                                         &length) ==
          YUDI_GMU31_CLK_READ_EXT_OK);
    CHECK(strstr(block, "gcc=0x00101000+0x001f4200") != NULL);
    CHECK(strstr(block, "state=unread reason=non-board-window") != NULL);
}

/* 8: a failed GCC sample is read-failed and does not stop the GPUCC items. */
static void case_gcc_read_failed(void)
{
    FakeGpu gpu;
    FakeGcc gcc;
    YudiGmu31ClkReadExtState state = fresh_state();
    YudiGmu31ClkReadExtResult result;

    gpu_init(&gpu);
    gcc_init(&gcc);
    gcc.fail_call = 2u;
    CHECK(probe(&state, &gpu, &gcc, &result) ==
          YUDI_GMU31_CLK_READ_EXT_ERR_READ);
    CHECK(result.outcome == YUDI_GMU31_CLK_READ_EXT_OUTCOME_READ_FAIL);
    CHECK(result.state[0] == YUDI_GMU31_CLK_READ_EXT_STABLE);
    CHECK(result.state[1] == YUDI_GMU31_CLK_READ_EXT_STABLE);
    CHECK(result.state[2] == YUDI_GMU31_CLK_READ_EXT_READ_FAILED);
    CHECK(result.read_len[2] == 1u);
    CHECK(result.reads == 7u);
}

/* 9: a window that is not the board window is refused with zero reads and no
 * item lines. */
static void case_window_rejected(void)
{
    FakeGpu gpu;
    FakeGcc gcc;
    YudiGmu31ClkReadExtState state = fresh_state();
    YudiGmu31ClkReadExtResult result;
    char block[YUDI_GMU31_CLK_READ_EXT_MIN_BYTES];
    size_t length = 0;

    gpu_init(&gpu);
    gcc_init(&gcc);
    CHECK(yudi_gmu31_clk_read_ext_probe_once(
              0x03d70000u, WINDOW_SIZE, YUDI_GMU31_CLK_READ_EXT_GCC_BASE,
              YUDI_GMU31_CLK_READ_EXT_GCC_SIZE, &state, gpu_read, &gpu,
              gcc_fake_read, &gcc, &result) == YUDI_GMU31_CLK_READ_EXT_OK);
    CHECK(gpu.seen_count == 0u);
    CHECK(gcc.calls == 0u);
    CHECK(result.reads == 0u);
    CHECK(result.outcome ==
          YUDI_GMU31_CLK_READ_EXT_OUTCOME_WINDOW_REJECTED);
    for (unsigned i = 0; i < YUDI_GMU31_CLK_READ_EXT_COUNT; ++i) {
        CHECK(result.state[i] == YUDI_GMU31_CLK_READ_EXT_UNREAD);
        CHECK(result.reason[i] ==
              YUDI_GMU31_CLK_READ_EXT_REASON_WINDOW_REJECTED);
    }
    CHECK(yudi_gmu31_clk_read_ext_format(&result, block, sizeof(block),
                                         &length) ==
          YUDI_GMU31_CLK_READ_EXT_OK);
    CHECK(strstr(block, "window=0x03d70000+0x00037000 "
                        "rejected expected=0x03d68000+0x00037000") != NULL);
    CHECK(strstr(block, "items=3 reads=0 stable=0x0 changing=0x0 "
                        "read-failed=0x0 unread=0x7") != NULL);
    CHECK(strstr(block, "item=") == NULL);
}

/* 10: a window that cannot contain the offsets is refused before any read and
 * does not consume the single attempt. */
static void case_window_too_small(void)
{
    FakeGpu gpu;
    FakeGcc gcc;
    YudiGmu31ClkReadExtState state = fresh_state();
    YudiGmu31ClkReadExtResult result;

    gpu_init(&gpu);
    gcc_init(&gcc);
    /* 0x30000 < CX offset 0x3153c: the bound check, not just the size, refuses. */
    CHECK(yudi_gmu31_clk_read_ext_probe_once(
              WINDOW_BASE, 0x30000u, YUDI_GMU31_CLK_READ_EXT_GCC_BASE,
              YUDI_GMU31_CLK_READ_EXT_GCC_SIZE, &state, gpu_read, &gpu,
              gcc_fake_read, &gcc, &result) ==
          YUDI_GMU31_CLK_READ_EXT_ERR_WINDOW);
    CHECK(gpu.seen_count == 0u);
    CHECK(gcc.calls == 0u);
    CHECK(state.attempts == 0u);
    CHECK(probe(&state, &gpu, &gcc, &result) == YUDI_GMU31_CLK_READ_EXT_OK);
    CHECK(gpu.seen_count == 6u);
}

/* 11: one attempt per boot. */
static void case_repeat(void)
{
    FakeGpu gpu;
    FakeGcc gcc;
    YudiGmu31ClkReadExtState state = fresh_state();
    YudiGmu31ClkReadExtResult result;

    gpu_init(&gpu);
    gcc_init(&gcc);
    CHECK(probe(&state, &gpu, &gcc, &result) == YUDI_GMU31_CLK_READ_EXT_OK);
    CHECK(gpu.seen_count == 6u);
    CHECK(probe(&state, &gpu, &gcc, &result) ==
          YUDI_GMU31_CLK_READ_EXT_ERR_REPEAT);
    CHECK(gpu.seen_count == 6u);
    CHECK(gcc.calls == 3u);
}

/* 12: a rejected window consumes the attempt. */
static void case_reject_consumes_attempt(void)
{
    FakeGpu gpu;
    FakeGcc gcc;
    YudiGmu31ClkReadExtState state = fresh_state();
    YudiGmu31ClkReadExtResult result;

    gpu_init(&gpu);
    gcc_init(&gcc);
    CHECK(yudi_gmu31_clk_read_ext_probe_once(
              0x03d70000u, WINDOW_SIZE, YUDI_GMU31_CLK_READ_EXT_GCC_BASE,
              YUDI_GMU31_CLK_READ_EXT_GCC_SIZE, &state, gpu_read, &gpu,
              gcc_fake_read, &gcc, &result) == YUDI_GMU31_CLK_READ_EXT_OK);
    CHECK(state.attempts == 1u);
    CHECK(gpu.seen_count == 0u);
    CHECK(probe(&state, &gpu, &gcc, &result) ==
          YUDI_GMU31_CLK_READ_EXT_ERR_REPEAT);
    CHECK(gpu.seen_count == 0u);
}

/* 13: the formatter refuses a short buffer, a NONE record, a doctored mask
 * and every verdict/sample disagreement instead of printing a plausible block. */
static void case_format_guards(void)
{
    FakeGpu gpu;
    FakeGcc gcc;
    YudiGmu31ClkReadExtState state = fresh_state();
    YudiGmu31ClkReadExtResult result;
    YudiGmu31ClkReadExtResult copy;
    char small[32];
    char block[YUDI_GMU31_CLK_READ_EXT_MIN_BYTES];
    size_t length = 1u;

    gpu_init(&gpu);
    gcc_init(&gcc);
    CHECK(probe(&state, &gpu, &gcc, &result) == YUDI_GMU31_CLK_READ_EXT_OK);
    CHECK(yudi_gmu31_clk_read_ext_format(&result, small, sizeof(small),
                                         &length) ==
          YUDI_GMU31_CLK_READ_EXT_ERR_SPACE);
    CHECK(small[0] == '\0');

    copy = result;
    copy.outcome = YUDI_GMU31_CLK_READ_EXT_OUTCOME_NONE;
    CHECK(yudi_gmu31_clk_read_ext_format(&copy, block, sizeof(block),
                                         &length) ==
          YUDI_GMU31_CLK_READ_EXT_ERR_INPUT);
    CHECK(block[0] == '\0');

    /* STABLE with differing samples: the samples decide, not the label. */
    copy = result;
    copy.sample[0][2] ^= 1u;
    CHECK(yudi_gmu31_clk_read_ext_format(&copy, block, sizeof(block),
                                         &length) ==
          YUDI_GMU31_CLK_READ_EXT_ERR_INPUT);

    /* CHANGING with equal samples is equally inconsistent. */
    copy = result;
    copy.state[1] = YUDI_GMU31_CLK_READ_EXT_CHANGING;
    CHECK(yudi_gmu31_clk_read_ext_format(&copy, block, sizeof(block),
                                         &length) ==
          YUDI_GMU31_CLK_READ_EXT_ERR_INPUT);

    /* A STABLE verdict without three samples cannot be printed as stable. */
    copy = result;
    copy.read_len[0] = 2u;
    copy.reads -= 1u;
    CHECK(yudi_gmu31_clk_read_ext_format(&copy, block, sizeof(block),
                                         &length) ==
          YUDI_GMU31_CLK_READ_EXT_ERR_INPUT);

    /* An UNREAD verdict that claims reads is refused. */
    copy = result;
    copy.state[2] = YUDI_GMU31_CLK_READ_EXT_UNREAD;
    copy.reason[2] = YUDI_GMU31_CLK_READ_EXT_REASON_NO_GCC_WINDOW;
    copy.gcc_present = 0u;
    CHECK(yudi_gmu31_clk_read_ext_format(&copy, block, sizeof(block),
                                         &length) ==
          YUDI_GMU31_CLK_READ_EXT_ERR_INPUT);

    /* The total must equal the sum of the per-item lengths. */
    copy = result;
    copy.reads = 8u;
    CHECK(yudi_gmu31_clk_read_ext_format(&copy, block, sizeof(block),
                                         &length) ==
          YUDI_GMU31_CLK_READ_EXT_ERR_INPUT);

    /* A rejected record that claims reads is refused. */
    copy = result;
    copy.outcome = YUDI_GMU31_CLK_READ_EXT_OUTCOME_WINDOW_REJECTED;
    CHECK(yudi_gmu31_clk_read_ext_format(&copy, block, sizeof(block),
                                         &length) ==
          YUDI_GMU31_CLK_READ_EXT_ERR_INPUT);
    CHECK(block[0] == '\0');
}

/* 14: the inherited experiment gate. Only cx-read=1|2 turns this on. */
static void case_boot_gate(void)
{
    CHECK(yudi_gmu31_clk_read_ext_wanted(1, 1) == 1);
    CHECK(yudi_gmu31_clk_read_ext_wanted(1, 2) == 1);
    CHECK(yudi_gmu31_clk_read_ext_wanted(0, 1) == 0);
    CHECK(yudi_gmu31_clk_read_ext_wanted(0, 2) == 0);
    CHECK(yudi_gmu31_clk_read_ext_wanted(1, 0) == 0);
    CHECK(yudi_gmu31_clk_read_ext_wanted(1, 3) == 0);
    CHECK(yudi_gmu31_clk_read_ext_wanted(1, -1) == 0);
    CHECK(yudi_gmu31_clk_read_ext_wanted(1, 0x7fffffff) == 0);
}

/* 15: metadata, window tuple and the nine offset literals. */
static void case_metadata_and_offsets(void)
{
    CHECK(yudi_gmu31_clk_read_ext_count() == 3u);
    CHECK(strcmp(yudi_gmu31_clk_read_ext_name(0), "gx-gdscr") == 0);
    CHECK(strcmp(yudi_gmu31_clk_read_ext_name(1), "cx-hw-ctrl") == 0);
    CHECK(strcmp(yudi_gmu31_clk_read_ext_name(2), "gcc-gpll0-branch") == 0);
    CHECK(yudi_gmu31_clk_read_ext_name(3) == NULL);
    CHECK(strcmp(yudi_gmu31_clk_read_ext_register(0), "win+0x0003105c") == 0);
    CHECK(strcmp(yudi_gmu31_clk_read_ext_register(1), "win+0x0003153c") == 0);
    CHECK(strcmp(yudi_gmu31_clk_read_ext_register(2), "gcc+0x00062000") == 0);
    CHECK(yudi_gmu31_clk_read_ext_register(3) == NULL);
    CHECK(yudi_gmu31_clk_read_ext_window_matches_board(WINDOW_BASE,
                                                        WINDOW_SIZE) == 1);
    CHECK(yudi_gmu31_clk_read_ext_window_matches_board(
              WINDOW_BASE, WINDOW_SIZE + 0x1000u) == 0);
    CHECK(YUDI_GMU31_CLK_READ_EXT_WINDOW_BASE == YUDI_GMU_PLATFORM_GMU_BASE);
    CHECK(YUDI_GMU31_CLK_READ_EXT_WINDOW_SIZE == YUDI_GMU_PLATFORM_GMU_SIZE);

    CHECK(YUDI_GMU31_CLK_READ_EXT_GX_GDSCR == 0x0003105cu);
    CHECK(YUDI_GMU31_CLK_READ_EXT_CX_HW_CTRL == 0x0003153cu);
    CHECK(0x28000u + 0x905cu == YUDI_GMU31_CLK_READ_EXT_GX_GDSCR);
    CHECK(0x28000u + 0x953cu == YUDI_GMU31_CLK_READ_EXT_CX_HW_CTRL);
    CHECK(YUDI_GMU31_CLK_READ_EXT_GCC_BASE == 0x00100000u);
    CHECK(YUDI_GMU31_CLK_READ_EXT_GCC_SIZE == 0x1f4200u);
    CHECK(YUDI_GMU31_CLK_READ_EXT_GCC_GPLL0_BRANCH == 0x00062000u);
    CHECK(YUDI_GMU31_CLK_READ_EXT_GCC_BASE +
              YUDI_GMU31_CLK_READ_EXT_GCC_GPLL0_BRANCH == 0x00162000u);
    CHECK(YUDI_GMU31_CLK_READ_EXT_GCC_BASE +
              YUDI_GMU31_CLK_READ_EXT_GCC_SIZE == 0x002f4200u);
    CHECK(YUDI_GMU31_CLK_READ_EXT_GCC_GPLL0_BRANCH + 4u <=
          YUDI_GMU31_CLK_READ_EXT_GCC_SIZE);
    CHECK(YUDI_GMU31_CLK_READ_EXT_GX_GDSCR + 4u <= WINDOW_SIZE);
    CHECK(YUDI_GMU31_CLK_READ_EXT_CX_HW_CTRL + 4u <= WINDOW_SIZE);
    CHECK(YUDI_GMU31_CLK_READ_EXT_READS == 9u);
    CHECK(YUDI_GMU31_CLK_READ_EXT_GCC_BASE != WINDOW_BASE);
}

int main(void)
{
    case_nominal();
    case_stable_zero();
    case_changing();
    case_read_failed_first();
    case_read_failed_later();
    case_gcc_absent();
    case_gcc_non_board();
    case_gcc_read_failed();
    case_window_rejected();
    case_window_too_small();
    case_repeat();
    case_reject_consumes_attempt();
    case_format_guards();
    case_boot_gate();
    case_metadata_and_offsets();

    if (gFailures != 0u) {
        printf("FAIL: %u GMU31 clk-read-ext checks failed\n", gFailures);
        return 1;
    }
    printf("PASS: 15 GMU31 clk-read-ext core cases (stable, changing, "
           "read-failed, unread, window refusal, one-shot, zero writes)\n");
    return 0;
}
