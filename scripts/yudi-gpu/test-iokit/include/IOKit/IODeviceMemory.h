/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host-only IOKit equivalent for stage40 emitter tests. Not XNU. */
#ifndef YUDI_TEST_IOKIT_DEVICE_MEMORY_H
#define YUDI_TEST_IOKIT_DEVICE_MEMORY_H
#include <cstdint>

constexpr unsigned kIOMapAnywhere = 1;
constexpr unsigned kIOMapInhibitCache = 2;
constexpr unsigned kIOMapReadOnly = 4;

struct IOMemoryMap {
    void *address;
    void *getVirtualAddress() const { return address; }
    void release() {}
};

struct IODeviceMemory {
    static inline bool fail_open = false;
    static inline unsigned char words[0x10000] = {};
    void release() {}
    static IODeviceMemory *withRange(uint32_t, uint32_t size)
    {
        static IODeviceMemory memory;
        if (fail_open || size != sizeof(words)) return nullptr;
        return &memory;
    }
    IOMemoryMap *map(unsigned)
    {
        static IOMemoryMap mapping;
        mapping.address = words;
        auto *hw = reinterpret_cast<uint32_t *>(words);
        hw[0x0c >> 2] = 8u << 12;
        return &mapping;
    }
};
#endif
