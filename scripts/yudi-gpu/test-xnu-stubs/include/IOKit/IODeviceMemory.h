/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host-only compile stub for yudi_stage40_platform_xnu.cpp. NOT real XNU.
 * IOMemoryMap carries an address so a host test can link its own
 * IODeviceMemory::withRange/map implementation and observe real bytes. */
#ifndef YUDI_STAGE40_STUB_IODEVICEMEMORY_H
#define YUDI_STAGE40_STUB_IODEVICEMEMORY_H
#include <stdint.h>

constexpr unsigned kIOMapAnywhere = 1u;
constexpr unsigned kIOMapInhibitCache = 2u;
constexpr unsigned kIOMapReadOnly = 4u;

struct IOMemoryMap {
    void *address = nullptr;
    void *getVirtualAddress() const { return address; }
    void release() {}
};

struct IODeviceMemory {
    static IODeviceMemory *withRange(uint32_t, uint32_t);
    IOMemoryMap *map(unsigned);
    void release();
};
#endif
