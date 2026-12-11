/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_smmu_memory_io.h"

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <kern/task.h>
#include <string.h>

extern "C" uint32_t yudi_smmu_stage20_stats[8] = {0};

int yudi_smmu_memory_io_allocate(YudiSmmuMemoryIo *io, unsigned output_bits)
{
    if (!io || io->descriptor || output_bits < 32 || output_bits > 48)
        return -1;
    memset(io, 0, sizeof(*io));
    const uint64_t limit = (UINT64_C(1) << output_bits) - 4096u;
    const IOOptionBits options =
        static_cast<IOOptionBits>(kIODirectionInOut) |
        static_cast<IOOptionBits>(kIOMemoryMapperNone) |
        kIOMemoryPhysicallyContiguous;
    IOBufferMemoryDescriptor *buffer =
        IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task, options,
            YUDI_SMMU_MEMORY_PAGES * YUDI_SMMU_PAGE_BYTES,
            static_cast<IOPhysicalAddress>(limit));
    if (!buffer) {
        ++yudi_smmu_stage20_stats[1];
        return -2;
    }
    if (buffer->prepare() != kIOReturnSuccess) {
        buffer->release();
        ++yudi_smmu_stage20_stats[1];
        return -3;
    }
    IOByteCount length = 0;
    const addr64_t physical =
        buffer->getPhysicalSegment(0, &length, kIOMemoryMapperNone);
    void *mapping = buffer->getBytesNoCopy();
    if (!physical || (physical & 4095u) || !mapping ||
        (reinterpret_cast<uintptr_t>(mapping) & 7u) ||
        length < YUDI_SMMU_MEMORY_PAGES * YUDI_SMMU_PAGE_BYTES ||
        physical > limit) {
        buffer->complete();
        buffer->release();
        ++yudi_smmu_stage20_stats[1];
        return -4;
    }
    memset(mapping, 0, YUDI_SMMU_MEMORY_PAGES * YUDI_SMMU_PAGE_BYTES);
    io->descriptor = buffer;
    io->mapping = mapping;
    io->physical = physical;
    io->bytes = YUDI_SMMU_MEMORY_PAGES * YUDI_SMMU_PAGE_BYTES;
    ++yudi_smmu_stage20_stats[0];
    return 0;
}

void yudi_smmu_memory_io_release(YudiSmmuMemoryIo *io)
{
    if (!io || !io->descriptor) return;
    auto *buffer = static_cast<IOBufferMemoryDescriptor *>(io->descriptor);
    buffer->complete();
    buffer->release();
    memset(io, 0, sizeof(*io));
}

int yudi_smmu_memory_publish_range(YudiSmmuMemoryIo *io, void *address,
                                   size_t bytes)
{
    if (!io || !io->mapping || !address || !bytes || bytes > io->bytes)
        return -1;
    const uintptr_t mapping = reinterpret_cast<uintptr_t>(io->mapping);
    const uintptr_t begin = reinterpret_cast<uintptr_t>(address);
    if (begin < mapping || begin - mapping > io->bytes - bytes)
        return -1;

    /* Match the CPU cache-line geometry rather than assuming 64 B. Clean
     * (not invalidate) every touched line, then complete the device-write
     * barrier. This publishes CPU stores; it does not prove DMA coherence. */
    uint64_t ctr = 0;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const size_t line = 4u << ((ctr >> 16) & 15);
    const uintptr_t end = begin + bytes;
    for (uintptr_t at = begin & ~(line - 1u); at < end; at += line)
        __asm__ volatile("dc cvac, %0" :: "r"(at) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
    return 0;
}

int yudi_smmu_memory_publish_tables(YudiSmmuMemoryIo *io,
                                    size_t table_pages)
{
    if (!io || !table_pages || table_pages > YUDI_SMMU_TABLE_PAGES ||
        table_pages * YUDI_SMMU_PAGE_BYTES > io->bytes)
        return -1;
    return yudi_smmu_memory_publish_range(
        io, io->mapping, table_pages * YUDI_SMMU_PAGE_BYTES);
}

int yudi_smmu_memory_publish_backing(YudiSmmuMemoryIo *io)
{
    if (!io || io->bytes <= YUDI_SMMU_TABLE_PAGES * YUDI_SMMU_PAGE_BYTES)
        return -1;
    const size_t offset = YUDI_SMMU_TABLE_PAGES * YUDI_SMMU_PAGE_BYTES;
    void *backing = static_cast<uint8_t *>(io->mapping) + offset;
    return yudi_smmu_memory_publish_range(io, backing, io->bytes - offset);
}

int yudi_smmu_memory_read_descriptor(void *cookie, uint64_t physical,
                                     uint64_t *value)
{
    auto *io = static_cast<YudiSmmuMemoryIo *>(cookie);
    if (!io || !io->mapping || !value || physical < io->physical ||
        physical - io->physical >= io->bytes || (physical & 7u))
        return -1;
    const uint64_t offset = physical - io->physical;
    const auto *table = static_cast<const volatile uint64_t *>(io->mapping);
    /* The table pool starts at offset zero; descriptors are read from the
     * CPU's cacheable, uniquely owned mapping. A DSB orders prior stores
     * before the audit's reads without pretending to clean caches. */
    __asm__ volatile("dsb ld" ::: "memory");
    *value = table[offset / 8u];
    return 0;
}
