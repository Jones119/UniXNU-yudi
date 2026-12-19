/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host unit tests for the GMU31 stage32 HFI queue preparation contract.
 *
 * Builds the stock table with yudi_hfi_table_init(), then mutates one input at
 * a time and checks the fixed error code. No queue access, MMIO or HFI call. */
#include "yudi_gmu31_hfi_prep.h"
#include "yudi_hfi_contract.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

#define TEST_IOVA 0x10000000u
#define TEST_EXTENT 0x4000u

static void base_input(YudiGmu31HfiPrepInput *input, YudiHfiTable *table)
{
    memset(input, 0, sizeof(*input));
    input->struct_version = YUDI_GMU31_HFI_PREP_VERSION;
    input->struct_size = (uint32_t)sizeof(*input);
    input->stage = YUDI_HFI_CONTRACT_STAGE32;
    input->table_iova = TEST_IOVA;
    input->extent_bytes = TEST_EXTENT;
    input->firmware_len = 16u;
    memcpy(input->firmware, "gmu_gen70000.bin", 16u);
    input->firmware[16] = '\0';
    CHECK(yudi_hfi_table_init(table, input->table_iova) == 0);
    input->table = table;
}

static void expect_error(const YudiGmu31HfiPrepInput *input, int error,
                         const char *label)
{
    YudiGmu31HfiPrepStatus status;

    memset(&status, 0xa5, sizeof(status));
    CHECK(yudi_gmu31_hfi_prep(input, &status) == error);
    CHECK(status.error == error);
    CHECK(status.prepared == 0u);
    CHECK(status.struct_version == YUDI_GMU31_HFI_PREP_VERSION);
    CHECK(status.struct_size == (uint32_t)sizeof(status));
    printf("PASS: %s -> %s\n", label, yudi_gmu31_hfi_prep_error_name(error));
}

int main(void)
{
    YudiHfiTable table;
    YudiGmu31HfiPrepInput input;
    YudiGmu31HfiPrepStatus status;

    /* Argument guards. */
    CHECK(yudi_gmu31_hfi_prep(NULL, &status) ==
          YUDI_GMU31_HFI_PREP_ERR_INPUT);
    base_input(&input, &table);
    CHECK(yudi_gmu31_hfi_prep(&input, NULL) ==
          YUDI_GMU31_HFI_PREP_ERR_INPUT);
    base_input(&input, &table);
    input.struct_version = YUDI_GMU31_HFI_PREP_VERSION + 1u;
    expect_error(&input, YUDI_GMU31_HFI_PREP_ERR_INPUT, "input-version");
    base_input(&input, &table);
    input.struct_size = (uint32_t)sizeof(input) - 4u;
    expect_error(&input, YUDI_GMU31_HFI_PREP_ERR_INPUT, "input-size");
    base_input(&input, &table);
    input.table = NULL;
    expect_error(&input, YUDI_GMU31_HFI_PREP_ERR_INPUT, "table-null");

    /* Stage guard: stage31 never prepares an HFI queue set. */
    base_input(&input, &table);
    input.stage = YUDI_HFI_CONTRACT_STAGE31;
    expect_error(&input, YUDI_GMU31_HFI_PREP_ERR_STAGE, "stage31");

    /* Firmware name is compared exactly against the recorded gen7 name. */
    base_input(&input, &table);
    input.firmware_len = 0u;
    input.firmware[0] = '\0';
    expect_error(&input, YUDI_GMU31_HFI_PREP_ERR_FIRMWARE, "firmware-empty");
    base_input(&input, &table);
    input.firmware_len = 15u;
    input.firmware[15] = '\0';
    expect_error(&input, YUDI_GMU31_HFI_PREP_ERR_FIRMWARE, "firmware-short");
    base_input(&input, &table);
    memcpy(input.firmware, "c500_gmu.bin", 12u);
    input.firmware_len = 12u;
    input.firmware[12] = '\0';
    expect_error(&input, YUDI_GMU31_HFI_PREP_ERR_FIRMWARE, "firmware-other");
    base_input(&input, &table);
    input.firmware_len = YUDI_GMU31_HFI_PREP_MAX_FIRMWARE;
    memset(input.firmware, 'a', YUDI_GMU31_HFI_PREP_MAX_FIRMWARE - 1u);
    input.firmware[YUDI_GMU31_HFI_PREP_MAX_FIRMWARE - 1u] = '\0';
    expect_error(&input, YUDI_GMU31_HFI_PREP_ERR_FIRMWARE, "firmware-oversized");

    /* Table IOVA: 4 KiB aligned, nonzero and covering the HFI block. */
    base_input(&input, &table);
    input.table_iova = 0u;
    CHECK(yudi_hfi_table_init(&table, input.table_iova) == 0);
    expect_error(&input, YUDI_GMU31_HFI_PREP_ERR_IOVA, "iova-zero");
    base_input(&input, &table);
    input.table_iova = TEST_IOVA + 0x100u;
    CHECK(yudi_hfi_table_init(&table, input.table_iova) == 0);
    expect_error(&input, YUDI_GMU31_HFI_PREP_ERR_IOVA, "iova-unaligned");
    base_input(&input, &table);
    input.table_iova = 0xfffff000u;
    CHECK(yudi_hfi_table_init(&table, input.table_iova) == 0);
    expect_error(&input, YUDI_GMU31_HFI_PREP_ERR_IOVA, "iova-wrap");

    /* Extent: at least 840 B + three 4 KiB queues and inside 32 bits. */
    base_input(&input, &table);
    input.extent_bytes = YUDI_HFI_MEM_BYTES - 1u;
    expect_error(&input, YUDI_GMU31_HFI_PREP_ERR_EXTENT, "extent-small");
    base_input(&input, &table);
    input.extent_bytes = 0xf0001000u;
    expect_error(&input, YUDI_GMU31_HFI_PREP_ERR_EXTENT, "extent-wrap");

    /* Table layout comes from the S2 contract, not a local copy. */
    base_input(&input, &table);
    table.num_q = 2u;
    expect_error(&input, YUDI_GMU31_HFI_PREP_ERR_TABLE, "table-layout");
    base_input(&input, &table);
    table.qhdr[2].start_addr = TEST_IOVA;
    expect_error(&input, YUDI_GMU31_HFI_PREP_ERR_TABLE, "table-queue-start");

    /* An already-advanced queue is a live ring, not a preparation input. */
    base_input(&input, &table);
    table.qhdr[1].write_index = 4u;
    expect_error(&input, YUDI_GMU31_HFI_PREP_ERR_QUEUE_BUSY, "queue-busy");

    /* Valid preparation: the stock table, empty queues, exact extent. */
    base_input(&input, &table);
    memset(&status, 0, sizeof(status));
    CHECK(yudi_gmu31_hfi_prep(&input, &status) == YUDI_GMU31_HFI_PREP_OK);
    CHECK(status.error == YUDI_GMU31_HFI_PREP_OK);
    CHECK(status.prepared == 1u);
    CHECK(status.table_iova == TEST_IOVA);
    CHECK(status.extent_bytes == TEST_EXTENT);
    CHECK(status.queue_count == YUDI_HFI_QUEUE_COUNT);
    CHECK(status.queue_bytes == YUDI_HFI_QUEUE_SIZE);
    CHECK(status.firmware_len == input.firmware_len);
    for (unsigned i = 0; i < YUDI_HFI_QUEUE_COUNT; ++i) {
        CHECK(status.queue_iova[i] == yudi_hfi_queue_start(TEST_IOVA, i));
        CHECK(status.read_index[i] == 0u);
        CHECK(status.write_index[i] == 0u);
    }
    printf("PASS: stock table empty queues -> prepared=1 (host-only input)\n");

    base_input(&input, &table);
    input.extent_bytes = YUDI_HFI_MEM_BYTES;
    CHECK(yudi_gmu31_hfi_prep(&input, &status) == YUDI_GMU31_HFI_PREP_OK);
    CHECK(status.prepared == 1u);
    printf("PASS: exact minimum extent %u bytes\n", (unsigned)YUDI_HFI_MEM_BYTES);

    /* Error names are stable, distinct and never NULL. */
    {
        static const int kCodes[] = {
            YUDI_GMU31_HFI_PREP_OK,
            YUDI_GMU31_HFI_PREP_ERR_INPUT,
            YUDI_GMU31_HFI_PREP_ERR_FIRMWARE,
            YUDI_GMU31_HFI_PREP_ERR_IOVA,
            YUDI_GMU31_HFI_PREP_ERR_EXTENT,
            YUDI_GMU31_HFI_PREP_ERR_TABLE,
            YUDI_GMU31_HFI_PREP_ERR_QUEUE_BUSY,
            YUDI_GMU31_HFI_PREP_ERR_STAGE,
        };
        const size_t count = sizeof(kCodes) / sizeof(kCodes[0]);

        for (size_t i = 0; i < count; ++i) {
            CHECK(yudi_gmu31_hfi_prep_error_name(kCodes[i]) != NULL);
            CHECK(yudi_gmu31_hfi_prep_error_name(kCodes[i])[0] != '\0');
            for (size_t j = i + 1u; j < count; ++j)
                CHECK(strcmp(yudi_gmu31_hfi_prep_error_name(kCodes[i]),
                             yudi_gmu31_hfi_prep_error_name(kCodes[j])) != 0);
        }
        CHECK(strcmp(yudi_gmu31_hfi_prep_error_name(0x7fffffff), "unknown") ==
              0);
        printf("PASS: hfi-prep error-name table (%zu distinct codes)\n", count);
    }

    printf("PASS: gmu31 hfi queue preparation\n");
    return 0;
}
