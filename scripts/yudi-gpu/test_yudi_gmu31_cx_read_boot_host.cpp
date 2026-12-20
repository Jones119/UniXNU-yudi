/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test for the GMU31 CX read-only snapshot XNU glue.
 *
 * The real yudi_gmu31_cx_read_xnu.cpp is compiled against the xnu stubs; this
 * file supplies the stub implementations: a fake GMU window behind a fake
 * read-only mapping, a controllable PE_parse_boot_argn(), and an IOLog capture.
 * Every scenario runs in its own process because the glue keeps a per-boot
 * one-shot word, exactly like the kernel.
 *
 * Asserted per scenario: boot-arg default-off behaviour (absent/0/2/-1 do not
 * map), the exact read-only mapping flags, the emitted lines, silence on every
 * failure path, one attempt per boot, and that the fake window is byte-for-byte
 * unchanged afterwards (no store reached the mapping).
 *
 * Host-only: no device, no kernel, no real MMIO. */
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <pexpert/pexpert.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern "C" void yudi_gmu31_cx_read_boot(uint32_t window_base,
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

char gLog[4096];
size_t gLogLength = 0;

IODeviceMemory gMemory;
IOMemoryMap gMapping;

void reset_window(uint32_t gdscr)
{
    static const uint32_t kOffsets[9] = {
        0x31318u, 0x3131cu, 0x313ecu, 0x313f0u, 0x31010u,
        0x31014u, 0x3111cu, 0x31150u, 0x31430u,
    };

    for (uint32_t i = 0; i < kWords; ++i) gWindow[i] = 0xa5a5a5a5u;
    for (unsigned i = 0; i < 9u; ++i)
        gWindow[kOffsets[i] >> 2u] = 0x00000060u + i;
    gWindow[0x31108u >> 2u] = gdscr;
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

bool is_disabled(const char *name)
{
    return strcmp(name, "absent") == 0 || strcmp(name, "zero") == 0 ||
           strcmp(name, "two") == 0 || strcmp(name, "negative") == 0;
}

bool is_silent_failure(const char *name)
{
    return strcmp(name, "alloc-fail") == 0 || strcmp(name, "map-fail") == 0 ||
           strcmp(name, "virtual-fail") == 0;
}

int scenario(const char *name)
{
    bool twice = strcmp(name, "twice") == 0;
    bool powered_off = strcmp(name, "off") == 0;
    bool reject = strcmp(name, "reject") == 0;
    unsigned window_valid = strcmp(name, "no-window") == 0 ? 0u : 1u;
    uint32_t size = strcmp(name, "bad-size") == 0 ? 0u : kSize;
    uint32_t base = reject ? 0x03d70000u : kBase;

    gPresent = !is_disabled(name);
    gValue = 1;
    if (strcmp(name, "zero") == 0) gValue = 0;
    if (strcmp(name, "two") == 0) gValue = 2;
    if (strcmp(name, "negative") == 0) gValue = -1;
    gFailRange = strcmp(name, "alloc-fail") == 0;
    gFailMap = strcmp(name, "map-fail") == 0;
    gFailVirtual = strcmp(name, "virtual-fail") == 0;

    reset_window(powered_off ? 0x0022f001u : 0xf822f000u);
    yudi_gmu31_cx_read_boot(base, size, window_valid);
    if (twice) yudi_gmu31_cx_read_boot(base, size, window_valid);

    /* A store could write the same bytes back, so this is only a regression
     * check. Zero writes is established by the core's read32-only entry points,
     * the host test's write-call count and the read-only mapping flag. */
    CHECK(memcmp(gSnapshot, gWindow, sizeof(gWindow)) == 0);

    if (is_disabled(name) || strcmp(name, "no-window") == 0 ||
        strcmp(name, "bad-size") == 0) {
        CHECK(gAllocations == 0u);
        CHECK(gMaps == 0u);
        CHECK(gLogLength == 0u);
        printf("PASS: %s (no map, no line)\n", name);
        return 0;
    }
    if (reject) {
        /* One named line with both bases, no mapping, one attempt. */
        CHECK(gAllocations == 0u);
        CHECK(gMaps == 0u);
        CHECK(line_count() == 1u);
        CHECK(strcmp(gLog,
                     "yudi-gmu31: cx-read: window=0x03d70000+0x00037000 "
                     "rejected expected=0x03d68000+0x00037000\n") == 0);
        printf("PASS: %s (one reject line, no map)\n", name);
        return 0;
    }
    if (is_silent_failure(name)) {
        /* The single attempt is consumed silently; no retry and no line. */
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
    if (powered_off) {
        CHECK(line_count() == 1u);
        CHECK(strcmp(gLog,
                     "yudi-gmu31: cx-read: window=0x03d68000 "
                     "gdscr=0x0022f001 powered=0 skip\n") == 0);
        printf("PASS: %s (one skip line, GPUCC not read)\n", name);
        return 0;
    }

    CHECK(line_count() == 11u);
    CHECK(strncmp(gLog,
                  "yudi-gmu31: cx-read: window=0x03d68000 "
                  "gdscr=0xf822f000 powered=1\n",
                  strlen("yudi-gmu31: cx-read: window=0x03d68000 "
                         "gdscr=0xf822f000 powered=1\n")) == 0);
    CHECK(strstr(gLog, "yudi-gmu31: cx-read: gmu_rcg_cmd=0x00000060") != nullptr);
    CHECK(strstr(gLog, "yudi-gmu31: cx-read: gmu_rcg_cfg=0x00000061") != nullptr);
    CHECK(strstr(gLog, "yudi-gmu31: cx-read: hub_rcg_cmd=0x00000062") != nullptr);
    CHECK(strstr(gLog, "yudi-gmu31: cx-read: hub_rcg_cfg=0x00000063") != nullptr);
    CHECK(strstr(gLog, "yudi-gmu31: cx-read: xo_rcg_cmd=0x00000064") != nullptr);
    CHECK(strstr(gLog, "yudi-gmu31: cx-read: xo_rcg_cfg=0x00000065") != nullptr);
    CHECK(strstr(gLog, "yudi-gmu31: cx-read: ahb_cbcr=0x00000066") != nullptr);
    CHECK(strstr(gLog, "yudi-gmu31: cx-read: memnoc_gfx_cbcr=0x00000067") != nullptr);
    CHECK(strstr(gLog, "yudi-gmu31: cx-read: hub_ahb_div=0x00000068") != nullptr);
    CHECK(strstr(gLog, "yudi-gmu31: cx-read: cx_gdscr=0xf822f000") != nullptr);
    printf("PASS: %s (11 lines, one read-only map)\n", name);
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
