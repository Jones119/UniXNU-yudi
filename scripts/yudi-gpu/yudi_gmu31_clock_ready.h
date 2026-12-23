/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 CLOCK owner readiness producer (freestanding, host-testable).
 *
 * One question: can the CLOCK owner prove, from read-only observations inside
 * the already-resolved GMU window and the board GCC window, that the GPUCC
 * roots and branches work at the platform-declared rates? The answer decides
 * whether this module may call yudi_gmu31_ready_report(YUDI_GMU31_READY_CLOCK).
 * It never enables a clock, votes a parent, programs an RCG or writes a bit.
 *
 * Read-only shape (the contract the anti-forgery rule `clock-ready-write`
 * enforces):
 *
 *   - the only callback type is a window-relative read32; there is no write
 *     and no delay callback, so a sequence that must wait cannot be expressed;
 *   - no global or static writable state: the one-shot word and the result
 *     live in caller storage;
 *   - every read offset is validated against its window before the first read;
 *     a window that cannot contain them is refused with no read;
 *   - exactly two windows exist, both board constants: the resolved GMU window
 *     and GCC 0x00100000+0x1f4200 from the stock DTB clock-controller@100000
 *     node. Any other GCC tuple is UNKNOWN(non-board-window) with zero reads;
 *   - one attempt per boot: a failure is retained, never retried.
 *
 * The six conditions are the ones recorded in
 * docs/gpu-stage31-clk-branch-gap.md §6. Each one is TRUE, FALSE or UNKNOWN,
 * and UNKNOWN is never folded into FALSE or into 0:
 *
 *   1 gpll0-lock      GCC +0x0 bit31: GPLL0 MODE locked. The name says lock, not
 *                     parent: only MODE bit31 is judged. L (+0x10), ALPHA
 *                     (+0x14) and the vote register are outside the read list
 *                     and are never decoded, so a lock is not a parent state
 *                     and not a rate. No GCC window -> UNKNOWN(no-gcc-window).
 *   2 gcc-gpll0-div   GCC +0x62000 bit16 set: the out_main_div GPU GPLL0
 *                     branch is requested (decision §4.1). bit15
 *                     (out_main) is still sampled and printed but never
 *                     decides the verdict; when condition 2 reached TRUE or
 *                     FALSE and bit15 is clear the log appends
 *                     `note=main-branch-not-requested`. An UNKNOWN condition 2
 *                     (no/refused GCC window, or a read failure) never carries
 *                     the note. That is a request, not
 *                     a running clock (BRANCH_HALT_DELAY has no readiness
 *                     bit). +0x81004 and +0x81010 are printed as observations
 *                     only; their on/off bit is not proven on yudi, so they
 *                     never decide the verdict.
 *                     No GCC window -> UNKNOWN(no-gcc-window).
 *   3 gmu-rcg         GMU RCG CMD/CFG settled on the 200 MHz row
 *                     (src_sel 6, pre_div_raw 2, HW_CLK_CTRL, UPDATE clear,
 *                     ROOT_OFF clear).
 *   4 hub-rcg         HUB RCG CMD/CFG settled on the 150 MHz row
 *                     (pre_div_raw 3). The read-only 0x9430 divider is still
 *                     sampled and printed, but is OBSERVATIONAL ONLY and does
 *                     NOT participate in this verdict: the stage12 real-device
 *                     run matched the RCG row and measured the ahb tap at
 *                     150 MHz while 0x9430 read zero, and diting's
 *                     DitingAdrenoClocks.c does not read or gate on 0x9430.
 *                     The formatter tags the line with note=div-observational.
 *   5 branches        CLK_OFF (bit31) clear on the three halt-polled GPUCC
 *                     branch CBCRs (0x913c, 0x9144, 0x9148). Software EN
 *                     (bit0) is deliberately not used as the predicate: on this
 *                     board it is not sticky. 0x911c (gpu_cc_ahb_clk) is still
 *                     sampled and printed, but is BRANCH_HALT_DELAY (delayed
 *                     sample only, matching DitingAdrenoClocks.c and
 *                     yudi_gmu31_clock_write.c) and does NOT participate in
 *                     this verdict; the formatter tags the line with
 *                     note=ahb-delay-only.
 *   6 measured-tap    An actual rate measurement through the debug mux.
 *                     That is a write -> UNKNOWN(write-required). Observational
 *                     only: decoupled from should_report() so it does not veto
 *                     CLOCK ready reporting when conditions 1..5 are TRUE.
 *
 * Nothing here changes `prepared`, `missing`, an eligibility or
 * release_ready(); the only side effect the glue may perform is one owner
 * report when the required conditions 1..5 (YUDI_GMU31_CLK_READY_REQUIRED_MASK)
 * are all TRUE with no FALSE.
 */
#ifndef YUDI_GMU31_CLOCK_READY_H
#define YUDI_GMU31_CLOCK_READY_H

#include <stddef.h>
#include <stdint.h>

#include "yudi_gmu_platform.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_GMU31_CLK_READY_VERSION 1u
/* No new window: the same board GMU window the read-only CX snapshot uses.
 * GPUCC is this window + 0x28000, so every offset below is inside it. */
#define YUDI_GMU31_CLK_READY_WINDOW_BASE YUDI_GMU_PLATFORM_GMU_BASE
#define YUDI_GMU31_CLK_READY_WINDOW_SIZE YUDI_GMU_PLATFORM_GMU_SIZE

#define YUDI_GMU31_CLK_READY_COUNT 6u
/* Conditions 1..5 are required to report CLOCK ready; condition 6
 * (measured-tap) is observational only and does not veto reporting. */
#define YUDI_GMU31_CLK_READY_REQUIRED_MASK 0x1fu
/* At most thirteen reads: 4 GCC (MODE, branches, two CBCR observations) plus
 * 9 GPUCC (2 GMU RCG, 3 HUB RCG, 4 branches). The array keeps three spare slots
 * so a future condition cannot overflow the log by construction. */
#define YUDI_GMU31_CLK_READY_MAX_READS 16u

/* Window-relative offsets. GPUCC byte offset + 0x28000. */
#define YUDI_GMU31_CLK_READY_GMU_RCG_CMD 0x31318u  /* GPUCC 0x9318 */
#define YUDI_GMU31_CLK_READY_GMU_RCG_CFG 0x3131cu  /* GPUCC 0x931c */
#define YUDI_GMU31_CLK_READY_HUB_RCG_CMD 0x313ecu  /* GPUCC 0x93ec */
#define YUDI_GMU31_CLK_READY_HUB_RCG_CFG 0x313f0u  /* GPUCC 0x93f0 */
#define YUDI_GMU31_CLK_READY_HUB_AHB_DIV 0x31430u  /* GPUCC 0x9430, read-only, OBSERVATIONAL only */
#define YUDI_GMU31_CLK_READY_BRANCH_CX_GMU 0x3113cu   /* GPUCC 0x913c */
#define YUDI_GMU31_CLK_READY_BRANCH_CXO 0x31144u      /* GPUCC 0x9144 */
#define YUDI_GMU31_CLK_READY_BRANCH_HUB 0x31148u      /* GPUCC 0x9148 */

/* GCC read-only window. Provenance (user-measured stock single.dtb):
 *   clock-controller@100000, compatible "qcom,cape-gcc","syscon",
 *   reg = <0x100000 0x1f4200>, #clock-cells = 1, i.e. 0x00100000-0x002f41ff.
 * The GPU clock controller is clock-controller@3d90000 with reg
 * <0x3d90000 0xa000>, so the GMU window above is not reused for GCC.
 * Only these four offsets are read, all inside the window:
 *   +0x00000000 GPLL0 MODE   bit31 = LOCK (stock clk-alpha-pll trion lock bit;
 *                            yudi matrix gpll0_parent.lock_bit=31)
 *   +0x00062000 GPU GPLL0 branches bit16 = gpll0_out_main_div is the request
 *                            condition 2 judges; bit15 = gpll0_out_main is
 *                            sampled and printed only (yudi matrix
 *                            gpll0_parent.gpu_main_branch/gpu_div_branch; same
 *                            two bits diting requests in one RMW)
 *   +0x00081004 gcc_gpu_cfg_ahb CBCR (yudi matrix offset 528388). Read for the
 *                            log only: which bit is "on" is not proven on yudi,
 *                            so it never decides a verdict.
 *   +0x00081010 gcc_gpu_memnoc_gfx CBCR (offset 528400). Read for the log only,
 *                            same reason.
 * L/ALPHA of GPLL0 are at +0x10/+0x14 and are deliberately not read: the rate
 * and the vote register 0x62018 stay UNKNOWN in this window. */
#define YUDI_GMU31_CLK_READY_GCC_BASE 0x00100000u
#define YUDI_GMU31_CLK_READY_GCC_SIZE 0x1f4200u
#define YUDI_GMU31_CLK_READY_GCC_GPLL0_MODE 0x00000000u
#define YUDI_GMU31_CLK_READY_GCC_GPLL0_BRANCH 0x00062000u
#define YUDI_GMU31_CLK_READY_GCC_CFG_AHB 0x00081004u
#define YUDI_GMU31_CLK_READY_GCC_MEMNOC 0x00081010u
#define YUDI_GMU31_CLK_READY_GCC_LOCK (1u << 31)
#define YUDI_GMU31_CLK_READY_GCC_MAIN_BRANCH (1u << 15)
#define YUDI_GMU31_CLK_READY_GCC_DIV_BRANCH (1u << 16)
#define YUDI_GMU31_CLK_READY_BRANCH_AHB 0x3111cu      /* GPUCC 0x911c */

/* Field contract shared with yudi_gpu_rcg.h: CMD bit0 UPDATE, CMD bit31
 * ROOT_OFF, and the CFG mask covering SRC_DIV[4:0], SRC_SEL[10:8], MODE[13:12]
 * and HW_CLK_CTRL(20). The host test asserts the mask equals
 * YUDI_RCG_CFG_UPDATE_MASK so the two cannot drift. */
#define YUDI_GMU31_CLK_READY_CFG_FIELD_MASK 0x10371fu
#define YUDI_GMU31_CLK_READY_CMD_UPDATE (1u << 0)
#define YUDI_GMU31_CLK_READY_CMD_ROOT_OFF (1u << 31)
#define YUDI_GMU31_CLK_READY_CBCR_CLK_OFF (1u << 31)
/* chosens rows from yudi-gpu-clock-reset-matrix.json: GMU 200 MHz
 * (src_sel 6, pre_div_raw 2), HUB 150 MHz (src_sel 6, pre_div_raw 3). */
#define YUDI_GMU31_CLK_READY_GMU_ROW 0x100602u
#define YUDI_GMU31_CLK_READY_HUB_ROW 0x100603u

/* 6 condition lines (~120 B each) + window line + summary line fits in ~900;
 * 1024 keeps the block intact with headroom and no dynamic memory. */
#define YUDI_GMU31_CLK_READY_MIN_BYTES 1280u

/* Inherited experimental gate. This producer runs only inside the existing
 * yudi-gmu31-cx-read experiment: value 1 is the read-only CX snapshot, value 2
 * is the CX enable path. A default yudi-gmu31-xnu=1 boot therefore performs
 * none of these nine reads. Absent, 0, 3, negative or non-numeric all stay off,
 * so no new boot argument and no budget change is needed. */
#define YUDI_GMU31_CLK_READY_MIN_MODE 1
#define YUDI_GMU31_CLK_READY_MAX_MODE 2

/* Per-condition verdict. TRUE and FALSE come from completed reads; UNKNOWN
 * means the predicate could not be evaluated at all and is never a failure
 * value and never a zero. */
enum {
    YUDI_GMU31_CLK_READY_TRUE = 1u,
    YUDI_GMU31_CLK_READY_FALSE = 2u,
    YUDI_GMU31_CLK_READY_UNKNOWN = 3u
};

/* Why a condition is UNKNOWN (or, for MISMATCH, why it is FALSE). */
enum {
    /* The condition held. */
    YUDI_GMU31_CLK_READY_REASON_NONE = 0u,
    /* The register that decides it lives in GCC and this path maps only the
     * GMU window. Never rendered as 0. */
    YUDI_GMU31_CLK_READY_REASON_NO_GCC_WINDOW = 1u,
    /* The only way to observe it is a measurement write (debug mux/counter). */
    YUDI_GMU31_CLK_READY_REASON_WRITE_REQUIRED = 2u,
    /* Read succeeded and the decoded field is not the platform row/state. */
    YUDI_GMU31_CLK_READY_REASON_MISMATCH = 3u,
    /* A read callback failed; the value is unread, not zero. */
    YUDI_GMU31_CLK_READY_REASON_READ_FAILED = 4u,
    /* An earlier condition stopped the walk; this one was never evaluated. */
    YUDI_GMU31_CLK_READY_REASON_NOT_RUN = 5u,
    /* The resolved window is not the board GMU window: nothing was read. */
    YUDI_GMU31_CLK_READY_REASON_WINDOW_REJECTED = 6u,
    /* The GCC window is missing, or its base/size is not the board tuple:
     * conditions 1 and 2 were not read at all. Never rendered as 0. */
    YUDI_GMU31_CLK_READY_REASON_NON_BOARD_WINDOW = 7u
};

enum {
    YUDI_GMU31_CLK_READY_OUTCOME_NONE = 0u,
    /* The six conditions were evaluated (whether or not they all held). */
    YUDI_GMU31_CLK_READY_OUTCOME_PROBED = 1u,
    /* A read failed; every condition still carries an explicit verdict. */
    YUDI_GMU31_CLK_READY_OUTCOME_READ_FAIL = 2u,
    /* Not the board window: one line, zero reads, no mapping upstream. */
    YUDI_GMU31_CLK_READY_OUTCOME_WINDOW_REJECTED = 3u
};

enum {
    YUDI_GMU31_CLK_READY_OK = 0,
    YUDI_GMU31_CLK_READY_ERR_INPUT = -1,
    /* Window shape or an offset does not fit: no read at all. */
    YUDI_GMU31_CLK_READY_ERR_WINDOW = -2,
    /* The single per-boot attempt was already consumed. */
    YUDI_GMU31_CLK_READY_ERR_REPEAT = -3,
    /* A read callback failed; the result carries the partial per-condition
     * verdicts and must never be read as ready. */
    YUDI_GMU31_CLK_READY_ERR_READ = -4,
    /* Destination too small; it is zeroed. */
    YUDI_GMU31_CLK_READY_ERR_SPACE = -5
};

typedef int (*YudiGmu31ClockReadyRead32)(void *ctx, uint32_t offset,
                                         uint32_t *value);

typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t attempts;
} YudiGmu31ClockReadyState;

typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t window_base;
    uint32_t window_size;
    uint32_t outcome;
    /* 1 only when every condition is TRUE. The glue reports the owner bit only
     * for 1; the core never reports anything itself. */
    uint32_t report;
    uint32_t true_mask;
    uint32_t false_mask;
    uint32_t unknown_mask;
    uint32_t state[YUDI_GMU31_CLK_READY_COUNT];
    uint32_t reason[YUDI_GMU31_CLK_READY_COUNT];
    /* Slice of the read log that belongs to each condition, so the formatted
     * line prints the values that were actually read and nothing else. */
    uint32_t first_read[YUDI_GMU31_CLK_READY_COUNT];
    uint32_t read_len[YUDI_GMU31_CLK_READY_COUNT];
    uint32_t read_count;
    uint32_t read_offset[YUDI_GMU31_CLK_READY_MAX_READS];
    uint32_t read_value[YUDI_GMU31_CLK_READY_MAX_READS];
} YudiGmu31ClockReadyResult;

/* Fixed metadata: contract order is asserted by the host test. */
unsigned yudi_gmu31_clock_ready_count(void);
const char *yudi_gmu31_clock_ready_name(unsigned index);
/* Register label for the log. Conditions 1/2 say "gcc+...", which is a label,
 * not a window-relative offset this module may read. */
const char *yudi_gmu31_clock_ready_register(unsigned index);

int yudi_gmu31_clock_ready_window_matches_board(uint32_t window_base,
                                                uint32_t window_size);

/* 1 only for present==1 and a value inside [MIN_MODE, MAX_MODE]. The glue
 * passes what PE_parse_boot_argn() returned for yudi-gmu31-cx-read. */
int yudi_gmu31_clock_ready_wanted(int present, int value);

/* Pointer contract shared by both entry points below: `state` and `out` live in
 * caller storage and must not overlap. The implementation writes `out` in place
 * through its own pointer (a stack copy would become a memcpy import in the
 * freestanding arm64 object), so aliasing the two is caller error and is not
 * detected or supported.
 *
 * Evaluates the six conditions once:
 *
 *   1. validates the window shape and every fixed offset (no read on failure,
 *      attempt not consumed);
 *   2. refuses a repeat with ERR_REPEAT (no callback runs);
 *   3. refuses a resolved window that is not the board window with
 *      OUTCOME_WINDOW_REJECTED, one logged line and zero reads;
 *   4. reads only inside the window and classifies each condition.
 *
 * A failed read returns ERR_READ but still fills an explicit verdict for every
 * condition (READ_FAILED for the one that failed, NOT_RUN afterwards), so the
 * log can name the exact step. `out` is zeroed first, so a refused call never
 * leaves a fabricated record. */
int yudi_gmu31_clock_ready_probe_once(uint32_t window_base,
                                      uint32_t window_size,
                                      YudiGmu31ClockReadyState *state,
                                      YudiGmu31ClockReadyRead32 read32,
                                      void *ctx,
                                      YudiGmu31ClockReadyResult *out);

/* Same contract plus the read-only GCC window that conditions 1 and 2 need.
 * gcc_read may be NULL, or gcc_base/gcc_size may be anything: both conditions
 * then stay UNKNOWN (NO_GCC_WINDOW / NON_BOARD_WINDOW) with zero GCC reads,
 * while the GPUCC conditions are still evaluated. A GCC read failure marks only
 * the affected condition UNKNOWN(READ_FAILED) and the walk continues, because
 * the two windows are independent.
 *
 * Condition 1 is TRUE iff gcc+0x0 bit31 (GPLL0 lock) is set. Condition 2 is
 * TRUE iff gcc+0x62000 bit16 (the out_main_div GPU GPLL0 branch) is set
 * (decision §4.1). bit15 (out_main) stays in the read log and is printed, but
 * it never decides the verdict; when condition 2 is TRUE or FALSE and bit15 is
 * clear, `note=main-branch-not-requested` is appended to that line, which
 * changes no state, no mask and no report bit. An UNKNOWN condition 2 never
 * carries the note, so a failed read cannot fabricate it. That is a request,
 * not a running clock, because
 * BRANCH_HALT_DELAY has no readiness bit. gcc+0x81004 and gcc+0x81010 are read
 * and printed for condition 2 but never decide it: their on/off bit is not
 * proven on yudi. */
int yudi_gmu31_clock_ready_probe_once_gcc(
    uint32_t window_base, uint32_t window_size, uint32_t gcc_base,
    uint32_t gcc_size, YudiGmu31ClockReadyState *state,
    YudiGmu31ClockReadyRead32 read32, void *ctx,
    YudiGmu31ClockReadyRead32 gcc_read, void *gcc_ctx,
    YudiGmu31ClockReadyResult *out);

/* 1 only when the record is complete and all six conditions are TRUE. */
int yudi_gmu31_clock_ready_should_report(
    const YudiGmu31ClockReadyResult *result);

/* Formats the block without a trailing newline, lines separated by '\n'. A
 * record with outcome NONE is refused and the destination zeroed. Values that
 * were not read print UNREAD, never 0x00000000. */
int yudi_gmu31_clock_ready_format(const YudiGmu31ClockReadyResult *result,
                                  char *buffer, size_t capacity,
                                  size_t *out_len);

/* Same block with a phase label on every line (`phase=<label>` right after the
 * `clk-ready:` tag), so a post-write sample cannot be mistaken for a pre-write
 * one. phase NULL or "" produces exactly the output of the call above. The label
 * is text only: it changes no verdict, mask, report bit or state. */
int yudi_gmu31_clock_ready_format_phase(
    const YudiGmu31ClockReadyResult *result, const char *phase, char *buffer,
    size_t capacity, size_t *out_len);

#ifdef __cplusplus
}
#endif
#endif
