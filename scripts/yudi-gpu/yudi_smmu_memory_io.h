/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* XNU/IOKit backing for the stage20 declared-context dry run.
 *
 * One physically contiguous 256 KiB descriptor supplies both the table pool
 * and the synthetic backing pages. Nothing here programs the SMMU; the
 * descriptor callback translates a real table PA to its cached CPU mapping
 * and ArmSmmu4KAuditTables walks every descriptor.
 */
#ifndef YUDI_SMMU_MEMORY_IO_H
#define YUDI_SMMU_MEMORY_IO_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_SMMU_MEMORY_PAGES 96u
#define YUDI_SMMU_TABLE_PAGES 32u
#define YUDI_SMMU_BACKING_PAGES 64u
#define YUDI_SMMU_PAGE_BYTES 4096u

typedef struct {
    void *descriptor;       /* IOBufferMemoryDescriptor */
    void *mapping;          /* CPU virtual address */
    uint64_t physical;
    uint64_t bytes;
} YudiSmmuMemoryIo;

/* Allocate/wire one contiguous cacheable 256 KiB buffer below output_bits.
 * Returns 0 on success. The object must be released with the function below. */
int yudi_smmu_memory_io_allocate(YudiSmmuMemoryIo *io, unsigned output_bits);
void yudi_smmu_memory_io_release(YudiSmmuMemoryIo *io);

/* ArmSmmu4KTableIo.read_descriptor-compatible callback. */
int yudi_smmu_memory_read_descriptor(void *cookie, uint64_t physical,
                                     uint64_t *value);

/* Clean the first table_pages of the cacheable CPU mapping to the point of
 * coherency before enabling an SMMU walk. This publishes descriptor stores;
 * it is not proof that the SMMU walked them successfully. */
int yudi_smmu_memory_publish_tables(YudiSmmuMemoryIo *io,
                                    size_t table_pages);

/* Clean an exact CPU-mapped byte range after writing GMU backing. The range
 * must stay inside the allocated descriptor. No IOVA or SMMU translation is
 * implied by this cache maintenance. */
int yudi_smmu_memory_publish_range(YudiSmmuMemoryIo *io, void *address,
                                   size_t bytes);
int yudi_smmu_memory_publish_backing(YudiSmmuMemoryIo *io);

#ifdef __cplusplus
}
#endif
#endif
