/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Owner readiness registry. Freestanding: no libc, no IOKit, no MMIO, no
 * atomics. Boot-time owners report from their own initialisation path on one
 * CPU, so a plain word is sufficient; the module never infers a bit. */
#include "yudi_gmu31_ready.h"

static uint32_t gReadyMask;

int yudi_gmu31_ready_report(uint32_t bits)
{
    if (bits == 0u) return YUDI_GMU31_READY_ERR_ARGUMENT;
    if ((bits & ~YUDI_GMU31_READY_ALL) != 0u)
        return YUDI_GMU31_READY_ERR_UNKNOWN_BIT;
    /* One owner, one bit: a combined report cannot be attributed to an owner,
     * and accepting it would let one subsystem satisfy another's prerequisite. */
    if ((bits & (bits - 1u)) != 0u) return YUDI_GMU31_READY_ERR_MULTI_BIT;
    gReadyMask |= bits;
    return YUDI_GMU31_READY_OK;
}

uint32_t yudi_gmu31_ready_mask(void)
{
    return gReadyMask;
}

uint32_t yudi_gmu31_ready_required(void)
{
    return YUDI_GMU31_READY_ALL;
}

const char *yudi_gmu31_ready_error_name(int error)
{
    switch (error) {
    case YUDI_GMU31_READY_OK:
        return "ok";
    case YUDI_GMU31_READY_ERR_ARGUMENT:
        return "argument";
    case YUDI_GMU31_READY_ERR_UNKNOWN_BIT:
        return "unknown-bit";
    case YUDI_GMU31_READY_ERR_MULTI_BIT:
        return "multi-bit";
    default:
        return "unknown";
    }
}

#ifdef YUDI_GMU31_READY_HOST_TEST
void yudi_gmu31_ready_reset(void)
{
    gReadyMask = 0;
}
#endif
