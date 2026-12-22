/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 stage31 clock-tree write candidate core (freestanding, host-testable).
 *
 * Scope: one default-off, per-boot attempt that requests the GMU 200 MHz and
 * HUB 150 MHz rows and the four in-bulk GPUCC branch clocks, in the exact order
 * recorded in docs/gpu-stage31-clock-write-design.md §3, and then clears the
 * RCG ROOT_EN bits. Decision §4 of the same document fixes the four rulings this
 * module implements: condition 2 is not evaluated here at all (it belongs to the
 * read-only producer), the already-on skip is a conjunction, the `0x911c` bit0
 * source is not a gate, and no RCG CFG/parent rollback happens on failure.
 *
 * The order is not free. The branch parent chain is
 * 0x9430 -> hub_clk_src (0x93ec) -> 0x911c, so the HUB RCG must settle before
 * the AHB branch is requested, and ROOT_EN must stay set while a mux changes and
 * only be cleared after the branches are requested (clk_rcg2 safe-config
 * semantics):
 *
 *   pre-gate, zero writes: G1-G8 are all read-only and every one of them is
 *   evaluated before the first store, so any refusal is a zero-write stop
 *   S1  GCC +0x62000: request bit16 only (bit15 is left exactly as read)
 *   S2  GMU RCG +0x9318/+0x931c: ROOT_EN -> CFG 0x00100602 -> UPDATE -> polls
 *   S3  HUB RCG +0x93ec/+0x93f0: ROOT_EN -> CFG 0x00100603 -> UPDATE -> polls
 *   S4  CBCR +0x913c -> +0x9144 -> +0x9148 -> +0x911c (no write when bit0 is 1)
 *   S5  clear ROOT_EN on both RCGs, then read the two CMDs back
 *
 * Failure policy (design §3.4): one attempt per boot; the first failed readback,
 * poll timeout, refused write or failed read stops the whole sequence with no
 * retry, no second write of the same register and no rollback of the RCG
 * CFG/parent. The single exception is the RCG protocol's own clear-force tail: a
 * ROOT_OFF poll timeout clears the ROOT_EN this module just set (one write, same
 * register), because that is the documented clk_rcg2 cleanup, not a rollback.
 * Every stop that leaves ROOT_EN set marks the record `keep-cx` so a caller can
 * retain the domain: a failed read in the ROOT_OFF/CFG/UPDATE/CMD polls, a
 * refused CFG/UPDATE store, a refused clear-force tail, a CFG readback mismatch,
 * an UPDATE poll timeout and every S4/S5 failure. The one stop that is not
 * `keep-cx` is the ROOT_OFF timeout whose clear-force tail succeeded, because
 * that tail removed the ROOT_EN this module set.
 *
 * already-on (decision §4.3): the sequence is skipped only when the GX GDSCR
 * (window +0x3105c = GPUCC 0x905c) bit31 AND the CX HW_CTRL
 * (window +0x3153c = GPUCC 0x953c) bit31 both read on. A bit that is not defined
 * for this board drops out of the conjunction (see the two *_DEFINED macros); if
 * both were undefined the skip would never happen. Any bit that is not on -
 * including a failed read of it - means "do not skip". Whether the sequence then
 * runs is still decided by G6 alone, so `0x953c` bit31 = 0 stops with zero
 * writes. A channel whose software EN is already 1 is not written
 * (`CLK_EN` unchanged -> no store), but its CLK_OFF(bit31) is still recorded
 * separately: EN=1 with CLK_OFF=1 is a third state, neither success nor a
 * failed write, exactly as A532DE72 showed.
 *
 * Evidence level of every field (see the design document for the session/row
 * behind each one):
 *
 *   - offsets, bit masks and the two CFG rows are E1 (fixed `yudi-t-oss`
 *     sources, the clock matrix and the vendor gpucc-waipio.ko cross-check)
 *     plus E2 where A1 already wrote and read them back on this board;
 *   - `0x62000` bit15/bit16 are two independent BRANCH_HALT_DELAY requests, not
 *     ready bits: a set bit proves a request, never a frequency;
 *   - the 10 us branch settle and the "1000 us" style上限 used elsewhere are
 *     reference values, not calibrated on yudi; this module uses the RCG
 *     clk_rcg2 budget (500 polls x 1 us) that A1 already completed inside, and
 *     10 us after a BRANCH_HALT_DELAY request;
 *   - CMD ROOT_OFF after S5 is explicitly NOT a predicate (never sampled on this
 *     board after a clear);
 *   - CLK_DIS_WAIT=8 and the 1000 us CX cap belong to the CX enable module and
 *     are not touched here.
 *
 * What this module does not do: no CX enable/collapse, no `0x9534`, no GPUCC
 * PLL0/PLL1 or `0x7000`, no GCC `0x9004` branch, no XO RCG rewrite, no GCC
 * parent vote beyond reading it, no firmware load, no CM3 release, no HFI, no
 * ICC/DDR vote, no SMMU, no owner report, and no change to `prepared`,
 * `ready_mask`, `missing`, the three eligibilities or release_ready(). A
 * completed sequence is a set of register requests with their readbacks; it is
 * not a clock rate, not a clock-ready bit and not a GPU-ready bit.
 */
#ifndef YUDI_GMU31_CLOCK_WRITE_H
#define YUDI_GMU31_CLOCK_WRITE_H

#include <stddef.h>
#include <stdint.h>

#include "yudi_gmu_platform.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_GMU31_CLK_WRITE_VERSION 1u

/* Same board GMU window as the read-only CX snapshot (no new constant). */
#define YUDI_GMU31_CLK_WRITE_WINDOW_BASE YUDI_GMU_PLATFORM_GMU_BASE
#define YUDI_GMU31_CLK_WRITE_WINDOW_SIZE YUDI_GMU_PLATFORM_GMU_SIZE
/* Board GCC window, unchanged from the read-only CLOCK producer:
 * stock DTB clock-controller@100000, reg <0x100000 0x1f4200>. The GPU clock
 * controller is clock-controller@3d90000, so the GMU window is never reused for
 * GCC. Only the six offsets below are touched. */
#define YUDI_GMU31_CLK_WRITE_GCC_BASE 0x00100000u
#define YUDI_GMU31_CLK_WRITE_GCC_SIZE 0x1f4200u

/* GMU-window relative offsets (GPUCC byte offset + 0x28000). */
#define YUDI_GMU31_CLK_WRITE_GX_GDSCR 0x3105cu     /* GPUCC 0x905c, GX GDSCR */
#define YUDI_GMU31_CLK_WRITE_CX_HW_CTRL 0x3153cu   /* GPUCC 0x953c, CX HW_CTRL */
#define YUDI_GMU31_CLK_WRITE_GMU_RCG_CMD 0x31318u  /* GPUCC 0x9318 */
#define YUDI_GMU31_CLK_WRITE_GMU_RCG_CFG 0x3131cu  /* GPUCC 0x931c */
#define YUDI_GMU31_CLK_WRITE_HUB_RCG_CMD 0x313ecu  /* GPUCC 0x93ec */
#define YUDI_GMU31_CLK_WRITE_HUB_RCG_CFG 0x313f0u  /* GPUCC 0x93f0 */
#define YUDI_GMU31_CLK_WRITE_HUB_DIV_942C 0x3142cu /* GPUCC 0x942c, read-only */
#define YUDI_GMU31_CLK_WRITE_HUB_DIV_9430 0x31430u /* GPUCC 0x9430, read-only */
#define YUDI_GMU31_CLK_WRITE_BRANCH_CX_GMU 0x3113cu /* GPUCC 0x913c */
#define YUDI_GMU31_CLK_WRITE_BRANCH_CXO 0x31144u    /* GPUCC 0x9144 */
#define YUDI_GMU31_CLK_WRITE_BRANCH_HUB 0x31148u    /* GPUCC 0x9148 */
#define YUDI_GMU31_CLK_WRITE_BRANCH_AHB 0x3111cu    /* GPUCC 0x911c */

/* GCC-window relative offsets. */
#define YUDI_GMU31_CLK_WRITE_GCC_GPLL0_MODE 0x00000000u
#define YUDI_GMU31_CLK_WRITE_GCC_GPLL0_L 0x00000010u
#define YUDI_GMU31_CLK_WRITE_GCC_GPLL0_ALPHA 0x00000014u
#define YUDI_GMU31_CLK_WRITE_GCC_GPLL0_USER_CTL 0x00000018u
#define YUDI_GMU31_CLK_WRITE_GCC_GPLL0_BRANCH 0x00062000u
#define YUDI_GMU31_CLK_WRITE_GCC_GPLL0_VOTE 0x00062018u

/* GPLL0: lock (G1), the recorded nominal L/ALPHA pair (G2), the FSM vote bits
 * (G3), and the two GPU GPLL0 branch requests. Only bit16 is ever written; bit15
 * is read, printed and left untouched (design §3.3 S1 and decision §4.1, which
 * keeps bit15 as an observation only). */
#define YUDI_GMU31_CLK_WRITE_GPLL0_LOCK (1u << 31)
#define YUDI_GMU31_CLK_WRITE_GPLL0_L_EXPECTED 31u
#define YUDI_GMU31_CLK_WRITE_GPLL0_L_MASK 0xffffu
#define YUDI_GMU31_CLK_WRITE_GPLL0_ALPHA_EXPECTED 0x4000u
#define YUDI_GMU31_CLK_WRITE_GPLL0_ALPHA_MASK 0xffffu
#define YUDI_GMU31_CLK_WRITE_GPLL0_FSM_ENABLE (1u << 25)
#define YUDI_GMU31_CLK_WRITE_GPLL0_VOTE_FSM (1u << 0)
#define YUDI_GMU31_CLK_WRITE_GCC_MAIN_BRANCH (1u << 15)
#define YUDI_GMU31_CLK_WRITE_GCC_DIV_BRANCH (1u << 16)

/* RCG CMD/CFG field contract, identical to yudi_gpu_rcg.h and the read-only
 * CLOCK producer: CMD bit0 UPDATE, CMD bit1 ROOT_EN, CMD bit31 ROOT_OFF; the CFG
 * mask covers SRC_DIV[4:0], SRC_SEL[10:8], MODE[13:12] and HW_CLK_CTRL(20). */
#define YUDI_GMU31_CLK_WRITE_CMD_UPDATE (1u << 0)
#define YUDI_GMU31_CLK_WRITE_CMD_ROOT_EN (1u << 1)
#define YUDI_GMU31_CLK_WRITE_CMD_ROOT_OFF (1u << 31)
#define YUDI_GMU31_CLK_WRITE_CFG_FIELD_MASK 0x0010371fu
/* GMU 200 MHz (src_sel 6, pre_div_raw 2) and HUB 150 MHz (pre_div_raw 3). */
#define YUDI_GMU31_CLK_WRITE_GMU_ROW 0x00100602u
#define YUDI_GMU31_CLK_WRITE_HUB_ROW 0x00100603u
/* clk_rcg2 budget A1 completed inside; the true hardware latency is UNKNOWN. */
#define YUDI_GMU31_CLK_WRITE_POLL_LIMIT 500u
#define YUDI_GMU31_CLK_WRITE_POLL_INTERVAL_US 1u

/* CBCR: bit0 CLK_EN request, bit22 CLK_DIS (must stay clear), bit31 CLK_OFF,
 * and the NOC FSM "on" pattern 0x2 << 28. A BRANCH_HALT_DELAY channel (0x911c)
 * has no readable ready state, so it is sampled once and never judged. */
#define YUDI_GMU31_CLK_WRITE_CBCR_CLK_EN (1u << 0)
#define YUDI_GMU31_CLK_WRITE_CBCR_CLK_DIS (1u << 22)
#define YUDI_GMU31_CLK_WRITE_CBCR_CLK_OFF (1u << 31)
#define YUDI_GMU31_CLK_WRITE_CBCR_NOC_MASK 0x30000000u
#define YUDI_GMU31_CLK_WRITE_CBCR_NOC_ON 0x20000000u
/* BRANCH_HALT_DELAY settle after a request. Reference value (diting/stock
 * sequence), NOT calibrated on yudi, and it cannot prove that a branch runs
 * because that halt type has no status bit. */
#define YUDI_GMU31_CLK_WRITE_BRANCH_SETTLE_US 10u

/* G6 and the already-on conjunction read the same two PWR_ON bits.
 * 0x953c bit31 has an authoritative E2 status reading on this board
 * (yudi_cx_power.h YUDI_CX_PWR_ON); GX GDSCR bit31 is E1 (stock FDT +
 * gdsc-regulator sequence) plus one read-only board value. If a reviewer rules
 * one of them undefined, set its *_DEFINED macro to 0: the bit then drops out of
 * the conjunction and the remaining bit decides alone. If both were 0 the skip
 * would never happen (fail-closed, the full sequence always runs). G6 itself is
 * never relaxed: it is the permission to write at all. */
#define YUDI_GMU31_CLK_WRITE_GX_GDSCR_DEFINED 1
#define YUDI_GMU31_CLK_WRITE_CX_HW_CTRL_DEFINED 1
#define YUDI_GMU31_CLK_WRITE_PWR_ON (1u << 31)

/* Four branch channels in fixed contract order; index 3 is the delay-only AHB
 * channel. The order is asserted by the host test. */
#define YUDI_GMU31_CLK_WRITE_BRANCH_COUNT 4u

/* Header line, the gate snapshot, up to five step lines and the second S5 line
 * at ~120 B each is ~1000; 1536 keeps the whole block intact with headroom and
 * no dynamic memory. */
#define YUDI_GMU31_CLK_WRITE_MIN_BYTES 1536u

/* Boot argument `yudi-gmu31-clock-write`. Only a present argument whose integer
 * value is exactly 1 enables the path; absent, 0, 2, negative and non-numeric
 * all stay off, so a default boot maps nothing and writes nothing. A dedicated
 * switch (rather than a second value of yudi-gmu31-cx-read) is used because this
 * sequence is not a CX operation. */
#define YUDI_GMU31_CLK_WRITE_BOOT_ARG "yudi-gmu31-clock-write"

enum {
    YUDI_GMU31_CLK_WRITE_MODE_OFF = 0,
    YUDI_GMU31_CLK_WRITE_MODE_WRITE = 1
};

/* Gate identifiers, in evaluation order. G7 samples all four channel CBCRs in
 * the read-only gate phase, so a force-disabled channel stops the whole sequence
 * before any store. S4 re-reads the word it is about to write (G8) and refuses
 * that channel if the bit changed after the gate phase. G8 is the "every
 * pre-write value was sampled" rule and holds by construction: every written
 * register is read in the same step before its write. */
enum {
    YUDI_GMU31_CLK_WRITE_GATE_NONE = 0u,
    YUDI_GMU31_CLK_WRITE_GATE_G1_PARENT_LOCK = 1u,
    YUDI_GMU31_CLK_WRITE_GATE_G2_PARENT_NOMINAL = 2u,
    YUDI_GMU31_CLK_WRITE_GATE_G3_FSM_VOTE = 3u,
    YUDI_GMU31_CLK_WRITE_GATE_G4_RCG_IDLE = 4u,
    YUDI_GMU31_CLK_WRITE_GATE_G5_DIVIDER_BASELINE = 5u,
    YUDI_GMU31_CLK_WRITE_GATE_G6_CX_NOT_ON = 6u,
    YUDI_GMU31_CLK_WRITE_GATE_G7_BRANCH_CLK_DIS = 7u,
    YUDI_GMU31_CLK_WRITE_GATE_G8_BASELINE_UNSAMPLED = 8u
};

/* Why the sequence stopped. GATE is decided before any write; every other
 * terminal reason happens after at least one write, except WRITE_ERROR, which is
 * the refused callback itself. */
enum {
    YUDI_GMU31_CLK_WRITE_STOP_NONE = 0u,
    YUDI_GMU31_CLK_WRITE_STOP_GATE = 1u,
    YUDI_GMU31_CLK_WRITE_STOP_READ = 2u,
    YUDI_GMU31_CLK_WRITE_STOP_WRITE = 3u,
    YUDI_GMU31_CLK_WRITE_STOP_S1_READBACK = 4u,
    YUDI_GMU31_CLK_WRITE_STOP_ROOT_OFF_TIMEOUT = 5u,
    YUDI_GMU31_CLK_WRITE_STOP_UPDATE_TIMEOUT = 6u,
    YUDI_GMU31_CLK_WRITE_STOP_CFG_MISMATCH = 7u,
    YUDI_GMU31_CLK_WRITE_STOP_BRANCH_TIMEOUT = 8u,
    /* S5's post-clear readback did not show ROOT_EN/UPDATE clear. Its own name:
     * no store was refused and nothing timed out. */
    YUDI_GMU31_CLK_WRITE_STOP_S5_READBACK = 9u,
    /* A written channel read CLK_DIS back as set. Not a poll timeout: the
     * channel turned off after its request, which is a different fact. */
    YUDI_GMU31_CLK_WRITE_STOP_BRANCH_CLK_DIS_AFTER = 10u
};

/* Per-step state. ALREADY means "the register already read as the requested
 * value, so this step wrote nothing"; it is never reported as DONE. */
enum {
    YUDI_GMU31_CLK_WRITE_STEP_NONE = 0u,
    YUDI_GMU31_CLK_WRITE_STEP_DONE = 1u,
    YUDI_GMU31_CLK_WRITE_STEP_ALREADY = 2u,
    YUDI_GMU31_CLK_WRITE_STEP_STOPPED = 3u
};

enum {
    YUDI_GMU31_CLK_WRITE_OK = 0,
    YUDI_GMU31_CLK_WRITE_ERR_INPUT = -1,
    /* Window shape, a fixed offset outside its window, or a tuple that is not
     * the board tuple: no callback ran. */
    YUDI_GMU31_CLK_WRITE_ERR_WINDOW = -2,
    /* The single per-boot attempt was already consumed: no callback ran. */
    YUDI_GMU31_CLK_WRITE_ERR_REPEAT = -3,
    /* A read callback failed; the record names the step and prints UNREAD. */
    YUDI_GMU31_CLK_WRITE_ERR_READ = -4,
    /* The destination cannot hold the block; it is zeroed. */
    YUDI_GMU31_CLK_WRITE_ERR_SPACE = -5,
    /* A write callback refused; nothing else is read or written. */
    YUDI_GMU31_CLK_WRITE_ERR_WRITE = -6,
    /* A readback, poll or gate stopped the sequence; retained, never retried. */
    YUDI_GMU31_CLK_WRITE_ERR_STOPPED = -7
};

enum {
    YUDI_GMU31_CLK_WRITE_OUTCOME_NONE = 0u,
    /* Both PWR_ON bits read on: zero writes, zero delays. */
    YUDI_GMU31_CLK_WRITE_OUTCOME_ALREADY_ON = 1u,
    /* G1-G8 refused: zero writes, zero delays, the gate id is recorded. */
    YUDI_GMU31_CLK_WRITE_OUTCOME_GATE_STOP = 2u,
    /* Not the board window pair: one line, no callback at all. */
    YUDI_GMU31_CLK_WRITE_OUTCOME_WINDOW_REJECTED = 3u,
    /* S1-S5 all completed or were already satisfied. */
    YUDI_GMU31_CLK_WRITE_OUTCOME_DONE = 4u,
    /* A write was issued and a later check stopped the sequence. */
    YUDI_GMU31_CLK_WRITE_OUTCOME_STOPPED = 5u,
    /* A read failed after a write: the record prints UNREAD, never 0. */
    YUDI_GMU31_CLK_WRITE_OUTCOME_READ_FAIL = 6u
};

/* Named values whose read may fail. One bit per value so the formatter can print
 * UNREAD instead of a fabricated 0x00000000. */
#define YUDI_GMU31_CLK_WRITE_READ_GX_GDSCR (1u << 0)
#define YUDI_GMU31_CLK_WRITE_READ_CX_HW_CTRL (1u << 1)
#define YUDI_GMU31_CLK_WRITE_READ_GCC_BRANCH_BEFORE (1u << 2)
#define YUDI_GMU31_CLK_WRITE_READ_GCC_BRANCH_AFTER (1u << 3)
#define YUDI_GMU31_CLK_WRITE_READ_GMU_CMD (1u << 4)
#define YUDI_GMU31_CLK_WRITE_READ_GMU_CFG (1u << 5)
#define YUDI_GMU31_CLK_WRITE_READ_GMU_CFG_AFTER (1u << 6)
#define YUDI_GMU31_CLK_WRITE_READ_GMU_CMD_AFTER (1u << 7)
#define YUDI_GMU31_CLK_WRITE_READ_HUB_CMD (1u << 8)
#define YUDI_GMU31_CLK_WRITE_READ_HUB_CFG (1u << 9)
#define YUDI_GMU31_CLK_WRITE_READ_HUB_CFG_AFTER (1u << 10)
#define YUDI_GMU31_CLK_WRITE_READ_HUB_CMD_AFTER (1u << 11)
#define YUDI_GMU31_CLK_WRITE_READ_BRANCH0 (1u << 12)
#define YUDI_GMU31_CLK_WRITE_READ_BRANCH1 (1u << 13)
#define YUDI_GMU31_CLK_WRITE_READ_BRANCH2 (1u << 14)
#define YUDI_GMU31_CLK_WRITE_READ_BRANCH3 (1u << 15)
#define YUDI_GMU31_CLK_WRITE_READ_S5_GMU_CMD (1u << 16)
#define YUDI_GMU31_CLK_WRITE_READ_S5_HUB_CMD (1u << 17)
/* The four channel words G7 reads in the read-only gate phase, before any
 * store. Kept apart from READ_BRANCH0..3, which are S4's own pre-write samples. */
#define YUDI_GMU31_CLK_WRITE_READ_BRANCH_GATE0 (1u << 18)
#define YUDI_GMU31_CLK_WRITE_READ_BRANCH_GATE1 (1u << 19)
#define YUDI_GMU31_CLK_WRITE_READ_BRANCH_GATE2 (1u << 20)
#define YUDI_GMU31_CLK_WRITE_READ_BRANCH_GATE3 (1u << 21)
/* S5's post-clear readback (ROOT_EN and UPDATE bits). Kept apart from
 * READ_S5_*_CMD, which are the pre-clear samples. */
#define YUDI_GMU31_CLK_WRITE_READ_S5_GMU_AFTER (1u << 22)
#define YUDI_GMU31_CLK_WRITE_READ_S5_HUB_AFTER (1u << 23)
/* S4's post-write sample per channel, so an already-requested channel still
 * prints both the value it read and the value it read after the (skipped) store.
 * Already-on channels were never written, so their after value is the word as
 * read, not the result of a store. */
#define YUDI_GMU31_CLK_WRITE_READ_BRANCH_AFTER0 (1u << 24)
#define YUDI_GMU31_CLK_WRITE_READ_BRANCH_AFTER1 (1u << 25)
#define YUDI_GMU31_CLK_WRITE_READ_BRANCH_AFTER2 (1u << 26)
#define YUDI_GMU31_CLK_WRITE_READ_BRANCH_AFTER3 (1u << 27)

/* Gate-phase inputs G1-G3 and the G5 baseline. They are read before any store
 * and printed on exactly the three outcomes that format a gate snapshot: done,
 * already-on and gate stop. A stopped or read-fail run prints no snapshot, so
 * this mask is only meaningful on those three lines. A second word because the
 * first one is full. */
#define YUDI_GMU31_CLK_WRITE_GATE_READ_MODE (1u << 0)
#define YUDI_GMU31_CLK_WRITE_GATE_READ_L (1u << 1)
#define YUDI_GMU31_CLK_WRITE_GATE_READ_ALPHA (1u << 2)
#define YUDI_GMU31_CLK_WRITE_GATE_READ_USER_CTL (1u << 3)
#define YUDI_GMU31_CLK_WRITE_GATE_READ_VOTE (1u << 4)
#define YUDI_GMU31_CLK_WRITE_GATE_READ_DIV_942C (1u << 5)
#define YUDI_GMU31_CLK_WRITE_GATE_READ_DIV_9430 (1u << 6)

/* Callbacks. Every offset is window-relative and was validated against the
 * resolved window, so no callback can be handed a guessed address. All three are
 * mandatory: a path that cannot wait must not write. */
typedef int (*YudiGmu31ClockWriteRead32)(void *ctx, unsigned window,
                                         uint32_t offset, uint32_t *value);
typedef int (*YudiGmu31ClockWriteWrite32)(void *ctx, unsigned window,
                                          uint32_t offset, uint32_t value);
typedef void (*YudiGmu31ClockWriteDelayUs)(void *ctx, uint32_t microseconds);

/* window selector for the callbacks: the two board windows. */
#define YUDI_GMU31_CLK_WRITE_WINDOW_GMU 0u
#define YUDI_GMU31_CLK_WRITE_WINDOW_GCC 1u

typedef struct {
    YudiGmu31ClockWriteRead32 read32;
    YudiGmu31ClockWriteWrite32 write32;
    YudiGmu31ClockWriteDelayUs delay_us;
    void *ctx;
} YudiGmu31ClockWriteOps;

typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t attempts;
} YudiGmu31ClockWriteState;

typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t window_base;
    uint32_t window_size;
    uint32_t gcc_base;
    uint32_t gcc_size;
    uint32_t outcome;
    uint32_t stop_reason;
    uint32_t stop_step;
    uint32_t gate;
    /* 1 when a stopped record must keep the CX domain up (ROOT_EN left set). */
    uint32_t keep_cx;
    uint32_t read_mask;

    /* already-on inputs (always read first, two reads at most). */
    uint32_t gx_gdscr;
    uint32_t cx_hw_ctrl;

    /* S1 */
    uint32_t s1_state;
    uint32_t gcc_branch_before;
    uint32_t gcc_branch_write;
    uint32_t gcc_branch_after;
    uint32_t gcc_branch_written;

    /* S2 */
    uint32_t s2_state;
    uint32_t gmu_cmd_before;
    uint32_t gmu_cfg_before;
    uint32_t gmu_cfg_write;
    uint32_t gmu_cfg_after;
    uint32_t gmu_cmd_after;
    /* root_polls is the poll count of the ROOT_OFF=0 check, not a handshake
     * result: when ROOT_OFF already reads 0 before this run writes ROOT_EN (the
     * documented baseline, e.g. gmu_cmd=0x80000000), the poll settles on its
     * first read and reports 1 without any write having completed. A 1 here
     * therefore does NOT mean the RCG acknowledged a halt; only update_polls
     * follows a store. */
    uint32_t gmu_root_polls;
    uint32_t gmu_update_polls;
    uint32_t gmu_writes;

    /* S3 */
    uint32_t s3_state;
    uint32_t hub_cmd_before;
    uint32_t hub_cfg_before;
    uint32_t hub_cfg_write;
    uint32_t hub_cfg_after;
    uint32_t hub_cmd_after;
    /* Same ROOT_OFF poll semantic as gmu_root_polls above: a 1 is a settled
     * read, not a halt handshake. */
    uint32_t hub_root_polls;
    uint32_t hub_update_polls;
    uint32_t hub_writes;

    /* S4: branch_before/after are the CBCR words; branch_polls is the number of
     * CLK_OFF polls counted for that channel, so an already-requested channel
     * that still had to be judged also reports its polls (the A532DE72 baseline
     * gives 1) and 0 only means "no poll was needed: either the channel was never
     * reached or it is the delay-only 0x911c channel". A channel that was not
     * written and not judged (sequence stopped earlier) reports 0 and
     * branch_state NONE. */
    uint32_t s4_state;
    uint32_t branch_before[YUDI_GMU31_CLK_WRITE_BRANCH_COUNT];
    uint32_t branch_after[YUDI_GMU31_CLK_WRITE_BRANCH_COUNT];
    uint32_t branch_polls[YUDI_GMU31_CLK_WRITE_BRANCH_COUNT];
    uint32_t branch_state[YUDI_GMU31_CLK_WRITE_BRANCH_COUNT];
    uint32_t branch_write[YUDI_GMU31_CLK_WRITE_BRANCH_COUNT];
    /* One bit per channel whose own store was refused by write32. The formatter
     * prints write=failed for that channel, so "no store" (already-requested,
     * write=none) and "store refused" cannot be read as the same thing. */
    uint32_t branch_write_refused;
    /* G7's own read-only samples, taken before any store. branch_gate_mask has
     * one bit per channel actually read; an unread channel stays UNREAD. */
    uint32_t branch_gate[YUDI_GMU31_CLK_WRITE_BRANCH_COUNT];
    uint32_t branch_gate_mask;

    /* Gate-phase inputs, printed on done / already-on / gate outcomes. An unread
     * value prints UNREAD: already-on reads none of them, so its snapshot is
     * honest about that instead of showing zeros. */
    uint32_t gate_read_mask;
    uint32_t gcc_mode;
    uint32_t gcc_l;
    uint32_t gcc_alpha;
    uint32_t gcc_user_ctl;
    uint32_t gcc_vote;
    uint32_t div_942c;
    uint32_t div_9430;

    /* S5 */
    uint32_t s5_state;
    uint32_t s5_gmu_cmd;
    uint32_t s5_hub_cmd;
    /* The post-clear readback of the same two CMD words, printed on their own
     * `root_en_after` line. */
    uint32_t s5_gmu_after;
    uint32_t s5_hub_after;

    uint32_t reads;
    uint32_t writes;
    uint32_t delays_us;
} YudiGmu31ClockWriteResult;

/* 1 only for present==1 and value==1. Every other input is OFF. */
int yudi_gmu31_clock_write_mode(int present, int value);

/* True only for the board GMU tuple; the GCC tuple is checked separately by
 * yudi_gmu31_clock_write_gcc_matches_board(). Both are repeated inside
 * yudi_gmu31_clock_write_once() so the decision is host-tested, not glue-only. */
int yudi_gmu31_clock_write_window_matches_board(uint32_t window_base,
                                                uint32_t window_size);
int yudi_gmu31_clock_write_gcc_matches_board(uint32_t gcc_base,
                                             uint32_t gcc_size);

/* Fixed S4 contract metadata: offset and whether the channel is poll-judged.
 * Index 3 (0x911c) is the BRANCH_HALT_DELAY channel: sampled once, never
 * judged. Out-of-range indices return 0. */
uint32_t yudi_gmu31_clock_write_branch_offset(unsigned index);
const char *yudi_gmu31_clock_write_branch_name(unsigned index);

/* already-on predicate: the conjunction of every PWR_ON bit that has a reliable
 * definition on this board. Returns 1 only when at least one bit is defined and
 * every defined bit reads on. */
int yudi_gmu31_clock_write_already_on(unsigned gx_gdscr_read,
                                      uint32_t gx_gdscr,
                                      unsigned cx_hw_ctrl_read,
                                      uint32_t cx_hw_ctrl);

/* Requested value helpers, exposed so the host test asserts the derivation and
 * that no bit outside the documented mask can change:
 *   S1  (before | bit16)              -- bit15 and every other bit preserved
 *   CFG (before & ~field_mask) | row   -- only the five documented fields change
 *   CBCR (before | bit0)               -- CLK_DIS can never be set by the value */
uint32_t yudi_gmu31_clock_write_gcc_branch_value(uint32_t before);
uint32_t yudi_gmu31_clock_write_cfg_value(uint32_t before, uint32_t row);
uint32_t yudi_gmu31_clock_write_branch_value(uint32_t before);

/* Performs the single attempt described in the header comment. `out` is zeroed
 * first, so a refused call never leaves a fabricated record. The attempt is
 * consumed once both windows are representable and cover every fixed offset. */
int yudi_gmu31_clock_write_once(uint32_t window_base, uint32_t window_size,
                                uint32_t gcc_base, uint32_t gcc_size,
                                YudiGmu31ClockWriteState *state,
                                const YudiGmu31ClockWriteOps *ops,
                                YudiGmu31ClockWriteResult *out);

/* Formats the block without a trailing newline, lines separated by '\n':
 *
 *   yudi-gmu31: clock-write: window=0x<8>+0x<8> gcc=0x<8>+0x<8> reads=<n>
 *       writes=<n> delays_us=<n> <word>
 *
 * where <word> is one of:
 *   already-on gx_gdscr=<v> cx_hw_ctrl=<v> skip writes=0
 *   gate=<name> stop writes=0
 *   rejected expected=0x<8>+0x<8>|0x<8>+0x<8> writes=0
 *   done
 *   stopped step=<n> reason=<name> keep_cx=<0|1>
 *   read-fail step=<n> keep_cx=<0|1>
 *
 * followed, when the sequence ran past the gates, by one line per step and, for
 * the done / already-on / gate outcomes, one gate snapshot:
 *
 *   yudi-gmu31: clock-write: gates gate_read_mask=<hex> gcc_mode=<v|UNREAD> gcc_l=<v|UNREAD> gcc_alpha=<v|UNREAD> gcc_user_ctl=<v|UNREAD> gcc_vote=<v|UNREAD> div_942c=<v|UNREAD> div_9430=<v|UNREAD> gx_gdscr=<v|UNREAD> cx_hw_ctrl=<v|UNREAD>
 *   yudi-gmu31: clock-write: s1 gcc_62000=<v> write=<v|none> readback=<v|UNREAD> state=<name>
 *   yudi-gmu31: clock-write: s2 gmu_rcg cmd=<v> cfg=<v> cfg_after=<v|UNREAD> cmd_after=<v|UNREAD> root_polls=<n> update_polls=<n> state=<name>
 *   yudi-gmu31: clock-write: s3 hub_rcg ...
 *   yudi-gmu31: clock-write: s4 branch_913c_before=<v> write=<v|none|failed> after=<v|UNREAD> branch_9144_... branch_9148_... branch_911c_... states=<n,n,n,n> polls=<n,n,n,n> state=<name>
 *   yudi-gmu31: clock-write: s5 root_en_before gmu=<v|UNREAD> hub=<v|UNREAD>
 *   yudi-gmu31: clock-write: s5 root_en_after gmu=<v|UNREAD> hub=<v|UNREAD> state=<name>
 *
 * The gate snapshot's values come from their own read mask, so an outcome that
 * never sampled them (already-on reads only the two PWR_ON words) prints UNREAD
 * instead of a fabricated zero. s5 is two lines on purpose: `root_en_before` is
 * what the clear decision saw and `root_en_after` is the measured CMD after it,
 * including ROOT_EN and UPDATE, so the two cannot be read as each other.
 *
 * A value that was never read prints UNREAD; a step that never ran is omitted.
 * All or nothing: an inconsistent record is refused and the destination zeroed. */
int yudi_gmu31_clock_write_format(const YudiGmu31ClockWriteResult *result,
                                  char *buffer, size_t capacity,
                                  size_t *out_len);

/* Gate and step names for the log; never NULL. */
const char *yudi_gmu31_clock_write_gate_name(uint32_t gate);
const char *yudi_gmu31_clock_write_stop_name(uint32_t reason);
const char *yudi_gmu31_clock_write_step_name(uint32_t state);

#ifdef __cplusplus
}
#endif
#endif
