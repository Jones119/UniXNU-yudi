/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 CLOCK read-only observation extension XNU glue.
 *
 * Scope: one read-only sampling pass over the already-resolved GMU window plus
 * the fixed GCC window, at the same resolution point the platform provider
 * already uses. It walks no device tree, has no write callback and no delay
 * callback, and it has no owner-report call at all.
 *
 * Gate: it runs only inside the existing experimental yudi-gmu31-cx-read
 * argument (value 1 or 2), so a default yudi-gmu31-xnu=1 boot performs no
 * mapping and no read and the command-line budget is unchanged. No new switch
 * exists.
 *
 * Both mappings are kIOMapReadOnly and the core has no store path, so this file
 * cannot enable a clock, release CM3 or touch HFI. A stable word, a changing
 * word and a failed read are three different log lines; none of them is a
 * ready bit. Nothing here changes `prepared`, `missing`, `ready_mask`, an
 * eligibility or release_ready().
 *
 * Failure is silent except two single lines: `skipped no-window` when the
 * resolver delivered no GMU window, and the core's `rejected ...` line when the
 * resolved window is not the board window. */
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

#include "yudi_gmu31_clk_read_ext.h"

namespace {

/* The formatted block, the result and the one-shot word live here because the
 * line must survive until the log consumer copies it; the core owns no
 * writable state. */
static char gBlock[YUDI_GMU31_CLK_READ_EXT_MIN_BYTES];
static YudiGmu31ClkReadExtResult gResult;
static YudiGmu31ClkReadExtState gState = {
    YUDI_GMU31_CLK_READ_EXT_VERSION,
    (uint32_t)sizeof(YudiGmu31ClkReadExtState),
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
 * and next to the other read-only observation glues. */
extern "C" void yudi_gmu31_clk_read_ext_boot(uint32_t window_base,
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
    if (!yudi_gmu31_clk_read_ext_wanted(present, mode)) return;
    if (!window_valid || window_size == 0u ||
        (uint64_t)window_base + (uint64_t)window_size > 0x100000000ull) {
        IOLog("yudi-gmu31: clk-read-ext: skipped no-window\n");
        return;
    }

    /* A resolved window that is not the board GMU window is refused by the core
     * with one line and zero reads, so no wrong-offset read and no mapping
     * happens. The core repeats the check, so the decision is host-tested
     * rather than glue-only. */
    if (!yudi_gmu31_clk_read_ext_window_matches_board(window_base,
                                                      window_size)) {
        rc = yudi_gmu31_clk_read_ext_probe_once(
            window_base, window_size, 0u, 0u, &gState, read32_mapped, nullptr,
            nullptr, nullptr, &gResult);
        if (rc == YUDI_GMU31_CLK_READ_EXT_OK &&
            yudi_gmu31_clk_read_ext_format(&gResult, gBlock, sizeof(gBlock),
                                           &length) ==
                YUDI_GMU31_CLK_READ_EXT_OK)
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
     * the GCC item stays unread with zero GCC reads and the two GPUCC items are
     * still sampled. Nothing here can write to either window. */
    gcc_memory = IODeviceMemory::withRange(YUDI_GMU31_CLK_READ_EXT_GCC_BASE,
                                           YUDI_GMU31_CLK_READ_EXT_GCC_SIZE);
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

    rc = yudi_gmu31_clk_read_ext_probe_once(
        window_base, window_size,
        gcc_map ? YUDI_GMU31_CLK_READ_EXT_GCC_BASE : 0u,
        gcc_map ? YUDI_GMU31_CLK_READ_EXT_GCC_SIZE : 0u, &gState,
        read32_mapped, words, gcc_map ? read32_mapped : nullptr, gcc_words,
        &gResult);
    map->release();
    if (gcc_map) gcc_map->release();

    /* A failed sample still carries an explicit verdict per item, so it is
     * logged; the log line names the failed item instead of a zero. */
    if (rc != YUDI_GMU31_CLK_READ_EXT_OK &&
        rc != YUDI_GMU31_CLK_READ_EXT_ERR_READ)
        return;
    if (yudi_gmu31_clk_read_ext_format(&gResult, gBlock, sizeof(gBlock),
                                       &length) != YUDI_GMU31_CLK_READ_EXT_OK)
        return;
    (void)length;
    log_block(gBlock);
}
