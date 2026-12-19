/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_iogpu_abi.h"

static void iogpu_zero(void *destination, unsigned bytes)
{
    uint8_t *p = (uint8_t *)destination;
    for (unsigned i = 0; i < bytes; ++i) p[i] = 0;
}

static int iogpu_power_of_two(uint64_t value)
{
    return value != 0u && (value & (value - 1u)) == 0u;
}

static int iogpu_device_valid(const YudiIogpuDevice *device)
{
    return device && device->magic == YUDI_IOGPU_DEVICE_MAGIC &&
           device->version == YUDI_IOGPU_ABI_VERSION;
}

static int iogpu_backend_check(const YudiIogpuBackend *backend)
{
    if (!backend) return YUDI_IOGPU_ERR_ABI;
    if (backend->magic != YUDI_IOGPU_BACKEND_MAGIC ||
        backend->version != YUDI_IOGPU_BACKEND_VERSION ||
        backend->struct_size != (uint32_t)sizeof(*backend) ||
        backend->reserved != 0u)
        return YUDI_IOGPU_ERR_ABI;
    if (!backend->provider_available || !backend->provider_open ||
        !backend->provider_close || !backend->user_client_open ||
        !backend->user_client_start || !backend->user_client_close ||
        !backend->submit)
        return YUDI_IOGPU_ERR_ABI;
    return YUDI_IOGPU_OK;
}

static YudiIogpuClient *iogpu_client_find(YudiIogpuDevice *device,
                                           uint32_t handle)
{
    YudiIogpuClient *client;
    if (!device || handle == 0u || handle > YUDI_IOGPU_MAX_CLIENTS)
        return 0;
    client = &device->clients[handle - 1u];
    if (client->handle != handle || !client->open) return 0;
    return client;
}

void yudi_iogpu_expected_abi(YudiIogpuProviderAbi *provider,
                             YudiIogpuUserClientAbi *user_client)
{
    if (provider) {
        provider->instance_bytes = YUDI_IOGPU_PROVIDER_INSTANCE_BYTES;
        provider->vtable_entries = YUDI_IOGPU_PROVIDER_VTABLE_ENTRIES;
        provider->parent_instance_bytes = YUDI_IOGPU_PROVIDER_PARENT_BYTES;
        provider->parent_vtable_entries = YUDI_IOGPU_PROVIDER_PARENT_ENTRIES;
    }
    if (user_client) {
        user_client->instance_bytes = YUDI_IOGPU_USERCLIENT_INSTANCE_BYTES;
        user_client->vtable_entries = YUDI_IOGPU_USERCLIENT_VTABLE_ENTRIES;
        user_client->parent_instance_bytes = YUDI_IOGPU_USERCLIENT_PARENT_BYTES;
        user_client->slot_free = YUDI_IOGPU_SLOT_FREE;
        user_client->slot_start = YUDI_IOGPU_SLOT_START;
        user_client->slot_stop = YUDI_IOGPU_SLOT_STOP;
        user_client->slot_new_user_client = YUDI_IOGPU_SLOT_NEW_USER_CLIENT;
        user_client->slot_shared_descriptor = YUDI_IOGPU_SLOT_SHARED_DESCRIPTOR;
        user_client->offset_device = YUDI_IOGPU_OFFSET_DEVICE;
        user_client->offset_subtype = YUDI_IOGPU_OFFSET_SUBTYPE;
        user_client->offset_mapping = YUDI_IOGPU_OFFSET_MAPPING;
        user_client->offset_shared_descriptor =
            YUDI_IOGPU_OFFSET_SHARED_DESCRIPTOR;
    }
}

int yudi_iogpu_provider_abi_check(const YudiIogpuProviderAbi *abi)
{
    if (!abi) return YUDI_IOGPU_ERR_INPUT;
    if (abi->instance_bytes != YUDI_IOGPU_PROVIDER_INSTANCE_BYTES ||
        abi->vtable_entries != YUDI_IOGPU_PROVIDER_VTABLE_ENTRIES ||
        abi->parent_instance_bytes != YUDI_IOGPU_PROVIDER_PARENT_BYTES ||
        abi->parent_vtable_entries != YUDI_IOGPU_PROVIDER_PARENT_ENTRIES)
        return YUDI_IOGPU_ERR_ABI;
    return YUDI_IOGPU_OK;
}

int yudi_iogpu_user_client_abi_check(const YudiIogpuUserClientAbi *abi)
{
    if (!abi) return YUDI_IOGPU_ERR_INPUT;
    if (abi->instance_bytes != YUDI_IOGPU_USERCLIENT_INSTANCE_BYTES ||
        abi->vtable_entries != YUDI_IOGPU_USERCLIENT_VTABLE_ENTRIES ||
        abi->parent_instance_bytes != YUDI_IOGPU_USERCLIENT_PARENT_BYTES ||
        abi->slot_free != YUDI_IOGPU_SLOT_FREE ||
        abi->slot_start != YUDI_IOGPU_SLOT_START ||
        abi->slot_stop != YUDI_IOGPU_SLOT_STOP ||
        abi->slot_new_user_client != YUDI_IOGPU_SLOT_NEW_USER_CLIENT ||
        abi->slot_shared_descriptor != YUDI_IOGPU_SLOT_SHARED_DESCRIPTOR ||
        abi->offset_device != YUDI_IOGPU_OFFSET_DEVICE ||
        abi->offset_subtype != YUDI_IOGPU_OFFSET_SUBTYPE ||
        abi->offset_mapping != YUDI_IOGPU_OFFSET_MAPPING ||
        abi->offset_shared_descriptor != YUDI_IOGPU_OFFSET_SHARED_DESCRIPTOR)
        return YUDI_IOGPU_ERR_ABI;
    return YUDI_IOGPU_OK;
}

int yudi_iogpu_mapping_check(const YudiIogpuMapping *mapping)
{
    if (!mapping) return YUDI_IOGPU_ERR_INPUT;
    if (mapping->reserved != 0u) return YUDI_IOGPU_ERR_INPUT;
    if (mapping->read_only > 1u) return YUDI_IOGPU_ERR_INPUT;
    if (mapping->cache_mode != YUDI_IOGPU_CACHE_DEFAULT &&
        mapping->cache_mode != YUDI_IOGPU_CACHE_NONCOHERENT)
        return YUDI_IOGPU_ERR_INPUT;
    if (mapping->alignment < YUDI_IOGPU_PAGE_BYTES ||
        mapping->alignment > (UINT32_C(1) << 20) ||
        !iogpu_power_of_two(mapping->alignment))
        return YUDI_IOGPU_ERR_INPUT;
    if (!mapping->length ||
        (mapping->length & (YUDI_IOGPU_PAGE_BYTES - 1u)) != 0u)
        return YUDI_IOGPU_ERR_INPUT;
    if ((mapping->address & (YUDI_IOGPU_PAGE_BYTES - 1u)) != 0u)
        return YUDI_IOGPU_ERR_INPUT;
    if (mapping->address > UINT64_MAX - mapping->length)
        return YUDI_IOGPU_ERR_INPUT;
    return YUDI_IOGPU_OK;
}

int yudi_iogpu_queue_check(const YudiIogpuQueueAbi *queue)
{
    if (!queue) return YUDI_IOGPU_ERR_INPUT;
    if (queue->reserved != 0u || queue->queue_id == 0u)
        return YUDI_IOGPU_ERR_INPUT;
    if (!iogpu_power_of_two(queue->ring_bytes) ||
        queue->ring_bytes < 2u * YUDI_IOGPU_PAGE_BYTES ||
        queue->ring_bytes > YUDI_IOGPU_MAX_COMMAND_BYTES)
        return YUDI_IOGPU_ERR_INPUT;
    if (!iogpu_power_of_two(queue->block_bytes) ||
        queue->block_bytes < 4u || queue->block_bytes > YUDI_IOGPU_PAGE_BYTES ||
        queue->block_bytes > queue->ring_bytes)
        return YUDI_IOGPU_ERR_INPUT;
    if ((queue->fence_offset & 3u) != 0u ||
        queue->fence_offset > queue->ring_bytes - 4u)
        return YUDI_IOGPU_ERR_INPUT;
    if (queue->entry_bytes != 4u && queue->entry_bytes != 8u &&
        queue->entry_bytes != 16u)
        return YUDI_IOGPU_ERR_INPUT;
    return YUDI_IOGPU_OK;
}

int yudi_iogpu_device_open(YudiIogpuDevice *device,
                           const YudiIogpuBackend *backend,
                           const YudiIogpuProviderAbi *provider_abi,
                           const YudiIogpuUserClientAbi *user_client_abi,
                           const YudiGpuStage9Gate *gate,
                           uint32_t *out_generation)
{
    int status;
    if (!device || !provider_abi || !user_client_abi || !gate ||
        !out_generation)
        return YUDI_IOGPU_ERR_INPUT;
    *out_generation = 0u;
    if (!yudi_stage9_gate_domain(gate, YUDI_STAGE9_DOMAIN_METAL))
        return YUDI_IOGPU_ERR_AUTH;
    status = iogpu_backend_check(backend);
    if (status != YUDI_IOGPU_OK) return status;
    status = yudi_iogpu_provider_abi_check(provider_abi);
    if (status != YUDI_IOGPU_OK) return status;
    status = yudi_iogpu_user_client_abi_check(user_client_abi);
    if (status != YUDI_IOGPU_OK) return status;
    /* A stamped device cannot be reopened; zero-initialize a new object. */
    if (device->magic == YUDI_IOGPU_DEVICE_MAGIC)
        return YUDI_IOGPU_ERR_STATE;
    if (backend->provider_available(backend->cookie) != 1)
        return YUDI_IOGPU_ERR_UNAVAILABLE;
    if (backend->provider_open(backend->cookie) != 0)
        return YUDI_IOGPU_ERR_OPEN;

    iogpu_zero(device, (unsigned)sizeof(*device));
    device->magic = YUDI_IOGPU_DEVICE_MAGIC;
    device->version = YUDI_IOGPU_ABI_VERSION;
    device->state = YUDI_IOGPU_DEVICE_OPEN;
    device->generation = 1u;
    device->backend = backend;
    device->gate = gate;
    device->provider_abi = *provider_abi;
    device->user_abi = *user_client_abi;
    device->submit_state = YUDI_IOGPU_SUBMIT_IDLE;
    *out_generation = device->generation;
    return YUDI_IOGPU_OK;
}

int yudi_iogpu_user_client_open(YudiIogpuDevice *device, uint32_t open_type,
                                uint32_t subtype, uint32_t *out_handle)
{
    YudiIogpuClient *client = 0;
    uint32_t index, ref = 0u;
    int status;
    if (!device || !out_handle || subtype > 0xffffu)
        return YUDI_IOGPU_ERR_INPUT;
    *out_handle = 0u;
    if (!iogpu_device_valid(device) ||
        device->state != YUDI_IOGPU_DEVICE_OPEN || device->retained)
        return YUDI_IOGPU_ERR_STATE;
    if (!device->gate ||
        !yudi_stage9_gate_domain(device->gate, YUDI_STAGE9_DOMAIN_METAL))
        return YUDI_IOGPU_ERR_AUTH;
    if ((open_type & 0xffffu) != YUDI_IOGPU_OPEN_TYPE_CLIENT)
        return YUDI_IOGPU_ERR_INPUT;
    if ((open_type >> 16) != subtype) return YUDI_IOGPU_ERR_INPUT;
    for (index = 0; index < YUDI_IOGPU_MAX_CLIENTS; ++index) {
        if (!device->clients[index].open) {
            client = &device->clients[index];
            break;
        }
    }
    if (!client) return YUDI_IOGPU_ERR_BUSY;
    if (device->backend->user_client_open(device->backend->cookie, open_type,
                                          subtype, &ref) != 0)
        return YUDI_IOGPU_ERR_OPEN;
    if (ref == 0u) return YUDI_IOGPU_ERR_ABI;
    status = device->backend->user_client_start(device->backend->cookie, ref);
    if (status != 0) {
        if (device->backend->user_client_close(device->backend->cookie, ref) !=
            0) {
            device->retained = 1u;
            return YUDI_IOGPU_ERR_RETAINED;
        }
        return YUDI_IOGPU_ERR_START;
    }
    iogpu_zero(client, (unsigned)sizeof(*client));
    client->handle = index + 1u;
    client->subtype = subtype;
    client->open = 1u;
    client->ref = ref;
    ++device->client_count;
    *out_handle = client->handle;
    return YUDI_IOGPU_OK;
}

int yudi_iogpu_queue_register(YudiIogpuDevice *device, uint32_t handle,
                              const YudiIogpuQueueAbi *queue)
{
    YudiIogpuClient *client;
    int status;
    if (!device || !queue) return YUDI_IOGPU_ERR_INPUT;
    if (!iogpu_device_valid(device) ||
        device->state != YUDI_IOGPU_DEVICE_OPEN || device->retained)
        return YUDI_IOGPU_ERR_STATE;
    if (!device->gate ||
        !yudi_stage9_gate_domain(device->gate, YUDI_STAGE9_DOMAIN_METAL))
        return YUDI_IOGPU_ERR_AUTH;
    client = iogpu_client_find(device, handle);
    if (!client) return YUDI_IOGPU_ERR_STATE;
    status = yudi_iogpu_queue_check(queue);
    if (status != YUDI_IOGPU_OK) return status;
    if (client->queue_valid) return YUDI_IOGPU_ERR_BUSY;
    for (uint32_t i = 0; i < YUDI_IOGPU_MAX_CLIENTS; ++i) {
        if (device->clients[i].open && device->clients[i].queue_valid &&
            device->clients[i].queue.queue_id == queue->queue_id)
            return YUDI_IOGPU_ERR_STATE;
    }
    client->queue = *queue;
    client->queue_valid = 1u;
    return YUDI_IOGPU_OK;
}

int yudi_iogpu_submit(YudiIogpuDevice *device, uint32_t handle,
                      const YudiIogpuSubmission *submission,
                      uint64_t *out_fence)
{
    YudiIogpuClient *client;
    uint64_t fence = 0u;
    if (!device || !submission || !out_fence) return YUDI_IOGPU_ERR_INPUT;
    *out_fence = 0u;
    if (!iogpu_device_valid(device) ||
        device->state != YUDI_IOGPU_DEVICE_OPEN || device->retained)
        return YUDI_IOGPU_ERR_STATE;
    if (!device->gate ||
        !yudi_stage9_gate_domain(device->gate, YUDI_STAGE9_DOMAIN_METAL))
        return YUDI_IOGPU_ERR_AUTH;
    client = iogpu_client_find(device, handle);
    if (!client) return YUDI_IOGPU_ERR_STATE;
    if (!client->queue_valid) return YUDI_IOGPU_ERR_STATE;
    if (submission->reserved != 0u || submission->flags != 0u)
        return YUDI_IOGPU_ERR_INPUT;
    if (submission->submission_id == 0u || submission->fence_target == 0u)
        return YUDI_IOGPU_ERR_INPUT;
    if (submission->queue_id != client->queue.queue_id)
        return YUDI_IOGPU_ERR_INPUT;
    if (submission->command_bytes == 0u ||
        submission->command_bytes > YUDI_IOGPU_MAX_COMMAND_BYTES)
        return YUDI_IOGPU_ERR_INPUT;
    if (device->submit_state == YUDI_IOGPU_SUBMIT_PENDING)
        return YUDI_IOGPU_ERR_BUSY;
    if (device->submit_state == YUDI_IOGPU_SUBMIT_FAILED ||
        device->submit_state == YUDI_IOGPU_SUBMIT_UNTRACKED)
        return YUDI_IOGPU_ERR_STATE;
    if (device->backend->submit(device->backend->cookie, client->ref,
                                submission, &fence) != 0)
        return YUDI_IOGPU_ERR_IO;
    if (fence == 0u || fence != submission->fence_target) {
        /* The backend accepted the command but the fence is unknown. The queue
         * may already have advanced, so record a terminal untracked state
         * instead of pretending the submission was refused. */
        device->submit_state = YUDI_IOGPU_SUBMIT_UNTRACKED;
        device->submit_client = handle;
        device->submit_id = submission->submission_id;
        device->submit_target = submission->fence_target;
        device->submit_fence = fence;
        return YUDI_IOGPU_ERR_ABI;
    }
    device->submit_state = YUDI_IOGPU_SUBMIT_PENDING;
    device->submit_client = handle;
    device->submit_id = submission->submission_id;
    device->submit_target = submission->fence_target;
    device->submit_fence = fence;
    *out_fence = fence;
    return YUDI_IOGPU_OK;
}

int yudi_iogpu_submit_complete(YudiIogpuDevice *device,
                               uint64_t observed_fence)
{
    if (!device) return YUDI_IOGPU_ERR_INPUT;
    if (!iogpu_device_valid(device)) return YUDI_IOGPU_ERR_STATE;
    if (!device->gate ||
        !yudi_stage9_gate_domain(device->gate, YUDI_STAGE9_DOMAIN_METAL))
        return YUDI_IOGPU_ERR_AUTH;
    if (device->submit_state != YUDI_IOGPU_SUBMIT_PENDING)
        return YUDI_IOGPU_ERR_STATE;
    if (observed_fence == 0u || observed_fence != device->submit_fence)
        return YUDI_IOGPU_ERR_FENCE;
    device->submit_state = YUDI_IOGPU_SUBMIT_COMPLETED;
    device->last_completed_fence = observed_fence;
    ++device->completed_count;
    return YUDI_IOGPU_OK;
}

int yudi_iogpu_submit_abort(YudiIogpuDevice *device)
{
    if (!device) return YUDI_IOGPU_ERR_INPUT;
    if (!iogpu_device_valid(device)) return YUDI_IOGPU_ERR_STATE;
    if (device->submit_state != YUDI_IOGPU_SUBMIT_PENDING)
        return YUDI_IOGPU_ERR_STATE;
    device->submit_state = YUDI_IOGPU_SUBMIT_FAILED;
    return YUDI_IOGPU_OK;
}

int yudi_iogpu_submit_reset(YudiIogpuDevice *device)
{
    if (!device) return YUDI_IOGPU_ERR_INPUT;
    if (!iogpu_device_valid(device)) return YUDI_IOGPU_ERR_STATE;
    if (!device->gate ||
        !yudi_stage9_gate_domain(device->gate, YUDI_STAGE9_DOMAIN_METAL))
        return YUDI_IOGPU_ERR_AUTH;
    if (device->submit_state != YUDI_IOGPU_SUBMIT_FAILED)
        return YUDI_IOGPU_ERR_STATE;
    device->submit_state = YUDI_IOGPU_SUBMIT_IDLE;
    device->submit_client = 0u;
    device->submit_id = 0u;
    device->submit_target = 0u;
    device->submit_fence = 0u;
    return YUDI_IOGPU_OK;
}

int yudi_iogpu_user_client_close(YudiIogpuDevice *device, uint32_t handle)
{
    YudiIogpuClient *client;
    if (!device || handle == 0u) return YUDI_IOGPU_ERR_INPUT;
    if (!iogpu_device_valid(device)) return YUDI_IOGPU_ERR_STATE;
    if (!device->gate ||
        !yudi_stage9_gate_domain(device->gate, YUDI_STAGE9_DOMAIN_METAL))
        return YUDI_IOGPU_ERR_AUTH;
    client = iogpu_client_find(device, handle);
    if (!client) return YUDI_IOGPU_ERR_STATE;
    if (client->retained) return YUDI_IOGPU_ERR_RETAINED;
    if (device->submit_state == YUDI_IOGPU_SUBMIT_PENDING &&
        device->submit_client == handle)
        return YUDI_IOGPU_ERR_BUSY;
    if (device->submit_state == YUDI_IOGPU_SUBMIT_UNTRACKED &&
        device->submit_client == handle)
        return YUDI_IOGPU_ERR_BUSY;
    if (device->backend->user_client_close(device->backend->cookie,
                                           client->ref) != 0) {
        client->retained = 1u;
        device->retained = 1u;
        return YUDI_IOGPU_ERR_IO;
    }
    iogpu_zero(client, (unsigned)sizeof(*client));
    if (device->client_count) --device->client_count;
    return YUDI_IOGPU_OK;
}

int yudi_iogpu_device_close(YudiIogpuDevice *device)
{
    if (!device) return YUDI_IOGPU_ERR_INPUT;
    if (!iogpu_device_valid(device)) return YUDI_IOGPU_ERR_STATE;
    if (device->retained) return YUDI_IOGPU_ERR_RETAINED;
    if (device->state != YUDI_IOGPU_DEVICE_OPEN)
        return YUDI_IOGPU_ERR_STATE;
    if (device->client_count != 0u) return YUDI_IOGPU_ERR_STATE;
    if (device->submit_state == YUDI_IOGPU_SUBMIT_PENDING ||
        device->submit_state == YUDI_IOGPU_SUBMIT_UNTRACKED)
        return YUDI_IOGPU_ERR_BUSY;
    device->state = YUDI_IOGPU_DEVICE_CLOSING;
    if (device->backend->provider_close(device->backend->cookie) != 0) {
        device->state = YUDI_IOGPU_DEVICE_FAILED;
        device->retained = 1u;
        return YUDI_IOGPU_ERR_RETAINED;
    }
    device->state = YUDI_IOGPU_DEVICE_CLOSED;
    device->backend = 0;
    device->gate = 0;
    return YUDI_IOGPU_OK;
}

unsigned yudi_iogpu_device_ready(const YudiIogpuDevice *device)
{
    if (!iogpu_device_valid(device)) return 0u;
    return device->state == YUDI_IOGPU_DEVICE_OPEN && !device->retained;
}

uint32_t yudi_iogpu_submit_state(const YudiIogpuDevice *device)
{
    if (!iogpu_device_valid(device)) return UINT32_MAX;
    return device->submit_state;
}
