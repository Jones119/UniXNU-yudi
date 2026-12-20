/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stage 10 stage31/32 preparation fault matrix.
 *
 * yudi_gmu31_hfi_prep() is the last caller-side gate before an HFI queue set
 * could be handed to stage32. Each fixed failure code must leave the status
 * with prepared=0, queue_count=0 and every queue_iova zero, so no caller can
 * read a half-validated queue set as a prepared one. The function owns no ops
 * and performs no register access; "before HFI" is structural here.
 *
 * The stage31 single-attempt/retained behaviour and stage32 returning -4 after
 * a failed stage31 are asserted by the existing stage31/32 wiring behaviour
 * suites, which run-stage10-offline.sh invokes and requires to pass; the real
 * archive path lives in the UniXNU checkout and is NOT_RUN in this repository.
 * No device, MMIO, queue write or HFI call. */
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

/* A failure status must never carry a usable queue set. */
static void expect_blocked(const YudiGmu31HfiPrepInput *input, int error,
                           const char *label)
{
    YudiGmu31HfiPrepStatus status;

    memset(&status, 0xa5, sizeof(status));
    CHECK(yudi_gmu31_hfi_prep(input, &status) == error);
    CHECK(status.error == error);
    CHECK(status.prepared == 0u);
    CHECK(status.queue_count == 0u);
    CHECK(status.queue_bytes == 0u);
    CHECK(status.firmware_len == 0u);
    for (unsigned i = 0; i < YUDI_HFI_QUEUE_COUNT; ++i) {
        CHECK(status.queue_iova[i] == 0u);
        CHECK(status.read_index[i] == 0u);
        CHECK(status.write_index[i] == 0u);
    }
    printf("PASS: stage10 hfi-prep %s -> %d blocked before HFI\n", label,
           error);
}

int main(void)
{
    YudiHfiTable table;
    YudiGmu31HfiPrepInput input;
    YudiGmu31HfiPrepStatus status;

    /* The baseline must be prepared, otherwise the negatives prove nothing. */
    base_input(&input, &table);
    memset(&status, 0, sizeof(status));
    CHECK(yudi_gmu31_hfi_prep(&input, &status) == YUDI_GMU31_HFI_PREP_OK);
    CHECK(status.prepared == 1u && status.queue_count == YUDI_HFI_QUEUE_COUNT);
    CHECK(status.queue_bytes == YUDI_HFI_QUEUE_SIZE);
    printf("PASS: stage10 hfi-prep baseline prepared=1 (host input)\n");

    /* Null caller input is the seventh fixed error, refused before any table
     * or firmware value is read. */
    base_input(&input, &table);
    input.table = NULL;
    expect_blocked(&input, YUDI_GMU31_HFI_PREP_ERR_INPUT, "input-null-table");

    /* Stage31 never prepares a stage32 queue set. */
    base_input(&input, &table);
    input.stage = YUDI_HFI_CONTRACT_STAGE31;
    expect_blocked(&input, YUDI_GMU31_HFI_PREP_ERR_STAGE, "stage31");

    /* Firmware identity. */
    base_input(&input, &table);
    input.firmware_len = 0u;
    input.firmware[0] = '\0';
    expect_blocked(&input, YUDI_GMU31_HFI_PREP_ERR_FIRMWARE, "firmware-empty");
    base_input(&input, &table);
    memcpy(input.firmware, "c500_gmu.bin", 12u);
    input.firmware_len = 12u;
    input.firmware[12] = '\0';
    expect_blocked(&input, YUDI_GMU31_HFI_PREP_ERR_FIRMWARE, "firmware-other");

    /* Table IOVA. */
    base_input(&input, &table);
    input.table_iova = TEST_IOVA + 0x100u;
    CHECK(yudi_hfi_table_init(&table, input.table_iova) == 0);
    expect_blocked(&input, YUDI_GMU31_HFI_PREP_ERR_IOVA, "iova-unaligned");

    /* Extent. */
    base_input(&input, &table);
    input.extent_bytes = YUDI_HFI_MEM_BYTES - 1u;
    expect_blocked(&input, YUDI_GMU31_HFI_PREP_ERR_EXTENT, "extent-small");

    /* Table snapshot layout and a live (advanced) queue. */
    base_input(&input, &table);
    table.num_q = 2u;
    expect_blocked(&input, YUDI_GMU31_HFI_PREP_ERR_TABLE, "table-layout");
    base_input(&input, &table);
    table.qhdr[1].write_index = 4u;
    expect_blocked(&input, YUDI_GMU31_HFI_PREP_ERR_QUEUE_BUSY, "queue-busy");

    /* A blocked attempt leaves the caller table untouched. */
    base_input(&input, &table);
    table.qhdr[1].write_index = 4u;
    expect_blocked(&input, YUDI_GMU31_HFI_PREP_ERR_QUEUE_BUSY,
                   "queue-busy-readonly");
    CHECK(table.qhdr[1].write_index == 4u);

    puts("PASS: stage10 stage31/32 preparation fault matrix (host-only)");
    return 0;
}
