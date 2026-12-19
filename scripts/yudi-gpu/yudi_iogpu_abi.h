/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stage 9 offline IOGPU provider / user-client / queue / submission contract.
 *
 * The numbers below are the 21H461 E1 baseline recorded in
 * metal/reports/21h461-iogpu-abi.md (provider 736 B / 215 entries, user client
 * 304 B / 189 entries, parent 216 B, slots 14/86/87/141/170). They are inputs
 * the caller must reproduce from the target build; this module never derives
 * them, never allocates an IOKit object and never calls XNU. A mismatch is an
 * ABI refusal, not a fallback. No provider, no authorization or a missing
 * callback keeps every entry closed.
 *
 * "open" here only means the offline lifecycle accepted a caller-supplied
 * backend. It is not a published IOGPU service, not a Metal device and not a
 * hardware execution result.
 */
#ifndef YUDI_IOGPU_ABI_H
#define YUDI_IOGPU_ABI_H

#include <stdint.h>

#include "yudi_stage9_authority.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_IOGPU_ABI_VERSION 1u
#define YUDI_IOGPU_DEVICE_MAGIC UINT32_C(0x59394744) /* "Y9GD" */
#define YUDI_IOGPU_BACKEND_MAGIC UINT32_C(0x59394742) /* "Y9GB" */
#define YUDI_IOGPU_BACKEND_VERSION 1u

#define YUDI_IOGPU_PROVIDER_INSTANCE_BYTES 736u
#define YUDI_IOGPU_PROVIDER_VTABLE_ENTRIES 215u
#define YUDI_IOGPU_PROVIDER_PARENT_BYTES 136u
#define YUDI_IOGPU_PROVIDER_PARENT_ENTRIES 168u

#define YUDI_IOGPU_USERCLIENT_INSTANCE_BYTES 304u
#define YUDI_IOGPU_USERCLIENT_VTABLE_ENTRIES 189u
#define YUDI_IOGPU_USERCLIENT_PARENT_BYTES 216u

#define YUDI_IOGPU_SLOT_FREE 14u
#define YUDI_IOGPU_SLOT_START 86u
#define YUDI_IOGPU_SLOT_STOP 87u
#define YUDI_IOGPU_SLOT_NEW_USER_CLIENT 141u
#define YUDI_IOGPU_SLOT_SHARED_DESCRIPTOR 170u

#define YUDI_IOGPU_OFFSET_DEVICE 288u
#define YUDI_IOGPU_OFFSET_SUBTYPE 296u
#define YUDI_IOGPU_OFFSET_MAPPING 272u
#define YUDI_IOGPU_OFFSET_SHARED_DESCRIPTOR 264u

/* Low 16 bits of the open type; the high 16 bits carry the subtype. */
#define YUDI_IOGPU_OPEN_TYPE_CLIENT 1u
#define YUDI_IOGPU_MAX_CLIENTS 4u
#define YUDI_IOGPU_MAX_COMMAND_BYTES (1024u * 1024u)
#define YUDI_IOGPU_PAGE_BYTES 4096u

enum {
    YUDI_IOGPU_OK = 0,
    YUDI_IOGPU_ERR_INPUT = -510,
    YUDI_IOGPU_ERR_AUTH = -511,
    YUDI_IOGPU_ERR_STATE = -512,
    YUDI_IOGPU_ERR_ABI = -513,
    YUDI_IOGPU_ERR_UNAVAILABLE = -514,
    YUDI_IOGPU_ERR_OPEN = -515,
    YUDI_IOGPU_ERR_START = -516,
    YUDI_IOGPU_ERR_IO = -517,
    YUDI_IOGPU_ERR_FENCE = -518,
    YUDI_IOGPU_ERR_BUSY = -519,
    YUDI_IOGPU_ERR_UNSUPPORTED = -520,
    YUDI_IOGPU_ERR_RETAINED = -521
};

enum {
    YUDI_IOGPU_DEVICE_CLOSED = 0,
    YUDI_IOGPU_DEVICE_OPEN = 1,
    YUDI_IOGPU_DEVICE_CLOSING = 2,
    YUDI_IOGPU_DEVICE_FAILED = 3
};

enum {
    YUDI_IOGPU_SUBMIT_IDLE = 0,
    YUDI_IOGPU_SUBMIT_PENDING = 1,
    YUDI_IOGPU_SUBMIT_COMPLETED = 2,
    YUDI_IOGPU_SUBMIT_FAILED = 3,
    /* The backend accepted a submission but reported a zero or mismatched
     * fence. The command may already be in the queue, so this state is
     * terminal for the device: no new submit, client close or device close.
     * It is not a retryable error and has no reset path. */
    YUDI_IOGPU_SUBMIT_UNTRACKED = 4
};

/* Cache policy for a user mapping; unknown values are refused rather than
 * mapped with an implicit default. */
enum {
    YUDI_IOGPU_CACHE_DEFAULT = 0,
    YUDI_IOGPU_CACHE_NONCOHERENT = 1
};

typedef struct {
    uint32_t instance_bytes;
    uint32_t vtable_entries;
    uint32_t parent_instance_bytes;
    uint32_t parent_vtable_entries;
} YudiIogpuProviderAbi;

typedef struct {
    uint32_t instance_bytes;
    uint32_t vtable_entries;
    uint32_t parent_instance_bytes;
    uint32_t slot_free;
    uint32_t slot_start;
    uint32_t slot_stop;
    uint32_t slot_new_user_client;
    uint32_t slot_shared_descriptor;
    uint32_t offset_device;
    uint32_t offset_subtype;
    uint32_t offset_mapping;
    uint32_t offset_shared_descriptor;
} YudiIogpuUserClientAbi;

/* One user mapping descriptor. No address, length or alignment is derived from
 * a board constant; the caller supplies the real values. */
typedef struct {
    uint64_t address;
    uint64_t length;
    uint32_t alignment;
    uint32_t cache_mode;
    uint32_t read_only;
    uint32_t reserved;
} YudiIogpuMapping;

/* One command queue descriptor. */
typedef struct {
    uint64_t queue_id;
    uint64_t ring_bytes;
    uint64_t block_bytes;
    uint64_t fence_offset;
    uint32_t entry_bytes;
    uint32_t reserved;
} YudiIogpuQueueAbi;

/* One submission. flags must stay 0 until a flag has a documented meaning. */
typedef struct {
    uint64_t submission_id;
    uint64_t queue_id;
    uint64_t command_bytes;
    uint64_t fence_target;
    uint32_t flags;
    uint32_t reserved;
} YudiIogpuSubmission;

_Static_assert(sizeof(YudiIogpuProviderAbi) == 16u, "provider ABI size");
_Static_assert(sizeof(YudiIogpuUserClientAbi) == 48u, "user client ABI size");
_Static_assert(sizeof(YudiIogpuMapping) == 32u, "mapping ABI size");
_Static_assert(sizeof(YudiIogpuQueueAbi) == 40u, "queue ABI size");
_Static_assert(sizeof(YudiIogpuSubmission) == 40u, "submission ABI size");

/* Caller-supplied backend. Every callback is required: an incomplete backend
 * is an ABI refusal, not a partially functional provider. Callbacks return 0
 * on success and nonzero on failure unless stated otherwise.
 *
 * Lifetime: the backend object and its cookie are caller-owned and must stay
 * valid until yudi_iogpu_device_close() returns (or the device is abandoned).
 * The device stores the pointer without copying; the caller must not mutate
 * callbacks while the device is open. */
typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t struct_size;
    uint32_t reserved;
    void *cookie;
    /* 1 when a real IOGPU provider is published; 0 keeps the device closed. */
    int (*provider_available)(void *cookie);
    int (*provider_open)(void *cookie);
    int (*provider_close)(void *cookie);
    /* out_ref must be nonzero on success; only the provider's own reference. */
    int (*user_client_open)(void *cookie, uint32_t open_type, uint32_t subtype,
                            uint32_t *out_ref);
    int (*user_client_start)(void *cookie, uint32_t ref);
    int (*user_client_close)(void *cookie, uint32_t ref);
    /* Writes the fence value the GPU will signal; must equal fence_target. */
    int (*submit)(void *cookie, uint32_t ref,
                  const YudiIogpuSubmission *submission, uint64_t *out_fence);
} YudiIogpuBackend;

typedef struct {
    uint32_t handle;   /* index + 1; 0 when empty */
    uint32_t subtype;
    uint32_t open;
    uint32_t queue_valid;
    uint32_t retained;
    uint32_t ref;      /* provider-owned reference; never a task port name */
    YudiIogpuQueueAbi queue;
} YudiIogpuClient;

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t state;
    uint32_t generation;
    uint32_t client_count;
    uint32_t retained;
    uint32_t submit_state;
    uint32_t submit_client;
    uint64_t submit_id;
    uint64_t submit_target;
    uint64_t submit_fence;
    uint64_t last_completed_fence;
    uint32_t completed_count;
    uint32_t reserved;
    const YudiIogpuBackend *backend;
    const YudiGpuStage9Gate *gate;
    YudiIogpuProviderAbi provider_abi;
    YudiIogpuUserClientAbi user_abi;
    YudiIogpuClient clients[YUDI_IOGPU_MAX_CLIENTS];
} YudiIogpuDevice;

/* Fills the audited 21H461 baseline. The caller must replace nothing: these
 * values are compared against the target, not used as a default. */
void yudi_iogpu_expected_abi(YudiIogpuProviderAbi *provider,
                             YudiIogpuUserClientAbi *user_client);

int yudi_iogpu_provider_abi_check(const YudiIogpuProviderAbi *abi);
int yudi_iogpu_user_client_abi_check(const YudiIogpuUserClientAbi *abi);

/* Mapping and queue descriptors are validated before any backend callback. */
int yudi_iogpu_mapping_check(const YudiIogpuMapping *mapping);
int yudi_iogpu_queue_check(const YudiIogpuQueueAbi *queue);

/* Opens the offline device lifecycle. The caller must zero-initialize the
 * device object first: a stamped device is terminal and cannot be reopened.
 * Requires YUDI_STAGE9_DOMAIN_METAL, a complete backend, a published provider
 * and an exact ABI match. Returns a nonzero generation on success. */
int yudi_iogpu_device_open(YudiIogpuDevice *device,
                           const YudiIogpuBackend *backend,
                           const YudiIogpuProviderAbi *provider_abi,
                           const YudiIogpuUserClientAbi *user_client_abi,
                           const YudiGpuStage9Gate *gate,
                           uint32_t *out_generation);

/* Opens and starts one user client. The handle is published only after the
 * provider's start callback succeeds; a failed start is closed again. A
 * success return with ref==0 is an ABI refusal: no close is attempted because
 * the provider published no reference, and the provider must be treated as
 * untrusted. The caller owns the gate and backend for the whole client life. */
int yudi_iogpu_user_client_open(YudiIogpuDevice *device, uint32_t open_type,
                                uint32_t subtype, uint32_t *out_handle);

int yudi_iogpu_queue_register(YudiIogpuDevice *device, uint32_t handle,
                              const YudiIogpuQueueAbi *queue);

/* Submits one command buffer. A returned fence means the backend accepted the
 * submission; it does not mean the GPU completed it. Completion is separate. */
int yudi_iogpu_submit(YudiIogpuDevice *device, uint32_t handle,
                      const YudiIogpuSubmission *submission,
                      uint64_t *out_fence);

/* Requires the observed fence to equal the submitted target and be nonzero. */
int yudi_iogpu_submit_complete(YudiIogpuDevice *device,
                               uint64_t observed_fence);
int yudi_iogpu_submit_abort(YudiIogpuDevice *device);
/* Clears an aborted submission; still requires the METAL grant. */
int yudi_iogpu_submit_reset(YudiIogpuDevice *device);

int yudi_iogpu_user_client_close(YudiIogpuDevice *device, uint32_t handle);
int yudi_iogpu_device_close(YudiIogpuDevice *device);

/* Contract state only; 1 does not mean a hardware IOGPU instance exists. */
unsigned yudi_iogpu_device_ready(const YudiIogpuDevice *device);
uint32_t yudi_iogpu_submit_state(const YudiIogpuDevice *device);

#ifdef __cplusplus
}
#endif
#endif
