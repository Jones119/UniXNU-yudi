/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 CLOCK read-only observation extension (freestanding, host-testable).
 *
 * This module adds observation only. It answers one question per register:
 * does the same address read back the same word three times in a row, or does
 * it change, or does the read fail? A stable zero and an unreadable register
 * are different facts and are printed differently.
 *
 * Read-only shape (the anti-forgery rule `clock-ready-write` covers this prefix
 * too):
 *
 *   - the only callback type is a window-relative read32; there is no write
 *     and no delay callback, so a sequence that must wait cannot be expressed;
 *   - no global or static writable state: the one-shot word and the result
 *     live in caller storage;
 *   - every read offset is validated against its window before the first read;
 *     a window that cannot contain them is refused with no read;
 *   - two windows exist, both board constants: the resolved GMU window
 *     0x03d68000+0x37000 and GCC 0x00100000+0x1f4200. A resolved window that is
 *     not the board GMU window is refused with zero reads; a GCC tuple that is
 *     not the board one leaves the GCC item unread with zero GCC reads;
 *   - one attempt per boot: a failure is retained, never retried.
 *
 * Items (all read32, both mappings kIOMapReadOnly):
 *
 *   1 gx-gdscr         GMU window +0x0003105c = GPUCC 0x905c: the GX domain
 *                      GDSCR. Read-only here; the write sequence that would
 *                      enable it belongs to the GX owner, not to this module.
 *   2 cx-hw-ctrl       GMU window +0x0003153c = GPUCC 0x953c: the CX domain
 *                      HW_CTRL word. The stock FDT hw-ctrl-addr for this domain
 *                      is 0x3d9953c, which is exactly 0x03d68000+0x3153c. Read
 *                      only, never written.
 *   3 gcc-gpll0-branch GCC +0x00062000 (absolute 0x00162000): the two GPU GPLL0
 *                      branch request bits. Sampled only; no bit decides
 *                      anything here, because a request is not a running clock.
 *
 * Each item is sampled SAMPLES times in a row. The verdict is one of:
 *
 *   stable      every sample was read and all three words are equal (a stable
 *               0x00000000 is `stable`, never `unread` and never a verdict);
 *   changing    every sample was read and they are not all equal;
 *   read-failed a read callback failed; that sample and the remaining ones are
 *               unread and print UNREAD, never 0x00000000;
 *   unread      the item was not sampled at all because its window is missing
 *               or is not the board tuple. This is not one of the three
 *               sampling outcomes above and is printed with its reason.
 *
 * A failed read of one item does not stop the other items: the three items are
 * independent observations. There is no report path at all: this module cannot
 * change `ready_mask`, `prepared`, `missing`, an eligibility or
 * release_ready(), and it has no owner-report call.
 */
#ifndef YUDI_GMU31_CLK_READ_EXT_H
#define YUDI_GMU31_CLK_READ_EXT_H

#include <stddef.h>
#include <stdint.h>

#include "yudi_gmu_platform.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_GMU31_CLK_READ_EXT_VERSION 1u
/* No new board window: the same resolved GMU window the CX snapshot and the
 * CLOCK readiness producer use. GPUCC is this window + 0x28000, so both GPUCC
 * offsets below are inside it. */
#define YUDI_GMU31_CLK_READ_EXT_WINDOW_BASE YUDI_GMU_PLATFORM_GMU_BASE
#define YUDI_GMU31_CLK_READ_EXT_WINDOW_SIZE YUDI_GMU_PLATFORM_GMU_SIZE

#define YUDI_GMU31_CLK_READ_EXT_COUNT 3u
#define YUDI_GMU31_CLK_READ_EXT_SAMPLES 3u
/* Exactly COUNT * SAMPLES = 9 reads, no more and no less. */
#define YUDI_GMU31_CLK_READ_EXT_READS \
    (YUDI_GMU31_CLK_READ_EXT_COUNT * YUDI_GMU31_CLK_READ_EXT_SAMPLES)

/* Window-relative offsets. GPUCC byte offset + 0x28000. */
#define YUDI_GMU31_CLK_READ_EXT_GX_GDSCR 0x0003105cu  /* GPUCC 0x905c */
#define YUDI_GMU31_CLK_READ_EXT_CX_HW_CTRL 0x0003153cu /* GPUCC 0x953c */

/* GCC read-only window, same board tuple the CLOCK readiness producer uses:
 * clock-controller@100000, reg = <0x100000 0x1f4200>. Only +0x62000 is read
 * here; the absolute address is 0x00162000. */
#define YUDI_GMU31_CLK_READ_EXT_GCC_BASE 0x00100000u
#define YUDI_GMU31_CLK_READ_EXT_GCC_SIZE 0x1f4200u
#define YUDI_GMU31_CLK_READ_EXT_GCC_GPLL0_BRANCH 0x00062000u

/* Inherited experimental gate: the same yudi-gmu31-cx-read argument, values 1
 * and 2. Absent, 0, 3, negative or non-numeric stay off, so a default boot
 * performs no mapping and no read and no new boot argument is needed. */
#define YUDI_GMU31_CLK_READ_EXT_MIN_MODE 1
#define YUDI_GMU31_CLK_READ_EXT_MAX_MODE 2

/* Window line + three item lines (~120 B each) + summary line fits in ~560;
 * 640 keeps the block intact with headroom and no dynamic memory. */
#define YUDI_GMU31_CLK_READ_EXT_MIN_BYTES 640u

/* Per-item verdict. UNREAD is not a sampling outcome: it means the item was
 * never sampled because its window was missing or not the board tuple. */
enum {
    YUDI_GMU31_CLK_READ_EXT_STABLE = 1u,
    YUDI_GMU31_CLK_READ_EXT_CHANGING = 2u,
    YUDI_GMU31_CLK_READ_EXT_READ_FAILED = 3u,
    YUDI_GMU31_CLK_READ_EXT_UNREAD = 4u
};

enum {
    YUDI_GMU31_CLK_READ_EXT_REASON_NONE = 0u,
    /* The GCC window was not supplied: the GCC item was not sampled. */
    YUDI_GMU31_CLK_READ_EXT_REASON_NO_GCC_WINDOW = 1u,
    /* The GCC tuple is not the board one: zero GCC reads. */
    YUDI_GMU31_CLK_READ_EXT_REASON_NON_BOARD_WINDOW = 2u,
    /* A read callback failed; the word is unread, not zero. */
    YUDI_GMU31_CLK_READ_EXT_REASON_READ_FAILED = 3u,
    /* The resolved window is not the board GMU window: nothing was read. */
    YUDI_GMU31_CLK_READ_EXT_REASON_WINDOW_REJECTED = 4u
};

enum {
    YUDI_GMU31_CLK_READ_EXT_OUTCOME_NONE = 0u,
    /* All three items were sampled (stable or changing, possibly with a
     * failed sample, which is why the outcome has its own value below). */
    YUDI_GMU31_CLK_READ_EXT_OUTCOME_SAMPLED = 1u,
    /* At least one sample read failed; every item still carries a verdict. */
    YUDI_GMU31_CLK_READ_EXT_OUTCOME_READ_FAIL = 2u,
    /* Not the board window: one line, zero reads, no mapping upstream. */
    YUDI_GMU31_CLK_READ_EXT_OUTCOME_WINDOW_REJECTED = 3u
};

enum {
    YUDI_GMU31_CLK_READ_EXT_OK = 0,
    YUDI_GMU31_CLK_READ_EXT_ERR_INPUT = -1,
    /* Window shape or an offset does not fit: no read at all. */
    YUDI_GMU31_CLK_READ_EXT_ERR_WINDOW = -2,
    /* The single per-boot attempt was already consumed. */
    YUDI_GMU31_CLK_READ_EXT_ERR_REPEAT = -3,
    /* A read callback failed; the result carries the partial verdicts and must
     * never be read as stable. */
    YUDI_GMU31_CLK_READ_EXT_ERR_READ = -4,
    /* Destination too small; it is zeroed. */
    YUDI_GMU31_CLK_READ_EXT_ERR_SPACE = -5
};

typedef int (*YudiGmu31ClkReadExtRead32)(void *ctx, uint32_t offset,
                                         uint32_t *value);

typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t attempts;
} YudiGmu31ClkReadExtState;

typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t window_base;
    uint32_t window_size;
    uint32_t gcc_base;
    uint32_t gcc_size;
    /* 1 only when a GCC read callback was supplied. */
    uint32_t gcc_present;
    uint32_t outcome;
    /* Successful reads only; a failed callback does not count. */
    uint32_t reads;
    uint32_t state[YUDI_GMU31_CLK_READ_EXT_COUNT];
    uint32_t reason[YUDI_GMU31_CLK_READ_EXT_COUNT];
    /* Samples actually read; the rest stay 0 in the record but print UNREAD. */
    uint32_t sample[YUDI_GMU31_CLK_READ_EXT_COUNT]
                   [YUDI_GMU31_CLK_READ_EXT_SAMPLES];
    uint32_t read_len[YUDI_GMU31_CLK_READ_EXT_COUNT];
} YudiGmu31ClkReadExtResult;

/* Fixed metadata: contract order is asserted by the host test. */
unsigned yudi_gmu31_clk_read_ext_count(void);
const char *yudi_gmu31_clk_read_ext_name(unsigned index);
/* Register label for the log: "win+0x..." for the GMU-window items and
 * "gcc+0x..." for the GCC item. A label is not an offset the other callback
 * may receive. */
const char *yudi_gmu31_clk_read_ext_register(unsigned index);

int yudi_gmu31_clk_read_ext_window_matches_board(uint32_t window_base,
                                                 uint32_t window_size);

/* 1 only for present==1 and a value inside [MIN_MODE, MAX_MODE]. The glue
 * passes what PE_parse_boot_argn() returned for yudi-gmu31-cx-read. */
int yudi_gmu31_clk_read_ext_wanted(int present, int value);

/* Pointer contract: `state` and `out` live in caller storage and must not
 * overlap. The implementation writes `out` in place through its own pointer (a
 * stack copy would become a memcpy import in the freestanding arm64 object), so
 * aliasing the two is caller error and is not detected or supported.
 *
 * Samples the three items once:
 *
 *   1. validates the window shape and both GPUCC offsets (no read on failure,
 *      attempt not consumed);
 *   2. refuses a repeat with ERR_REPEAT (no callback runs);
 *   3. refuses a resolved window that is not the board window with
 *      OUTCOME_WINDOW_REJECTED, zero reads and an attempt consumed;
 *   4. samples each item SAMPLES times, in contract order, through the matching
 *      callback only.
 *
 * gcc_read may be NULL, or gcc_base/gcc_size may be anything: the GCC item then
 * stays UNREAD (NO_GCC_WINDOW / NON_BOARD_WINDOW) with zero GCC reads, while the
 * two GPUCC items are still sampled. A read failure returns ERR_READ and still
 * fills an explicit verdict for every item. `out` is zeroed first, so a refused
 * call never leaves a fabricated record. */
int yudi_gmu31_clk_read_ext_probe_once(
    uint32_t window_base, uint32_t window_size, uint32_t gcc_base,
    uint32_t gcc_size, YudiGmu31ClkReadExtState *state,
    YudiGmu31ClkReadExtRead32 read32, void *ctx,
    YudiGmu31ClkReadExtRead32 gcc_read, void *gcc_ctx,
    YudiGmu31ClkReadExtResult *out);

/* Formats the block without a trailing newline, lines separated by '\n'. A
 * record whose outcome is NONE, whose verdicts and samples disagree, or whose
 * read count is not the sum of the per-item lengths is refused and the
 * destination zeroed. Values that were not read print UNREAD, never
 * 0x00000000. A record is rejected when a STABLE/CHANGING verdict does not have
 * three samples, when a STABLE verdict's samples differ, or when a CHANGING
 * verdict's samples are all equal. */
int yudi_gmu31_clk_read_ext_format(const YudiGmu31ClkReadExtResult *result,
                                   char *buffer, size_t capacity,
                                   size_t *out_len);

#ifdef __cplusplus
}
#endif
#endif
