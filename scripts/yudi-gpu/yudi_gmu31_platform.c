/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Freestanding GMU31 platform record validation. No libc, no IOKit, no MMIO:
 * it only checks values the platform glue already read and reports one fixed
 * error code plus the missing bits. */
#include "yudi_gmu31_platform.h"

#include "yudi_gmu.h"
#include "yudi_gmu_platform.h"

static void platform_zero(void *destination, size_t bytes)
{
    uint8_t *p = (uint8_t *)destination;

    for (size_t i = 0; i < bytes; ++i) p[i] = 0;
}

static void platform_copy(void *destination, const void *source, size_t bytes)
{
    uint8_t *d = (uint8_t *)destination;
    const uint8_t *s = (const uint8_t *)source;

    for (size_t i = 0; i < bytes; ++i) d[i] = s[i];
}

/* 4 KiB alignment, nonempty, and inside the 32-bit physical space. */
static int window_shape_valid(uint32_t base, uint32_t size)
{
    if (base == 0u || size < YUDI_GMU31_PLATFORM_WINDOW_MIN) return 0;
    if ((base & 0xfffu) != 0u || (size & 0xfffu) != 0u) return 0;
    if ((uint64_t)base + (uint64_t)size > 0x100000000ull) return 0;
    return 1;
}

/* The resolved window must be the recorded board window: any other value is a
 * mismatch, not a new fact. */
static int window_matches_board(uint32_t base, uint32_t size, uint32_t want_base,
                                uint32_t want_size)
{
    return base == want_base && size == want_size;
}

/* Every register the GMU31 path needs must land inside the resolved window;
 * this reuses the reviewed dword-to-offset rules instead of re-deriving them. */
static int gmu_registers_fit(void)
{
    static const uint32_t kRegisters[] = {
        YUDI_GMU_CM3_SYSRESET,
        YUDI_GMU_CM3_FW_INIT_RESULT,
        YUDI_GMU_CM3_CFG,
        YUDI_GMU_HFI_CTRL_INIT,
    };

    uint32_t offset = 0;

    for (unsigned i = 0; i < sizeof(kRegisters) / sizeof(kRegisters[0]); ++i) {
        if (yudi_gmu_platform_reg_offset(YUDI_GMU_WINDOW_GMU, kRegisters[i],
                                        &offset) != YUDI_GMU_PLATFORM_OK)
            return 0;
    }
    return yudi_gmu_platform_reg_offset(YUDI_GMU_WINDOW_GPU, YUDI_GPU_GBIF_HALT,
                                        &offset) == YUDI_GMU_PLATFORM_OK;
}

/* A firmware name is a bare file name: printable, nonempty, NUL terminated at
 * exactly firmware_len and free of separators or relative-path markers. */
static int firmware_name_valid(const YudiGmu31PlatformRecord *record)
{
    uint32_t length = record->firmware_len;

    if (length == 0u || length >= YUDI_GMU31_PLATFORM_MAX_FIRMWARE_NAME)
        return 0;
    if (record->firmware[length] != '\0') return 0;
    for (uint32_t i = 0; i < length; ++i) {
        char c = record->firmware[i];

        if (c == '/' || c == '\\' || c == ':') return 0;
        if ((unsigned char)c < 0x20u || (unsigned char)c > 0x7eu) return 0;
    }
    return record->firmware[0] != '.';
}

int yudi_gmu31_platform_evaluate(const YudiGmu31PlatformRecord *record,
                                 YudiGmu31PlatformStatus *out_status)
{
    YudiGmu31PlatformStatus status;
    uint32_t missing = 0;

    if (!out_status) return YUDI_GMU31_PLATFORM_ERR_INPUT;
    platform_zero(&status, sizeof(status));
    status.struct_version = YUDI_GMU31_PLATFORM_VERSION;
    status.struct_size = (uint32_t)sizeof(status);
    if (!record) {
        status.error = YUDI_GMU31_PLATFORM_ERR_INPUT;
        platform_copy(out_status, &status, sizeof(status));
        return status.error;
    }
    if (record->struct_version != YUDI_GMU31_PLATFORM_VERSION ||
        record->struct_size != (uint32_t)sizeof(*record)) {
        status.error = YUDI_GMU31_PLATFORM_ERR_INPUT;
        platform_copy(out_status, &status, sizeof(status));
        return status.error;
    }

    status.error = YUDI_GMU31_PLATFORM_OK;

    /* An ambiguous tree cannot attribute a window; report it before any other
     * check so the caller does not read a half-selected node. */
    if (record->ambiguous != 0u) {
        status.error = YUDI_GMU31_PLATFORM_ERR_AMBIGUOUS;
        status.missing_mask = YUDI_GMU31_PLATFORM_OBS_GMU_NODE;
        platform_copy(out_status, &status, sizeof(status));
        return status.error;
    }

    /* Every block records its own missing bits; only the first error is
     * reported, because the caller logs one reason. */
    if ((record->observed_mask & YUDI_GMU31_PLATFORM_OBS_GMU_NODE) == 0u) {
        /* Without the node its window cannot be observed either. */
        missing |= YUDI_GMU31_PLATFORM_OBS_GMU_NODE |
                   YUDI_GMU31_PLATFORM_OBS_GMU_WINDOW;
        status.error = YUDI_GMU31_PLATFORM_ERR_NODE_MISSING;
    } else if ((record->observed_mask & YUDI_GMU31_PLATFORM_OBS_GMU_WINDOW) ==
               0u) {
        missing |= YUDI_GMU31_PLATFORM_OBS_GMU_WINDOW;
        status.error = YUDI_GMU31_PLATFORM_ERR_REG_MISSING;
    } else if (!window_shape_valid(record->gmu_base, record->gmu_size)) {
        status.error = YUDI_GMU31_PLATFORM_ERR_WINDOW;
    } else if (!window_matches_board(record->gmu_base, record->gmu_size,
                                     YUDI_GMU_PLATFORM_GMU_BASE,
                                     YUDI_GMU_PLATFORM_GMU_SIZE)) {
        status.error = YUDI_GMU31_PLATFORM_ERR_WINDOW_MISMATCH;
    }

    {
        int error = YUDI_GMU31_PLATFORM_OK;

        if ((record->observed_mask & YUDI_GMU31_PLATFORM_OBS_GPU_WINDOW) ==
            0u) {
            missing |= YUDI_GMU31_PLATFORM_OBS_GPU_WINDOW;
            error = YUDI_GMU31_PLATFORM_ERR_REG_MISSING;
        } else if (!window_shape_valid(record->gpu_base, record->gpu_size)) {
            error = YUDI_GMU31_PLATFORM_ERR_WINDOW;
        } else if (!window_matches_board(record->gpu_base, record->gpu_size,
                                         YUDI_GMU_PLATFORM_GPU_BASE,
                                         YUDI_GMU_PLATFORM_GPU_SIZE)) {
            error = YUDI_GMU31_PLATFORM_ERR_WINDOW_MISMATCH;
        } else if (!gmu_registers_fit()) {
            error = YUDI_GMU31_PLATFORM_ERR_WINDOW;
        }
        if (status.error == YUDI_GMU31_PLATFORM_OK) status.error = error;
    }

    {
        int error = YUDI_GMU31_PLATFORM_OK;

        if ((record->observed_mask & YUDI_GMU31_PLATFORM_OBS_IRQ) == 0u) {
            missing |= YUDI_GMU31_PLATFORM_OBS_IRQ;
            error = YUDI_GMU31_PLATFORM_ERR_IRQ_MISSING;
        } else if (record->irq == 0u ||
                   record->irq > YUDI_GMU31_PLATFORM_IRQ_MAX) {
            error = YUDI_GMU31_PLATFORM_ERR_IRQ_RANGE;
        }
        if (status.error == YUDI_GMU31_PLATFORM_OK) status.error = error;
    }

    {
        int error = YUDI_GMU31_PLATFORM_OK;

        if ((record->observed_mask & YUDI_GMU31_PLATFORM_OBS_FIRMWARE) == 0u) {
            missing |= YUDI_GMU31_PLATFORM_OBS_FIRMWARE;
            error = YUDI_GMU31_PLATFORM_ERR_FIRMWARE_MISSING;
        } else if (!firmware_name_valid(record)) {
            error = YUDI_GMU31_PLATFORM_ERR_FIRMWARE_NAME;
        }
        if (status.error == YUDI_GMU31_PLATFORM_OK) status.error = error;
    }

    /* Prerequisites are last: a geometry error is reported first because it is
     * the fact the platform layer itself owns. */
    {
        uint32_t absent = yudi_gmu31_platform_required_ready() &
                          ~record->ready_mask;

        if (absent != 0u) {
            missing |= absent << 8;
            if (status.error == YUDI_GMU31_PLATFORM_OK)
                status.error = YUDI_GMU31_PLATFORM_ERR_PREREQ;
        }
    }

    if (status.error == YUDI_GMU31_PLATFORM_OK) {
        status.gmu_base = record->gmu_base;
        status.gmu_size = record->gmu_size;
        status.gpu_base = record->gpu_base;
        status.gpu_size = record->gpu_size;
        status.irq = record->irq;
        status.firmware_len = record->firmware_len;
        status.prepared = 1u;
    }
    status.missing_mask = missing;
    platform_copy(out_status, &status, sizeof(status));
    return status.error;
}

uint32_t yudi_gmu31_platform_required_ready(void)
{
    return YUDI_GMU31_PLATFORM_READY_ALL;
}

const char *yudi_gmu31_platform_error_name(int error)
{
    switch (error) {
    case YUDI_GMU31_PLATFORM_OK:
        return "ok";
    case YUDI_GMU31_PLATFORM_ERR_INPUT:
        return "input";
    case YUDI_GMU31_PLATFORM_ERR_NODE_MISSING:
        return "gmu-node-missing";
    case YUDI_GMU31_PLATFORM_ERR_REG_MISSING:
        return "gmu-reg-missing";
    case YUDI_GMU31_PLATFORM_ERR_WINDOW:
        return "window-invalid";
    case YUDI_GMU31_PLATFORM_ERR_WINDOW_MISMATCH:
        return "window-mismatch";
    case YUDI_GMU31_PLATFORM_ERR_IRQ_MISSING:
        return "irq-missing";
    case YUDI_GMU31_PLATFORM_ERR_IRQ_RANGE:
        return "irq-range";
    case YUDI_GMU31_PLATFORM_ERR_FIRMWARE_MISSING:
        return "firmware-missing";
    case YUDI_GMU31_PLATFORM_ERR_FIRMWARE_NAME:
        return "firmware-name";
    case YUDI_GMU31_PLATFORM_ERR_PREREQ:
        return "prerequisite-not-ready";
    case YUDI_GMU31_PLATFORM_ERR_AMBIGUOUS:
        return "ambiguous-node";
    default:
        return "unknown";
    }
}
