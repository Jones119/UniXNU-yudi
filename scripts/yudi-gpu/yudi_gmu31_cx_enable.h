/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 CX diting-style enable core (freestanding, host-testable).
 *
 * Scope: one per-boot, default-off attempt to bring the GPU CX domain out of
 * SW-collapse through the resolved GMU window, then read the same ten GPUCC
 * registers the read-only snapshot already knows. It is the write-capable
 * sibling of yudi_gmu31_cx_read.c and deliberately a separate module: the
 * read-only core keeps its read32-only contract and its anti-forgery rule
 * (cx-read-write) untouched, while everything that can store lives here under
 * its own rule (cx-enable-write / cx-enable-order).
 *
 * Sequence (one attempt, then retained):
 *
 *   0. refuse any resolved window that is not the board GMU window, one line,
 *      no callback;
 *   1. read GDSCR (+0x31108) once and apply three settled-state gates in the
 *      same order and with the same meaning as the existing
 *      yudi_cx_gdsc_enable(), each consuming the attempt with ZERO writes, ZERO
 *      polls, ZERO delays and no further read:
 *        bit1  HW_CONTROL set    -> `busy`        (that core returns -2)
 *        bit31 PWR_ON set        -> `already-on`  (that core returns -3)
 *        bit0  SW_COLLAPSE clear -> `already-out` (that core returns -4)
 *      The -3 comparison is not the same register: that core tests bit31 of the
 *      hw-ctrl status +0x3153c, this module tests bit31 of GDSCR itself, which
 *      is the field session 0805B1C1 saw hardware set to 1 after the enable.
 *      PWR_ON is checked first because 0xf822f000 satisfies both gates and the
 *      existing core likewise returns -3 before -4;
 *   2. read the authoritative hw-ctrl status (+0x3153c) once, before writing,
 *      so the log carries a pre-write observation;
 *   3. read-modify-write GDSCR: clear bit0 SW_COLLAPSE, set CLK_DIS_WAIT
 *      [15:12] = 8, leave every other bit exactly as read;
 *   4. wait 1 us, then poll +0x3153c bit31 PWR_ON at most 1000 times with a
 *      1 us interval. No delay follows the final failed poll, so delays_us is
 *      at most 1000 (1 settle + 999 intervals) and the delay budget can never
 *      outrun the poll budget. Timeout is final: the attempt is poisoned, no
 *      collapse write, no readback, no entry read, no second try;
 *   5. on ack, read GDSCR once as the write readback, then read the ten fixed
 *      offsets in the read core's contract order and print them.
 *
 * A poll read that fails leaves no final status value, so the read_fail line
 * prints hw_ctrl_final=UNREAD instead of a fabricated 0x00000000.
 *
 * Evidence level of every bit this module may change (see the doc for the
 * device session behind each row):
 *
 *   bit0   SW_COLLAPSE 1->0   vendor gdsc encoding + yudi device readback
 *                             (session 0805B1C1 wrote the wait field alone as
 *                             00228001, then the CX enable cleared SW_COLLAPSE
 *                             and 0x9108 read f8228000 with PWR_ON set by
 *                             hardware). Observed, not documented for yudi.
 *   [15:12] CLK_DIS_WAIT F->8  diting-derived assumption (DitingAdrenoClocks.c
 *                             writes 8) plus stock FDT qcom,clk-dis-wait-val=8
 *                             and a yudi readback of the field (same session).
 *                             The field name is NOT authoritative on yudi: the
 *                             bits accept and return a value, the meaning of 8
 *                             is unproven here. Treated as "diting 派生假设、
 *                             未在 yudi 证实".
 *   all others (bit1 HW_CONTROL, [23:16] wait values, bit11 retain, bit31
 *   PWR_ON) are preserved bit-for-bit from the read value. PWR_ON is hardware
 *   owned and is never set by software here.
 *
 * What it does not do: no GCC write (gcc_gpu_cfg_ahb 0x81004 was already 1 in
 * device session 55EC11C7 and this path has no GCC window), no RCG/CBCR/PLL/
 * BCR/GX/GBIF write, no CX ARC vote, no ICC/DDR vote, no firmware load, no CM3
 * release, no HFI, no SMMU, no collapse/restore, no `prepared`, `ready_mask`,
 * `missing`, eligibility or release_ready() change.
 *
 * A successful ack is a power-domain observation. It is not a clock rate, not
 * a clock-ready bit and not a GPU-ready bit.
 */
#ifndef YUDI_GMU31_CX_ENABLE_H
#define YUDI_GMU31_CX_ENABLE_H

#include <stddef.h>
#include <stdint.h>

#include "yudi_gmu31_cx_read.h"
#include "yudi_gmu_platform.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Record contract version. Version 2 adds the already-on and already-out
 * outcomes, the hw_ctrl_final=UNREAD form and the delay cap that can never
 * exceed the poll budget; version 1 records are refused. */
#define YUDI_GMU31_CX_EN_VERSION 2u
/* Same board GMU window as the read-only core: no new board constant. */
#define YUDI_GMU31_CX_EN_WINDOW_BASE YUDI_GMU31_CX_READ_WINDOW_BASE
#define YUDI_GMU31_CX_EN_WINDOW_SIZE YUDI_GMU31_CX_READ_WINDOW_SIZE
/* GDSCR is GPUCC + 0x9108, i.e. GMU window + 0x31108, the offset the read-only
 * core already uses (see its header for why window + 0x9108 is not read). */
#define YUDI_GMU31_CX_EN_GDSCR_OFFSET YUDI_GMU31_CX_READ_GDSCR_OFFSET
/* Stock CX GDSC hw-ctrl-addr 0x3d9953c = window + 0x3153c; the authoritative
 * PWR_ON status register when hw_ctrl exists (vendor gdsc / gdsc-regulator). */
#define YUDI_GMU31_CX_EN_HW_CTRL_OFFSET 0x3153cu

/* Vendor GDSC bit encoding, as already used by yudi_cx_power.h. */
#define YUDI_GMU31_CX_EN_SW_COLLAPSE (1u << 0)
#define YUDI_GMU31_CX_EN_HW_CONTROL (1u << 1)
#define YUDI_GMU31_CX_EN_PWR_ON (1u << 31)

/* CLK_DIS_WAIT field. Shift/mask follow the existing YudiCxClkDisWait helper;
 * the write value 8 and the name are diting/stock-FDT derived, not proven on
 * yudi (see the header comment). */
#define YUDI_GMU31_CX_EN_CLK_DIS_WAIT_SHIFT 12u
#define YUDI_GMU31_CX_EN_CLK_DIS_WAIT_MASK (0xfu << YUDI_GMU31_CX_EN_CLK_DIS_WAIT_SHIFT)
#define YUDI_GMU31_CX_EN_CLK_DIS_WAIT_VALUE 8u
/* The only mask this module changes; every other bit is preserved. */
#define YUDI_GMU31_CX_EN_WRITE_MASK \
    (YUDI_GMU31_CX_EN_SW_COLLAPSE | YUDI_GMU31_CX_EN_CLK_DIS_WAIT_MASK)

/* diting writes the mask, waits 1 us, then polls with a 1000 us timeout. The
 * 1 us settle is part of that sequence. 1000 us is the only bound any yudi
 * evidence supports: the existing yudi CX enable core polls two bounded 500 us
 * passes (gdsc-regulator.c hw_ctrl double poll) and device session 0805B1C1
 * completed inside it, but the true hardware latency is UNKNOWN and this is
 * not a calibrated value. The poll interval 1 us matches that existing core;
 * diting's interval is UNKNOWN. The cap doubles as the delay cap: the loop never
 * delays after its final failed poll, so a timed-out attempt spends exactly
 * 1000 us of delay (1 settle + 999 intervals) and never more. */
#define YUDI_GMU31_CX_EN_ENABLE_DELAY_US 1u
#define YUDI_GMU31_CX_EN_POLL_INTERVAL_US 1u
#define YUDI_GMU31_CX_EN_POLL_LIMIT 1000u

/* 145-byte header line plus ten ~54-byte entry lines is ~690; 768 keeps the
 * whole block intact with headroom and no dynamic memory. */
#define YUDI_GMU31_CX_EN_MIN_BYTES 768u

/* Boot-arg value selector for the shared yudi-gmu31-cx-read argument. Value 1
 * stays the read-only snapshot; value 2 is this enable path. No new switch is
 * added, so the command-line budget is unchanged. Everything else (absent, 0,
 * 3, negative, non-numeric) is OFF. */
enum {
    YUDI_GMU31_CX_EN_MODE_OFF = 0,
    YUDI_GMU31_CX_EN_MODE_READ_ONLY = 1,
    YUDI_GMU31_CX_EN_MODE_ENABLE = 2
};

enum {
    YUDI_GMU31_CX_EN_OK = 0,
    YUDI_GMU31_CX_EN_ERR_INPUT = -1,
    YUDI_GMU31_CX_EN_ERR_WINDOW = -2,
    YUDI_GMU31_CX_EN_ERR_REPEAT = -3,
    YUDI_GMU31_CX_EN_ERR_READ = -4,
    YUDI_GMU31_CX_EN_ERR_SPACE = -5,
    /* The write callback refused; no ack poll and no entry read follows and
     * the attempt is not retried. */
    YUDI_GMU31_CX_EN_ERR_WRITE = -6,
    /* +0x3153c bit31 never came up inside the cap: poisoned, nothing else was
     * read or written afterwards. */
    YUDI_GMU31_CX_EN_ERR_TIMEOUT = -7
};

enum {
    /* No outcome: refused, or a read failed before any write (silent). */
    YUDI_GMU31_CX_EN_OUTCOME_NONE = 0u,
    /* bit1 HW_CONTROL was set: zero writes, zero polls, no entry read. */
    YUDI_GMU31_CX_EN_OUTCOME_BUSY = 1u,
    /* Write accepted, +0x3153c bit31 acked, readback and ten entries read. */
    YUDI_GMU31_CX_EN_OUTCOME_ENABLED = 2u,
    /* Write accepted, ack never came: poisoned, nothing read afterwards. */
    YUDI_GMU31_CX_EN_OUTCOME_TIMEOUT = 3u,
    /* Not the board window: one line, no callback at all. */
    YUDI_GMU31_CX_EN_OUTCOME_WINDOW_REJECTED = 4u,
    /* A read failed after the write was issued: one line, no fabricated
     * readback and no entry values. */
    YUDI_GMU31_CX_EN_OUTCOME_READ_FAIL = 5u,
    /* GDSCR bit31 PWR_ON was already 1: the domain reads powered, so there is
     * nothing to enable. Zero writes, zero polls, zero delays, one GDSCR read.
     * Same settled state the existing yudi_cx_gdsc_enable() reports as -3. */
    YUDI_GMU31_CX_EN_OUTCOME_ALREADY_ON = 6u,
    /* GDSCR bit31 clear but bit0 SW_COLLAPSE already 0: the domain already left
     * collapse without this module. Zero writes, zero polls, zero delays, one
     * GDSCR read. Same settled state that core reports as -4. */
    YUDI_GMU31_CX_EN_OUTCOME_ALREADY_OUT = 7u
};

/* Callbacks. The core only ever passes a window-relative byte offset that it
 * validated against the resolved window, so a callback cannot be handed a
 * guessed address. All three are mandatory: a path that cannot delay must not
 * write, because the settle time is part of the sequence. */
typedef int (*YudiGmu31CxEnableRead32)(void *ctx, uint32_t offset, uint32_t *value);
typedef int (*YudiGmu31CxEnableWrite32)(void *ctx, uint32_t offset, uint32_t value);
/* A delay cannot fail; the sequence only needs it to be present, because a
 * path that cannot wait must not write. */
typedef void (*YudiGmu31CxEnableDelayUs)(void *ctx, uint32_t microseconds);

typedef struct {
    YudiGmu31CxEnableRead32 read32;
    YudiGmu31CxEnableWrite32 write32;
    YudiGmu31CxEnableDelayUs delay_us;
    void *ctx;
} YudiGmu31CxEnableOps;

/* Per-boot one-shot word. attempts is 0 before the single attempt and 1 after
 * it, including after busy, timeout and a failed read: a fault is retained. */
typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t attempts;
} YudiGmu31CxEnableState;

typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t window_base;
    uint32_t window_size;
    uint32_t outcome;
    uint32_t gdscr_before;
    /* The exact value handed to write32 (0 when no write happened). */
    uint32_t gdscr_write;
    /* GDSCR read back after the ack (0 when not read). */
    uint32_t gdscr_after;
    /* +0x3153c before the write and the last value the poll saw. */
    uint32_t hw_ctrl_before;
    uint32_t hw_ctrl_final;
    uint32_t polls;
    uint32_t writes;
    uint32_t delays_us;
    uint32_t read_mask;
    uint32_t value[YUDI_GMU31_CX_READ_COUNT];
} YudiGmu31CxEnableResult;

/* Boot-arg selector: present && value == 1 -> READ_ONLY, present && value == 2
 * -> ENABLE, everything else OFF (default off). */
int yudi_gmu31_cx_enable_mode(int present, int value);

/* The exact read-modify-write value: only bit0 and [15:12] may differ from
 * `before`; exposed so the test can assert the derivation and that every bit
 * outside YUDI_GMU31_CX_EN_WRITE_MASK is preserved bit-for-bit. */
uint32_t yudi_gmu31_cx_enable_write_value(uint32_t before);

/* Performs the single attempt described in the header comment. `out` is zeroed
 * first, so a refused attempt leaves struct_version 0 and no fabricated value.
 * The attempt is consumed once the window is representable and covers every
 * fixed offset, i.e. from the board-window decision onwards. */
int yudi_gmu31_cx_enable_once(uint32_t window_base, uint32_t window_size,
                              YudiGmu31CxEnableState *state,
                              const YudiGmu31CxEnableOps *ops,
                              YudiGmu31CxEnableResult *out);

/* Formats the block without a trailing newline, lines separated by '\n':
 *
 *   yudi-gmu31: cx-enable: window=0x<8>+0x<8> rejected expected=0x<8>+0x<8>
 *   yudi-gmu31: cx-enable: window=0x<8> gdscr_before=0x<8> busy hw_control=1 writes=0
 *   yudi-gmu31: cx-enable: window=0x<8> gdscr=0x<8> already-on pwr_on=1 writes=0
 *   yudi-gmu31: cx-enable: window=0x<8> gdscr=0x<8> already-out sw_collapse=0 writes=0
 *   yudi-gmu31: cx-enable: window=0x<8> gdscr_before=0x<8> write=0x<8> readback=0x<8> hw_ctrl_final=0x<8> polls=<n> enabled
 *   yudi-gmu31: cx-enable: <name>=0x<8>   (ten lines, contract order)
 *   yudi-gmu31: cx-enable: window=0x<8> gdscr_before=0x<8> write=0x<8> hw_ctrl_final=0x<8> polls=<n> timeout poisoned
 *   yudi-gmu31: cx-enable: window=0x<8> gdscr_before=0x<8> write=0x<8> hw_ctrl_final=UNREAD polls=<n> read_fail poisoned
 *
 * hw_ctrl_final is UNREAD exactly when no poll read succeeded, so a failed
 * status read is never printed as the value 0x00000000.
 *
 * All or nothing: an inconsistent record (busy/already-on/already-out with a
 * write or a poll, enabled with a partial read mask, timeout/read_fail with
 * entries, a timeout that polled fewer times than the cap, a delay beyond the
 * poll cap, a non-board window) is refused and the destination is zeroed. */
int yudi_gmu31_cx_enable_format(const YudiGmu31CxEnableResult *result,
                                char *buffer, size_t capacity,
                                size_t *out_len);

#ifdef __cplusplus
}
#endif
#endif
