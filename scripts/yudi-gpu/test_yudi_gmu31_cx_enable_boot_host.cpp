/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test for the GMU31 CX diting-style enable XNU glue.
 *
 * The real yudi_gmu31_cx_enable_xnu.cpp is compiled against the xnu stubs;
 * this file supplies a fake GMU window behind a fake writable mapping, a
 * controllable PE_parse_boot_argn(), an IOLog capture and an IODelay that can
 * make the +0x3153c ack appear after the settle delay. Every scenario runs in
 * its own process because the glue keeps a per-boot one-shot word, exactly like
 * the kernel.
 *
 * Asserted per scenario: the boot-arg selector (values other than 2 do not even
 * map), the exact mapping flags (writable, not kIOMapReadOnly), the emitted
 * lines, the stored GDSCR value, silence on the pre-write failure paths, one
 * attempt per boot, the zero-write busy / already-on / already-out paths (window
 * bytes unchanged in every one of them) and the poisoned timeout path.
 *
 * Host-only: no device, no kernel, no real MMIO. */
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <pexpert/pexpert.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "yudi_gmu31_cx_enable.h"

extern "C" void yudi_gmu31_cx_enable_boot(uint32_t window_base,
                                          uint32_t window_size,
                                          unsigned window_valid);

namespace {

constexpr uint32_t kBase = 0x03d68000u;
constexpr uint32_t kSize = 0x37000u;
constexpr uint32_t kWords = kSize / 4u;
constexpr uint32_t kGdscrIndex = 0x31108u >> 2u;
constexpr uint32_t kHwCtrlIndex = 0x3153cu >> 2u;
/* Session 0805B1C1: 0x9108 read 0022f001, and after the CX enable cleared
 * SW_COLLAPSE it read f8228000; 0x953c went 00005ff4 -> 80001fe0. This module
 * changes both fields in one write, i.e. 0022f001 -> 00228000. */
constexpr uint32_t kGdscrCollapsed = 0x0022f001u;
constexpr uint32_t kGdscrWritten = 0x00228000u;
/* Settled states: powered (bit31, the value session 0805B1C1 read back after the
 * enable) and already out of collapse without power (bit0 clear). */
constexpr uint32_t kGdscrPowered = 0xf822f000u;
constexpr uint32_t kGdscrAlreadyOut = 0x0022f000u;
constexpr uint32_t kHwCtrlBefore = 0x00005ff4u;
constexpr uint32_t kHwCtrlAfter = 0x80001fe0u;

uint32_t gWindow[kWords];
uint32_t gSnapshot[kWords];

bool gPresent = false;
int gValue = 0;
bool gAckOnDelay = false;
bool gFailRange = false;
bool gFailMap = false;
bool gFailVirtual = false;
uint32_t gRequestedBase = 0;
uint32_t gRequestedSize = 0;
unsigned gAllocations = 0;
unsigned gMaps = 0;
unsigned gMapFlags = 0;
unsigned gReleases = 0;
unsigned gDelays = 0;
uint32_t gDelayTotal = 0;

char gLog[8192];
size_t gLogLength = 0;

IODeviceMemory gMemory;
IOMemoryMap gMapping;

void reset_window(uint32_t gdscr, uint32_t hw_ctrl)
{
    static const uint32_t kOffsets[9] = {
        0x31318u, 0x3131cu, 0x313ecu, 0x313f0u, 0x31010u,
        0x31014u, 0x3111cu, 0x31150u, 0x31430u,
    };

    for (uint32_t i = 0; i < kWords; ++i) gWindow[i] = 0xa5a5a5a5u;
    for (unsigned i = 0; i < 9u; ++i)
        gWindow[kOffsets[i] >> 2u] = 0x00000070u + i;
    gWindow[kGdscrIndex] = gdscr;
    gWindow[kHwCtrlIndex] = hw_ctrl;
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
           strcmp(name, "one") == 0 || strcmp(name, "three") == 0 ||
           strcmp(name, "negative") == 0;
}

bool is_silent_failure(const char *name)
{
    return strcmp(name, "alloc-fail") == 0 || strcmp(name, "map-fail") == 0 ||
           strcmp(name, "virtual-fail") == 0;
}

int scenario(const char *name)
{
    bool twice = strcmp(name, "twice") == 0;
    bool busy = strcmp(name, "busy") == 0;
    bool already_on = strcmp(name, "already-on") == 0;
    bool already_out = strcmp(name, "already-out") == 0;
    bool timeout = strcmp(name, "timeout") == 0;
    bool reject = strcmp(name, "reject") == 0;
    unsigned window_valid = strcmp(name, "no-window") == 0 ? 0u : 1u;
    uint32_t size = strcmp(name, "bad-size") == 0 ? 0u : kSize;
    uint32_t base = reject ? 0x03d70000u : kBase;
    uint32_t gdscr = kGdscrCollapsed;

    /* Settled-state inputs: HW_CONTROL owned, already powered, already out of
     * collapse. */
    if (busy) gdscr = 0x0022f003u;
    if (already_on) gdscr = kGdscrPowered;
    if (already_out) gdscr = kGdscrAlreadyOut;

    gPresent = !is_disabled(name);
    gValue = 2;
    if (strcmp(name, "zero") == 0) gValue = 0;
    if (strcmp(name, "one") == 0) gValue = 1; /* read-only path, not this one */
    if (strcmp(name, "three") == 0) gValue = 3;
    if (strcmp(name, "negative") == 0) gValue = -1;
    gFailRange = strcmp(name, "alloc-fail") == 0;
    gFailMap = strcmp(name, "map-fail") == 0;
    gFailVirtual = strcmp(name, "virtual-fail") == 0;
    /* The ack arrives only when a delay callback runs, so a glue that dropped
     * the settle would time out instead of passing. The settled-state paths
     * never reach a delay at all. */
    gAckOnDelay = !timeout && !busy && !already_on && !already_out;

    reset_window(gdscr, kHwCtrlBefore);
    yudi_gmu31_cx_enable_boot(base, size, window_valid);
    if (twice) yudi_gmu31_cx_enable_boot(base, size, window_valid);

    if (is_disabled(name) || strcmp(name, "no-window") == 0 ||
        strcmp(name, "bad-size") == 0) {
        CHECK(gAllocations == 0u);
        CHECK(gMaps == 0u);
        CHECK(gLogLength == 0u);
        CHECK(memcmp(gSnapshot, gWindow, sizeof(gWindow)) == 0);
        printf("PASS: %s (no map, no line)\n", name);
        return 0;
    }
    if (reject) {
        CHECK(gAllocations == 0u);
        CHECK(gMaps == 0u);
        CHECK(line_count() == 1u);
        CHECK(strcmp(gLog,
                     "yudi-gmu31: cx-enable: window=0x03d70000+0x00037000 "
                     "rejected expected=0x03d68000+0x00037000\n") == 0);
        printf("PASS: %s (one reject line, no map)\n", name);
        return 0;
    }
    if (is_silent_failure(name)) {
        CHECK(gAllocations <= 1u);
        CHECK(gMaps <= 1u);
        CHECK(gReleases <= gAllocations);
        CHECK(gLogLength == 0u);
        CHECK(memcmp(gSnapshot, gWindow, sizeof(gWindow)) == 0);
        printf("PASS: %s (silent, no line)\n", name);
        return 0;
    }

    CHECK(gAllocations == 1u);
    CHECK(gMaps == 1u);
    CHECK(gReleases == 1u);
    CHECK(gRequestedBase == kBase);
    CHECK(gRequestedSize == kSize);
    /* Writable on purpose, and never read-only: the one store must be real. */
    CHECK(gMapFlags == (kIOMapAnywhere | kIOMapInhibitCache));
    CHECK((gMapFlags & kIOMapReadOnly) == 0u);

    if (busy) {
        CHECK(line_count() == 1u);
        CHECK(strcmp(gLog,
                     "yudi-gmu31: cx-enable: window=0x03d68000 "
                     "gdscr_before=0x0022f003 busy hw_control=1 writes=0\n") == 0);
        CHECK(gDelays == 0u);
        /* Zero writes: not one byte of the window changed. */
        CHECK(memcmp(gSnapshot, gWindow, sizeof(gWindow)) == 0);
        printf("PASS: %s (one busy line, zero write)\n", name);
        return 0;
    }
    if (already_on) {
        CHECK(line_count() == 1u);
        CHECK(strcmp(gLog,
                     "yudi-gmu31: cx-enable: window=0x03d68000 "
                     "gdscr=0xf822f000 already-on pwr_on=1 writes=0\n") == 0);
        CHECK(gDelays == 0u);
        /* The domain already reads powered: not one byte of the window moved. */
        CHECK(memcmp(gSnapshot, gWindow, sizeof(gWindow)) == 0);
        printf("PASS: %s (one already-on line, zero write)\n", name);
        return 0;
    }
    if (already_out) {
        CHECK(line_count() == 1u);
        CHECK(strcmp(gLog,
                     "yudi-gmu31: cx-enable: window=0x03d68000 "
                     "gdscr=0x0022f000 already-out sw_collapse=0 writes=0\n") == 0);
        CHECK(gDelays == 0u);
        /* Collapse already clear: no store and no status poll. */
        CHECK(memcmp(gSnapshot, gWindow, sizeof(gWindow)) == 0);
        printf("PASS: %s (one already-out line, zero write)\n", name);
        return 0;
    }
    if (timeout) {
        /* 1 us settle plus 999 one-us intervals: the last failed poll is never
         * followed by a delay, so the delay budget equals the poll cap. */
        CHECK(gDelays == YUDI_GMU31_CX_EN_POLL_LIMIT);
        CHECK(gDelayTotal == YUDI_GMU31_CX_EN_POLL_LIMIT);
        CHECK(line_count() == 1u);
        CHECK(strcmp(gLog,
                     "yudi-gmu31: cx-enable: window=0x03d68000 "
                     "gdscr_before=0x0022f001 write=0x00228000 "
                     "hw_ctrl_final=0x00005ff4 polls=1000 timeout poisoned\n") == 0);
        /* The write reached the mapping and never touched another word. */
        CHECK(gWindow[kGdscrIndex] == kGdscrWritten);
        CHECK(gWindow[kHwCtrlIndex] == kHwCtrlBefore);
        for (uint32_t i = 0; i < kWords; ++i) {
            if (i == kGdscrIndex) continue;
            CHECK(gWindow[i] == gSnapshot[i]);
        }
        printf("PASS: %s (one poisoned line, polls capped)\n", name);
        return 0;
    }

    CHECK(line_count() == 12u);
    CHECK(strncmp(gLog,
                  "yudi-gmu31: cx-enable: window=0x03d68000 "
                  "gdscr_before=0x0022f001 write=0x00228000 "
                  "readback=0x00228000 hw_ctrl_final=0x80001fe0 polls=1 "
                  "enabled\n",
                  strlen("yudi-gmu31: cx-enable: window=0x03d68000 "
                         "gdscr_before=0x0022f001 write=0x00228000 "
                         "readback=0x00228000 hw_ctrl_final=0x80001fe0 "
                         "polls=1 enabled\n")) == 0);
    CHECK(strstr(gLog, "yudi-gmu31: cx-enable: gmu_rcg_cmd=0x00000070") != nullptr);
    CHECK(strstr(gLog, "yudi-gmu31: cx-enable: memnoc_gfx_cbcr=0x00000077") != nullptr);
    CHECK(strstr(gLog, "yudi-gmu31: cx-enable: cx_gdscr=0x00228000") != nullptr);
    CHECK(strstr(gLog, "yudi-gmu31: power-ready: rc=0 fail=0x00 report=1") != nullptr);
    CHECK(gWindow[kGdscrIndex] == kGdscrWritten);
    CHECK(gWindow[kHwCtrlIndex] == kHwCtrlAfter);
    for (uint32_t i = 0; i < kWords; ++i) {
        if (i == kGdscrIndex || i == kHwCtrlIndex) continue;
        CHECK(gWindow[i] == gSnapshot[i]);
    }
    if (twice) {
        /* One attempt per boot: the second call maps nothing and logs nothing
         * extra. */
        CHECK(gAllocations == 1u);
        CHECK(gMaps == 1u);
    }
    printf("PASS: %s (11 lines, one writable map)\n", name);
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

/* Models the hardware updating the authoritative status word after the domain
 * is released from collapse: only the settle delay triggers it, so a path that
 * skipped the delay would never see the ack. */
extern "C" void IODelay(unsigned microseconds)
{
    ++gDelays;
    gDelayTotal += microseconds;
    if (gAckOnDelay && microseconds == YUDI_GMU31_CX_EN_ENABLE_DELAY_US)
        gWindow[kHwCtrlIndex] = kHwCtrlAfter;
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
