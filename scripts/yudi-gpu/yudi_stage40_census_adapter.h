/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Single adaptation seam between the stage40 board archive and the S0
 * read-only census public header.
 *
 * S0 owns the stage40 census implementation and MMIO ops contract. The board
 * archive supplies validated platform geometry and a read32-only ops table.
 * When S0 publishes its public header, only yudi_stage40_census_adapter.c is
 * changed to call that header; no census traversal or classification logic is
 * copied into this repository.
 */
#ifndef YUDI_STAGE40_CENSUS_ADAPTER_H
#define YUDI_STAGE40_CENSUS_ADAPTER_H

#include <stdint.h>

#include "yudi_stage40_platform.h"
#include "yudi_stage40_mmio.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Runs the S0 frozen read-only census core through the caller's read32-only
 * ops table and emits yudi-icc-census-v1 JSONL through the shared emitter.
 * Returns 0 on success, or the S0 core failure code (-80 pre-geometry/sink
 * failure, -81 geometry/profile, -82 read failure). Never supplies or calls a
 * write callback; requires no MMIO mapping ownership of its own. */
int yudi_stage40_census_adapter_run(const YudiStage40Geometry *geometry,
                                    const YudiStage40ReadOps *read_ops);

#ifdef __cplusplus
}
#endif
#endif
