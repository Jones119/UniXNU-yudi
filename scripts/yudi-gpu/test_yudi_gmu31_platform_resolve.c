/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host unit tests for the GMU31 platform record validator.
 *
 * The validator is pure: every case feeds a synthetic record and checks the
 * fixed error code, the missing bits and the prepared flag. No device, no
 * IOKit, no MMIO. The "all-ready" case only proves the arithmetic of the
 * validator; it is not hardware evidence and production never supplies it. */
#include "yudi_gmu31_platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static void base_record(YudiGmu31PlatformRecord *record)
{
    memset(record, 0, sizeof(*record));
    record->struct_version = YUDI_GMU31_PLATFORM_VERSION;
    record->struct_size = (uint32_t)sizeof(*record);
    record->observed_mask = YUDI_GMU31_PLATFORM_OBS_GMU_NODE |
                            YUDI_GMU31_PLATFORM_OBS_GMU_WINDOW |
                            YUDI_GMU31_PLATFORM_OBS_GPU_WINDOW |
                            YUDI_GMU31_PLATFORM_OBS_IRQ |
                            YUDI_GMU31_PLATFORM_OBS_FIRMWARE;
    record->gmu_base = 0x03d68000u;
    record->gmu_size = 0x37000u;
    record->gpu_base = 0x03d00000u;
    record->gpu_size = 0x40000u;
    record->irq = 305u;
    record->firmware_len = 16u;
    memcpy(record->firmware, "gmu_gen70000.bin", 16u);
    record->firmware[16] = '\0';
}

static void expect_error(const YudiGmu31PlatformRecord *record, int error,
                         const char *label)
{
    YudiGmu31PlatformStatus status;

    memset(&status, 0xa5, sizeof(status));
    CHECK(yudi_gmu31_platform_evaluate(record, &status) == error);
    CHECK(status.error == error);
    CHECK(status.prepared == 0u);
    CHECK(status.struct_version == YUDI_GMU31_PLATFORM_VERSION);
    CHECK(status.struct_size == (uint32_t)sizeof(status));
    printf("PASS: %s -> %s\n", label, yudi_gmu31_platform_error_name(error));
}

int main(void)
{
    YudiGmu31PlatformRecord record;
    YudiGmu31PlatformStatus status;
    uint32_t ready_failed;

    /* Argument and version/size guards. */
    CHECK(yudi_gmu31_platform_evaluate(NULL, &status) ==
          YUDI_GMU31_PLATFORM_ERR_INPUT);
    base_record(&record);
    record.struct_version = YUDI_GMU31_PLATFORM_VERSION + 1u;
    expect_error(&record, YUDI_GMU31_PLATFORM_ERR_INPUT, "record-version");
    base_record(&record);
    record.struct_size = (uint32_t)sizeof(record) - 4u;
    expect_error(&record, YUDI_GMU31_PLATFORM_ERR_INPUT, "record-size");

    /* No GMU node: the tree carried nothing, every other fact is absent too
     * and all prerequisite bits are reported missing. */
    memset(&record, 0, sizeof(record));
    record.struct_version = YUDI_GMU31_PLATFORM_VERSION;
    record.struct_size = (uint32_t)sizeof(record);
    expect_error(&record, YUDI_GMU31_PLATFORM_ERR_NODE_MISSING, "empty-tree");
    CHECK(yudi_gmu31_platform_evaluate(&record, &status) ==
          YUDI_GMU31_PLATFORM_ERR_NODE_MISSING);
    CHECK((status.missing_mask & (YUDI_GMU31_PLATFORM_OBS_GMU_NODE |
                                  YUDI_GMU31_PLATFORM_OBS_GMU_WINDOW |
                                  YUDI_GMU31_PLATFORM_OBS_GPU_WINDOW |
                                  YUDI_GMU31_PLATFORM_OBS_IRQ |
                                  YUDI_GMU31_PLATFORM_OBS_FIRMWARE)) ==
          (YUDI_GMU31_PLATFORM_OBS_GMU_NODE |
           YUDI_GMU31_PLATFORM_OBS_GMU_WINDOW |
           YUDI_GMU31_PLATFORM_OBS_GPU_WINDOW |
           YUDI_GMU31_PLATFORM_OBS_IRQ |
           YUDI_GMU31_PLATFORM_OBS_FIRMWARE));
    ready_failed = status.missing_mask >> 8;
    CHECK(ready_failed == yudi_gmu31_platform_required_ready());

    /* Observed node without a usable reg entry. */
    base_record(&record);
    record.observed_mask &= ~YUDI_GMU31_PLATFORM_OBS_GMU_WINDOW;
    expect_error(&record, YUDI_GMU31_PLATFORM_ERR_REG_MISSING, "gmu-reg");

    /* Window geometry: zero, unaligned, empty and wrapping. */
    base_record(&record);
    record.gmu_base = 0u;
    expect_error(&record, YUDI_GMU31_PLATFORM_ERR_WINDOW, "gmu-base-zero");
    base_record(&record);
    record.gmu_base = 0x03d68100u;
    expect_error(&record, YUDI_GMU31_PLATFORM_ERR_WINDOW, "gmu-base-align");
    base_record(&record);
    record.gmu_size = 0u;
    expect_error(&record, YUDI_GMU31_PLATFORM_ERR_WINDOW, "gmu-size-zero");
    base_record(&record);
    record.gmu_size = 0xfff00000u;
    expect_error(&record, YUDI_GMU31_PLATFORM_ERR_WINDOW, "gmu-size-wrap");

    /* A window that is shaped correctly but is not the recorded board window
     * must not be accepted (here the GPU window passed off as the GMU one). */
    base_record(&record);
    record.gmu_base = 0x03d00000u;
    record.gmu_size = 0x40000u;
    expect_error(&record, YUDI_GMU31_PLATFORM_ERR_WINDOW_MISMATCH,
                 "gmu-window-mismatch");

    /* GPU window is required for the GBIF_HALT prepare step. */
    base_record(&record);
    record.observed_mask &= ~YUDI_GMU31_PLATFORM_OBS_GPU_WINDOW;
    expect_error(&record, YUDI_GMU31_PLATFORM_ERR_REG_MISSING, "gpu-reg");
    base_record(&record);
    record.gpu_base = 0x03d60000u;
    record.gpu_size = 0x40000u;
    expect_error(&record, YUDI_GMU31_PLATFORM_ERR_WINDOW_MISMATCH,
                 "gpu-window-mismatch");

    /* Interrupt. */
    base_record(&record);
    record.observed_mask &= ~YUDI_GMU31_PLATFORM_OBS_IRQ;
    expect_error(&record, YUDI_GMU31_PLATFORM_ERR_IRQ_MISSING, "irq-missing");
    base_record(&record);
    record.irq = 0u;
    expect_error(&record, YUDI_GMU31_PLATFORM_ERR_IRQ_RANGE, "irq-zero");
    base_record(&record);
    record.irq = YUDI_GMU31_PLATFORM_IRQ_MAX + 1u;
    expect_error(&record, YUDI_GMU31_PLATFORM_ERR_IRQ_RANGE, "irq-overflow");

    /* Firmware name. */
    base_record(&record);
    record.observed_mask &= ~YUDI_GMU31_PLATFORM_OBS_FIRMWARE;
    expect_error(&record, YUDI_GMU31_PLATFORM_ERR_FIRMWARE_MISSING,
                 "firmware-missing");
    base_record(&record);
    record.firmware_len = 0u;
    record.firmware[0] = '\0';
    expect_error(&record, YUDI_GMU31_PLATFORM_ERR_FIRMWARE_NAME,
                 "firmware-empty");
    base_record(&record);
    record.firmware_len = 9u;
    memcpy(record.firmware, "fw/../bin", 9u);
    record.firmware[9] = '\0';
    expect_error(&record, YUDI_GMU31_PLATFORM_ERR_FIRMWARE_NAME,
                 "firmware-separator");
    base_record(&record);
    record.firmware_len = 4u;
    memcpy(record.firmware, ".bin", 4u);
    record.firmware[4] = '\0';
    expect_error(&record, YUDI_GMU31_PLATFORM_ERR_FIRMWARE_NAME,
                 "firmware-relative");
    base_record(&record);
    record.firmware_len = YUDI_GMU31_PLATFORM_MAX_FIRMWARE_NAME;
    memset(record.firmware, 'a', YUDI_GMU31_PLATFORM_MAX_FIRMWARE_NAME - 1u);
    record.firmware[YUDI_GMU31_PLATFORM_MAX_FIRMWARE_NAME - 1u] = '\0';
    expect_error(&record, YUDI_GMU31_PLATFORM_ERR_FIRMWARE_NAME,
                 "firmware-oversized");
    base_record(&record);
    record.firmware_len = 4u;
    memcpy(record.firmware, "gu\x01\0", 4u);
    record.firmware[4] = '\0';
    expect_error(&record, YUDI_GMU31_PLATFORM_ERR_FIRMWARE_NAME,
                 "firmware-control-char");

    /* Ambiguous tree outranks the other checks. */
    base_record(&record);
    record.ambiguous = 1u;
    expect_error(&record, YUDI_GMU31_PLATFORM_ERR_AMBIGUOUS, "ambiguous-tree");

    /* Prerequisites: complete geometry is still not prepared without every
     * owner reporting ready. */
    base_record(&record);
    expect_error(&record, YUDI_GMU31_PLATFORM_ERR_PREREQ, "prereq-none");
    CHECK(yudi_gmu31_platform_evaluate(&record, &status) ==
          YUDI_GMU31_PLATFORM_ERR_PREREQ);
    CHECK((status.missing_mask >> 8) == yudi_gmu31_platform_required_ready());
    base_record(&record);
    record.ready_mask = YUDI_GMU31_PLATFORM_READY_ALL &
                        ~YUDI_GMU31_PLATFORM_READY_SMMU;
    expect_error(&record, YUDI_GMU31_PLATFORM_ERR_PREREQ, "prereq-smmu");
    CHECK(yudi_gmu31_platform_evaluate(&record, &status) ==
          YUDI_GMU31_PLATFORM_ERR_PREREQ);
    CHECK((status.missing_mask >> 8) == YUDI_GMU31_PLATFORM_READY_SMMU);

    /* Complete record: the status echoes the resolved values. Host-only. */
    base_record(&record);
    record.ready_mask = YUDI_GMU31_PLATFORM_READY_ALL;
    memset(&status, 0, sizeof(status));
    CHECK(yudi_gmu31_platform_evaluate(&record, &status) ==
          YUDI_GMU31_PLATFORM_OK);
    CHECK(status.error == YUDI_GMU31_PLATFORM_OK);
    CHECK(status.prepared == 1u);
    CHECK(status.missing_mask == 0u);
    CHECK(status.gmu_base == record.gmu_base);
    CHECK(status.gmu_size == record.gmu_size);
    CHECK(status.gpu_base == record.gpu_base);
    CHECK(status.gpu_size == record.gpu_size);
    CHECK(status.irq == record.irq);
    CHECK(status.firmware_len == record.firmware_len);
    printf("PASS: all-ready -> ok prepared=1 (host-only input; no hardware)\n");

    /* Error names are stable, distinct and never NULL. */
    {
        static const int kCodes[] = {
            YUDI_GMU31_PLATFORM_OK,
            YUDI_GMU31_PLATFORM_ERR_INPUT,
            YUDI_GMU31_PLATFORM_ERR_NODE_MISSING,
            YUDI_GMU31_PLATFORM_ERR_REG_MISSING,
            YUDI_GMU31_PLATFORM_ERR_WINDOW,
            YUDI_GMU31_PLATFORM_ERR_WINDOW_MISMATCH,
            YUDI_GMU31_PLATFORM_ERR_IRQ_MISSING,
            YUDI_GMU31_PLATFORM_ERR_IRQ_RANGE,
            YUDI_GMU31_PLATFORM_ERR_FIRMWARE_MISSING,
            YUDI_GMU31_PLATFORM_ERR_FIRMWARE_NAME,
            YUDI_GMU31_PLATFORM_ERR_PREREQ,
            YUDI_GMU31_PLATFORM_ERR_AMBIGUOUS,
        };
        const size_t count = sizeof(kCodes) / sizeof(kCodes[0]);

        for (size_t i = 0; i < count; ++i) {
            CHECK(yudi_gmu31_platform_error_name(kCodes[i]) != NULL);
            CHECK(yudi_gmu31_platform_error_name(kCodes[i])[0] != '\0');
            for (size_t j = i + 1u; j < count; ++j)
                CHECK(strcmp(yudi_gmu31_platform_error_name(kCodes[i]),
                             yudi_gmu31_platform_error_name(kCodes[j])) != 0);
        }
        CHECK(strcmp(yudi_gmu31_platform_error_name(0x7fffffff), "unknown") ==
              0);
        printf("PASS: error-name table (%zu distinct codes)\n", count);
    }

    printf("PASS: gmu31 platform record validation\n");
    return 0;
}
