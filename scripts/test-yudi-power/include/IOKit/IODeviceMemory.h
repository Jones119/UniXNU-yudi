/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Separate CC/RSC windows for the host power probe. Not XNU or MMIO evidence. */
#ifndef YUDI_POWER_TEST_DEVICE_MEMORY_H
#define YUDI_POWER_TEST_DEVICE_MEMORY_H
#include <cstdint>

constexpr unsigned kIOMapAnywhere = 1;
constexpr unsigned kIOMapInhibitCache = 2;
constexpr unsigned kIOMapReadOnly = 4;

extern "C" {
uint32_t *yudi_power_host_cc_words(void);
uint32_t *yudi_power_host_rsc_words(void);
void yudi_power_host_map_release(const void *address);
}

struct IOMemoryMap {
    void *address = nullptr;
    void *getVirtualAddress() const { return address; }
    void release() { yudi_power_host_map_release(address); }
};

struct IODeviceMemory {
    uint64_t base = 0;
    uint64_t size = 0;
    void release() {}

    static IODeviceMemory *withRange(uint64_t base, uint64_t size)
    {
        static IODeviceMemory cc, rsc;
        if (base == 0x03d90000 && size == 0xa000) {
            cc.base = base; cc.size = size;
            return &cc;
        }
        if (base == 0x17a20000 && size == 0x10000) {
            rsc.base = base; rsc.size = size;
            return &rsc;
        }
        return nullptr;
    }

    IOMemoryMap *map(unsigned)
    {
        static IOMemoryMap cc_map, rsc_map;
        if (base == 0x03d90000) {
            cc_map.address = yudi_power_host_cc_words();
            return &cc_map;
        }
        rsc_map.address = yudi_power_host_rsc_words();
        return &rsc_map;
    }
};
#endif
