/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test for the GMU31 CLOCK read-only observation extension XNU glue.
 *
 * The real yudi_gmu31_clk_read_ext_xnu.cpp is compiled against the xnu stubs;
 * this file supplies them: two fake windows (GMU and GCC) behind fake
 * read-only mappings, a controllable PE_parse_boot_argn(), and an IOLog
 * capture. Every scenario runs in its own process because the glue keeps a
 * per-boot one-shot word.
 *
 * Asserted per scenario: the inherited yudi-gmu31-cx-read gate (absent/0/3/
 * negative map nothing, while both accepted values 1 and 2 open the read-only
 * path), the no-window line, silent alloc/map/virtual failures,
 * the reject line with zero mappings, one attempt per boot, both mappings
 * read-only and at the board ranges, a five-line observation block, a refused
 * GCC mapping degrading to unread instead of a failed sample, and both fake
 * windows byte-for-byte unchanged.
 *
 * Host-only: no device, no kernel, no real MMIO. */
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <pexpert/pexpert.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "yudi_gmu31_clk_read_ext.h"

extern "C" void yudi_gmu31_clk_read_ext_boot(uint32_t window_base,
                                             uint32_t window_size,
                                             unsigned window_valid);

namespace {

constexpr uint32_t kBase = 0x03d68000u;
constexpr uint32_t kSize = 0x37000u;
constexpr uint32_t kWords = kSize / 4u;
constexpr uint32_t kGccBase = YUDI_GMU31_CLK_READ_EXT_GCC_BASE;
constexpr uint32_t kGccSize = YUDI_GMU31_CLK_READ_EXT_GCC_SIZE;
constexpr uint32_t kGccWords = kGccSize / 4u;

uint32_t gWindow[kWords];
uint32_t gSnapshot[kWords];
uint32_t gGcc[kGccWords];
uint32_t gGccSnapshot[kGccWords];

bool gPresent = false;
int gValue = 0;
bool gFailRange = false;
bool gFailMap = false;
bool gFailVirtual = false;
bool gFailGccRange = false;
uint32_t gRequestedBase[4];
uint32_t gRequestedSize[4];
uint32_t *gNextWindow = nullptr;
unsigned gAllocations = 0;
unsigned gMaps = 0;
unsigned gMapFlags[4];
unsigned gReleases = 0;

char gLog[8192];
size_t gLogLength = 0;

IODeviceMemory gMemory[4];
IOMemoryMap gMapping[4];

constexpr unsigned kNominalLines = 5u;

void reset_windows(void)
{
    for (uint32_t i = 0; i < kWords; ++i) gWindow[i] = 0xa5a5a5a5u;
    gWindow[YUDI_GMU31_CLK_READ_EXT_GX_GDSCR >> 2u] = 0x0022f001u;
    gWindow[YUDI_GMU31_CLK_READ_EXT_CX_HW_CTRL >> 2u] = 0x00005ff2u;
    memcpy(gSnapshot, gWindow, sizeof(gWindow));

    for (uint32_t i = 0; i < kGccWords; ++i) gGcc[i] = 0xa5a5a5a5u;
    gGcc[YUDI_GMU31_CLK_READ_EXT_GCC_GPLL0_BRANCH >> 2u] = 0x00e0257fu;
    memcpy(gGccSnapshot, gGcc, sizeof(gGcc));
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
    bool gcc_lost = strcmp(name, "gcc-lost") == 0;
    unsigned window_valid = strcmp(name, "no-window") == 0 ? 0u : 1u;
    uint32_t size = strcmp(name, "bad-size") == 0 ? 0u : kSize;
    uint32_t base = reject ? 0x03d70000u : kBase;

    gPresent = !gate_closed(name);
    gValue = 1;
    if (strcmp(name, "zero") == 0) gValue = 0;
    if (strcmp(name, "three") == 0) gValue = 3;
    if (strcmp(name, "negative") == 0) gValue = -1;
    if (strcmp(name, "two") == 0) gValue = 2;
    gFailRange = strcmp(name, "alloc-fail") == 0;
    gFailMap = strcmp(name, "map-fail") == 0;
    gFailVirtual = strcmp(name, "virtual-fail") == 0;
    gFailGccRange = gcc_lost;

    reset_windows();
    yudi_gmu31_clk_read_ext_boot(base, size, window_valid);
    if (twice) yudi_gmu31_clk_read_ext_boot(base, size, window_valid);

    /* A store could write the same bytes back; this is a regression check. */
    CHECK(memcmp(gSnapshot, gWindow, sizeof(gWindow)) == 0);
    CHECK(memcmp(gGccSnapshot, gGcc, sizeof(gGcc)) == 0);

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
        CHECK(strcmp(gLog,
                     "yudi-gmu31: clk-read-ext: skipped no-window\n") == 0);
        printf("PASS: %s (one skip line, no map)\n", name);
        return 0;
    }
    if (reject) {
        CHECK(gAllocations == 0u);
        CHECK(gMaps == 0u);
        CHECK(line_count() == 2u);
        CHECK(strcmp(gLog,
                     "yudi-gmu31: clk-read-ext: "
                     "window=0x03d70000+0x00037000 "
                     "rejected expected=0x03d68000+0x00037000\n"
                     "yudi-gmu31: clk-read-ext: items=3 reads=0 stable=0x0 "
                     "changing=0x0 read-failed=0x0 unread=0x7\n") == 0);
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

    CHECK(gRequestedBase[0] == kBase);
    CHECK(gRequestedSize[0] == kSize);
    CHECK(gMapFlags[0] == (kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly));
    if (gcc_lost) {
        /* A refused GCC mapping is not a failed sample: item 3 stays unread
         * with no-gcc-window and the two GPUCC items are still sampled. */
        CHECK(gMaps == 1u);
        CHECK(gAllocations == 2u);
        CHECK(gReleases == 1u);
        CHECK(line_count() == kNominalLines);
        CHECK(strstr(gLog, "gcc=none") != nullptr);
        CHECK(strstr(gLog, "item=3 name=gcc-gpll0-branch reg=gcc+0x00062000 "
                           "s0=UNREAD s1=UNREAD s2=UNREAD "
                           "state=unread reason=no-gcc-window") != nullptr);
        CHECK(strstr(gLog, "items=3 reads=6 stable=0x3 changing=0x0 "
                           "read-failed=0x0 unread=0x4") != nullptr);
        printf("PASS: %s (GCC refused, unread item, GPUCC still read)\n", name);
        return 0;
    }

    CHECK(gAllocations == 2u);
    CHECK(gMaps == 2u);
    CHECK(gReleases == 2u);
    CHECK(gRequestedBase[1] == kGccBase);
    CHECK(gRequestedSize[1] == kGccSize);
    CHECK(gMapFlags[1] == (kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly));
    CHECK(line_count() == kNominalLines);
    CHECK(strncmp(gLog,
                  "yudi-gmu31: clk-read-ext: "
                  "window=0x03d68000+0x00037000 gcc=0x00100000+0x001f4200\n",
                  strlen("yudi-gmu31: clk-read-ext: "
                         "window=0x03d68000+0x00037000 "
                         "gcc=0x00100000+0x001f4200\n")) == 0);
    CHECK(strstr(gLog, "item=1 name=gx-gdscr reg=win+0x0003105c "
                       "s0=0x0022f001 s1=0x0022f001 s2=0x0022f001 "
                       "state=stable reason=none") != nullptr);
    CHECK(strstr(gLog, "item=2 name=cx-hw-ctrl reg=win+0x0003153c "
                       "s0=0x00005ff2 s1=0x00005ff2 s2=0x00005ff2 "
                       "state=stable reason=none") != nullptr);
    CHECK(strstr(gLog, "item=3 name=gcc-gpll0-branch reg=gcc+0x00062000 "
                       "s0=0x00e0257f s1=0x00e0257f s2=0x00e0257f "
                       "state=stable reason=none") != nullptr);
    CHECK(strstr(gLog, "items=3 reads=9 stable=0x7 changing=0x0 "
                       "read-failed=0x0 unread=0x0") != nullptr);
    if (twice) {
        /* The one-shot word is in the glue, so the second call maps nothing
         * and logs nothing. */
        CHECK(gAllocations == 2u);
        CHECK(gMaps == 2u);
    }
    if (strcmp(name, "two") == 0) {
        /* cx-read=2 is the second accepted gate value: the core unit test only
         * proves wanted(1, 2), so the glue itself must map both windows and
         * print the same five lines as value 1. */
        CHECK(gValue == 2);
        printf("PASS: two (cx-read=2 reads both windows, %u lines, "
               "one attempt)\n", kNominalLines);
        return 0;
    }
    printf("PASS: %s (%u lines, two read-only maps, one attempt)\n", name,
           kNominalLines);
    return 0;
}

} // namespace

/* --- xnu stubs ------------------------------------------------------------ */

IODeviceMemory *IODeviceMemory::withRange(uint32_t base, uint32_t size)
{
    unsigned index = gAllocations < 4u ? gAllocations : 3u;

    gRequestedBase[index] = base;
    gRequestedSize[index] = size;
    ++gAllocations;
    if (base == kGccBase) {
        gNextWindow = gGcc;
        if (gFailGccRange) return nullptr;
    } else {
        gNextWindow = gWindow;
        if (gFailRange) return nullptr;
    }
    return &gMemory[index];
}

IOMemoryMap *IODeviceMemory::map(unsigned flags)
{
    unsigned index = gMaps < 4u ? gMaps : 3u;
    IOMemoryMap *mapping = &gMapping[index];

    gMapFlags[index] = flags;
    ++gMaps;
    if (gNextWindow == gGcc ? false : gFailMap) return nullptr;
    mapping->address = (gNextWindow == gGcc ? false : gFailVirtual)
                           ? nullptr
                           : static_cast<void *>(gNextWindow);
    return mapping;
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
