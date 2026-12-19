/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stage 9 IOGPU lifecycle, ABI, mapping/queue and submission error injection. */
#include "yudi_iogpu_abi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

typedef struct {
    int available;
    int provider_open_result;
    int provider_close_result;
    int uc_open_result;
    int start_result;
    int uc_close_result;
    int submit_result;
    int zero_ref;
    uint64_t fence_out;
    unsigned provider_available_calls;
    unsigned provider_open_calls;
    unsigned provider_close_calls;
    unsigned uc_open_calls;
    unsigned start_calls;
    unsigned uc_close_calls;
    unsigned submit_calls;
    uint32_t last_open_type;
    uint32_t last_subtype;
    uint32_t last_ref;
    uint32_t next_ref;
    YudiIogpuSubmission last_submission;
} Fake;

static void fake_reset(Fake *fake)
{
    memset(fake, 0, sizeof(*fake));
    fake->available = 1;
    fake->next_ref = 100u;
    fake->fence_out = 7u;
}

static int fake_available(void *cookie)
{
    Fake *fake = cookie;
    ++fake->provider_available_calls;
    return fake->available;
}

static int fake_provider_open(void *cookie)
{
    Fake *fake = cookie;
    ++fake->provider_open_calls;
    return fake->provider_open_result;
}

static int fake_provider_close(void *cookie)
{
    Fake *fake = cookie;
    ++fake->provider_close_calls;
    return fake->provider_close_result;
}

static int fake_uc_open(void *cookie, uint32_t open_type, uint32_t subtype,
                        uint32_t *out_ref)
{
    Fake *fake = cookie;
    ++fake->uc_open_calls;
    fake->last_open_type = open_type;
    fake->last_subtype = subtype;
    if (fake->uc_open_result) return fake->uc_open_result;
    *out_ref = fake->zero_ref ? 0u : ++fake->next_ref;
    fake->last_ref = *out_ref;
    return 0;
}

static int fake_start(void *cookie, uint32_t ref)
{
    Fake *fake = cookie;
    ++fake->start_calls;
    fake->last_ref = ref;
    return fake->start_result;
}

static int fake_uc_close(void *cookie, uint32_t ref)
{
    Fake *fake = cookie;
    ++fake->uc_close_calls;
    fake->last_ref = ref;
    return fake->uc_close_result;
}

static int fake_submit(void *cookie, uint32_t ref,
                       const YudiIogpuSubmission *submission,
                       uint64_t *out_fence)
{
    Fake *fake = cookie;
    ++fake->submit_calls;
    fake->last_ref = ref;
    fake->last_submission = *submission;
    *out_fence = fake->fence_out;
    return fake->submit_result;
}

static YudiIogpuBackend fake_backend(Fake *fake)
{
    YudiIogpuBackend backend;
    memset(&backend, 0, sizeof(backend));
    backend.magic = YUDI_IOGPU_BACKEND_MAGIC;
    backend.version = YUDI_IOGPU_BACKEND_VERSION;
    backend.struct_size = (uint32_t)sizeof(backend);
    backend.cookie = fake;
    backend.provider_available = fake_available;
    backend.provider_open = fake_provider_open;
    backend.provider_close = fake_provider_close;
    backend.user_client_open = fake_uc_open;
    backend.user_client_start = fake_start;
    backend.user_client_close = fake_uc_close;
    backend.submit = fake_submit;
    return backend;
}

static YudiGpuStage9Gate armed_gate(uint32_t domains)
{
    YudiGpuStage9Gate gate;
    YudiGpuStage9Auth auth;
    memset(&gate, 0, sizeof(gate));
    yudi_stage9_gate_init(&gate);
    memset(&auth, 0, sizeof(auth));
    auth.magic = YUDI_STAGE9_AUTH_MAGIC;
    auth.version = YUDI_STAGE9_AUTH_VERSION;
    auth.struct_size = YUDI_STAGE9_AUTH_SIZE;
    auth.write_enable = 1u;
    auth.domains = domains;
    auth.token = YUDI_STAGE9_AUTH_TOKEN;
    CHECK(yudi_stage9_gate_authorize(&gate, &auth) == YUDI_STAGE9_OK);
    return gate;
}

static YudiIogpuQueueAbi valid_queue(uint64_t id)
{
    YudiIogpuQueueAbi queue;
    memset(&queue, 0, sizeof(queue));
    queue.queue_id = id;
    queue.ring_bytes = 16384u;
    queue.block_bytes = 64u;
    queue.fence_offset = 64u;
    queue.entry_bytes = 16u;
    return queue;
}

static YudiIogpuSubmission valid_submission(uint64_t id, uint64_t queue_id,
                                            uint64_t fence)
{
    YudiIogpuSubmission submission;
    memset(&submission, 0, sizeof(submission));
    submission.submission_id = id;
    submission.queue_id = queue_id;
    submission.command_bytes = 256u;
    submission.fence_target = fence;
    return submission;
}

static int open_device(YudiIogpuDevice *device, Fake *fake,
                       YudiIogpuBackend *backend, YudiGpuStage9Gate *gate)
{
    YudiIogpuProviderAbi provider_abi;
    YudiIogpuUserClientAbi user_abi;
    uint32_t generation = 0u;
    yudi_iogpu_expected_abi(&provider_abi, &user_abi);
    *backend = fake_backend(fake);
    return yudi_iogpu_device_open(device, backend, &provider_abi, &user_abi,
                                  gate, &generation);
}

static uint32_t open_client(YudiIogpuDevice *device, uint32_t subtype)
{
    uint32_t handle = 0u;
    CHECK(yudi_iogpu_user_client_open(device, (subtype << 16) | 1u, subtype,
                                      &handle) == YUDI_IOGPU_OK);
    CHECK(handle != 0u);
    return handle;
}

static void test_abi_and_descriptors(void)
{
    YudiIogpuProviderAbi provider;
    YudiIogpuUserClientAbi user;
    YudiIogpuMapping mapping;
    YudiIogpuQueueAbi queue;

    yudi_iogpu_expected_abi(&provider, &user);
    CHECK(provider.instance_bytes == 736u);
    CHECK(provider.vtable_entries == 215u);
    CHECK(provider.parent_instance_bytes == 136u);
    CHECK(provider.parent_vtable_entries == 168u);
    CHECK(user.instance_bytes == 304u);
    CHECK(user.vtable_entries == 189u);
    CHECK(user.parent_instance_bytes == 216u);
    CHECK(yudi_iogpu_provider_abi_check(&provider) == YUDI_IOGPU_OK);
    CHECK(yudi_iogpu_user_client_abi_check(&user) == YUDI_IOGPU_OK);

    provider.instance_bytes = 735u;
    CHECK(yudi_iogpu_provider_abi_check(&provider) == YUDI_IOGPU_ERR_ABI);
    yudi_iogpu_expected_abi(&provider, &user);
    provider.vtable_entries = 214u;
    CHECK(yudi_iogpu_provider_abi_check(&provider) == YUDI_IOGPU_ERR_ABI);
    yudi_iogpu_expected_abi(&provider, &user);
    provider.parent_instance_bytes = 0u;
    CHECK(yudi_iogpu_provider_abi_check(&provider) == YUDI_IOGPU_ERR_ABI);
    yudi_iogpu_expected_abi(&provider, &user);
    provider.parent_vtable_entries = 0u;
    CHECK(yudi_iogpu_provider_abi_check(&provider) == YUDI_IOGPU_ERR_ABI);
    CHECK(yudi_iogpu_provider_abi_check(NULL) == YUDI_IOGPU_ERR_INPUT);

    yudi_iogpu_expected_abi(&provider, &user);
    user.instance_bytes = 0u;
    CHECK(yudi_iogpu_user_client_abi_check(&user) == YUDI_IOGPU_ERR_ABI);
    yudi_iogpu_expected_abi(&provider, &user);
    user.vtable_entries = 188u;
    CHECK(yudi_iogpu_user_client_abi_check(&user) == YUDI_IOGPU_ERR_ABI);
    yudi_iogpu_expected_abi(&provider, &user);
    user.parent_instance_bytes = 0u;
    CHECK(yudi_iogpu_user_client_abi_check(&user) == YUDI_IOGPU_ERR_ABI);
    yudi_iogpu_expected_abi(&provider, &user);
    user.slot_start = 85u;
    CHECK(yudi_iogpu_user_client_abi_check(&user) == YUDI_IOGPU_ERR_ABI);
    yudi_iogpu_expected_abi(&provider, &user);
    user.slot_stop = 88u;
    CHECK(yudi_iogpu_user_client_abi_check(&user) == YUDI_IOGPU_ERR_ABI);
    yudi_iogpu_expected_abi(&provider, &user);
    user.slot_free = 15u;
    CHECK(yudi_iogpu_user_client_abi_check(&user) == YUDI_IOGPU_ERR_ABI);
    yudi_iogpu_expected_abi(&provider, &user);
    user.slot_new_user_client = 140u;
    CHECK(yudi_iogpu_user_client_abi_check(&user) == YUDI_IOGPU_ERR_ABI);
    yudi_iogpu_expected_abi(&provider, &user);
    user.slot_shared_descriptor = 171u;
    CHECK(yudi_iogpu_user_client_abi_check(&user) == YUDI_IOGPU_ERR_ABI);
    yudi_iogpu_expected_abi(&provider, &user);
    user.offset_device = 0u;
    CHECK(yudi_iogpu_user_client_abi_check(&user) == YUDI_IOGPU_ERR_ABI);
    CHECK(yudi_iogpu_user_client_abi_check(NULL) == YUDI_IOGPU_ERR_INPUT);

    mapping.address = 0x100000u;
    mapping.length = 0x2000u;
    mapping.alignment = 0x1000u;
    mapping.cache_mode = YUDI_IOGPU_CACHE_DEFAULT;
    mapping.read_only = 1u;
    mapping.reserved = 0u;
    CHECK(yudi_iogpu_mapping_check(&mapping) == YUDI_IOGPU_OK);
    mapping.address = 0x100001u;
    CHECK(yudi_iogpu_mapping_check(&mapping) == YUDI_IOGPU_ERR_INPUT);
    mapping.address = 0x100000u;
    mapping.length = 0u;
    CHECK(yudi_iogpu_mapping_check(&mapping) == YUDI_IOGPU_ERR_INPUT);
    mapping.length = 0x1001u;
    CHECK(yudi_iogpu_mapping_check(&mapping) == YUDI_IOGPU_ERR_INPUT);
    mapping.length = 0x2000u;
    mapping.alignment = 2048u;
    CHECK(yudi_iogpu_mapping_check(&mapping) == YUDI_IOGPU_ERR_INPUT);
    mapping.alignment = 8192u;
    CHECK(yudi_iogpu_mapping_check(&mapping) == YUDI_IOGPU_OK);
    mapping.alignment = 0x1000u;
    mapping.cache_mode = 2u;
    CHECK(yudi_iogpu_mapping_check(&mapping) == YUDI_IOGPU_ERR_INPUT);
    mapping.cache_mode = YUDI_IOGPU_CACHE_NONCOHERENT;
    mapping.read_only = 2u;
    CHECK(yudi_iogpu_mapping_check(&mapping) == YUDI_IOGPU_ERR_INPUT);
    mapping.read_only = 0u;
    mapping.reserved = 1u;
    CHECK(yudi_iogpu_mapping_check(&mapping) == YUDI_IOGPU_ERR_INPUT);
    mapping.reserved = 0u;
    mapping.address = UINT64_MAX - 0xfffu;
    CHECK(yudi_iogpu_mapping_check(&mapping) == YUDI_IOGPU_ERR_INPUT);
    CHECK(yudi_iogpu_mapping_check(NULL) == YUDI_IOGPU_ERR_INPUT);

    queue = valid_queue(5u);
    CHECK(yudi_iogpu_queue_check(&queue) == YUDI_IOGPU_OK);
    queue.queue_id = 0u;
    CHECK(yudi_iogpu_queue_check(&queue) == YUDI_IOGPU_ERR_INPUT);
    queue = valid_queue(5u);
    queue.ring_bytes = 4096u;
    CHECK(yudi_iogpu_queue_check(&queue) == YUDI_IOGPU_ERR_INPUT);
    queue = valid_queue(5u);
    queue.ring_bytes = 12288u;
    CHECK(yudi_iogpu_queue_check(&queue) == YUDI_IOGPU_ERR_INPUT);
    queue = valid_queue(5u);
    queue.ring_bytes = 2u * 1024u * 1024u;
    CHECK(yudi_iogpu_queue_check(&queue) == YUDI_IOGPU_ERR_INPUT);
    queue = valid_queue(5u);
    queue.block_bytes = 3u;
    CHECK(yudi_iogpu_queue_check(&queue) == YUDI_IOGPU_ERR_INPUT);
    queue = valid_queue(5u);
    queue.block_bytes = 8192u;
    CHECK(yudi_iogpu_queue_check(&queue) == YUDI_IOGPU_ERR_INPUT);
    queue = valid_queue(5u);
    queue.block_bytes = 32768u;
    CHECK(yudi_iogpu_queue_check(&queue) == YUDI_IOGPU_ERR_INPUT);
    queue = valid_queue(5u);
    queue.fence_offset = 62u;
    CHECK(yudi_iogpu_queue_check(&queue) == YUDI_IOGPU_ERR_INPUT);
    queue = valid_queue(5u);
    queue.fence_offset = queue.ring_bytes - 2u;
    CHECK(yudi_iogpu_queue_check(&queue) == YUDI_IOGPU_ERR_INPUT);
    queue = valid_queue(5u);
    queue.entry_bytes = 2u;
    CHECK(yudi_iogpu_queue_check(&queue) == YUDI_IOGPU_ERR_INPUT);
    queue = valid_queue(5u);
    queue.reserved = 1u;
    CHECK(yudi_iogpu_queue_check(&queue) == YUDI_IOGPU_ERR_INPUT);
    CHECK(yudi_iogpu_queue_check(NULL) == YUDI_IOGPU_ERR_INPUT);
}

static void test_open_refusals(void)
{
    YudiIogpuDevice device;
    YudiIogpuProviderAbi provider_abi;
    YudiIogpuUserClientAbi user_abi;
    YudiGpuStage9Gate gate;
    YudiIogpuBackend backend;
    Fake fake;
    uint32_t generation = 99u;

    memset(&device, 0, sizeof(device));
    fake_reset(&fake);
    backend = fake_backend(&fake);
    yudi_iogpu_expected_abi(&provider_abi, &user_abi);
    memset(&gate, 0, sizeof(gate));
    yudi_stage9_gate_init(&gate);
    CHECK(yudi_iogpu_device_open(&device, &backend, &provider_abi, &user_abi,
                                 &gate, &generation) ==
          YUDI_IOGPU_ERR_AUTH);
    CHECK(generation == 0u);
    CHECK(fake.provider_available_calls == 0u);
    CHECK(yudi_iogpu_device_open(&device, &backend, &provider_abi, &user_abi,
                                 NULL, &generation) == YUDI_IOGPU_ERR_INPUT);

    gate = armed_gate(YUDI_STAGE9_DOMAIN_TURNIP);
    CHECK(yudi_iogpu_device_open(&device, &backend, &provider_abi, &user_abi,
                                 &gate, &generation) ==
          YUDI_IOGPU_ERR_AUTH);
    CHECK(fake.provider_available_calls == 0u);

    gate = armed_gate(YUDI_STAGE9_DOMAIN_METAL);
    CHECK(yudi_iogpu_device_open(&device, NULL, &provider_abi, &user_abi,
                                 &gate, &generation) == YUDI_IOGPU_ERR_ABI);
    backend.submit = NULL;
    CHECK(yudi_iogpu_device_open(&device, &backend, &provider_abi, &user_abi,
                                 &gate, &generation) == YUDI_IOGPU_ERR_ABI);
    backend = fake_backend(&fake);
    provider_abi.instance_bytes = 0u;
    CHECK(yudi_iogpu_device_open(&device, &backend, &provider_abi, &user_abi,
                                 &gate, &generation) == YUDI_IOGPU_ERR_ABI);
    yudi_iogpu_expected_abi(&provider_abi, &user_abi);
    user_abi.slot_start = 0u;
    CHECK(yudi_iogpu_device_open(&device, &backend, &provider_abi, &user_abi,
                                 &gate, &generation) == YUDI_IOGPU_ERR_ABI);

    yudi_iogpu_expected_abi(&provider_abi, &user_abi);
    fake.available = 0;
    CHECK(yudi_iogpu_device_open(&device, &backend, &provider_abi, &user_abi,
                                 &gate, &generation) ==
          YUDI_IOGPU_ERR_UNAVAILABLE);
    CHECK(fake.provider_open_calls == 0u);
    fake.available = 1;
    fake.provider_open_result = -1;
    CHECK(yudi_iogpu_device_open(&device, &backend, &provider_abi, &user_abi,
                                 &gate, &generation) == YUDI_IOGPU_ERR_OPEN);

    fake.provider_open_result = 0;
    CHECK(open_device(&device, &fake, &backend, &gate) == YUDI_IOGPU_OK);
    CHECK(device.generation != 0u);
    CHECK(yudi_iogpu_device_ready(&device) == 1u);
    CHECK(fake.provider_available_calls == 3u);
    CHECK(fake.provider_open_calls == 2u);
    CHECK(open_device(&device, &fake, &backend, &gate) ==
          YUDI_IOGPU_ERR_STATE);
    CHECK(yudi_iogpu_user_client_open(&device, 1u, 0u, NULL) ==
          YUDI_IOGPU_ERR_INPUT);
}

static void test_client_lifecycle(void)
{
    YudiIogpuDevice device;
    YudiGpuStage9Gate gate;
    YudiIogpuBackend backend;
    Fake fake;
    uint32_t handle = 0u;

    memset(&device, 0, sizeof(device));
    fake_reset(&fake);
    gate = armed_gate(YUDI_STAGE9_DOMAIN_METAL);
    CHECK(open_device(&device, &fake, &backend, &gate) == YUDI_IOGPU_OK);

    CHECK(yudi_iogpu_user_client_open(&device, 0u, 0u, &handle) ==
          YUDI_IOGPU_ERR_INPUT);
    CHECK(handle == 0u);
    CHECK(yudi_iogpu_user_client_open(&device, 0x00020001u, 1u, &handle) ==
          YUDI_IOGPU_ERR_INPUT);
    CHECK(yudi_iogpu_user_client_open(&device, 0x00030001u, 2u, &handle) ==
          YUDI_IOGPU_ERR_INPUT);
    CHECK(fake.uc_open_calls == 0u);

    /* start failure closes the provider reference and publishes no handle. */
    fake.start_result = -1;
    CHECK(yudi_iogpu_user_client_open(&device, 0x00020001u, 2u, &handle) ==
          YUDI_IOGPU_ERR_START);
    CHECK(handle == 0u);
    CHECK(device.client_count == 0u);
    CHECK(fake.uc_open_calls == 1u);
    CHECK(fake.start_calls == 1u);
    CHECK(fake.uc_close_calls == 1u);
    fake.start_result = 0;

    /* A failed start close retains the reference rather than freeing it. */
    fake.start_result = -1;
    fake.uc_close_result = -1;
    CHECK(yudi_iogpu_user_client_open(&device, 0x00020001u, 2u, &handle) ==
          YUDI_IOGPU_ERR_RETAINED);
    CHECK(handle == 0u);
    CHECK(device.retained == 1u);
    CHECK(yudi_iogpu_device_ready(&device) == 0u);
    CHECK(yudi_iogpu_user_client_open(&device, 0x00020001u, 2u, &handle) ==
          YUDI_IOGPU_ERR_STATE);
    fake.start_result = 0;
    fake.uc_close_result = 0;

    /* Fresh device: four clients fit, the fifth is BUSY. */
    memset(&device, 0, sizeof(device));
    fake_reset(&fake);
    CHECK(open_device(&device, &fake, &backend, &gate) == YUDI_IOGPU_OK);
    handle = open_client(&device, 2u);
    CHECK(handle == 1u);
    CHECK(device.client_count == 1u);
    CHECK(fake.last_open_type == 0x00020001u);
    CHECK(fake.last_subtype == 2u);
    open_client(&device, 3u);
    open_client(&device, 4u);
    open_client(&device, 5u);
    CHECK(device.client_count == 4u);
    CHECK(yudi_iogpu_user_client_open(&device, 0x00060001u, 6u, &handle) ==
          YUDI_IOGPU_ERR_BUSY);
    CHECK(fake.uc_open_calls == 4u);

    /* Queue registration: only after a started client, one per client. */
    CHECK(yudi_iogpu_queue_register(&device, 0u, NULL) ==
          YUDI_IOGPU_ERR_INPUT);
    {
        YudiIogpuQueueAbi queue = valid_queue(1u);
        CHECK(yudi_iogpu_queue_register(&device, 1u, &queue) ==
              YUDI_IOGPU_OK);
        CHECK(yudi_iogpu_queue_register(&device, 1u, &queue) ==
              YUDI_IOGPU_ERR_BUSY);
        queue = valid_queue(1u);
        CHECK(yudi_iogpu_queue_register(&device, 2u, &queue) ==
              YUDI_IOGPU_ERR_STATE);
        queue = valid_queue(2u);
        CHECK(yudi_iogpu_queue_register(&device, 2u, &queue) ==
              YUDI_IOGPU_OK);
        queue = valid_queue(0u);
        CHECK(yudi_iogpu_queue_register(&device, 3u, &queue) ==
              YUDI_IOGPU_ERR_INPUT);
        CHECK(yudi_iogpu_queue_register(&device, 99u,
                                        &queue) == YUDI_IOGPU_ERR_STATE);
    }

    /* Closing a client releases its slot; a repeated close is refused. */
    CHECK(yudi_iogpu_user_client_close(&device, 2u) == YUDI_IOGPU_OK);
    CHECK(device.client_count == 3u);
    CHECK(yudi_iogpu_user_client_close(&device, 2u) ==
          YUDI_IOGPU_ERR_STATE);
    CHECK(yudi_iogpu_user_client_close(&device, 0u) ==
          YUDI_IOGPU_ERR_INPUT);

    /* Device close refuses while a client remains. */
    CHECK(yudi_iogpu_device_close(&device) == YUDI_IOGPU_ERR_STATE);
    CHECK(yudi_iogpu_user_client_close(&device, 1u) == YUDI_IOGPU_OK);
    CHECK(yudi_iogpu_user_client_close(&device, 3u) == YUDI_IOGPU_OK);
    CHECK(yudi_iogpu_user_client_close(&device, 4u) == YUDI_IOGPU_OK);
    CHECK(yudi_iogpu_device_close(&device) == YUDI_IOGPU_OK);
    CHECK(fake.provider_close_calls == 1u);
    CHECK(yudi_iogpu_device_ready(&device) == 0u);
    CHECK(yudi_iogpu_device_close(&device) == YUDI_IOGPU_ERR_STATE);

    /* Provider close failure retains the device. */
    memset(&device, 0, sizeof(device));
    fake_reset(&fake);
    CHECK(open_device(&device, &fake, &backend, &gate) == YUDI_IOGPU_OK);
    fake.provider_close_result = -1;
    CHECK(yudi_iogpu_device_close(&device) == YUDI_IOGPU_ERR_RETAINED);
    CHECK(device.retained == 1u);
    CHECK(yudi_iogpu_device_close(&device) == YUDI_IOGPU_ERR_RETAINED);
}

static void test_ref_zero_refusal(void)
{
    YudiIogpuDevice device;
    YudiGpuStage9Gate gate;
    YudiIogpuBackend backend;
    Fake fake;
    uint32_t handle = 99u;

    memset(&device, 0, sizeof(device));
    fake_reset(&fake);
    gate = armed_gate(YUDI_STAGE9_DOMAIN_METAL);
    CHECK(open_device(&device, &fake, &backend, &gate) == YUDI_IOGPU_OK);
    /* Success with no published reference is an ABI refusal; close(0) is never
     * attempted and no handle is published. */
    fake.zero_ref = 1;
    CHECK(yudi_iogpu_user_client_open(&device, 0x00020001u, 2u, &handle) ==
          YUDI_IOGPU_ERR_ABI);
    CHECK(handle == 0u);
    CHECK(device.client_count == 0u);
    CHECK(fake.uc_close_calls == 0u);
    CHECK(fake.start_calls == 0u);
}

static void test_close_failure_retention(void)
{
    YudiIogpuDevice device;
    YudiGpuStage9Gate gate;
    YudiIogpuBackend backend;
    YudiIogpuQueueAbi queue;
    YudiIogpuSubmission submission;
    Fake fake;
    uint32_t handle;
    uint64_t fence = 0u;

    memset(&device, 0, sizeof(device));
    fake_reset(&fake);
    gate = armed_gate(YUDI_STAGE9_DOMAIN_METAL);
    CHECK(open_device(&device, &fake, &backend, &gate) == YUDI_IOGPU_OK);
    handle = open_client(&device, 2u);
    queue = valid_queue(1u);
    CHECK(yudi_iogpu_queue_register(&device, handle, &queue) ==
          YUDI_IOGPU_OK);

    /* A provider close failure retains both the client and the device. */
    fake.uc_close_result = -1;
    CHECK(yudi_iogpu_user_client_close(&device, handle) ==
          YUDI_IOGPU_ERR_IO);
    CHECK(device.retained == 1u);
    CHECK(device.clients[0].retained == 1u);
    CHECK(device.client_count == 1u);
    CHECK(yudi_iogpu_user_client_close(&device, handle) ==
          YUDI_IOGPU_ERR_RETAINED);
    submission = valid_submission(1u, 1u, 7u);
    CHECK(yudi_iogpu_submit(&device, handle, &submission, &fence) ==
          YUDI_IOGPU_ERR_STATE);
    CHECK(fake.submit_calls == 0u);
    CHECK(yudi_iogpu_device_close(&device) == YUDI_IOGPU_ERR_RETAINED);
}

static void test_submission_lifecycle(void)
{
    YudiIogpuDevice device;
    YudiGpuStage9Gate gate;
    YudiIogpuBackend backend;
    Fake fake;
    YudiIogpuQueueAbi queue;
    YudiIogpuSubmission submission;
    uint32_t handle;
    uint64_t fence = 0u;

    memset(&device, 0, sizeof(device));
    fake_reset(&fake);
    gate = armed_gate(YUDI_STAGE9_DOMAIN_METAL);
    CHECK(open_device(&device, &fake, &backend, &gate) == YUDI_IOGPU_OK);
    handle = open_client(&device, 2u);

    submission = valid_submission(11u, 1u, 7u);
    CHECK(yudi_iogpu_submit(&device, handle, &submission, &fence) ==
          YUDI_IOGPU_ERR_STATE);
    queue = valid_queue(1u);
    CHECK(yudi_iogpu_queue_register(&device, handle, &queue) ==
          YUDI_IOGPU_OK);
    CHECK(yudi_iogpu_submit(&device, handle, &submission, &fence) ==
          YUDI_IOGPU_OK);
    CHECK(fence == 7u);
    CHECK(yudi_iogpu_submit_state(&device) == YUDI_IOGPU_SUBMIT_PENDING);
    CHECK(fake.submit_calls == 1u);

    /* One in-flight submission at a time. */
    CHECK(yudi_iogpu_submit(&device, handle, &submission, &fence) ==
          YUDI_IOGPU_ERR_BUSY);
    CHECK(yudi_iogpu_user_client_close(&device, handle) ==
          YUDI_IOGPU_ERR_BUSY);

    /* Completion needs the exact nonzero fence; abort/reset is the recovery. */
    CHECK(yudi_iogpu_submit_complete(&device, 0u) == YUDI_IOGPU_ERR_FENCE);
    CHECK(yudi_iogpu_submit_complete(&device, 8u) == YUDI_IOGPU_ERR_FENCE);
    CHECK(yudi_iogpu_submit_state(&device) == YUDI_IOGPU_SUBMIT_PENDING);
    CHECK(yudi_iogpu_submit_abort(&device) == YUDI_IOGPU_OK);
    CHECK(yudi_iogpu_submit_state(&device) == YUDI_IOGPU_SUBMIT_FAILED);
    CHECK(yudi_iogpu_submit(&device, handle, &submission, &fence) ==
          YUDI_IOGPU_ERR_STATE);
    CHECK(yudi_iogpu_submit_reset(&device) == YUDI_IOGPU_OK);
    CHECK(yudi_iogpu_submit_state(&device) == YUDI_IOGPU_SUBMIT_IDLE);

    submission = valid_submission(12u, 1u, 9u);
    fake.fence_out = 9u;
    CHECK(yudi_iogpu_submit(&device, handle, &submission, &fence) ==
          YUDI_IOGPU_OK);
    CHECK(yudi_iogpu_submit_complete(&device, 9u) == YUDI_IOGPU_OK);
    CHECK(yudi_iogpu_submit_state(&device) == YUDI_IOGPU_SUBMIT_COMPLETED);
    CHECK(device.completed_count == 1u);
    CHECK(device.last_completed_fence == 9u);
    CHECK(yudi_iogpu_submit_complete(&device, 9u) ==
          YUDI_IOGPU_ERR_STATE);

    /* A backend submit failure is a clean IO refusal; state stays COMPLETED. */
    submission = valid_submission(13u, 1u, 10u);
    fake.fence_out = 10u;
    fake.submit_result = -1;
    CHECK(yudi_iogpu_submit(&device, handle, &submission, &fence) ==
          YUDI_IOGPU_ERR_IO);
    CHECK(yudi_iogpu_submit_state(&device) == YUDI_IOGPU_SUBMIT_COMPLETED);
    CHECK(fake.submit_calls == 3u);
    fake.submit_result = 0;

    /* The backend accepted the command but returned the wrong fence. The queue
     * may already have advanced, so the device must become UNTRACKED and stay
     * closed to new submits/closes; it is not a retryable refusal. */
    submission = valid_submission(14u, 1u, 11u);
    fake.fence_out = 12u;
    CHECK(yudi_iogpu_submit(&device, handle, &submission, &fence) ==
          YUDI_IOGPU_ERR_ABI);
    CHECK(fence == 0u);
    CHECK(yudi_iogpu_submit_state(&device) == YUDI_IOGPU_SUBMIT_UNTRACKED);
    CHECK(device.submit_client == handle);
    CHECK(device.submit_id == 14u);
    CHECK(device.submit_target == 11u);
    CHECK(device.submit_fence == 12u);
    CHECK(fake.submit_calls == 4u);
    submission = valid_submission(15u, 1u, 13u);
    CHECK(yudi_iogpu_submit(&device, handle, &submission, &fence) ==
          YUDI_IOGPU_ERR_STATE);
    CHECK(fake.submit_calls == 4u);
    CHECK(yudi_iogpu_submit_complete(&device, 12u) ==
          YUDI_IOGPU_ERR_STATE);
    CHECK(yudi_iogpu_submit_abort(&device) == YUDI_IOGPU_ERR_STATE);
    CHECK(yudi_iogpu_submit_reset(&device) == YUDI_IOGPU_ERR_STATE);
    CHECK(yudi_iogpu_user_client_close(&device, handle) ==
          YUDI_IOGPU_ERR_BUSY);

    /* Malformed submissions never reach the backend. */
    submission = valid_submission(0u, 1u, 10u);
    CHECK(yudi_iogpu_submit(&device, handle, &submission, &fence) ==
          YUDI_IOGPU_ERR_INPUT);
    submission = valid_submission(16u, 2u, 10u);
    CHECK(yudi_iogpu_submit(&device, handle, &submission, &fence) ==
          YUDI_IOGPU_ERR_INPUT);
    submission = valid_submission(16u, 1u, 0u);
    CHECK(yudi_iogpu_submit(&device, handle, &submission, &fence) ==
          YUDI_IOGPU_ERR_INPUT);
    submission = valid_submission(16u, 1u, 10u);
    submission.command_bytes = 0u;
    CHECK(yudi_iogpu_submit(&device, handle, &submission, &fence) ==
          YUDI_IOGPU_ERR_INPUT);
    submission.command_bytes = YUDI_IOGPU_MAX_COMMAND_BYTES + 1u;
    CHECK(yudi_iogpu_submit(&device, handle, &submission, &fence) ==
          YUDI_IOGPU_ERR_INPUT);
    submission.command_bytes = 256u;
    submission.flags = 1u;
    CHECK(yudi_iogpu_submit(&device, handle, &submission, &fence) ==
          YUDI_IOGPU_ERR_INPUT);
    submission.flags = 0u;
    submission.reserved = 1u;
    CHECK(yudi_iogpu_submit(&device, handle, &submission, &fence) ==
          YUDI_IOGPU_ERR_INPUT);
    CHECK(fake.submit_calls == 4u);

    /* Revocation after open blocks new submissions before the backend. */
    CHECK(yudi_stage9_gate_revoke(&gate) == YUDI_STAGE9_OK);
    submission = valid_submission(17u, 1u, 10u);
    CHECK(yudi_iogpu_submit(&device, handle, &submission, &fence) ==
          YUDI_IOGPU_ERR_AUTH);
    CHECK(fake.submit_calls == 4u);
    CHECK(yudi_iogpu_submit_complete(&device, 9u) ==
          YUDI_IOGPU_ERR_AUTH);
    CHECK(yudi_iogpu_user_client_close(&device, handle) ==
          YUDI_IOGPU_ERR_AUTH);

    /* Cleanup stays blocked because the untracked client cannot be closed. */
    CHECK(yudi_iogpu_device_close(&device) == YUDI_IOGPU_ERR_STATE);
}

int main(void)
{
    test_abi_and_descriptors();
    test_open_refusals();
    test_client_lifecycle();
    test_ref_zero_refusal();
    test_close_failure_retention();
    test_submission_lifecycle();
    printf("PASS: stage9 IOGPU provider/userclient/queue/submission contract\n");
    return 0;
}
