/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stage40 S0 census adaptation seam.
 *
 * S0 branch is not available in this task. This fallback fails closed and
 * performs no MMIO. After S0 publishes its stage40 census + MMIO ops public
 * header, replace this body with the direct call to that header (passing the
 * geometry and read32-only ops) without copying its census traversal,
 * classification, logging or eligibility logic here.
 */
#include "yudi_stage40_census_adapter.h"

int yudi_stage40_census_adapter_run(const YudiStage40Geometry *geometry,
                                    const YudiStage40ReadOps *read_ops)
{
    if (!geometry || !read_ops || !read_ops->read32)
        return YUDI_STAGE40_ERR_INPUT;
    if (yudi_stage40_geometry_validate(geometry) != YUDI_STAGE40_OK)
        return YUDI_STAGE40_ERR_GEOMETRY;
    (void)read_ops;
    return YUDI_STAGE40_ERR_UNSUPPORTED;
}
