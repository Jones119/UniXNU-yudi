/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 stage31 clock-tree write candidate XNU glue.
 *
 * Scope: one write-capable pass over the already-resolved GMU window and the
 * board GCC window, and only when the dedicated `yudi-gmu31-clock-write` boot
 * argument is present with the exact value 1. Absent, 0, 2, negative and
 * non-numeric all return before the first allocation, so a default boot maps
 * nothing, reads nothing and writes nothing.
 *
 * Mapping discipline: every read goes through a kIOMapReadOnly mapping of its
 * window, so the eight gates and every readback cannot store even by accident.
 * A writable view exists only for the two windows this sequence may write (GMU
 * and GCC), is created lazily by writable_for() on the first store into that
 * window, and is reachable only through write32_mapped(), which the core calls
 * at an offset it already validated. A run that stops in the gate phase - the
 * zero-write case - therefore never asks for write permission at all. Both window pairs are the board tuples the existing
 * resolver and the read-only CLOCK producer already use, so this file adds no
 * board address and no second device-tree walk.
 *
 * What it does not do: no CX enable or collapse, no `0x9534`, no GPUCC PLL0/PLL1
 * or `0x7000`, no XO RCG rewrite, no GCC parent vote, no GX/GBIF write, no ICC
 * or DDR vote, no firmware load, no CM3 release, no HFI, no SMMU, no owner
 * report, and no change to `prepared`, `ready_mask`, `missing`, the three
 * eligibilities or release_ready(). A completed block is a set of register
 * requests with their readbacks; it is not a clock rate and not a ready bit.
 *
 * Failure policy: a missing/invalid window, a failed allocation or mapping and a
 * failed read before the first write are silent and change no return code. A
 * resolved window that is not a board tuple prints one `rejected` line with zero
 * mappings. Every stop after the first write prints its line, because a store
 * may already be in flight and silence would hide it. The attempt happens once
 * per boot and a retained failure is never retried. */
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

#include "yudi_gmu31_clock_ready.h"
#include "yudi_gmu31_clock_write.h"

extern "C" void yudi_gmu31_clock_ready_report_result(
    const YudiGmu31ClockReadyResult *result);

namespace {

/* The formatted block, the record and the one-shot word live here because the
 * line must survive until the log consumer copies it; the core owns no writable
 * state. */
static char gBlock[YUDI_GMU31_CLK_WRITE_MIN_BYTES];
static YudiGmu31ClockWriteResult gResult;
static YudiGmu31ClockWriteState gState = {
    YUDI_GMU31_CLK_WRITE_VERSION,
    (uint32_t)sizeof(YudiGmu31ClockWriteState),
    0u,
};

/* One pair of windows: a read-only view for every read and a writable view used
 * only by write32_mapped(). The writable views start empty: writable_for()
 * creates one the first time the core actually stores into that window, so a run
 * that stops in the gate phase (the zero-write case) never asks for write
 * permission at all. */
struct Windows {
    volatile uint32_t *gmu_read;
    volatile uint32_t *gcc_read;
    volatile uint32_t *gmu_write;
    volatile uint32_t *gcc_write;
    uint32_t gmu_base;
    uint32_t gmu_size;
};

static volatile uint32_t *pick_read(const Windows *windows, unsigned window)
{
    if (!windows) return nullptr;
    return window == YUDI_GMU31_CLK_WRITE_WINDOW_GCC ? windows->gcc_read
                                                     : windows->gmu_read;
}

static volatile uint32_t *pick_write(const Windows *windows, unsigned window)
{
    if (!windows) return nullptr;
    return window == YUDI_GMU31_CLK_WRITE_WINDOW_GCC ? windows->gcc_write
                                                     : windows->gmu_write;
}

/* Reads through the read-only mapping. The core only ever passes a validated
 * window-relative offset; a NULL word pointer means the read-only map failed,
 * which is a failed read and never a zero. */
static int read32_mapped(void *ctx, unsigned window, uint32_t offset,
                         uint32_t *value)
{
    const Windows *windows = static_cast<const Windows *>(ctx);
    volatile uint32_t *words = pick_read(windows, window);

    if (!words || !value) return -1;
    if ((offset & 3u) != 0u) return -1;
    *value = words[offset >> 2u];
    return 0;
}

static volatile uint32_t *map_window(uint32_t base, uint32_t size,
                                     unsigned flags);

/* Lazy write permission: the first store into a window creates its writable
 * view, and every later store reuses it. Returns 1 when the view exists. Each
 * assignment is its own statement so the static gate can classify the mapping as
 * the writable view it is. */
static int writable_for(Windows *windows, unsigned window)
{
    if (window == YUDI_GMU31_CLK_WRITE_WINDOW_GCC) {
        if (!windows->gcc_write)
            windows->gcc_write = map_window(YUDI_GMU31_CLK_WRITE_GCC_BASE,
                                            YUDI_GMU31_CLK_WRITE_GCC_SIZE,
                                            kIOMapAnywhere | kIOMapInhibitCache);
        return windows->gcc_write ? 1 : 0;
    }
    if (!windows->gmu_write)
        windows->gmu_write = map_window(windows->gmu_base, windows->gmu_size,
                                        kIOMapAnywhere | kIOMapInhibitCache);
    return windows->gmu_write ? 1 : 0;
}

/* The only store in this file, and the only shape the static gate allows: one
 * aligned 32-bit store at an offset the core already validated, never a
 * whole-window copy and never a memcpy/memset. */
static int write32_mapped(void *ctx, unsigned window, uint32_t offset,
                          uint32_t value)
{
    Windows *windows = static_cast<Windows *>(ctx);
    volatile uint32_t *words;

    if (!windows) return -1;
    if ((offset & 3u) != 0u) return -1;
    if (!writable_for(windows, window)) return -1;
    words = pick_write(windows, window);
    if (!words) return -1;
    words[offset >> 2u] = value;
    return 0;
}

static void delay_us_mapped(void *ctx, uint32_t microseconds)
{
    (void)ctx;
    IODelay(microseconds);
}

static volatile uint32_t *map_window(uint32_t base, uint32_t size, unsigned flags)
{
    IODeviceMemory *memory = IODeviceMemory::withRange(base, size);
    IOMemoryMap *map;
    volatile uint32_t *words;

    if (!memory) return nullptr;
    map = memory->map(flags);
    memory->release();
    if (!map) return nullptr;
    words = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
    if (!words) {
        map->release();
        return nullptr;
    }
    /* The mapping stays alive for the rest of the boot: the block is emitted
     * from the same call and no later stage reuses these pointers. */
    return words;
}

static void log_block(const char *block)
{
    IOLog("%s\n", block);
}

/* Post-write re-sample of the six clock-ready conditions through the same
 * read-only views. It has its own one-shot state, so the pre-write
 * `yudi-gmu31-clock-ready` probe is unaffected, and it can only read: the write
 * block above is already finished, no store follows, and neither ready_mask nor
 * prepared nor missing nor an eligibility nor release_ready() is touched.
 *
 * cond6 (`measured-tap`) stays UNKNOWN(write-required) on purpose: measuring the
 * tap would itself be a write, so no observation can promote it. The clock-ready
 * report is therefore still 0 after a completed write block, which the summary
 * line states explicitly so a 0 is not read as "the write failed". */
static char gPostBlock[YUDI_GMU31_CLK_READY_MIN_BYTES];
static YudiGmu31ClockReadyResult gPostReady;
static YudiGmu31ClockReadyState gPostState = {
    YUDI_GMU31_CLK_READY_VERSION,
    (uint32_t)sizeof(YudiGmu31ClockReadyState),
    0u,
};

static int post_read_gmu(void *ctx, uint32_t offset, uint32_t *value)
{
    return read32_mapped(ctx, YUDI_GMU31_CLK_WRITE_WINDOW_GMU, offset, value);
}

static int post_read_gcc(void *ctx, uint32_t offset, uint32_t *value)
{
    return read32_mapped(ctx, YUDI_GMU31_CLK_WRITE_WINDOW_GCC, offset, value);
}

/* Only the three outcomes that stored anything reach the post-write probe, so
 * this names those; "other" is never printed but keeps the switch total. */
static const char *write_outcome_name(uint32_t outcome)
{
    switch (outcome) {
    case YUDI_GMU31_CLK_WRITE_OUTCOME_DONE: return "done";
    case YUDI_GMU31_CLK_WRITE_OUTCOME_STOPPED: return "stopped";
    case YUDI_GMU31_CLK_WRITE_OUTCOME_READ_FAIL: return "read-fail";
    default: return "other";
    }
}

static void log_post_write_probe(const Windows *windows, uint32_t writes,
                                 uint32_t outcome)
{
    size_t length = 0;
    int rc;

    if (!windows || writes == 0u) return;
    if (gPostState.attempts != 0u) return;
    rc = yudi_gmu31_clock_ready_probe_once_gcc(
        windows->gmu_base, windows->gmu_size, YUDI_GMU31_CLK_WRITE_GCC_BASE,
        YUDI_GMU31_CLK_WRITE_GCC_SIZE, &gPostState, post_read_gmu,
        const_cast<Windows *>(windows), post_read_gcc,
        const_cast<Windows *>(windows), &gPostReady);
    if (rc != YUDI_GMU31_CLK_READY_OK && rc != YUDI_GMU31_CLK_READY_ERR_READ)
        return;
    /* This line states only what the probe measured. It deliberately prints no
     * ready_mask / prepared / missing / eligibility / release_ready() values:
     * this file never touches them, and the platform line has its own values
     * (missing=0x3f00 on this board), so a literal 0 here would be a fabricated
     * fact rather than an "unchanged" one. */
    IOLog("yudi-gmu31: clock-write: phase=post-write probe writes=%u "
          "outcome=%s report=%u cond6=unknown(write-required) "
          "note=post-write-clock-owner-report\n",
          (unsigned)writes, write_outcome_name(outcome),
          (unsigned)gPostReady.report);
    if (yudi_gmu31_clock_ready_format_phase(&gPostReady, "post-write", gPostBlock,
                                            sizeof(gPostBlock),
                                            &length) ==
        YUDI_GMU31_CLK_READY_OK)
        log_block(gPostBlock);
    yudi_gmu31_clock_ready_report_result(&gPostReady);
}

} // namespace

/* Called once from the existing platform resolution with the resolved GMU
 * window. window_valid is the resolver's own observation bit. The GCC window is
 * the board tuple above, the same one the read-only CLOCK producer reads. */
extern "C" void yudi_gmu31_clock_write_boot(uint32_t window_base,
                                            uint32_t window_size,
                                            unsigned window_valid)
{
    YudiGmu31ClockWriteOps ops;
    Windows windows;
    size_t length = 0;
    int value = 0;
    int present;
    int rc;

    present = PE_parse_boot_argn(YUDI_GMU31_CLK_WRITE_BOOT_ARG, &value,
                                 sizeof(value))
                  ? 1
                  : 0;
    /* Default off: only the exact value 1 reaches this path, and nothing is
     * allocated or mapped before this decision. */
    if (yudi_gmu31_clock_write_mode(present, value) !=
        YUDI_GMU31_CLK_WRITE_MODE_WRITE)
        return;
    if (!window_valid || window_size == 0u ||
        (uint64_t)window_base + (uint64_t)window_size > 0x100000000ull)
        return;
    if (gState.attempts != 0u) return;

    /* A GMU window that is not the board window is refused with one named line
     * and no mapping at all. The core repeats the check, so the decision is
     * host-tested rather than glue-only; the null context below is never
     * dereferenced on that path. */
    if (!yudi_gmu31_clock_write_window_matches_board(window_base, window_size)) {
        ops.read32 = read32_mapped;
        ops.write32 = write32_mapped;
        ops.delay_us = delay_us_mapped;
        ops.ctx = nullptr;
        rc = yudi_gmu31_clock_write_once(
            window_base, window_size, YUDI_GMU31_CLK_WRITE_GCC_BASE,
            YUDI_GMU31_CLK_WRITE_GCC_SIZE, &gState, &ops, &gResult);
        if (rc == YUDI_GMU31_CLK_WRITE_OK &&
            yudi_gmu31_clock_write_format(&gResult, gBlock, sizeof(gBlock),
                                          &length) == YUDI_GMU31_CLK_WRITE_OK)
            log_block(gBlock);
        return;
    }

    /* Reads stay read-only. No writable view is created here: writable_for()
     * asks for write permission only when the core is about to store, so a gate
     * stop maps two read-only views and nothing writable. */
    windows.gmu_write = nullptr;
    windows.gcc_write = nullptr;
    windows.gmu_base = window_base;
    windows.gmu_size = window_size;
    windows.gmu_read = map_window(window_base, window_size,
                                  kIOMapAnywhere | kIOMapInhibitCache |
                                      kIOMapReadOnly);
    windows.gcc_read = map_window(YUDI_GMU31_CLK_WRITE_GCC_BASE,
                                  YUDI_GMU31_CLK_WRITE_GCC_SIZE,
                                  kIOMapAnywhere | kIOMapInhibitCache |
                                      kIOMapReadOnly);
    if (!windows.gmu_read || !windows.gcc_read) return;

    ops.read32 = read32_mapped;
    ops.write32 = write32_mapped;
    ops.delay_us = delay_us_mapped;
    ops.ctx = &windows;

    rc = yudi_gmu31_clock_write_once(window_base, window_size,
                                     YUDI_GMU31_CLK_WRITE_GCC_BASE,
                                     YUDI_GMU31_CLK_WRITE_GCC_SIZE, &gState,
                                     &ops, &gResult);
    if (rc != YUDI_GMU31_CLK_WRITE_OK &&
        gResult.outcome == YUDI_GMU31_CLK_WRITE_OUTCOME_NONE)
        return;
    if (yudi_gmu31_clock_write_format(&gResult, gBlock, sizeof(gBlock),
                                      &length) != YUDI_GMU31_CLK_WRITE_OK)
        return;
    (void)length;
    log_block(gBlock);
    /* Only after at least one store: a zero-write run (already-on, gate stop) has
     * nothing to re-sample and stays silent. */
    log_post_write_probe(&windows, gResult.writes, gResult.outcome);
}
