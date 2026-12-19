/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 production XNU platform provider (fail-closed skeleton).
 *
 * Resolves the weak provider consumed by yudi_gmu31_board_archive.c and
 * supplies the strict yudi-gmu31-xnu boot-arg callback. Real platform
 * prerequisites (ICC/release authority, RPMh/clock/power/SMMU and GMU
 * prepare) and the real gate request/HFI inputs are not wired yet, so
 * platform_prepared() returns 0 and stage31_request()/stage32_inputs() fail
 * closed. This file performs no MMIO, no CM3/HFI write, no RPMh/DDR/SMMU
 * operation and changes no eligibility or release_ready() state. */

#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

#include "yudi_gmu31_board_archive.h"

namespace {

int boot_arg_enabled(void *)
{
    int value = 0;

    if (!PE_parse_boot_argn("yudi-gmu31-xnu", &value, sizeof(value)))
        return 0;
    return value == 1 ? 1 : 0;
}

int platform_prepared(void *)
{
    /* Real prerequisites are not wired yet; keep the gate fail-closed. */
    return 0;
}

int stage31_request(void *, const YudiGmu31GateRequest **out_request)
{
    if (out_request) *out_request = nullptr;
    return -1;
}

int stage32_inputs(void *, YudiGmu31ArchiveStage32Input *out_inputs)
{
    if (out_inputs) memset(out_inputs, 0, sizeof(*out_inputs));
    return -1;
}

YudiGmu31ArchiveBackend gPlatformBackend = {
    YUDI_GMU31_ARCHIVE_BACKEND_VERSION,
    (uint32_t)sizeof(YudiGmu31ArchiveBackend),
    nullptr,
    boot_arg_enabled,
    platform_prepared,
    stage31_request,
    stage32_inputs,
};

} // namespace

extern "C" int yudi_gmu31_xnu_platform_backend(
    const YudiGmu31ArchiveBackend **out)
{
    if (!out) return -1;
    *out = &gPlatformBackend;
    return 0;
}
