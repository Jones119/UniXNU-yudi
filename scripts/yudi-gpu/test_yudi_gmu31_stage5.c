/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host unit tests for the GMU31 stage5 platform preparation and the owner
 * readiness registry.
 *
 * Every case feeds a synthetic record and checks the fixed error code, the
 * missing bits and the prepared flag. The "all-ready" case only proves the
 * arithmetic of the validator; it is not hardware evidence and production
 * never supplies it. No device, IOKit or MMIO access. */
/* The registry reset seam exists only in a host-test build. */
#define YUDI_GMU31_READY_HOST_TEST 1

#include "yudi_gmu31_stage5.h"
#include "yudi_gmu31_ready.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static void report_all_ready(void)
{
    CHECK(yudi_gmu31_ready_report(YUDI_GMU31_READY_ICC_RELEASE) ==
          YUDI_GMU31_READY_OK);
    CHECK(yudi_gmu31_ready_report(YUDI_GMU31_READY_RPMH) ==
          YUDI_GMU31_READY_OK);
    CHECK(yudi_gmu31_ready_report(YUDI_GMU31_READY_CLOCK) ==
          YUDI_GMU31_READY_OK);
    CHECK(yudi_gmu31_ready_report(YUDI_GMU31_READY_POWER) ==
          YUDI_GMU31_READY_OK);
    CHECK(yudi_gmu31_ready_report(YUDI_GMU31_READY_SMMU) ==
          YUDI_GMU31_READY_OK);
    CHECK(yudi_gmu31_ready_report(YUDI_GMU31_READY_GMU_PREPARE) ==
          YUDI_GMU31_READY_OK);
    CHECK(yudi_gmu31_ready_mask() == YUDI_GMU31_READY_ALL);
}

static void base_record(YudiGmu31Stage5Record *record)
{
    memset(record, 0, sizeof(*record));
    record->struct_version = YUDI_GMU31_STAGE5_VERSION;
    record->struct_size = (uint32_t)sizeof(*record);
    record->observed_mask = YUDI_GMU31_STAGE5_OBS_ALL;
    record->core.struct_version = YUDI_GMU31_PLATFORM_VERSION;
    record->core.struct_size = (uint32_t)sizeof(record->core);
    record->core.observed_mask = YUDI_GMU31_PLATFORM_OBS_GMU_NODE |
                                 YUDI_GMU31_PLATFORM_OBS_GMU_WINDOW |
                                 YUDI_GMU31_PLATFORM_OBS_GPU_WINDOW |
                                 YUDI_GMU31_PLATFORM_OBS_IRQ |
                                 YUDI_GMU31_PLATFORM_OBS_FIRMWARE;
    record->core.gmu_base = 0x03d68000u;
    record->core.gmu_size = 0x37000u;
    record->core.gpu_base = 0x03d00000u;
    record->core.gpu_size = 0x40000u;
    record->core.irq = YUDI_GMU31_STAGE5_GMU_IRQ;
    record->core.firmware_len = 16u;
    memcpy(record->core.firmware, "gmu_gen70000.bin", 16u);
    record->core.firmware[16] = '\0';
    record->rscc_base = YUDI_GMU31_STAGE5_RSCC_BASE;
    record->rscc_size = YUDI_GMU31_STAGE5_RSCC_SIZE;
    record->pdc_base = YUDI_GMU31_STAGE5_PDC_BASE;
    record->pdc_size = YUDI_GMU31_STAGE5_PDC_SIZE;
    record->ao_base = YUDI_GMU31_STAGE5_AO_BASE;
    record->ao_size = YUDI_GMU31_STAGE5_AO_SIZE;
    record->hfi_irq = YUDI_GMU31_STAGE5_HFI_IRQ;
    record->gpu_irq = YUDI_GMU31_STAGE5_GPU_IRQ;
    record->clock_name_mask = YUDI_GMU31_STAGE5_CLOCK_NAMES;
    record->power_name_mask = YUDI_GMU31_STAGE5_POWER_NAMES;
}

static void expect_error(const YudiGmu31Stage5Record *record, int error,
                         const char *label)
{
    YudiGmu31Stage5Status status;

    memset(&status, 0xa5, sizeof(status));
    CHECK(yudi_gmu31_stage5_evaluate(record, &status) == error);
    CHECK(status.error == error);
    CHECK(status.prepared == 0u);
    CHECK(status.struct_version == YUDI_GMU31_STAGE5_VERSION);
    CHECK(status.struct_size == (uint32_t)sizeof(status));
    printf("PASS: %s -> %s\n", label, yudi_gmu31_stage5_error_name(error));
}

int main(void)
{
    YudiGmu31Stage5Record record;
    YudiGmu31Stage5Status status;

    /* Registry: one owner, one bit; unknown and combined reports change
     * nothing. */
    yudi_gmu31_ready_reset();
    CHECK(yudi_gmu31_ready_mask() == 0u);
    CHECK(yudi_gmu31_ready_required() == YUDI_GMU31_READY_ALL);
    CHECK(yudi_gmu31_ready_report(0u) == YUDI_GMU31_READY_ERR_ARGUMENT);
    CHECK(yudi_gmu31_ready_report(YUDI_GMU31_READY_ALL) ==
          YUDI_GMU31_READY_ERR_MULTI_BIT);
    CHECK(yudi_gmu31_ready_report(YUDI_GMU31_READY_ICC_RELEASE |
                                  YUDI_GMU31_READY_RPMH) ==
          YUDI_GMU31_READY_ERR_MULTI_BIT);
    CHECK(yudi_gmu31_ready_report(1u << 6) ==
          YUDI_GMU31_READY_ERR_UNKNOWN_BIT);
    CHECK(yudi_gmu31_ready_mask() == 0u);
    CHECK(yudi_gmu31_ready_report(YUDI_GMU31_READY_ICC_RELEASE) ==
          YUDI_GMU31_READY_OK);
    CHECK(yudi_gmu31_ready_report(YUDI_GMU31_READY_ICC_RELEASE) ==
          YUDI_GMU31_READY_OK);
    CHECK(yudi_gmu31_ready_mask() == YUDI_GMU31_READY_ICC_RELEASE);
    printf("PASS: ready registry (single bit, idempotent, rejects zero/unknown/multi)\n");

    report_all_ready();

    /* Argument and version/size guards. */
    CHECK(yudi_gmu31_stage5_evaluate(NULL, &status) ==
          YUDI_GMU31_STAGE5_ERR_INPUT);
    base_record(&record);
    record.struct_version = YUDI_GMU31_STAGE5_VERSION + 1u;
    expect_error(&record, YUDI_GMU31_STAGE5_ERR_INPUT, "record-version");
    base_record(&record);
    record.struct_size = (uint32_t)sizeof(record) - 4u;
    expect_error(&record, YUDI_GMU31_STAGE5_ERR_INPUT, "record-size");

    /* A duplicated node at either level cannot be attributed. */
    base_record(&record);
    record.ambiguous = 1u;
    expect_error(&record, YUDI_GMU31_STAGE5_ERR_AMBIGUOUS, "ambiguous-stage5");
    base_record(&record);
    record.core.ambiguous = 1u;
    expect_error(&record, YUDI_GMU31_STAGE5_ERR_AMBIGUOUS, "ambiguous-core");

    /* Embedded v1 facts keep their own code in core_error. */
    base_record(&record);
    record.core.gmu_size = 0x36000u;
    expect_error(&record, YUDI_GMU31_STAGE5_ERR_CORE, "core-gmu-window");
    CHECK(yudi_gmu31_stage5_evaluate(&record, &status) ==
          YUDI_GMU31_STAGE5_ERR_CORE);
    CHECK(status.core_error == YUDI_GMU31_PLATFORM_ERR_WINDOW_MISMATCH);
    base_record(&record);
    record.core.observed_mask &= ~YUDI_GMU31_PLATFORM_OBS_GMU_NODE;
    expect_error(&record, YUDI_GMU31_STAGE5_ERR_CORE, "core-node-missing");

    /* The GMU interrupt is pinned to 305, not just to 0..1023. */
    base_record(&record);
    record.core.irq = YUDI_GMU31_STAGE5_HFI_IRQ;
    expect_error(&record, YUDI_GMU31_STAGE5_ERR_IRQ_MISMATCH, "gmu-irq");

    /* RSCC/PDC/AO windows: absent is its own code, wrong is a mismatch. */
    base_record(&record);
    record.observed_mask &= ~YUDI_GMU31_STAGE5_OBS_RSCC;
    expect_error(&record, YUDI_GMU31_STAGE5_ERR_RSCC_MISSING, "rscc-missing");
    CHECK(yudi_gmu31_stage5_evaluate(&record, &status) ==
          YUDI_GMU31_STAGE5_ERR_RSCC_MISSING);
    CHECK((status.missing_mask & YUDI_GMU31_STAGE5_OBS_RSCC) != 0u);
    base_record(&record);
    record.rscc_base = 0x03d60000u;
    expect_error(&record, YUDI_GMU31_STAGE5_ERR_WINDOW, "rscc-mismatch");
    base_record(&record);
    record.rscc_size = 0x8000u;
    expect_error(&record, YUDI_GMU31_STAGE5_ERR_WINDOW, "rscc-shape");

    base_record(&record);
    record.observed_mask &= ~YUDI_GMU31_STAGE5_OBS_PDC;
    expect_error(&record, YUDI_GMU31_STAGE5_ERR_PDC_MISSING, "pdc-missing");
    base_record(&record);
    record.pdc_base = 0x0b220000u;
    expect_error(&record, YUDI_GMU31_STAGE5_ERR_WINDOW, "pdc-mismatch");

    base_record(&record);
    record.observed_mask &= ~YUDI_GMU31_STAGE5_OBS_AO;
    expect_error(&record, YUDI_GMU31_STAGE5_ERR_AO_MISSING, "ao-missing");
    base_record(&record);
    record.ao_size = 0x20000u;
    expect_error(&record, YUDI_GMU31_STAGE5_ERR_WINDOW, "ao-mismatch");

    /* HFI and GPU interrupts are separate facts. */
    base_record(&record);
    record.observed_mask &= ~YUDI_GMU31_STAGE5_OBS_HFI_IRQ;
    expect_error(&record, YUDI_GMU31_STAGE5_ERR_IRQ_MISSING, "hfi-irq-missing");
    base_record(&record);
    record.hfi_irq = YUDI_GMU31_STAGE5_GMU_IRQ;
    expect_error(&record, YUDI_GMU31_STAGE5_ERR_IRQ_MISMATCH, "hfi-irq");
    base_record(&record);
    record.observed_mask &= ~YUDI_GMU31_STAGE5_OBS_GPU_IRQ;
    expect_error(&record, YUDI_GMU31_STAGE5_ERR_IRQ_MISSING, "gpu-irq-missing");
    base_record(&record);
    record.gpu_irq = YUDI_GMU31_STAGE5_GPU_IRQ + 1u;
    expect_error(&record, YUDI_GMU31_STAGE5_ERR_IRQ_MISMATCH, "gpu-irq");

    /* Clock and power name lists: every recorded name, no unknown name. */
    base_record(&record);
    record.observed_mask &= ~YUDI_GMU31_STAGE5_OBS_CLOCK_NAMES;
    expect_error(&record, YUDI_GMU31_STAGE5_ERR_CLOCK_NAMES,
                 "clock-names-missing");
    base_record(&record);
    record.clock_name_mask = YUDI_GMU31_STAGE5_CLOCK_NAMES & ~(1u << 5);
    expect_error(&record, YUDI_GMU31_STAGE5_ERR_CLOCK_NAMES,
                 "clock-names-incomplete");
    base_record(&record);
    record.clock_unknown = 1u;
    expect_error(&record, YUDI_GMU31_STAGE5_ERR_CLOCK_NAMES,
                 "clock-names-unknown");

    base_record(&record);
    record.observed_mask &= ~YUDI_GMU31_STAGE5_OBS_POWER_NAMES;
    expect_error(&record, YUDI_GMU31_STAGE5_ERR_POWER_NAMES,
                 "power-names-missing");
    base_record(&record);
    record.power_name_mask = YUDI_GMU31_STAGE5_POWER_NAMES & 1u;
    expect_error(&record, YUDI_GMU31_STAGE5_ERR_POWER_NAMES,
                 "power-names-incomplete");
    base_record(&record);
    record.power_unknown = 1u;
    expect_error(&record, YUDI_GMU31_STAGE5_ERR_POWER_NAMES,
                 "power-names-unknown");

    /* The record cannot carry readiness: only the registry decides. */
    yudi_gmu31_ready_reset();
    base_record(&record);
    expect_error(&record, YUDI_GMU31_STAGE5_ERR_OWNER_NOT_READY,
                 "owner-none");
    CHECK(yudi_gmu31_stage5_evaluate(&record, &status) ==
          YUDI_GMU31_STAGE5_ERR_OWNER_NOT_READY);
    CHECK(status.ready_mask == 0u);
    CHECK(status.ready_missing == yudi_gmu31_stage5_required_ready());
    CHECK((status.missing_mask >> 8) == yudi_gmu31_stage5_required_ready());

    CHECK(yudi_gmu31_ready_report(YUDI_GMU31_READY_ICC_RELEASE) ==
          YUDI_GMU31_READY_OK);
    CHECK(yudi_gmu31_ready_report(YUDI_GMU31_READY_RPMH) ==
          YUDI_GMU31_READY_OK);
    base_record(&record);
    expect_error(&record, YUDI_GMU31_STAGE5_ERR_OWNER_NOT_READY,
                 "owner-partial");
    CHECK(yudi_gmu31_stage5_evaluate(&record, &status) ==
          YUDI_GMU31_STAGE5_ERR_OWNER_NOT_READY);
    CHECK(status.ready_missing == (YUDI_GMU31_READY_ALL &
                                   ~(YUDI_GMU31_READY_ICC_RELEASE |
                                     YUDI_GMU31_READY_RPMH)));

    /* Complete record with every owner reporting: host-only. */
    report_all_ready();
    base_record(&record);
    memset(&status, 0, sizeof(status));
    CHECK(yudi_gmu31_stage5_evaluate(&record, &status) ==
          YUDI_GMU31_STAGE5_OK);
    CHECK(status.error == YUDI_GMU31_STAGE5_OK);
    CHECK(status.prepared == 1u);
    CHECK(status.missing_mask == 0u);
    CHECK(status.ready_missing == 0u);
    CHECK(status.ready_mask == YUDI_GMU31_READY_ALL);
    CHECK(status.gmu_base == record.core.gmu_base);
    CHECK(status.gpu_base == record.core.gpu_base);
    CHECK(status.rscc_base == record.rscc_base);
    CHECK(status.pdc_base == record.pdc_base);
    CHECK(status.ao_base == record.ao_base);
    CHECK(status.hfi_irq == record.hfi_irq);
    CHECK(status.gpu_irq == record.gpu_irq);
    CHECK(status.clock_name_mask == record.clock_name_mask);
    CHECK(status.power_name_mask == record.power_name_mask);
    printf("PASS: all-ready -> ok prepared=1 (host-only input; no hardware)\n");

    /* Error names are stable, distinct and never NULL. */
    {
        static const int kCodes[] = {
            YUDI_GMU31_STAGE5_OK,
            YUDI_GMU31_STAGE5_ERR_INPUT,
            YUDI_GMU31_STAGE5_ERR_CORE,
            YUDI_GMU31_STAGE5_ERR_AMBIGUOUS,
            YUDI_GMU31_STAGE5_ERR_RSCC_MISSING,
            YUDI_GMU31_STAGE5_ERR_PDC_MISSING,
            YUDI_GMU31_STAGE5_ERR_AO_MISSING,
            YUDI_GMU31_STAGE5_ERR_WINDOW,
            YUDI_GMU31_STAGE5_ERR_IRQ_MISSING,
            YUDI_GMU31_STAGE5_ERR_IRQ_MISMATCH,
            YUDI_GMU31_STAGE5_ERR_CLOCK_NAMES,
            YUDI_GMU31_STAGE5_ERR_POWER_NAMES,
            YUDI_GMU31_STAGE5_ERR_OWNER_NOT_READY,
        };
        const size_t count = sizeof(kCodes) / sizeof(kCodes[0]);

        for (size_t i = 0; i < count; ++i) {
            CHECK(yudi_gmu31_stage5_error_name(kCodes[i]) != NULL);
            CHECK(yudi_gmu31_stage5_error_name(kCodes[i])[0] != '\0');
            for (size_t j = i + 1u; j < count; ++j)
                CHECK(strcmp(yudi_gmu31_stage5_error_name(kCodes[i]),
                             yudi_gmu31_stage5_error_name(kCodes[j])) != 0);
        }
        CHECK(strcmp(yudi_gmu31_stage5_error_name(0x7fffffff), "unknown") == 0);
        printf("PASS: stage5 error-name table (%zu distinct codes)\n", count);
    }

    printf("PASS: gmu31 stage5 platform preparation\n");
    return 0;
}
