/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 stage5 platform-preparation validation. Freestanding: no libc, no
 * IOKit, no MMIO, no RPMH/CM3/HFI access. Only values the platform glue
 * already read are checked, and only the owner registry decides readiness. */
#include "yudi_gmu31_stage5.h"

#include "yudi_gmu31_ready.h"

static void stage5_zero(void *destination, size_t bytes)
{
    uint8_t *p = (uint8_t *)destination;

    for (size_t i = 0; i < bytes; ++i) p[i] = 0;
}

static void stage5_copy(void *destination, const void *source, size_t bytes)
{
    uint8_t *d = (uint8_t *)destination;
    const uint8_t *s = (const uint8_t *)source;

    for (size_t i = 0; i < bytes; ++i) d[i] = s[i];
}

/* 4 KiB aligned, nonempty, inside the 32-bit physical space. */
static int window_shape_valid(uint32_t base, uint32_t size)
{
    if (base == 0u || size < YUDI_GMU31_PLATFORM_WINDOW_MIN) return 0;
    if ((base & 0xfffu) != 0u || (size & 0xfffu) != 0u) return 0;
    if ((uint64_t)base + (uint64_t)size > 0x100000000ull) return 0;
    return 1;
}

/* 0 = matches, -1 = invalid shape, -2 = correctly shaped but not recorded. */
static int window_check(uint32_t base, uint32_t size, uint32_t want_base,
                        uint32_t want_size)
{
    if (!window_shape_valid(base, size)) return -1;
    if (base != want_base || size != want_size) return -2;
    return 0;
}

static int core_evaluate(const YudiGmu31Stage5Record *record,
                         YudiGmu31PlatformStatus *out_core)
{
    YudiGmu31PlatformRecord core = record->core;

    /* Owner readiness is stage5's own fact from the registry; the embedded v1
     * record must not be able to pass it through a caller-written mask. */
    core.struct_version = YUDI_GMU31_PLATFORM_VERSION;
    core.struct_size = (uint32_t)sizeof(core);
    core.ready_mask = YUDI_GMU31_PLATFORM_READY_ALL;
    return yudi_gmu31_platform_evaluate(&core, out_core);
}

int yudi_gmu31_stage5_evaluate(const YudiGmu31Stage5Record *record,
                               YudiGmu31Stage5Status *out_status)
{
    YudiGmu31Stage5Status status;
    YudiGmu31PlatformStatus core;
    uint32_t missing = 0u;
    uint32_t ready;

    if (!out_status) return YUDI_GMU31_STAGE5_ERR_INPUT;
    stage5_zero(&status, sizeof(status));
    status.struct_version = YUDI_GMU31_STAGE5_VERSION;
    status.struct_size = (uint32_t)sizeof(status);
    if (!record) {
        status.error = YUDI_GMU31_STAGE5_ERR_INPUT;
        stage5_copy(out_status, &status, sizeof(status));
        return status.error;
    }
    if (record->struct_version != YUDI_GMU31_STAGE5_VERSION ||
        record->struct_size != (uint32_t)sizeof(*record)) {
        status.error = YUDI_GMU31_STAGE5_ERR_INPUT;
        stage5_copy(out_status, &status, sizeof(status));
        return status.error;
    }

    status.error = YUDI_GMU31_STAGE5_OK;

    /* A duplicated node cannot be attributed; report it before reading any
     * value so a half-selected pair is never accepted. */
    if (record->ambiguous != 0u || record->core.ambiguous != 0u) {
        status.error = YUDI_GMU31_STAGE5_ERR_AMBIGUOUS;
        stage5_copy(out_status, &status, sizeof(status));
        return status.error;
    }

    /* The GMU/GPU window, the GMU interrupt and the firmware name are still
     * owned by the v1 validator; its fixed code is carried verbatim. */
    if (core_evaluate(record, &core) != YUDI_GMU31_PLATFORM_OK) {
        status.core_error = core.error;
        status.error = YUDI_GMU31_STAGE5_ERR_CORE;
        status.ready_mask = yudi_gmu31_ready_mask();
        status.ready_missing = yudi_gmu31_ready_required() & ~status.ready_mask;
        stage5_copy(out_status, &status, sizeof(status));
        return status.error;
    }

    /* Stage5 pins the v1 interrupt to the recorded GMU SPI, not just to the
     * architectural 0..1023 range the v1 core checks. */
    if (core.irq != YUDI_GMU31_STAGE5_GMU_IRQ) {
        status.error = YUDI_GMU31_STAGE5_ERR_IRQ_MISMATCH;
        status.core_error = YUDI_GMU31_PLATFORM_OK;
        status.hfi_irq = record->hfi_irq;
        status.gpu_irq = record->gpu_irq;
        status.ready_mask = yudi_gmu31_ready_mask();
        status.ready_missing = yudi_gmu31_ready_required() & ~status.ready_mask;
        stage5_copy(out_status, &status, sizeof(status));
        return status.error;
    }

    /* RSCC window: required by the RSC/RPMh hand-off, not by the v1 core. */
    if ((record->observed_mask & YUDI_GMU31_STAGE5_OBS_RSCC) == 0u) {
        missing |= YUDI_GMU31_STAGE5_OBS_RSCC;
        if (status.error == YUDI_GMU31_STAGE5_OK)
            status.error = YUDI_GMU31_STAGE5_ERR_RSCC_MISSING;
    } else {
        int check = window_check(record->rscc_base, record->rscc_size,
                                 YUDI_GMU31_STAGE5_RSCC_BASE,
                                 YUDI_GMU31_STAGE5_RSCC_SIZE);
        if (check != 0 && status.error == YUDI_GMU31_STAGE5_OK)
            status.error = YUDI_GMU31_STAGE5_ERR_WINDOW;
    }

    if ((record->observed_mask & YUDI_GMU31_STAGE5_OBS_PDC) == 0u) {
        missing |= YUDI_GMU31_STAGE5_OBS_PDC;
        if (status.error == YUDI_GMU31_STAGE5_OK)
            status.error = YUDI_GMU31_STAGE5_ERR_PDC_MISSING;
    } else {
        int check = window_check(record->pdc_base, record->pdc_size,
                                 YUDI_GMU31_STAGE5_PDC_BASE,
                                 YUDI_GMU31_STAGE5_PDC_SIZE);
        if (check != 0 && status.error == YUDI_GMU31_STAGE5_OK)
            status.error = YUDI_GMU31_STAGE5_ERR_WINDOW;
    }

    if ((record->observed_mask & YUDI_GMU31_STAGE5_OBS_AO) == 0u) {
        missing |= YUDI_GMU31_STAGE5_OBS_AO;
        if (status.error == YUDI_GMU31_STAGE5_OK)
            status.error = YUDI_GMU31_STAGE5_ERR_AO_MISSING;
    } else {
        int check = window_check(record->ao_base, record->ao_size,
                                 YUDI_GMU31_STAGE5_AO_BASE,
                                 YUDI_GMU31_STAGE5_AO_SIZE);
        if (check != 0 && status.error == YUDI_GMU31_STAGE5_OK)
            status.error = YUDI_GMU31_STAGE5_ERR_WINDOW;
    }

    /* HFI and GPU interrupts are their own facts; the v1 core only knows the
     * GMU interrupt. */
    if ((record->observed_mask & YUDI_GMU31_STAGE5_OBS_HFI_IRQ) == 0u) {
        missing |= YUDI_GMU31_STAGE5_OBS_HFI_IRQ;
        if (status.error == YUDI_GMU31_STAGE5_OK)
            status.error = YUDI_GMU31_STAGE5_ERR_IRQ_MISSING;
    } else if (record->hfi_irq != YUDI_GMU31_STAGE5_HFI_IRQ &&
               status.error == YUDI_GMU31_STAGE5_OK) {
        status.error = YUDI_GMU31_STAGE5_ERR_IRQ_MISMATCH;
    }

    if ((record->observed_mask & YUDI_GMU31_STAGE5_OBS_GPU_IRQ) == 0u) {
        missing |= YUDI_GMU31_STAGE5_OBS_GPU_IRQ;
        if (status.error == YUDI_GMU31_STAGE5_OK)
            status.error = YUDI_GMU31_STAGE5_ERR_IRQ_MISSING;
    } else if (record->gpu_irq != YUDI_GMU31_STAGE5_GPU_IRQ &&
               status.error == YUDI_GMU31_STAGE5_OK) {
        status.error = YUDI_GMU31_STAGE5_ERR_IRQ_MISMATCH;
    }

    /* The GMU clock list must be exactly the seven recorded names; an extra
     * unrecognised name is an error, not something to ignore. */
    if ((record->observed_mask & YUDI_GMU31_STAGE5_OBS_CLOCK_NAMES) == 0u) {
        missing |= YUDI_GMU31_STAGE5_OBS_CLOCK_NAMES;
        if (status.error == YUDI_GMU31_STAGE5_OK)
            status.error = YUDI_GMU31_STAGE5_ERR_CLOCK_NAMES;
    } else if ((record->clock_name_mask != YUDI_GMU31_STAGE5_CLOCK_NAMES ||
                record->clock_unknown != 0u) &&
               status.error == YUDI_GMU31_STAGE5_OK) {
        status.error = YUDI_GMU31_STAGE5_ERR_CLOCK_NAMES;
    }

    if ((record->observed_mask & YUDI_GMU31_STAGE5_OBS_POWER_NAMES) == 0u) {
        missing |= YUDI_GMU31_STAGE5_OBS_POWER_NAMES;
        if (status.error == YUDI_GMU31_STAGE5_OK)
            status.error = YUDI_GMU31_STAGE5_ERR_POWER_NAMES;
    } else if ((record->power_name_mask != YUDI_GMU31_STAGE5_POWER_NAMES ||
                record->power_unknown != 0u) &&
               status.error == YUDI_GMU31_STAGE5_OK) {
        status.error = YUDI_GMU31_STAGE5_ERR_POWER_NAMES;
    }

    /* Owners decide readiness; the record cannot carry or imply it. */
    ready = yudi_gmu31_ready_mask();
    status.ready_mask = ready;
    {
        uint32_t absent = yudi_gmu31_ready_required() & ~ready;

        status.ready_missing = absent;
        if (absent != 0u) {
            missing |= absent << 8;
            if (status.error == YUDI_GMU31_STAGE5_OK)
                status.error = YUDI_GMU31_STAGE5_ERR_OWNER_NOT_READY;
        }
    }

    status.missing_mask = missing;
    if (status.error == YUDI_GMU31_STAGE5_OK) {
        status.gmu_base = core.gmu_base;
        status.gmu_size = core.gmu_size;
        status.gpu_base = core.gpu_base;
        status.gpu_size = core.gpu_size;
        status.rscc_base = record->rscc_base;
        status.rscc_size = record->rscc_size;
        status.pdc_base = record->pdc_base;
        status.pdc_size = record->pdc_size;
        status.ao_base = record->ao_base;
        status.ao_size = record->ao_size;
        status.hfi_irq = record->hfi_irq;
        status.gpu_irq = record->gpu_irq;
        status.clock_name_mask = record->clock_name_mask;
        status.power_name_mask = record->power_name_mask;
        status.prepared = 1u;
    }
    stage5_copy(out_status, &status, sizeof(status));
    return status.error;
}

uint32_t yudi_gmu31_stage5_required_ready(void)
{
    return yudi_gmu31_ready_required();
}

const char *yudi_gmu31_stage5_error_name(int error)
{
    switch (error) {
    case YUDI_GMU31_STAGE5_OK:
        return "ok";
    case YUDI_GMU31_STAGE5_ERR_INPUT:
        return "input";
    case YUDI_GMU31_STAGE5_ERR_CORE:
        return "core";
    case YUDI_GMU31_STAGE5_ERR_AMBIGUOUS:
        return "ambiguous-node";
    case YUDI_GMU31_STAGE5_ERR_RSCC_MISSING:
        return "rscc-missing";
    case YUDI_GMU31_STAGE5_ERR_PDC_MISSING:
        return "pdc-missing";
    case YUDI_GMU31_STAGE5_ERR_AO_MISSING:
        return "ao-missing";
    case YUDI_GMU31_STAGE5_ERR_WINDOW:
        return "window-mismatch";
    case YUDI_GMU31_STAGE5_ERR_IRQ_MISSING:
        return "irq-missing";
    case YUDI_GMU31_STAGE5_ERR_IRQ_MISMATCH:
        return "irq-mismatch";
    case YUDI_GMU31_STAGE5_ERR_CLOCK_NAMES:
        return "clock-names";
    case YUDI_GMU31_STAGE5_ERR_POWER_NAMES:
        return "power-names";
    case YUDI_GMU31_STAGE5_ERR_OWNER_NOT_READY:
        return "owner-not-ready";
    default:
        return "unknown";
    }
}
