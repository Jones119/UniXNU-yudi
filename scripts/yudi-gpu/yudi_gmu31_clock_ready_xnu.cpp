/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 CLOCK owner readiness XNU glue.
 *
 * Scope: one read-only pass over the already-resolved GMU window plus the fixed
 * GCC window, at the same resolution point the platform provider already uses,
 * then one owner report iff every condition was proven. It walks no device
 * tree, has no write callback and no delay callback.
 *
 * Gate: it runs only inside the existing experimental yudi-gmu31-cx-read
 * argument (value 1 or 2), so a default yudi-gmu31-xnu=1 boot performs none of
 * these reads and the command-line budget is unchanged. No new switch exists.
 *
 * Both mappings are kIOMapReadOnly and the core has no store path, so this file
 * cannot enable a clock. A successful report is still only "the read-only
 * conditions hold", not "the GPU clocks run": condition 6 is UNKNOWN by
 * construction (it needs a measurement write), and conditions 1/2 only assert
 * GPLL0 lock and the two branch requests, so the expected device verdict is
 * ready=0.
 *
 * The report is the only side effect and it goes through the existing owner
 * registry, which accepts one bit per call. It cannot set `prepared` (stage5
 * still needs all six owner bits), an eligibility or release_ready().
 *
 * Failure is silent except two single lines: `skipped no-window` when the
 * resolver delivered no GMU window, and the core's `rejected ...` line when
 * the resolved window is not the board window. Neither reports anything. */
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

#include "yudi_gmu31_clock_ready.h"
#include "yudi_gmu31_ready.h"

namespace {

/* The formatted block, the result and the one-shot word live here because the
 * line must survive until the log consumer copies it; the core owns no
 * writable state. */
static char gBlock[YUDI_GMU31_CLK_READY_MIN_BYTES];
static YudiGmu31ClockReadyResult gResult;
static YudiGmu31ClockReadyState gState = {
    YUDI_GMU31_CLK_READY_VERSION,
    (uint32_t)sizeof(YudiGmu31ClockReadyState),
    0u,
};

/* Reads through the read-only mapping. The core only passes a validated
 * window-relative offset; `words` is the window's virtual base. */
static int read32_mapped(void *ctx, uint32_t offset, uint32_t *value)
{
    volatile uint32_t *words = static_cast<volatile uint32_t *>(ctx);

    if (!words || !value) return -1;
    if ((offset & 3u) != 0u) return -1;
    *value = words[offset >> 2u];
    return 0;
}

static void log_block(const char *block)
{
    IOLog("%s\n", block);
}

} // namespace

/* Called once from the platform resolution, after the ADT nodes were resolved
 * and before the stage5 status that consumes ready_mask() is evaluated. */
extern "C" void yudi_gmu31_clock_ready_boot(uint32_t window_base,
                                            uint32_t window_size,
                                            unsigned window_valid)
{
    IODeviceMemory *memory;
    IOMemoryMap *map;
    void *words;
    IODeviceMemory *gcc_memory;
    IOMemoryMap *gcc_map = nullptr;
    void *gcc_words = nullptr;
    size_t length = 0;
    int mode = 0;
    int present;
    int rc;

    if (gState.attempts != 0u) return;
    /* Inherited experiment gate: only inside yudi-gmu31-cx-read=1|2. A default
     * yudi-gmu31-xnu=1 boot returns here and does not touch the window. */
    present = PE_parse_boot_argn("yudi-gmu31-cx-read", &mode,
                                 (int)sizeof(mode)) != 0
                  ? 1
                  : 0;
    if (!yudi_gmu31_clock_ready_wanted(present, mode)) return;
    if (!window_valid || window_size == 0u ||
        (uint64_t)window_base + (uint64_t)window_size > 0x100000000ull) {
        IOLog("yudi-gmu31: clk-ready: skipped no-window\n");
        return;
    }

    /* A resolved window that is not the board GMU window is refused by the
     * core with one named line and zero reads, so no wrong-offset read and no
     * mapping happens. The core repeats the check, so the decision is
     * host-tested rather than glue-only. */
    if (!yudi_gmu31_clock_ready_window_matches_board(window_base,
                                                     window_size)) {
        rc = yudi_gmu31_clock_ready_probe_once(window_base, window_size,
                                               &gState, read32_mapped, nullptr,
                                               &gResult);
        if (rc == YUDI_GMU31_CLK_READY_OK &&
            yudi_gmu31_clock_ready_format(&gResult, gBlock, sizeof(gBlock),
                                          &length) ==
                YUDI_GMU31_CLK_READY_OK)
            log_block(gBlock);
        return;
    }

    memory = IODeviceMemory::withRange(window_base, window_size);
    if (!memory) return;
    map = memory->map(kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly);
    memory->release();
    if (!map) return;
    words = reinterpret_cast<void *>(map->getVirtualAddress());
    if (!words) {
        map->release();
        return;
    }

    /* Second read-only window: GCC 0x00100000+0x1f4200 from the stock DTB
     * clock-controller@100000 node. It is optional: when the mapping is refused
     * the two GCC conditions stay UNKNOWN with zero GCC reads and the GPUCC
     * walk still runs. Nothing here can write to either window. */
    gcc_memory = IODeviceMemory::withRange(YUDI_GMU31_CLK_READY_GCC_BASE,
                                           YUDI_GMU31_CLK_READY_GCC_SIZE);
    if (gcc_memory) {
        gcc_map = gcc_memory->map(kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly);
        gcc_memory->release();
        if (gcc_map) {
            gcc_words = reinterpret_cast<void *>(gcc_map->getVirtualAddress());
            if (!gcc_words) {
                gcc_map->release();
                gcc_map = nullptr;
            }
        }
    }

    rc = yudi_gmu31_clock_ready_probe_once_gcc(
        window_base, window_size, YUDI_GMU31_CLK_READY_GCC_BASE,
        YUDI_GMU31_CLK_READY_GCC_SIZE, &gState, read32_mapped, words,
        gcc_map ? read32_mapped : nullptr, gcc_words, &gResult);
    map->release();
    if (gcc_map) gcc_map->release();

    /* A failed read still carries an explicit per-condition verdict, so it is
     * logged; it reports only when required conditions 1..5 are TRUE with no
     * FALSE (condition 6 is observational only). */
    if (rc != YUDI_GMU31_CLK_READY_OK && rc != YUDI_GMU31_CLK_READY_ERR_READ)
        return;
    if (yudi_gmu31_clock_ready_format(&gResult, gBlock, sizeof(gBlock),
                                      &length) != YUDI_GMU31_CLK_READY_OK)
        return;
    (void)length;
    log_block(gBlock);

    if (yudi_gmu31_clock_ready_should_report(&gResult))
        (void)yudi_gmu31_ready_report(YUDI_GMU31_READY_CLOCK);
}

/* Called by the clock-write post-write re-sample so the CLOCK owner bit stays
 * strictly reported from this registered owner file. */
extern "C" void yudi_gmu31_clock_ready_report_result(
    const YudiGmu31ClockReadyResult *result)
{
    if (yudi_gmu31_clock_ready_should_report(result))
        (void)yudi_gmu31_ready_report(YUDI_GMU31_READY_CLOCK);
}
