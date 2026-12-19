/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 stage32 HFI queue preparation. Freestanding: validates a caller
 * snapshot only. No table build, no queue write, no MMIO, no HFI call. */
#include "yudi_gmu31_hfi_prep.h"

#include "yudi_gmu_platform.h"
#include "yudi_hfi_contract.h"

static void hfi_prep_zero(void *destination, size_t bytes)
{
    uint8_t *p = (uint8_t *)destination;

    for (size_t i = 0; i < bytes; ++i) p[i] = 0;
}

static void hfi_prep_copy(void *destination, const void *source, size_t bytes)
{
    uint8_t *d = (uint8_t *)destination;
    const uint8_t *s = (const uint8_t *)source;

    for (size_t i = 0; i < bytes; ++i) d[i] = s[i];
}

/* The firmware name must be a bare, NUL-terminated copy of the recorded name. */
static int firmware_matches(const YudiGmu31HfiPrepInput *input)
{
    static const char kWant[] = YUDI_GMU31_HFI_PREP_FIRMWARE;
    const uint32_t want_len = (uint32_t)(sizeof(kWant) - 1u);
    uint32_t length = input->firmware_len;

    if (length == 0u || length >= YUDI_GMU31_HFI_PREP_MAX_FIRMWARE)
        return 0;
    if (input->firmware[length] != '\0') return 0;
    if (length != want_len) return 0;
    for (uint32_t i = 0; i < length; ++i)
        if (input->firmware[i] != kWant[i]) return 0;
    return 1;
}

int yudi_gmu31_hfi_prep(const YudiGmu31HfiPrepInput *input,
                        YudiGmu31HfiPrepStatus *out_status)
{
    YudiGmu31HfiPrepStatus status;

    if (!out_status) return YUDI_GMU31_HFI_PREP_ERR_INPUT;
    hfi_prep_zero(&status, sizeof(status));
    status.struct_version = YUDI_GMU31_HFI_PREP_VERSION;
    status.struct_size = (uint32_t)sizeof(status);
    if (!input || !input->table) {
        status.error = YUDI_GMU31_HFI_PREP_ERR_INPUT;
        hfi_prep_copy(out_status, &status, sizeof(status));
        return status.error;
    }
    if (input->struct_version != YUDI_GMU31_HFI_PREP_VERSION ||
        input->struct_size != (uint32_t)sizeof(*input)) {
        status.error = YUDI_GMU31_HFI_PREP_ERR_INPUT;
        hfi_prep_copy(out_status, &status, sizeof(status));
        return status.error;
    }

    status.error = YUDI_GMU31_HFI_PREP_OK;
    status.table_iova = input->table_iova;
    status.extent_bytes = input->extent_bytes;

    if (input->stage != YUDI_HFI_CONTRACT_STAGE32)
        status.error = YUDI_GMU31_HFI_PREP_ERR_STAGE;
    else if (!firmware_matches(input))
        status.error = YUDI_GMU31_HFI_PREP_ERR_FIRMWARE;
    else if (yudi_gmu_platform_hfi_iova(input->table_iova) !=
             YUDI_GMU_PLATFORM_OK)
        status.error = YUDI_GMU31_HFI_PREP_ERR_IOVA;
    else if (input->extent_bytes < YUDI_HFI_MEM_BYTES ||
             input->extent_bytes >
                 0x100000000ull - (uint64_t)input->table_iova)
        status.error = YUDI_GMU31_HFI_PREP_ERR_EXTENT;
    else if (yudi_hfi_contract_table(input->table, input->table_iova,
                                     input->extent_bytes) !=
             YUDI_HFI_CONTRACT_OK)
        status.error = YUDI_GMU31_HFI_PREP_ERR_TABLE;

    if (status.error == YUDI_GMU31_HFI_PREP_OK) {
        for (unsigned i = 0; i < YUDI_HFI_QUEUE_COUNT; ++i) {
            const YudiHfiQueueHeader *queue = &input->table->qhdr[i];

            if (queue->read_index != queue->write_index) {
                status.error = YUDI_GMU31_HFI_PREP_ERR_QUEUE_BUSY;
                break;
            }
        }
    }

    if (status.error == YUDI_GMU31_HFI_PREP_OK) {
        status.queue_count = YUDI_HFI_QUEUE_COUNT;
        status.queue_bytes = YUDI_HFI_QUEUE_SIZE;
        status.firmware_len = input->firmware_len;
        for (unsigned i = 0; i < YUDI_HFI_QUEUE_COUNT; ++i) {
            status.queue_iova[i] = input->table->qhdr[i].start_addr;
            status.read_index[i] = input->table->qhdr[i].read_index;
            status.write_index[i] = input->table->qhdr[i].write_index;
        }
        status.prepared = 1u;
    }
    hfi_prep_copy(out_status, &status, sizeof(status));
    return status.error;
}

const char *yudi_gmu31_hfi_prep_error_name(int error)
{
    switch (error) {
    case YUDI_GMU31_HFI_PREP_OK:
        return "ok";
    case YUDI_GMU31_HFI_PREP_ERR_INPUT:
        return "input";
    case YUDI_GMU31_HFI_PREP_ERR_FIRMWARE:
        return "firmware-name";
    case YUDI_GMU31_HFI_PREP_ERR_IOVA:
        return "table-iova";
    case YUDI_GMU31_HFI_PREP_ERR_EXTENT:
        return "extent";
    case YUDI_GMU31_HFI_PREP_ERR_TABLE:
        return "table-layout";
    case YUDI_GMU31_HFI_PREP_ERR_QUEUE_BUSY:
        return "queue-busy";
    case YUDI_GMU31_HFI_PREP_ERR_STAGE:
        return "stage";
    default:
        return "unknown";
    }
}
