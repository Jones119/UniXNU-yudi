/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host-only compile stub for yudi_stage40_platform_xnu.cpp. NOT real XNU. */
#ifndef YUDI_STAGE40_STUB_IODEVICEMEMORY_H
#define YUDI_STAGE40_STUB_IODEVICEMEMORY_H
#include <stdint.h>

constexpr unsigned kIOMapAnywhere = 1u;
constexpr unsigned kIOMapInhibitCache = 2u;
constexpr unsigned kIOMapReadOnly = 4u;

struct IOMemoryMap {
    void *getVirtualAddress() const { return nullptr; }
    void release() {}
};

struct IODeviceMemory {
    static IODeviceMemory *withRange(uint32_t, uint32_t);
    IOMemoryMap *map(unsigned);
    void release();
};
#endif
