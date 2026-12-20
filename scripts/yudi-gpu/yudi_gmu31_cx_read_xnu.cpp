/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 CX read-only snapshot XNU glue.
 *
 * Scope: one read-only pass over the already-resolved GMU window when the
 * yudi-gmu31-cx-read boot argument is present and exactly 1. The window
 * base/size are the ones the existing platform resolver (resolve_status() in
 * yudi_gmu31_platform_xnu.cpp) read from the "gmu" ADT node; this file adds no
 * board address, no second tree walk and no new boot flow.
 *
 * What it does not do: no write of any register, no clock enable, no CX vote,
 * no CM3 release, no HFI, no ready/eligibility change. The mapping is created
 * with kIOMapReadOnly and the core has no write callback, so a store cannot be
 * issued through this path. Read-only here is established by three things: the
 * core's read32-only entry points, the host test's zero write-call count and
 * the read-only mapping flag. A byte-identical window afterwards is only a
 * regression check, not proof, because writing a value back unchanged would
 * also leave the bytes equal.
 *
 * Failure is silent: a missing window, a failed mapping or a failed read
 * produces no line and changes no return code. A resolved window that is not
 * the board window is the one exception: it prints a single `rejected ...
 * expected=...` line naming the base and size, then stays quiet. The snapshot
 * is attempted once per boot; a retained failure is not retried.
 *
 * GDSCR bit31 is a working assumption (vendor GDSC PWR_ON = BIT(31)), not a
 * proven yudi fact: the device log is what validates it. A bit31=0 line means
 * "GPUCC was not read", never "CX is off"; a bit31=1 line means "these
 * registers were readable", never "the clocks run at the nominal rate". */
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

#include "yudi_gmu31_cx_read.h"

namespace {

/* The formatted block, the result and the one-shot word live here because the
 * snapshot must survive until the log consumer copies it; the core itself owns
 * no writable state. */
static char gBlock[YUDI_GMU31_CX_READ_MIN_BYTES];
static YudiGmu31CxReadResult gResult;
static YudiGmu31CxReadState gState = {
    YUDI_GMU31_CX_READ_VERSION,
    (uint32_t)sizeof(YudiGmu31CxReadState),
    0u,
};

/* Reads through the read-only mapping. The core only ever passes a validated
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

/* Called once from the existing platform resolution with the resolved window.
 * window_valid is the resolver's own observation bit: when the tree did not
 * deliver a GMU window there is nothing to read and nothing to report. */
extern "C" void yudi_gmu31_cx_read_boot(uint32_t window_base,
                                        uint32_t window_size,
                                        unsigned window_valid)
{
    IODeviceMemory *memory;
    IOMemoryMap *map;
    void *words;
    int value = 0;
    int present;
    size_t length = 0;
    int rc;

    present = PE_parse_boot_argn("yudi-gmu31-cx-read", &value, sizeof(value))
                  ? 1
                  : 0;
    if (!yudi_gmu31_cx_read_wanted(present, value)) return;
    if (!window_valid || window_size == 0u ||
        (uint64_t)window_base + (uint64_t)window_size > 0x100000000ull)
        return;
    /* Do not even create a second mapping: the core still refuses a repeat
     * with YUDI_GMU31_CX_READ_ERR_REPEAT, this only keeps the retained
     * single attempt from touching the window again. */
    if (gState.attempts != 0u) return;

    /* window_matches_board: a resolved window that is not the board GMU window
     * is refused with one named line and no mapping at all. The core repeats
     * the check, so the decision is host-tested rather than glue-only; the
     * null context below is never dereferenced on that path. */
    if (!yudi_gmu31_cx_read_window_matches_board(window_base, window_size)) {
        rc = yudi_gmu31_cx_read_once(window_base, window_size, &gState,
                                     read32_mapped, nullptr, &gResult);
        if (rc == YUDI_GMU31_CX_READ_OK &&
            yudi_gmu31_cx_read_format(&gResult, gBlock, sizeof(gBlock),
                                      &length) == YUDI_GMU31_CX_READ_OK)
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

    rc = yudi_gmu31_cx_read_once(window_base, window_size, &gState,
                                 read32_mapped, words, &gResult);
    map->release();
    if (rc != YUDI_GMU31_CX_READ_OK) return;
    if (yudi_gmu31_cx_read_format(&gResult, gBlock, sizeof(gBlock),
                                  &length) != YUDI_GMU31_CX_READ_OK)
        return;
    (void)length;
    log_block(gBlock);
}
