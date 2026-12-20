/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Minimal link case for the stage31 honest path.
 *
 * The production archive is force-loaded into the kernel (-Wl,-force_load), so
 * every object of libYudiGpuClockProbe.a is pulled in and an object whose
 * symbols are missing from the same archive is a kernel link error, not a dead
 * helper. This translation unit is the link target: it only provides the
 * XNU-side symbols the ADT glue expects from the kernel, then calls the
 * read-only diagnostic export once.
 *
 * test-stage31-diag-link.py builds this together with the real glue and the
 * GMU31 modules twice: with yudi_gmu31_diag.c the link must succeed, without it
 * the link must fail on yudi_gmu31_diag_build/emit_once. NOT real XNU: the
 * IOKit surface below is the synthetic tree, no MMIO, no CM3/HFI. */
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSIterator.h>
#include <pexpert/pexpert.h>

#include "test_yudi_gmu31_xnu_fake_tree.h"
#include "yudi_gmu31_diag.h"

extern "C" int yudi_gmu31_xnu_platform_diag(const YudiGmu31Diag **out_diag);

extern "C" void IOLog(const char *, ...)
{
}

/* Resolved by the CX enable glue, which is default-off in this case (no boot
 * argument), so the delay is never requested here. */
extern "C" void IODelay(unsigned)
{
}

bool PE_parse_boot_argn(const char *, void *, int)
{
    return false;
}

/* The CX read-only glue links into this binary as part of the same archive. It
 * is default-off here (no boot argument) so it never asks for memory; the stub
 * returns none, which the glue treats as a silent no-op. */
IODeviceMemory *IODeviceMemory::withRange(uint32_t, uint32_t)
{
    return nullptr;
}

IOMemoryMap *IODeviceMemory::map(unsigned)
{
    return nullptr;
}

void IODeviceMemory::release()
{
}

int main(void)
{
    const YudiGmu31Diag *diag = nullptr;

    /* No node in the fake tree: the export must still resolve, report every
     * node missing and keep prepared at 0. */
    if (yudi_gmu31_xnu_platform_diag(&diag) == 0) return 1;
    if (!diag) return 2;
    if (diag->struct_version != YUDI_GMU31_DIAG_VERSION) return 3;
    if (diag->node_missing != YUDI_GMU31_DIAG_NODE_ALL) return 4;
    if (diag->prepared != 0u) return 5;
    return 0;
}
