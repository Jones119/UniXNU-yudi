/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host stubs for test_yudi_gmu31_stage32_wiring.c: a controllable
 * PE_parse_boot_argn plus the weak stage31/stage32 entries the wiring block
 * may resolve. YUDI_STAGE32_STUB_PRESENT=0 omits the stage32 definition so the
 * weak entry-absent branch can be exercised in a separate link. */
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

int g_boot_present;
int g_boot_value;
int g_stage31_rc;
int g_stage32_rc;
unsigned g_stage31_calls;
unsigned g_stage32_calls;

/* Mirrors XNU: false when the argument is absent, the size is wrong or the
 * name does not match; otherwise the parsed value is written to out. */
bool PE_parse_boot_argn(const char *name, void *out, int size)
{
    if (!name || !out || size != (int)sizeof(int))
        return false;
    if (strcmp(name, "yudi-gmu31-xnu") != 0)
        return false;
    if (!g_boot_present)
        return false;
    *(int *)out = g_boot_value;
    return true;
}

/* Never part of the stage32-only block; counted only to prove the block does
 * not call stage31 itself. */
int yudi_gmu31_xnu_stage31(void)
{
    ++g_stage31_calls;
    return g_stage31_rc;
}

#ifndef YUDI_STAGE32_STUB_PRESENT
#define YUDI_STAGE32_STUB_PRESENT 1
#endif

#if YUDI_STAGE32_STUB_PRESENT
int yudi_gmu31_xnu_stage32(void)
{
    ++g_stage32_calls;
    return g_stage32_rc;
}
#endif
