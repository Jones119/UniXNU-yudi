/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 CX diting-style enable XNU glue.
 *
 * Scope: one write-capable pass over the already-resolved GMU window, and only
 * when the shared yudi-gmu31-cx-read boot argument is present with the exact
 * value 2. Value 1 keeps the read-only snapshot (yudi_gmu31_cx_read_xnu.cpp);
 * everything else is off, so the default is unchanged and no new command-line
 * switch is introduced.
 *
 * The window base/size are the ones the existing platform resolver
 * (resolve_status() in yudi_gmu31_platform_xnu.cpp) read from the "gmu" ADT
 * node. This file adds no board address, no second tree walk and no new boot
 * flow. It creates one writable mapping (kIOMapAnywhere | kIOMapInhibitCache,
 * no kIOMapReadOnly), and the only store that can reach it is write32_mapped(),
 * called once by the core at GDSCR. Read32 goes through its own callback.
 *
 * What it does not do: no GCC 0x81004 write (that branch was already 1 in
 * device session 55EC11C7 and there is no GCC window here), no RCG/CBCR/PLL/
 * BCR/GX/GBIF write, no CX ARC vote, no ICC/DDR vote, no firmware load, no CM3
 * release, no HFI, no SMMU, no collapse or restore, and no change to
 * `prepared`, `ready_mask`, `missing`, the three eligibilities or
 * release_ready().
 *
 * Failure policy: a missing window, a failed mapping, a failed read before the
 * write and a refused write are silent and change no return code. A resolved
 * window that is not the board window prints one `rejected ... expected=...`
 * line. Busy, timeout and a read failure after the write each print one line,
 * because a write may already be in flight and silence would hide it. The
 * attempt happens once per boot; a retained busy/timeout/failure is never
 * retried. */
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

#include "yudi_gmu31_cx_enable.h"
#include "yudi_gmu31_power_ready.h"

namespace {

/* The formatted block, the result and the one-shot word live here because the
 * line must survive until the log consumer copies it; the core itself owns no
 * writable state. */
static char gBlock[YUDI_GMU31_CX_EN_MIN_BYTES];
static YudiGmu31CxEnableResult gResult;
static YudiGmu31CxEnableState gState = {
    YUDI_GMU31_CX_EN_VERSION,
    (uint32_t)sizeof(YudiGmu31CxEnableState),
    0u,
};

/* Reads through the mapping. The core only ever passes a validated
 * window-relative offset; `words` is the window's virtual base. */
static int read32_mapped(void *ctx, uint32_t offset, uint32_t *value)
{
    volatile uint32_t *words = static_cast<volatile uint32_t *>(ctx);

    if (!words || !value) return -1;
    if ((offset & 3u) != 0u) return -1;
    *value = words[offset >> 2u];
    return 0;
}

/* The only store in this file. It is deliberately the single narrow shape the
 * static gate allows: one aligned 32-bit store at an offset the core already
 * validated, never a whole-window copy, never a memcpy/memset. */
static int write32_mapped(void *ctx, uint32_t offset, uint32_t value)
{
    volatile uint32_t *words = static_cast<volatile uint32_t *>(ctx);

    if (!words) return -1;
    if ((offset & 3u) != 0u) return -1;
    words[offset >> 2u] = value;
    return 0;
}

static void delay_us_mapped(void *ctx, uint32_t microseconds)
{
    (void)ctx;
    IODelay(microseconds);
}

static void log_block(const char *block)
{
    IOLog("%s\n", block);
}

} // namespace

/* Called once from the existing platform resolution with the resolved window.
 * window_valid is the resolver's own observation bit. */
extern "C" void yudi_gmu31_cx_enable_boot(uint32_t window_base,
                                          uint32_t window_size,
                                          unsigned window_valid)
{
    YudiGmu31CxEnableOps ops;
    IODeviceMemory *memory;
    IOMemoryMap *map;
    void *words;
    size_t length = 0;
    int value = 0;
    int present;
    int rc;

    present = PE_parse_boot_argn("yudi-gmu31-cx-read", &value, sizeof(value))
                  ? 1
                  : 0;
    /* Default off: only the exact value 2 reaches the enable path, and value 1
     * belongs to the read-only snapshot, which runs from its own glue. */
    if (yudi_gmu31_cx_enable_mode(present, value) !=
        YUDI_GMU31_CX_EN_MODE_ENABLE)
        return;
    if (!window_valid || window_size == 0u ||
        (uint64_t)window_base + (uint64_t)window_size > 0x100000000ull)
        return;
    if (gState.attempts != 0u) return;

    ops.read32 = read32_mapped;
    ops.write32 = write32_mapped;
    ops.delay_us = delay_us_mapped;
    ops.ctx = nullptr;

    /* A window that is not the board GMU window is refused with one named line
     * and no mapping at all. The core repeats the check, so the decision is
     * host-tested rather than glue-only; the null context below is never
     * dereferenced on that path. */
    if (!yudi_gmu31_cx_read_window_matches_board(window_base, window_size)) {
        rc = yudi_gmu31_cx_enable_once(window_base, window_size, &gState, &ops,
                                       &gResult);
        if (rc == YUDI_GMU31_CX_EN_OK &&
            yudi_gmu31_cx_enable_format(&gResult, gBlock, sizeof(gBlock),
                                        &length) == YUDI_GMU31_CX_EN_OK)
            log_block(gBlock);
        return;
    }

    memory = IODeviceMemory::withRange(window_base, window_size);
    if (!memory) return;
    /* Writable on purpose: this is the one path that must issue a store. It is
     * reachable only with the boot argument value 2. */
    map = memory->map(kIOMapAnywhere | kIOMapInhibitCache);
    memory->release();
    if (!map) return;
    words = reinterpret_cast<void *>(map->getVirtualAddress());
    if (!words) {
        map->release();
        return;
    }
    ops.ctx = words;

    rc = yudi_gmu31_cx_enable_once(window_base, window_size, &gState, &ops,
                                   &gResult);
    map->release();
    if (rc != YUDI_GMU31_CX_EN_OK &&
        gResult.outcome == YUDI_GMU31_CX_EN_OUTCOME_NONE)
        return;
    if (yudi_gmu31_cx_enable_format(&gResult, gBlock, sizeof(gBlock),
                                    &length) != YUDI_GMU31_CX_EN_OK)
        return;
    (void)length;
    log_block(gBlock);
    /* Feed real post-write hardware readbacks into the POWER owner reporter.
     * Only OUTCOME_ENABLED read both GDSCR (0x9108) and HW_CTRL (0x953c); no
     * other outcome is allowed to report YUDI_GMU31_READY_POWER. */
    if (gResult.outcome == YUDI_GMU31_CX_EN_OUTCOME_ENABLED) {
        YudiGmu31PowerReadyFacts facts = {
            YUDI_GMU31_PWR_READY_VERSION,
            (uint32_t)sizeof(YudiGmu31PowerReadyFacts),
            1u,
            1u,
            1u,
            gResult.gdscr_after,
            gResult.hw_ctrl_final,
            0,
        };
        YudiGmu31PowerReadyResult power_result;
        int power_rc = yudi_gmu31_power_ready_submit(&facts, &power_result);
        IOLog("yudi-gmu31: power-ready: rc=%d fail=0x%02x report=%u\n",
              power_rc, (unsigned)power_result.fail_mask,
              (unsigned)power_result.report);
    }
}
