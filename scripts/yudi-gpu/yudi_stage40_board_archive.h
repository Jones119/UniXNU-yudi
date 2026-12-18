/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stage40 read-only census board archive registration for XNU.
 *
 * The XNU wiring patch weak-imports yudi_stage40_xnu_census() and calls it
 * after bsd_do_post only when boot-arg yudi-stage40-census=1 is present.
 * This module provides the read-only census entry contract, boot-arg gate,
 * one-shot lifecycle, backend registration order and fixed error codes. It
 * never enables stage31/stage32, never writes MMIO/CM3/HFI_INIT/DDR/SMMU and
 * never changes eligibility or release_ready().
 *
 * The S0 census implementation is reached only through backend->census_run
 * with geometry and a read32-only ops table. No write callback exists in
 * that contract.
 */
#ifndef YUDI_STAGE40_BOARD_ARCHIVE_H
#define YUDI_STAGE40_BOARD_ARCHIVE_H

#include <stddef.h>
#include <stdint.h>

#include "yudi_stage40_platform.h"
#include "yudi_stage40_mmio.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_STAGE40_BOARD_BACKEND_VERSION 1u
#define YUDI_STAGE40_BOARD_BOOT_ARG "yudi-stage40-census"

/* Fixed ABI return codes for the weak entry symbol. Only OK is success; the
 * XNU caller treats every nonzero value as retained and never retries. */
enum {
    YUDI_STAGE40_BOARD_OK = 0,
    YUDI_STAGE40_BOARD_ERR_DISABLED = -1,
    YUDI_STAGE40_BOARD_ERR_UNSUPPORTED = -2,
    YUDI_STAGE40_BOARD_ERR_ORDER = -3,
    YUDI_STAGE40_BOARD_ERR_RETAINED = -4,
    YUDI_STAGE40_BOARD_ERR_REPEAT = -5,
    YUDI_STAGE40_BOARD_ERR_BACKEND = -6,
    YUDI_STAGE40_BOARD_ERR_GEOMETRY = -7,
    YUDI_STAGE40_BOARD_ERR_MMIO = -8,
    YUDI_STAGE40_BOARD_ERR_WRITE_BLOCKED = -9,
    YUDI_STAGE40_BOARD_ERR_CENSUS = -10
};

/* Platform backend supplied by the XNU glue. Every callback is mandatory and
 * boot_arg_enabled must return exactly 1 only for boot-arg
 * yudi-stage40-census=1.
 *
 * platform_acquire is called only after boot_arg_enabled returns 1. It must
 * fill geometry from FDT/ADT/platform data and a read-only mapping adapter;
 * it must not perform MMIO reads/writes or leave mappings behind on failure.
 * platform_release is called on every exit after platform_acquire is invoked.
 * census_run receives geometry plus a read32-only ops table. */
typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    void *cookie;
    int (*boot_arg_enabled)(void *cookie);
    int (*platform_acquire)(void *cookie, YudiStage40Geometry *out_geometry,
                            YudiStage40PlatformMap *out_map);
    void (*platform_release)(void *cookie);
    int (*census_run)(void *cookie, const YudiStage40Geometry *geometry,
                      const YudiStage40ReadOps *read_ops);
} YudiStage40BoardBackend;

#if defined(__GNUC__) || defined(__clang__)
#define YUDI_STAGE40_BOARD_ABI __attribute__((visibility("default")))
#else
#define YUDI_STAGE40_BOARD_ABI
#endif

/* Weak-imported XNU entry symbol: C linkage, default visibility, one strong
 * definition in the board archive, one-shot per boot. */
YUDI_STAGE40_BOARD_ABI int yudi_stage40_xnu_census(void);

/* Production platform backend provider implemented by the XNU glue
 * (yudi_stage40_platform_xnu.cpp). Board archive declares it weak so the
 * archive also links/fails closed in host probes without the XNU glue. */
int yudi_stage40_xnu_platform_backend(const YudiStage40BoardBackend **out);

#if defined(YUDI_STAGE40_BOARD_HOST_TEST)
/* Host-test-only seam. Never compiled into production objects. Registration
 * is ordered: it is accepted only once before any entry attempt or disabled
 * state, and duplicate registration returns ERR_ORDER until reset. */
int yudi_stage40_board_test_register(const YudiStage40BoardBackend *backend);
void yudi_stage40_board_test_reset(void);
#endif

#ifdef __cplusplus
}
#endif
#endif
