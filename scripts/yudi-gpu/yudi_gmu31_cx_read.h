/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 CX read-only snapshot core (freestanding, host-testable).
 *
 * One question only: when the GPU CX domain is powered, are the GPUCC clock
 * registers that stage12/13/15/16 already know about readable through the GMU
 * window, and do their raw values match the nominal rows the platform claims?
 *
 * The core is deliberately narrower than a driver:
 *
 *   - it takes a window base/size and one read32 callback; there is no write
 *     callback in the type and no write anywhere in the implementation;
 *   - it owns no global or static writable state: the per-boot one-shot word
 *     and the result live in caller-supplied storage;
 *   - every offset is a fixed relative offset inside the resolved GMU window,
 *     validated before the first read, so an out-of-window offset refuses the
 *     whole snapshot instead of guessing an address;
 *   - a failed callback ends the snapshot with a fixed error code and no
 *     partial result is formatted, because a short read must never look like a
 *     reading of a different register;
 *   - `powered` decodes GDSCR bit31 only. That bit is a working assumption
 *     taken from the vendor GDSC encoding (PWR_ON = BIT(31)); yudi's own
 *     hardware has not confirmed it, and this snapshot does not decide CX
 *     power (stock CX GDSC also has a separate hw-ctrl register at +0x953c).
 *
 * Nothing here releases CM3, touches HFI, votes ICC/DDR, programs a clock or
 * enables a branch. Values are raw readings; a reading is not a ready bit.
 */
#ifndef YUDI_GMU31_CX_READ_H
#define YUDI_GMU31_CX_READ_H

#include <stddef.h>
#include <stdint.h>

#include "yudi_gmu_platform.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_GMU31_CX_READ_VERSION 1u
/* The only window this snapshot may read, from the board evidence carried by
 * yudi_gmu_platform.h (the same constants the v1 platform validator checks a
 * resolved GMU node against). A resolved window that differs is refused with a
 * single logged line instead of being read. */
#define YUDI_GMU31_CX_READ_WINDOW_BASE YUDI_GMU_PLATFORM_GMU_BASE
#define YUDI_GMU31_CX_READ_WINDOW_SIZE YUDI_GMU_PLATFORM_GMU_SIZE
/* GDSCR offset relative to the resolved GMU window.
 *
 * The task text says "GDSCR at GMU window relative 0x9108", but 0x9108 is the
 * GPUCC-relative offset (docs/gpu-acceleration-plan.md: `cc+0x9108`). Inside
 * the 0x03d68000+0x37000 GMU window the same register is
 * 0x03d68000 + 0x31108 = 0x03d99108 = GPUCC + 0x9108, which is also the offset
 * recorded in docs/gpu-stage31-owner-readonly.md §6.3. Reading window +0x9108
 * would touch 0x03d71108, an address no evidence in this repository names, so
 * this module reads +0x31108 and does not guess. The discrepancy is reported
 * for confirmation; until then 0x31108 is the only GDSCR offset used. */
#define YUDI_GMU31_CX_READ_GDSCR_OFFSET 0x31108u
/* Working assumption, not a proven yudi fact: GDSC PWR_ON is bit31
 * (vendor gdsc.c encodes PWR_ON=BIT(31), SW_COLLAPSE=BIT(0)). */
#define YUDI_GMU31_CX_READ_GDSCR_POWER_ON 0x80000000u
/* Fixed entry count; the order is part of the contract and is asserted by the
 * host test so a reshuffle cannot silently change what the log means. */
#define YUDI_GMU31_CX_READ_COUNT 10u
/* 66 bytes for the GDSCR line plus 10 * 47-byte entry lines plus separators is
 * 546; 576 keeps the whole block intact with headroom and no dynamic memory. */
#define YUDI_GMU31_CX_READ_MIN_BYTES 576u

enum {
    YUDI_GMU31_CX_READ_OK = 0,
    /* NULL out/state/read32, or a state/result built by another version. */
    YUDI_GMU31_CX_READ_ERR_INPUT = -1,
    /* The resolved window cannot contain all fixed offsets (size, alignment,
     * 32-bit wrap): nothing was read. */
    YUDI_GMU31_CX_READ_ERR_WINDOW = -2,
    /* This per-boot state already consumed its single attempt: nothing was
     * read and no callback ran. */
    YUDI_GMU31_CX_READ_ERR_REPEAT = -3,
    /* The read32 callback failed; the snapshot stops there and is not
     * formatted (a failed read is not a zero and not a stable value). */
    YUDI_GMU31_CX_READ_ERR_READ = -4,
    /* The destination cannot hold the whole block; it is zeroed. */
    YUDI_GMU31_CX_READ_ERR_SPACE = -5
};

enum {
    /* No outcome yet: refused, or stopped by a failed read. */
    YUDI_GMU31_CX_READ_OUTCOME_NONE = 0u,
    /* GDSCR bit31 == 0: GPUCC was not read at all. */
    YUDI_GMU31_CX_READ_OUTCOME_SKIPPED = 1u,
    /* GDSCR bit31 == 1 and all fixed offsets were read. */
    YUDI_GMU31_CX_READ_OUTCOME_READ = 2u,
    /* The resolved window is inside 32 bits and covers every fixed offset, but
     * it is not the board window: refused with one line, nothing read. */
    YUDI_GMU31_CX_READ_OUTCOME_WINDOW_REJECTED = 3u
};

/* Reads one aligned 32-bit word at a GMU-window relative byte offset. Returns
 * 0 on success; any other value aborts the snapshot. The callback receives the
 * relative offset, never an absolute address, so it cannot be handed a guessed
 * physical address by this module. */
typedef int (*YudiGmu31CxRead32)(void *ctx, uint32_t offset, uint32_t *value);

/* Per-boot one-shot word. attempts is 0 before the single allowed snapshot and
 * 1 afterwards, including after a failed read: a fault is retained, not
 * retried. */
typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t attempts;
} YudiGmu31CxReadState;

typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t window_base;
    uint32_t window_size;
    uint32_t outcome;
    uint32_t gdscr;
    uint32_t powered;
    uint32_t read_mask;
    uint32_t value[YUDI_GMU31_CX_READ_COUNT];
} YudiGmu31CxReadResult;

/* Boot-arg predicate: enabled only for a present argument whose integer value
 * is exactly 1. 0, 2, -1, a non-numeric parse or an absent argument are all
 * disabled. */
int yudi_gmu31_cx_read_wanted(int present, int value);

/* True only for the board GMU window recorded in yudi_gmu_platform.h. The glue
 * calls this before creating a mapping so a rejected window never touches
 * MMIO; yudi_gmu31_cx_read_once() repeats the check itself and turns it into a
 * single logged line, so the decision is host-tested. */
int yudi_gmu31_cx_read_window_matches_board(uint32_t window_base,
                                            uint32_t window_size);

/* Fixed entry metadata. Out-of-range indices return count 0 / offset 0 / NULL. */
unsigned yudi_gmu31_cx_read_count(void);
uint32_t yudi_gmu31_cx_read_offset(unsigned index);
const char *yudi_gmu31_cx_read_name(unsigned index);

/* Performs the single read-only snapshot:
 *
 *   1. validates the window against every fixed offset (no read on failure);
 *   2. refuses any window that is not the board window with
 *      OUTCOME_WINDOW_REJECTED and one logged line: the attempt is consumed and
 *      the read32 callback is never invoked, so the reject path needs no
 *      mapping;
 *   3. reads GDSCR once and stops with OUTCOME_SKIPPED when bit31 is 0;
 *   4. otherwise reads the ten fixed offsets in contract order.
 *
 * `out` is zeroed on every call before anything else, so a refused snapshot
 * leaves a record with struct_version 0 and never a fabricated value. The
 * attempt is consumed once the window is inside 32 bits and covers every fixed
 * offset, i.e. from the board-window decision onwards; a bound/alignment
 * failure is reported without consuming it. */
int yudi_gmu31_cx_read_once(uint32_t window_base, uint32_t window_size,
                            YudiGmu31CxReadState *state,
                            YudiGmu31CxRead32 read32, void *ctx,
                            YudiGmu31CxReadResult *out);

/* Formats the block without a trailing newline, lines separated by '\n':
 *
 *   yudi-gmu31: cx-read: window=0x<8 hex>+0x<8 hex> rejected expected=0x<8 hex>+0x<8 hex>
 *   yudi-gmu31: cx-read: window=0x<8 hex> gdscr=0x<8 hex> powered=0 skip
 *   yudi-gmu31: cx-read: window=0x<8 hex> gdscr=0x<8 hex> powered=1
 *   yudi-gmu31: cx-read: gmu_rcg_cmd=0x<8 hex>
 *   ... ten entry lines in contract order
 *
 * All or nothing: a partial, skipped-with-entries or otherwise inconsistent
 * record is refused, and the destination is zeroed. */
int yudi_gmu31_cx_read_format(const YudiGmu31CxReadResult *result,
                              char *buffer, size_t capacity, size_t *out_len);

#ifdef __cplusplus
}
#endif
#endif
