/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_icc_cmd_plan.h"

#include "yudi_rpmh_adapter.h"

static void iccp_zero(void *destination, size_t bytes)
{
    uint8_t *p = (uint8_t *)destination;
    for (size_t i = 0; i < bytes; ++i) p[i] = 0;
}

int yudi_iccp_build_from_model(
    const YudiVmModel *model, unsigned bucket, uint32_t tcs_wait_mask,
    uint32_t tcs, YudiIccLeaseCommand out[YUDI_ICCP_MAX_COMMANDS],
    uint32_t *out_count)
{
    YudiVmCmd vm[YUDI_VM_MAX_BCMS];
    unsigned count = 0;
    int rc;

    if (!model || !out || !out_count || bucket >= YUDI_VM_BUCKETS ||
        tcs >= YUDI_IL_TCS_COUNT)
        return YUDI_ICCP_ERR_INPUT;
    iccp_zero(out, sizeof(*out) * YUDI_ICCP_MAX_COMMANDS);
    *out_count = 0u;
    iccp_zero(vm, sizeof(vm));
    rc = yudi_vm_batch(model, bucket, tcs_wait_mask, vm, YUDI_VM_MAX_BCMS,
                       &count);
    if (rc != YUDI_VM_OK) return YUDI_ICCP_ERR_STATE;
    if (!count || count > YUDI_ICCP_MAX_COMMANDS || count > YUDI_IL_MAX_COMMANDS)
        return YUDI_ICCP_ERR_PLAN;
    for (unsigned i = 0; i < count; ++i) {
        const YudiVmCmd *src = &vm[i];
        YudiIccLeaseCommand *dst = &out[i];
        if (src->voter_index != 0u) return YUDI_ICCP_ERR_VOTER;
        dst->tcs = tcs;
        dst->slot = src->voter_index; /* lease plan contract: apps voter 0 */
        dst->msgid = src->wait ? YUDI_RSC_MSGID_WRITE_WAIT
                               : YUDI_RPMH_ADAPTER_MSGID_WRITE;
        dst->address = src->address;
        dst->data = src->data;
        if (!dst->address || !dst->data ||
            !(dst->msgid | dst->address | dst->data))
            return YUDI_ICCP_ERR_PLAN;
    }
    *out_count = (uint32_t)count;
    return YUDI_ICCP_OK;
}
