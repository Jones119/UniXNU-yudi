/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test for the GMU31 CLOCK readiness XNU glue.
 *
 * The real yudi_gmu31_clock_ready_xnu.cpp is compiled against the xnu stubs;
 * this file supplies them: a fake GMU window behind a fake read-only mapping, a
 * controllable PE_parse_boot_argn(), an IOLog capture, and the real owner
 * registry so "no report" is checked against ready_mask(). Every scenario runs
 * in its own process because the glue keeps a per-boot one-shot word.
 *
 * Asserted per scenario: the inherited yudi-gmu31-cx-read gate (absent/0/3/
 * negative map nothing), the no-window line, null-ctx silence, the reject line
 * with zero mappings, one attempt per boot, the exact read-only mapping flags,
 * an eight-line verdict block ending in ready=0 report=0, ready_mask() still 0,
 * and the fake window byte-for-byte unchanged (no store reached the mapping).
 *
 * Host-only: no device, no kernel, no real MMIO. */
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <pexpert/pexpert.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "yudi_gmu31_clock_ready.h"
#include "yudi_gmu31_ready.h"

extern "C" void yudi_gmu31_clock_ready_boot(uint32_t window_base,
                                            uint32_t window_size,
                                            unsigned window_valid);

namespace {

constexpr uint32_t kBase = 0x03d68000u;
constexpr uint32_t kSize = 0x37000u;
constexpr uint32_t kWords = kSize / 4u;

uint32_t gWindow[kWords];
uint32_t gSnapshot[kWords];

bool gPresent = false;
int gValue = 0;
bool gFailRange = false;
bool gFailMap = false;
bool gFailVirtual = false;
uint32_t gRequestedBase = 0;
uint32_t gRequestedSize = 0;
unsigned gAllocations = 0;
unsigned gMaps = 0;
unsigned gMapFlags = 0;
unsigned gReleases = 0;

char gLog[8192];
size_t gLogLength = 0;

IODeviceMemory gMemory;
IOMemoryMap gMapping;

constexpr unsigned kNominalLines = 8u;

void reset_window(void)
{
    for (uint32_t i = 0; i < kWords; ++i) gWindow[i] = 0xa5a5a5a5u;
    gWindow[YUDI_GMU31_CLK_READY_GMU_RCG_CMD >> 2u] = 0u;
    gWindow[YUDI_GMU31_CLK_READY_GMU_RCG_CFG >> 2u] =
        YUDI_GMU31_CLK_READY_GMU_ROW;
    gWindow[YUDI_GMU31_CLK_READY_HUB_RCG_CMD >> 2u] = 0u;
    gWindow[YUDI_GMU31_CLK_READY_HUB_RCG_CFG >> 2u] =
        YUDI_GMU31_CLK_READY_HUB_ROW;
    gWindow[YUDI_GMU31_CLK_READY_HUB_AHB_DIV >> 2u] = 3u;
    gWindow[YUDI_GMU31_CLK_READY_BRANCH_CX_GMU >> 2u] = 0u;
    gWindow[YUDI_GMU31_CLK_READY_BRANCH_CXO >> 2u] = 0u;
    gWindow[YUDI_GMU31_CLK_READY_BRANCH_HUB >> 2u] = 0u;
    gWindow[YUDI_GMU31_CLK_READY_BRANCH_AHB >> 2u] = 0u;
    memcpy(gSnapshot, gWindow, sizeof(gWindow));
}

unsigned line_count(void)
{
    unsigned lines = 0;

    for (size_t i = 0; i < gLogLength; ++i)
        if (gLog[i] == '\n') ++lines;
    return lines;
}

int fail(const char *what)
{
    printf("FAIL: %s\nlog=%s\n", what, gLogLength ? gLog : "(empty)");
    return 1;
}

#define CHECK(cond) \
    do { \
        if (!(cond)) return fail(#cond); \
    } while (0)

bool gate_closed(const char *name)
{
    return strcmp(name, "absent") == 0 || strcmp(name, "zero") == 0 ||
           strcmp(name, "three") == 0 || strcmp(name, "negative") == 0;
}

bool silent_failure(const char *name)
{
    return strcmp(name, "alloc-fail") == 0 || strcmp(name, "map-fail") == 0 ||
           strcmp(name, "virtual-fail") == 0;
}

int scenario(const char *name)
{
    bool twice = strcmp(name, "twice") == 0;
    bool reject = strcmp(name, "reject") == 0;
    unsigned window_valid = strcmp(name, "no-window") == 0 ? 0u : 1u;
    uint32_t size = strcmp(name, "bad-size") == 0 ? 0u : kSize;
    uint32_t base = reject ? 0x03d70000u : kBase;

    gPresent = !gate_closed(name);
    gValue = 1;
    if (strcmp(name, "zero") == 0) gValue = 0;
    if (strcmp(name, "three") == 0) gValue = 3;
    if (strcmp(name, "negative") == 0) gValue = -1;
    gFailRange = strcmp(name, "alloc-fail") == 0;
    gFailMap = strcmp(name, "map-fail") == 0;
    gFailVirtual = strcmp(name, "virtual-fail") == 0;

    reset_window();
    yudi_gmu31_clock_ready_boot(base, size, window_valid);
    if (twice) yudi_gmu31_clock_ready_boot(base, size, window_valid);

    /* A store could write the same bytes back; this is a regression check. */
    CHECK(memcmp(gSnapshot, gWindow, sizeof(gWindow)) == 0);
    /* The producer never reports on this board: conditions 1, 2 and 6 unknown. */
    CHECK(yudi_gmu31_ready_mask() == 0u);

    if (gate_closed(name)) {
        CHECK(gAllocations == 0u);
        CHECK(gMaps == 0u);
        CHECK(gLogLength == 0u);
        printf("PASS: %s (gate closed, no map, no line)\n", name);
        return 0;
    }
    if (strcmp(name, "no-window") == 0 || strcmp(name, "bad-size") == 0) {
        CHECK(gAllocations == 0u);
        CHECK(gMaps == 0u);
        CHECK(gLogLength == strlen("yudi-gmu31: clk-ready: skipped no-window\n"));
        CHECK(strcmp(gLog,
                     "yudi-gmu31: clk-ready: skipped no-window\n") == 0);
        printf("PASS: %s (one skip line, no map)\n", name);
        return 0;
    }
    if (reject) {
        CHECK(gAllocations == 0u);
        CHECK(gMaps == 0u);
        CHECK(line_count() == 2u);
        CHECK(strcmp(gLog,
                     "yudi-gmu31: clk-ready: window=0x03d70000+0x00037000 "
                     "rejected expected=0x03d68000+0x00037000\n"
                     "yudi-gmu31: clk-ready: ready=0 report=0 true=0x00 "
                     "false=0x00 unknown=0x3f\n") == 0);
        printf("PASS: %s (one reject line, no map)\n", name);
        return 0;
    }
    if (silent_failure(name)) {
        CHECK(gAllocations <= 1u);
        CHECK(gMaps <= 1u);
        CHECK(gReleases <= gAllocations);
        CHECK(gLogLength == 0u);
        printf("PASS: %s (silent, no line)\n", name);
        return 0;
    }

    CHECK(gAllocations == 1u);
    CHECK(gMaps == 1u);
    CHECK(gReleases == 1u);
    CHECK(gRequestedBase == kBase);
    CHECK(gRequestedSize == kSize);
    CHECK(gMapFlags == (kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly));
    CHECK(line_count() == kNominalLines);
    CHECK(strncmp(gLog,
                  "yudi-gmu31: clk-ready: window=0x03d68000+0x00037000\n",
                  strlen("yudi-gmu31: clk-ready: window=0x03d68000+0x00037000\n")) == 0);
    CHECK(strstr(gLog, "cond=1 name=gpll0-parent state=unknown "
                       "reason=no-gcc-window") != nullptr);
    CHECK(strstr(gLog, "cond=3 name=gmu-rcg state=true reason=none "
                       "reg=win+0x00031318/0x0003131c") != nullptr);
    CHECK(strstr(gLog, "cond=5 name=branches state=true reason=none "
                       "reg=win+0x0003111c/0x0003113c/0x00031144/0x00031148") !=
          nullptr);
    CHECK(strstr(gLog, "cond=6 name=measured-tap state=unknown "
                       "reason=write-required reg=none value=UNREAD") != nullptr);
    CHECK(strstr(gLog, "ready=0 report=0 true=0x1c false=0x00 unknown=0x23") !=
          nullptr);
    printf("PASS: %s (%u lines, one read-only map, no report)\n", name,
           kNominalLines);
    return 0;
}

} // namespace

/* --- xnu stubs ------------------------------------------------------------ */

IODeviceMemory *IODeviceMemory::withRange(uint32_t base, uint32_t size)
{
    ++gAllocations;
    gRequestedBase = base;
    gRequestedSize = size;
    if (gFailRange) return nullptr;
    return &gMemory;
}

IOMemoryMap *IODeviceMemory::map(unsigned flags)
{
    ++gMaps;
    gMapFlags = flags;
    if (gFailMap) return nullptr;
    gMapping.address = gFailVirtual ? nullptr : static_cast<void *>(gWindow);
    return &gMapping;
}

void IODeviceMemory::release()
{
    ++gReleases;
}

extern "C" void IOLog(const char *format, ...)
{
    va_list args;
    int written;

    va_start(args, format);
    written = vsnprintf(gLog + gLogLength, sizeof(gLog) - gLogLength, format,
                        args);
    va_end(args);
    if (written > 0) {
        size_t added = static_cast<size_t>(written);

        gLogLength += added < sizeof(gLog) - gLogLength
                          ? added
                          : sizeof(gLog) - gLogLength - 1u;
    }
}

bool PE_parse_boot_argn(const char *name, void *out, int size)
{
    if (!gPresent || !name || strcmp(name, "yudi-gmu31-cx-read") != 0 ||
        !out || size != static_cast<int>(sizeof(int)))
        return false;
    *static_cast<int *>(out) = gValue;
    return true;
}

/* --- entry ---------------------------------------------------------------- */

int main(int argc, char **argv)
{
    if (argc != 2) {
        printf("usage: %s <scenario>\n", argv[0]);
        return 2;
    }
    return scenario(argv[1]);
}
