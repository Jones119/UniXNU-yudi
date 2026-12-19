/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stage 10 stage-9 (Metal/IOGPU, GOP presentation, Turnip) error matrix.
 *
 * Host backends only: no IOKit service, GPU, Metal, Vulkan, Turnip driver or
 * firmware framebuffer is touched. The cross-cutting assertions are that a
 * failed vtable/start/open path performs no later callback, a zero/mismatched
 * fence is terminal, a non-zero GOP completion never flips, and a NOT_RUN
 * Turnip probe is a recorded terminal result rather than a retry. */
#include "yudi_gop_present.h"
#include "yudi_iogpu_abi.h"
#include "yudi_turnip_abi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static YudiGpuStage9Gate stage9_gate(uint32_t domains)
{
    YudiGpuStage9Gate gate;
    YudiGpuStage9Auth auth;

    memset(&gate, 0, sizeof(gate));
    memset(&auth, 0, sizeof(auth));
    yudi_stage9_gate_init(&gate);
    auth.magic = YUDI_STAGE9_AUTH_MAGIC;
    auth.version = YUDI_STAGE9_AUTH_VERSION;
    auth.struct_size = YUDI_STAGE9_AUTH_SIZE;
    auth.write_enable = 1u;
    auth.domains = domains;
    auth.token = YUDI_STAGE9_AUTH_TOKEN;
    CHECK(yudi_stage9_gate_authorize(&gate, &auth) == YUDI_STAGE9_OK);
    return gate;
}

/* ---------------------------------------------------------------- IOGPU */

typedef struct {
    int available, provider_open_rc, provider_close_rc;
    int uc_open_rc, start_rc, uc_close_rc, submit_rc;
    unsigned zero_ref;
    uint64_t fence_out;
    uint64_t next_ref;
    unsigned available_calls, open_calls, close_calls;
    unsigned uc_open_calls, start_calls, uc_close_calls, submit_calls;
} IoFake;

static int io_available(void *c) { IoFake *f = c; ++f->available_calls; return f->available; }
static int io_open(void *c) { IoFake *f = c; ++f->open_calls; return f->provider_open_rc; }
static int io_close(void *c) { IoFake *f = c; ++f->close_calls; return f->provider_close_rc; }
static int io_uc_open(void *c, uint32_t type, uint32_t subtype, uint32_t *ref)
{
    IoFake *f = c;

    (void)type;
    (void)subtype;
    ++f->uc_open_calls;
    if (f->uc_open_rc) return f->uc_open_rc;
    *ref = f->zero_ref ? 0u : (uint32_t)++f->next_ref;
    return 0;
}
static int io_start(void *c, uint32_t ref)
{
    IoFake *f = c;

    (void)ref;
    ++f->start_calls;
    return f->start_rc;
}
static int io_uc_close(void *c, uint32_t ref)
{
    IoFake *f = c;

    (void)ref;
    ++f->uc_close_calls;
    return f->uc_close_rc;
}
static int io_submit(void *c, uint32_t ref,
                     const YudiIogpuSubmission *submission, uint64_t *fence)
{
    IoFake *f = c;

    (void)ref;
    (void)submission;
    ++f->submit_calls;
    *fence = f->fence_out;
    return f->submit_rc;
}

static YudiIogpuBackend io_backend(IoFake *f)
{
    YudiIogpuBackend b;

    memset(&b, 0, sizeof(b));
    b.magic = YUDI_IOGPU_BACKEND_MAGIC;
    b.version = YUDI_IOGPU_BACKEND_VERSION;
    b.struct_size = (uint32_t)sizeof(b);
    b.cookie = f;
    b.provider_available = io_available;
    b.provider_open = io_open;
    b.provider_close = io_close;
    b.user_client_open = io_uc_open;
    b.user_client_start = io_start;
    b.user_client_close = io_uc_close;
    b.submit = io_submit;
    return b;
}

static void io_defaults(IoFake *f)
{
    memset(f, 0, sizeof(*f));
    f->available = 1;
    f->fence_out = 7u;
}

static YudiIogpuQueueAbi io_queue(void)
{
    YudiIogpuQueueAbi q;

    memset(&q, 0, sizeof(q));
    q.queue_id = 1u;
    q.ring_bytes = 8192u;
    q.block_bytes = 4u;
    q.fence_offset = 0u;
    q.entry_bytes = 4u;
    return q;
}

static YudiIogpuSubmission io_submission(void)
{
    YudiIogpuSubmission s;

    memset(&s, 0, sizeof(s));
    s.submission_id = 1u;
    s.queue_id = 1u;
    s.command_bytes = 4u;
    s.fence_target = 7u;
    return s;
}

static void stage10_iogpu_matrix(void)
{
    YudiGpuStage9Gate gate = stage9_gate(YUDI_STAGE9_DOMAIN_METAL);
    YudiIogpuProviderAbi provider;
    YudiIogpuUserClientAbi user;
    YudiIogpuDevice device;
    YudiIogpuBackend backend;
    YudiIogpuQueueAbi queue = io_queue();
    YudiIogpuSubmission submission = io_submission();
    uint32_t generation = 0, handle = 0;
    uint64_t fence = 0;
    IoFake f;

    yudi_iogpu_expected_abi(&provider, &user);

    /* No METAL grant: refused before any backend callback. */
    {
        YudiGpuStage9Gate empty;
        IoFake g;

        memset(&empty, 0, sizeof(empty));
        yudi_stage9_gate_init(&empty);
        io_defaults(&g);
        backend = io_backend(&g);
        memset(&device, 0, sizeof(device));
        CHECK(yudi_iogpu_device_open(&device, &backend, &provider, &user,
                                     &empty, &generation) ==
              YUDI_IOGPU_ERR_AUTH);
        CHECK(g.available_calls == 0u && g.open_calls == 0u);
    }

    /* A partially populated vtable is an ABI refusal, not a partial provider. */
    io_defaults(&f);
    backend = io_backend(&f);
    backend.submit = NULL;
    memset(&device, 0, sizeof(device));
    CHECK(yudi_iogpu_device_open(&device, &backend, &provider, &user, &gate,
                                 &generation) == YUDI_IOGPU_ERR_ABI);
    CHECK(f.available_calls == 0u);

    /* Mismatched ABI is refused before provider callbacks. */
    provider.instance_bytes -= 8u;
    backend = io_backend(&f);
    memset(&device, 0, sizeof(device));
    CHECK(yudi_iogpu_device_open(&device, &backend, &provider, &user, &gate,
                                 &generation) == YUDI_IOGPU_ERR_ABI);
    CHECK(f.open_calls == 0u);
    yudi_iogpu_expected_abi(&provider, &user);

    /* provider_open failure: device stays unopened and reusable. */
    io_defaults(&f);
    f.provider_open_rc = -1;
    backend = io_backend(&f);
    memset(&device, 0, sizeof(device));
    CHECK(yudi_iogpu_device_open(&device, &backend, &provider, &user, &gate,
                                 &generation) == YUDI_IOGPU_ERR_OPEN);
    CHECK(f.open_calls == 1u && f.uc_open_calls == 0u);
    CHECK(device.magic == 0u && generation == 0u);

    /* start failure closes the just-opened provider client once. */
    f.provider_open_rc = 0;
    f.start_rc = -1;
    CHECK(yudi_iogpu_device_open(&device, &backend, &provider, &user, &gate,
                                 &generation) == YUDI_IOGPU_OK);
    CHECK(yudi_iogpu_user_client_open(&device, 1u, 0u, &handle) ==
          YUDI_IOGPU_ERR_START);
    CHECK(handle == 0u);
    CHECK(f.start_calls == 1u && f.uc_close_calls == 1u);
    CHECK(device.client_count == 0u);
    /* A start failure whose cleanup also fails is retained, not retried. */
    f.start_rc = -1;
    f.uc_close_rc = -1;
    CHECK(yudi_iogpu_user_client_open(&device, 1u, 0u, &handle) ==
          YUDI_IOGPU_ERR_RETAINED);
    CHECK(device.retained == 1u);
    CHECK(yudi_iogpu_user_client_open(&device, 1u, 0u, &handle) ==
          YUDI_IOGPU_ERR_STATE);
    CHECK(f.uc_open_calls == 2u);

    /* Zero fence / target mismatch after a submitted command is terminal. */
    io_defaults(&f);
    f.fence_out = 0u;
    backend = io_backend(&f);
    memset(&device, 0, sizeof(device));
    CHECK(yudi_iogpu_device_open(&device, &backend, &provider, &user, &gate,
                                 &generation) == YUDI_IOGPU_OK);
    CHECK(yudi_iogpu_user_client_open(&device, 1u, 0u, &handle) ==
          YUDI_IOGPU_OK);
    CHECK(yudi_iogpu_queue_register(&device, handle, &queue) ==
          YUDI_IOGPU_OK);
    CHECK(yudi_iogpu_submit(&device, handle, &submission, &fence) ==
          YUDI_IOGPU_ERR_ABI);
    CHECK(fence == 0u && f.submit_calls == 1u);
    CHECK(yudi_iogpu_submit_state(&device) == YUDI_IOGPU_SUBMIT_UNTRACKED);
    CHECK(yudi_iogpu_submit(&device, handle, &submission, &fence) ==
          YUDI_IOGPU_ERR_STATE);
    CHECK(f.submit_calls == 1u);
    CHECK(yudi_iogpu_user_client_close(&device, handle) == YUDI_IOGPU_ERR_BUSY);
    /* The untracked client is still counted, so device_close refuses at the
     * client-count check (STATE) before its own busy/submit check. */
    CHECK(yudi_iogpu_device_close(&device) == YUDI_IOGPU_ERR_STATE);
    CHECK(f.uc_close_calls == 0u && f.close_calls == 0u);

    /* user-client close failure is retained and never retried. */
    io_defaults(&f);
    f.uc_close_rc = -1;
    backend = io_backend(&f);
    memset(&device, 0, sizeof(device));
    CHECK(yudi_iogpu_device_open(&device, &backend, &provider, &user, &gate,
                                 &generation) == YUDI_IOGPU_OK);
    CHECK(yudi_iogpu_user_client_open(&device, 1u, 0u, &handle) ==
          YUDI_IOGPU_OK);
    CHECK(yudi_iogpu_user_client_close(&device, handle) == YUDI_IOGPU_ERR_IO);
    CHECK(device.retained == 1u);
    CHECK(yudi_iogpu_user_client_close(&device, handle) ==
          YUDI_IOGPU_ERR_RETAINED);
    CHECK(f.uc_close_calls == 1u);
    CHECK(yudi_iogpu_device_close(&device) == YUDI_IOGPU_ERR_RETAINED);
    CHECK(f.close_calls == 0u);

    /* provider_close failure leaves a failed/retained device. */
    io_defaults(&f);
    f.provider_close_rc = -1;
    backend = io_backend(&f);
    memset(&device, 0, sizeof(device));
    CHECK(yudi_iogpu_device_open(&device, &backend, &provider, &user, &gate,
                                 &generation) == YUDI_IOGPU_OK);
    CHECK(yudi_iogpu_device_close(&device) == YUDI_IOGPU_ERR_RETAINED);
    CHECK(device.state == YUDI_IOGPU_DEVICE_FAILED && device.retained == 1u);
    CHECK(f.close_calls == 1u);
    CHECK(yudi_iogpu_device_ready(&device) == 0u);
    puts("PASS: stage10 IOGPU vtable/open/start/fence/close failure matrix");
}

/* ------------------------------------------------------------------- GOP */

typedef struct {
    int copy_rc, complete_rc;
    unsigned copy_calls, complete_calls;
    uint64_t last_sequence;
    uint32_t last_status;
} GopFake;

static int gop_copy(void *c, const YudiGopFrame *frame, const YudiGopMode *mode)
{
    GopFake *f = c;

    (void)frame;
    (void)mode;
    ++f->copy_calls;
    return f->copy_rc;
}
static int gop_complete(void *c, uint64_t sequence, uint32_t status)
{
    GopFake *f = c;

    ++f->complete_calls;
    f->last_sequence = sequence;
    f->last_status = status;
    return f->complete_rc;
}

static YudiGopBackend gop_backend(GopFake *f)
{
    YudiGopBackend b;

    memset(&b, 0, sizeof(b));
    b.magic = YUDI_GOP_BACKEND_MAGIC;
    b.version = YUDI_GOP_BACKEND_VERSION;
    b.struct_size = (uint32_t)sizeof(b);
    b.cookie = f;
    b.copy = gop_copy;
    b.complete = gop_complete;
    return b;
}

static YudiGopMode gop_mode(void)
{
    YudiGopMode m;

    memset(&m, 0, sizeof(m));
    m.version = YUDI_GOP_PRESENT_VERSION;
    m.format = YUDI_GOP_FORMAT_BGRA8888;
    m.width = 4u;
    m.height = 4u;
    m.address = 0x200000u;
    m.stride = 16u;
    m.bytes = 4096u;
    return m;
}

static YudiGopFrame gop_frame(uint64_t address, uint64_t fence)
{
    YudiGopFrame fr;

    memset(&fr, 0, sizeof(fr));
    fr.address = address;
    fr.bytes = 4096u;
    fr.stride = 16u;
    fr.fence_target = fence;
    fr.width = 4u;
    fr.height = 4u;
    fr.format = YUDI_GOP_FORMAT_BGRA8888;
    fr.source_id = 1u;
    return fr;
}

static void stage10_gop_matrix(void)
{
    YudiGpuStage9Gate gate = stage9_gate(YUDI_STAGE9_DOMAIN_PRESENT);
    YudiGopMode mode = gop_mode();
    YudiGopPresenter presenter;
    YudiGopBackend backend;
    YudiGopFrame frame;
    uint32_t sequence = 0;
    GopFake f;

    /* copy failure: retained, no flip, a later submit is refused. */
    memset(&f, 0, sizeof(f));
    f.copy_rc = -1;
    backend = gop_backend(&f);
    memset(&presenter, 0, sizeof(presenter));
    CHECK(yudi_gop_present_open(&presenter, &mode, &backend, &gate) ==
          YUDI_GOP_OK);
    CHECK(yudi_gop_present_enable(&presenter) == YUDI_GOP_OK);
    frame = gop_frame(0x300000u, 3u);
    CHECK(yudi_gop_present_submit(&presenter, &frame, &sequence) ==
          YUDI_GOP_ERR_IO);
    CHECK(sequence == 0u && f.copy_calls == 1u);
    CHECK(presenter.retained == 1u && presenter.pending == 0u);
    CHECK(presenter.have_front == 0u);
    CHECK(yudi_gop_present_submit(&presenter, &frame, &sequence) ==
          YUDI_GOP_ERR_STATE);
    CHECK(f.copy_calls == 1u);
    CHECK(yudi_gop_present_close(&presenter) == YUDI_GOP_ERR_RETAINED);

    /* Non-zero completion status is terminal: the backend complete callback
     * is never reached and the front slot is unchanged. */
    memset(&f, 0, sizeof(f));
    backend = gop_backend(&f);
    memset(&presenter, 0, sizeof(presenter));
    CHECK(yudi_gop_present_open(&presenter, &mode, &backend, &gate) ==
          YUDI_GOP_OK);
    CHECK(yudi_gop_present_enable(&presenter) == YUDI_GOP_OK);
    frame = gop_frame(0x300000u, 3u);
    CHECK(yudi_gop_present_submit(&presenter, &frame, &sequence) ==
          YUDI_GOP_OK);
    CHECK(sequence == 1u && f.copy_calls == 1u);
    CHECK(yudi_gop_present_complete(&presenter, sequence + 1u, 0u, 3u) ==
          YUDI_GOP_ERR_STALE);
    CHECK(f.complete_calls == 0u);
    CHECK(yudi_gop_present_complete(&presenter, sequence, 1u, 3u) ==
          YUDI_GOP_ERR_IO);
    CHECK(f.complete_calls == 0u);
    CHECK(presenter.retained == 1u && presenter.pending == 0u);
    CHECK(presenter.have_front == 0u && presenter.front == 0u);
    CHECK(yudi_gop_present_close(&presenter) == YUDI_GOP_ERR_RETAINED);

    /* complete callback failure also retains without flipping. */
    memset(&f, 0, sizeof(f));
    f.complete_rc = -1;
    backend = gop_backend(&f);
    memset(&presenter, 0, sizeof(presenter));
    CHECK(yudi_gop_present_open(&presenter, &mode, &backend, &gate) ==
          YUDI_GOP_OK);
    CHECK(yudi_gop_present_enable(&presenter) == YUDI_GOP_OK);
    frame = gop_frame(0x300000u, 3u);
    CHECK(yudi_gop_present_submit(&presenter, &frame, &sequence) ==
          YUDI_GOP_OK);
    CHECK(yudi_gop_present_complete(&presenter, sequence, 0u, 3u) ==
          YUDI_GOP_ERR_IO);
    CHECK(f.complete_calls == 1u);
    CHECK(presenter.have_front == 0u && presenter.completed_count == 0u);
    CHECK(presenter.retained == 1u);
    puts("PASS: stage10 GOP non-zero-status/copy/complete failure never flips");
}

/* ---------------------------------------------------------------- Turnip */

typedef struct {
    int probe_rc, handshake_rc;
    unsigned probe_calls, handshake_calls;
} TurnipFake;

static int turnip_probe(void *c)
{
    TurnipFake *f = c;

    ++f->probe_calls;
    return f->probe_rc;
}
static int turnip_handshake(void *c, const YudiTurnipProfile *profile)
{
    TurnipFake *f = c;

    (void)profile;
    ++f->handshake_calls;
    return f->handshake_rc;
}

static YudiTurnipBackend turnip_backend(TurnipFake *f)
{
    YudiTurnipBackend b;

    memset(&b, 0, sizeof(b));
    b.magic = YUDI_TURNIP_BACKEND_MAGIC;
    b.version = YUDI_TURNIP_BACKEND_VERSION;
    b.struct_size = (uint32_t)sizeof(b);
    b.cookie = f;
    b.driver_probe = turnip_probe;
    b.handshake = turnip_handshake;
    return b;
}

static YudiTurnipProfile turnip_profile(void)
{
    YudiTurnipProfile p;

    yudi_turnip_profile_defaults(&p);
    p.api_version = (1u << 22) | (1u << 12);
    p.min_api_version = 1u << 22;
    p.driver_build = 0x12345678u;
    return p;
}

static void stage10_turnip_matrix(void)
{
    YudiGpuStage9Gate gate = stage9_gate(YUDI_STAGE9_DOMAIN_TURNIP);
    YudiTurnipProfile profile = turnip_profile();
    YudiTurnipHandshake handshake;
    YudiTurnipBackend backend;
    TurnipFake f;

    /* No driver: a recorded NOT_RUN result, not a retry. */
    memset(&f, 0, sizeof(f));
    f.probe_rc = -1;
    backend = turnip_backend(&f);
    memset(&handshake, 0, sizeof(handshake));
    CHECK(yudi_turnip_handshake(&handshake, &profile, &backend, &gate) ==
          YUDI_TURNIP_ERR_NOT_RUN);
    CHECK(yudi_turnip_state(&handshake) == YUDI_TURNIP_STATE_NOT_RUN);
    CHECK(handshake.verified == 0u && handshake.gmem_verified == 0u);
    CHECK(f.probe_calls == 1u && f.handshake_calls == 0u);
    CHECK(yudi_turnip_handshake(&handshake, &profile, &backend, &gate) ==
          YUDI_TURNIP_ERR_STATE);
    CHECK(f.probe_calls == 1u);

    /* Driver handshake failure is also terminal for this object. */
    memset(&f, 0, sizeof(f));
    f.handshake_rc = -1;
    backend = turnip_backend(&f);
    memset(&handshake, 0, sizeof(handshake));
    CHECK(yudi_turnip_handshake(&handshake, &profile, &backend, &gate) ==
          YUDI_TURNIP_ERR_DRIVER);
    CHECK(yudi_turnip_state(&handshake) == YUDI_TURNIP_STATE_FAILED);
    CHECK(f.probe_calls == 1u && f.handshake_calls == 1u);
    CHECK(yudi_turnip_handshake(&handshake, &profile, &backend, &gate) ==
          YUDI_TURNIP_ERR_STATE);
    CHECK(f.probe_calls == 1u);

    /* Success stays contract-only: verified/gmem_verified remain 0. */
    memset(&f, 0, sizeof(f));
    backend = turnip_backend(&f);
    memset(&handshake, 0, sizeof(handshake));
    CHECK(yudi_turnip_handshake(&handshake, &profile, &backend, &gate) ==
          YUDI_TURNIP_OK);
    CHECK(yudi_turnip_state(&handshake) == YUDI_TURNIP_STATE_READY);
    CHECK(handshake.verified == 0u && handshake.gmem_verified == 0u);
    puts("PASS: stage10 Turnip NOT_RUN/DRIVER failures are terminal, no retry");
}

int main(void)
{
    stage10_iogpu_matrix();
    stage10_gop_matrix();
    stage10_turnip_matrix();
    puts("PASS: stage10 stage9 error-injection matrix (host-only)");
    return 0;
}
