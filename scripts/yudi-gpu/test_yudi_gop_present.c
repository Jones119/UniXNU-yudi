/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stage 9 GPU -> GOP handoff: geometry, overlap, double-buffer, flip and
 * failure retention. The fake backend is the only copy path. */
#include "yudi_gop_present.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

typedef struct {
    int copy_result;
    int complete_result;
    unsigned copy_calls;
    unsigned complete_calls;
    uint64_t last_sequence;
    uint32_t last_status;
    const YudiGopFrame *last_frame;
} Fake;

static int fake_copy(void *cookie, const YudiGopFrame *frame,
                     const YudiGopMode *mode)
{
    Fake *fake = cookie;
    ++fake->copy_calls;
    fake->last_frame = frame;
    if (!mode || mode->format != YUDI_GOP_FORMAT_BGRA8888) return -1;
    return fake->copy_result;
}

static int fake_complete(void *cookie, uint64_t sequence, uint32_t status)
{
    Fake *fake = cookie;
    ++fake->complete_calls;
    fake->last_sequence = sequence;
    fake->last_status = status;
    return fake->complete_result;
}

static YudiGopBackend fake_backend(Fake *fake)
{
    YudiGopBackend backend;
    memset(&backend, 0, sizeof(backend));
    backend.magic = YUDI_GOP_BACKEND_MAGIC;
    backend.version = YUDI_GOP_BACKEND_VERSION;
    backend.struct_size = (uint32_t)sizeof(backend);
    backend.cookie = fake;
    backend.copy = fake_copy;
    backend.complete = fake_complete;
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

static YudiGopMode valid_mode(void)
{
    YudiGopMode mode;
    memset(&mode, 0, sizeof(mode));
    mode.version = YUDI_GOP_PRESENT_VERSION;
    mode.format = YUDI_GOP_FORMAT_BGRA8888;
    mode.width = 4u;
    mode.height = 4u;
    mode.address = 0x200000u;
    mode.stride = 16u;
    mode.bytes = 4096u;
    return mode;
}

static YudiGopFrame valid_frame(uint64_t address, uint64_t fence)
{
    YudiGopFrame frame;
    memset(&frame, 0, sizeof(frame));
    frame.address = address;
    frame.bytes = 4096u;
    frame.stride = 16u;
    frame.fence_target = fence;
    frame.width = 4u;
    frame.height = 4u;
    frame.format = YUDI_GOP_FORMAT_BGRA8888;
    frame.source_id = 1u;
    return frame;
}

static void test_mode_and_frame_checks(void)
{
    YudiGopMode mode = valid_mode();
    YudiGopFrame frame = valid_frame(0x300000u, 7u);

    CHECK(yudi_gop_mode_check(&mode) == YUDI_GOP_OK);
    CHECK(yudi_gop_frame_check(&mode, &frame) == YUDI_GOP_OK);
    CHECK(yudi_gop_frame_check(NULL, &frame) == YUDI_GOP_ERR_MODE);
    CHECK(yudi_gop_frame_check(&mode, NULL) == YUDI_GOP_ERR_INPUT);

    mode.version = 0u;
    CHECK(yudi_gop_mode_check(&mode) == YUDI_GOP_ERR_MODE);
    mode = valid_mode();
    mode.format = 2u;
    CHECK(yudi_gop_mode_check(&mode) == YUDI_GOP_ERR_MODE);
    mode = valid_mode();
    mode.reserved = 1u;
    CHECK(yudi_gop_mode_check(&mode) == YUDI_GOP_ERR_MODE);
    mode = valid_mode();
    mode.width = 0u;
    CHECK(yudi_gop_mode_check(&mode) == YUDI_GOP_ERR_MODE);
    mode = valid_mode();
    mode.width = YUDI_GOP_MAX_DIM + 1u;
    CHECK(yudi_gop_mode_check(&mode) == YUDI_GOP_ERR_MODE);
    mode = valid_mode();
    mode.height = 0u;
    CHECK(yudi_gop_mode_check(&mode) == YUDI_GOP_ERR_MODE);
    mode = valid_mode();
    mode.height = YUDI_GOP_MAX_DIM + 1u;
    CHECK(yudi_gop_mode_check(&mode) == YUDI_GOP_ERR_MODE);
    mode = valid_mode();
    mode.stride = 15u;
    CHECK(yudi_gop_mode_check(&mode) == YUDI_GOP_ERR_MODE);
    mode = valid_mode();
    mode.stride = 17u;
    CHECK(yudi_gop_mode_check(&mode) == YUDI_GOP_ERR_MODE);
    mode = valid_mode();
    mode.bytes = 4000u;
    CHECK(yudi_gop_mode_check(&mode) == YUDI_GOP_ERR_MODE);
    mode = valid_mode();
    mode.bytes = 4097u;
    CHECK(yudi_gop_mode_check(&mode) == YUDI_GOP_ERR_MODE);
    mode = valid_mode();
    mode.address = 0x200001u;
    CHECK(yudi_gop_mode_check(&mode) == YUDI_GOP_ERR_MODE);
    mode = valid_mode();
    mode.stride = UINT64_MAX / 2u;
    mode.height = 4u;
    CHECK(yudi_gop_mode_check(&mode) == YUDI_GOP_ERR_MODE);
    mode = valid_mode();
    mode.address = UINT64_MAX - 4095u;
    mode.bytes = 8192u;
    CHECK(yudi_gop_mode_check(&mode) == YUDI_GOP_ERR_MODE);
    CHECK(yudi_gop_mode_check(NULL) == YUDI_GOP_ERR_INPUT);

    mode = valid_mode();
    frame = valid_frame(0x300000u, 7u);
    frame.format = 2u;
    CHECK(yudi_gop_frame_check(&mode, &frame) == YUDI_GOP_ERR_FRAME);
    frame = valid_frame(0x300000u, 7u);
    frame.width = 8u;
    CHECK(yudi_gop_frame_check(&mode, &frame) == YUDI_GOP_ERR_FRAME);
    frame = valid_frame(0x300000u, 7u);
    frame.height = 8u;
    CHECK(yudi_gop_frame_check(&mode, &frame) == YUDI_GOP_ERR_FRAME);
    frame = valid_frame(0x300000u, 7u);
    frame.source_id = 0u;
    CHECK(yudi_gop_frame_check(&mode, &frame) == YUDI_GOP_ERR_FRAME);
    frame = valid_frame(0x300000u, 0u);
    CHECK(yudi_gop_frame_check(&mode, &frame) == YUDI_GOP_ERR_FRAME);
    frame = valid_frame(0x300000u, 7u);
    frame.flags = 1u;
    CHECK(yudi_gop_frame_check(&mode, &frame) == YUDI_GOP_ERR_FRAME);
    frame = valid_frame(0x300000u, 7u);
    frame.reserved = 1u;
    CHECK(yudi_gop_frame_check(&mode, &frame) == YUDI_GOP_ERR_FRAME);
    frame = valid_frame(0x300000u, 7u);
    frame.stride = 17u;
    CHECK(yudi_gop_frame_check(&mode, &frame) == YUDI_GOP_ERR_FRAME);
    frame = valid_frame(0x300000u, 7u);
    frame.bytes = 4097u;
    CHECK(yudi_gop_frame_check(&mode, &frame) == YUDI_GOP_ERR_FRAME);
    frame = valid_frame(0x300001u, 7u);
    CHECK(yudi_gop_frame_check(&mode, &frame) == YUDI_GOP_ERR_FRAME);
    frame = valid_frame(UINT64_MAX - 4095u, 7u);
    frame.bytes = 8192u;
    CHECK(yudi_gop_frame_check(&mode, &frame) == YUDI_GOP_ERR_FRAME);

    /* The frame may not alias the firmware scanout or wrap around it. */
    frame = valid_frame(mode.address, 7u);
    CHECK(yudi_gop_frame_check(&mode, &frame) == YUDI_GOP_ERR_OVERLAP);
    frame = valid_frame(mode.address - 4096u, 7u);
    frame.bytes = 8192u;
    CHECK(yudi_gop_frame_check(&mode, &frame) == YUDI_GOP_ERR_OVERLAP);
    frame = valid_frame(mode.address + mode.bytes, 7u);
    CHECK(yudi_gop_frame_check(&mode, &frame) == YUDI_GOP_OK);
    frame = valid_frame(mode.address - 4096u, 7u);
    CHECK(yudi_gop_frame_check(&mode, &frame) == YUDI_GOP_OK);
}

static void test_open_refusals(void)
{
    YudiGopPresenter presenter;
    YudiGopMode mode = valid_mode();
    YudiGopBackend backend;
    YudiGpuStage9Gate gate;
    Fake fake;

    memset(&presenter, 0, sizeof(presenter));
    memset(&fake, 0, sizeof(fake));
    backend = fake_backend(&fake);
    memset(&gate, 0, sizeof(gate));
    yudi_stage9_gate_init(&gate);
    CHECK(yudi_gop_present_open(&presenter, &mode, &backend, &gate) ==
          YUDI_GOP_ERR_AUTH);
    CHECK(yudi_gop_present_write_count(&presenter) == 0u);
    CHECK(yudi_gop_present_ready(&presenter) == 0u);

    gate = armed_gate(YUDI_STAGE9_DOMAIN_METAL);
    CHECK(yudi_gop_present_open(&presenter, &mode, &backend, &gate) ==
          YUDI_GOP_ERR_AUTH);
    gate = armed_gate(YUDI_STAGE9_DOMAIN_PRESENT);
    mode.format = 2u;
    CHECK(yudi_gop_present_open(&presenter, &mode, &backend, &gate) ==
          YUDI_GOP_ERR_MODE);
    mode = valid_mode();
    CHECK(yudi_gop_present_open(&presenter, &mode, NULL, &gate) ==
          YUDI_GOP_ERR_NO_BACKEND);
    backend.copy = NULL;
    CHECK(yudi_gop_present_open(&presenter, &mode, &backend, &gate) ==
          YUDI_GOP_ERR_NO_BACKEND);
    backend = fake_backend(&fake);
    backend.complete = NULL;
    CHECK(yudi_gop_present_open(&presenter, &mode, &backend, &gate) ==
          YUDI_GOP_ERR_NO_BACKEND);
    backend = fake_backend(&fake);
    backend.magic = 0u;
    CHECK(yudi_gop_present_open(&presenter, &mode, &backend, &gate) ==
          YUDI_GOP_ERR_NO_BACKEND);
    backend = fake_backend(&fake);
    CHECK(yudi_gop_present_open(&presenter, NULL, &backend, &gate) ==
          YUDI_GOP_ERR_INPUT);
    CHECK(yudi_gop_present_open(&presenter, &mode, &backend, NULL) ==
          YUDI_GOP_ERR_INPUT);

    CHECK(yudi_gop_present_open(&presenter, &mode, &backend, &gate) ==
          YUDI_GOP_OK);
    CHECK(presenter.enabled == 0u);
    CHECK(yudi_gop_present_ready(&presenter) == 0u);
    CHECK(yudi_gop_present_write_count(&presenter) == 0u);
    CHECK(yudi_gop_present_open(&presenter, &mode, &backend, &gate) ==
          YUDI_GOP_ERR_STATE);
}

static void test_double_buffer_and_flip(void)
{
    YudiGopPresenter presenter;
    YudiGopMode mode = valid_mode();
    YudiGopBackend backend;
    YudiGpuStage9Gate gate;
    YudiGopFrame frame;
    Fake fake;
    uint32_t sequence = 0u;

    memset(&presenter, 0, sizeof(presenter));
    memset(&fake, 0, sizeof(fake));
    backend = fake_backend(&fake);
    gate = armed_gate(YUDI_STAGE9_DOMAIN_PRESENT);
    CHECK(yudi_gop_present_open(&presenter, &mode, &backend, &gate) ==
          YUDI_GOP_OK);

    frame = valid_frame(0x300000u, 7u);
    CHECK(yudi_gop_present_submit(&presenter, &frame, &sequence) ==
          YUDI_GOP_ERR_STATE);
    CHECK(fake.copy_calls == 0u);
    CHECK(yudi_gop_present_enable(&presenter) == YUDI_GOP_OK);
    CHECK(yudi_gop_present_ready(&presenter) == 1u);
    CHECK(yudi_gop_present_enable(&presenter) == YUDI_GOP_ERR_STATE);
    CHECK(yudi_gop_present_write_count(&presenter) == 0u);

    /* Invalid frames never reach the copy callback. */
    frame = valid_frame(0x300000u, 7u);
    frame.stride = 17u;
    CHECK(yudi_gop_present_submit(&presenter, &frame, &sequence) ==
          YUDI_GOP_ERR_FRAME);
    CHECK(fake.copy_calls == 0u);
    frame = valid_frame(mode.address, 7u);
    CHECK(yudi_gop_present_submit(&presenter, &frame, &sequence) ==
          YUDI_GOP_ERR_OVERLAP);
    CHECK(fake.copy_calls == 0u);
    CHECK(yudi_gop_present_write_count(&presenter) == 0u);

    /* First frame goes to the back slot; the front does not move yet. */
    frame = valid_frame(0x300000u, 7u);
    CHECK(yudi_gop_present_submit(&presenter, &frame, &sequence) ==
          YUDI_GOP_OK);
    CHECK(sequence == 1u);
    CHECK(presenter.pending == 1u);
    CHECK(presenter.front == 0u);
    CHECK(presenter.back == 1u);
    CHECK(fake.copy_calls == 1u);
    CHECK(yudi_gop_present_write_count(&presenter) == 1u);
    CHECK(yudi_gop_present_submit(&presenter, &frame, &sequence) ==
          YUDI_GOP_ERR_BUSY);
    CHECK(yudi_gop_present_disable(&presenter) == YUDI_GOP_ERR_BUSY);
    CHECK(yudi_gop_present_close(&presenter) == YUDI_GOP_ERR_BUSY);

    /* Completion requires the pending sequence and the GPU fence. */
    CHECK(yudi_gop_present_complete(&presenter, 2u, 0u, 7u) ==
          YUDI_GOP_ERR_STALE);
    CHECK(yudi_gop_present_complete(&presenter, 1u, 0u, 8u) ==
          YUDI_GOP_ERR_FENCE);
    CHECK(presenter.pending == 1u);
    CHECK(presenter.front == 0u);
    CHECK(yudi_gop_present_complete(&presenter, 1u, 0u, 7u) ==
          YUDI_GOP_OK);
    CHECK(presenter.front == 1u);
    CHECK(presenter.back == 0u);
    CHECK(presenter.last_sequence == 1u);
    CHECK(presenter.completed_count == 1u);
    CHECK(fake.complete_calls == 1u);
    CHECK(fake.last_sequence == 1u);

    /* Second frame uses the other slot and flips back. */
    frame = valid_frame(0x310000u, 8u);
    CHECK(yudi_gop_present_submit(&presenter, &frame, &sequence) ==
          YUDI_GOP_OK);
    CHECK(sequence == 2u);
    CHECK(presenter.pending_slot == 0u);
    CHECK(yudi_gop_present_complete(&presenter, 2u, 0u, 8u) ==
          YUDI_GOP_OK);
    CHECK(presenter.front == 0u);
    CHECK(presenter.back == 1u);
    CHECK(presenter.last_sequence == 2u);
    CHECK(presenter.completed_count == 2u);

    /* The current front surface cannot be used as the next source. */
    frame = valid_frame(0x310000u, 9u);
    CHECK(yudi_gop_present_submit(&presenter, &frame, &sequence) ==
          YUDI_GOP_ERR_OVERLAP);
    CHECK(fake.copy_calls == 2u);

    /* Abort drops the pending frame without flipping. */
    frame = valid_frame(0x300000u, 9u);
    CHECK(yudi_gop_present_submit(&presenter, &frame, &sequence) ==
          YUDI_GOP_OK);
    CHECK(sequence == 3u);
    CHECK(yudi_gop_present_abort(&presenter) == YUDI_GOP_OK);
    CHECK(presenter.pending == 0u);
    CHECK(presenter.front == 0u);
    CHECK(yudi_gop_present_abort(&presenter) == YUDI_GOP_ERR_STATE);
    CHECK(yudi_gop_present_complete(&presenter, 3u, 0u, 9u) ==
          YUDI_GOP_ERR_STATE);

    /* After the abort a new sequence starts at 4 and can complete. */
    frame = valid_frame(0x300000u, 10u);
    CHECK(yudi_gop_present_submit(&presenter, &frame, &sequence) ==
          YUDI_GOP_OK);
    CHECK(sequence == 4u);
    CHECK(yudi_gop_present_complete(&presenter, 4u, 0u, 10u) ==
          YUDI_GOP_OK);
    CHECK(presenter.front == 1u);
    CHECK(yudi_gop_present_disable(&presenter) == YUDI_GOP_OK);
    CHECK(yudi_gop_present_ready(&presenter) == 0u);
    CHECK(yudi_gop_present_enable(&presenter) == YUDI_GOP_OK);
    CHECK(yudi_gop_present_close(&presenter) == YUDI_GOP_OK);
    CHECK(yudi_gop_present_close(&presenter) == YUDI_GOP_ERR_STATE);
}

static void test_nonzero_status_is_terminal(void)
{
    YudiGopPresenter presenter;
    YudiGopMode mode = valid_mode();
    YudiGopBackend backend;
    YudiGpuStage9Gate gate;
    YudiGopFrame frame = valid_frame(0x300000u, 7u);
    Fake fake;
    uint32_t sequence = 0u;

    memset(&presenter, 0, sizeof(presenter));
    memset(&fake, 0, sizeof(fake));
    backend = fake_backend(&fake);
    gate = armed_gate(YUDI_STAGE9_DOMAIN_PRESENT);
    CHECK(yudi_gop_present_open(&presenter, &mode, &backend, &gate) ==
          YUDI_GOP_OK);
    CHECK(yudi_gop_present_enable(&presenter) == YUDI_GOP_OK);
    CHECK(yudi_gop_present_submit(&presenter, &frame, &sequence) ==
          YUDI_GOP_OK);

    /* A failed GPU completion is terminal: no retry, no flip, retained. */
    CHECK(yudi_gop_present_complete(&presenter, sequence, 1u, 7u) ==
          YUDI_GOP_ERR_IO);
    CHECK(presenter.pending == 0u);
    CHECK(presenter.front == 0u);
    CHECK(presenter.retained == 1u);
    CHECK(presenter.state == YUDI_GOP_STATE_FAILED);
    CHECK(yudi_gop_present_complete(&presenter, sequence, 0u, 7u) ==
          YUDI_GOP_ERR_STATE);
    CHECK(fake.complete_calls == 0u);
    CHECK(yudi_gop_present_close(&presenter) == YUDI_GOP_ERR_RETAINED);
}

static void test_copy_and_complete_failures(void)
{
    YudiGopPresenter presenter;
    YudiGopMode mode = valid_mode();
    YudiGopBackend backend;
    YudiGpuStage9Gate gate;
    YudiGopFrame frame = valid_frame(0x300000u, 7u);
    Fake fake;
    uint32_t sequence = 0u;

    /* A failed copy retains the presenter and never flips. */
    memset(&presenter, 0, sizeof(presenter));
    memset(&fake, 0, sizeof(fake));
    backend = fake_backend(&fake);
    gate = armed_gate(YUDI_STAGE9_DOMAIN_PRESENT);
    CHECK(yudi_gop_present_open(&presenter, &mode, &backend, &gate) ==
          YUDI_GOP_OK);
    CHECK(yudi_gop_present_enable(&presenter) == YUDI_GOP_OK);
    fake.copy_result = -1;
    CHECK(yudi_gop_present_submit(&presenter, &frame, &sequence) ==
          YUDI_GOP_ERR_IO);
    CHECK(presenter.pending == 0u);
    CHECK(presenter.front == 0u);
    CHECK(presenter.retained == 1u);
    CHECK(presenter.state == YUDI_GOP_STATE_FAILED);
    CHECK(yudi_gop_present_ready(&presenter) == 0u);
    CHECK(yudi_gop_present_submit(&presenter, &frame, &sequence) ==
          YUDI_GOP_ERR_STATE);
    CHECK(yudi_gop_present_close(&presenter) == YUDI_GOP_ERR_RETAINED);

    /* A failed retirement retains too; the front is not advanced. */
    memset(&presenter, 0, sizeof(presenter));
    memset(&fake, 0, sizeof(fake));
    backend = fake_backend(&fake);
    CHECK(yudi_gop_present_open(&presenter, &mode, &backend, &gate) ==
          YUDI_GOP_OK);
    CHECK(yudi_gop_present_enable(&presenter) == YUDI_GOP_OK);
    CHECK(yudi_gop_present_submit(&presenter, &frame, &sequence) ==
          YUDI_GOP_OK);
    fake.complete_result = -1;
    CHECK(yudi_gop_present_complete(&presenter, sequence, 0u, 7u) ==
          YUDI_GOP_ERR_IO);
    CHECK(presenter.front == 0u);
    CHECK(presenter.pending == 1u);
    CHECK(presenter.retained == 1u);
    CHECK(presenter.state == YUDI_GOP_STATE_FAILED);
    CHECK(yudi_gop_present_complete(&presenter, sequence, 0u, 7u) ==
          YUDI_GOP_ERR_STATE);
    CHECK(yudi_gop_present_close(&presenter) == YUDI_GOP_ERR_RETAINED);
}

static void test_revocation_and_cleanup(void)
{
    YudiGopPresenter presenter;
    YudiGopMode mode = valid_mode();
    YudiGopBackend backend;
    YudiGpuStage9Gate gate;
    YudiGopFrame frame = valid_frame(0x300000u, 7u);
    Fake fake;
    uint32_t sequence = 0u;

    memset(&presenter, 0, sizeof(presenter));
    memset(&fake, 0, sizeof(fake));
    backend = fake_backend(&fake);
    gate = armed_gate(YUDI_STAGE9_DOMAIN_PRESENT);
    CHECK(yudi_gop_present_open(&presenter, &mode, &backend, &gate) ==
          YUDI_GOP_OK);
    CHECK(yudi_gop_present_enable(&presenter) == YUDI_GOP_OK);
    CHECK(yudi_stage9_gate_revoke(&gate) == YUDI_STAGE9_OK);
    CHECK(yudi_gop_present_submit(&presenter, &frame, &sequence) ==
          YUDI_GOP_ERR_AUTH);
    CHECK(fake.copy_calls == 0u);
    CHECK(yudi_gop_present_write_count(&presenter) == 0u);
    CHECK(yudi_gop_present_disable(&presenter) == YUDI_GOP_OK);
    CHECK(yudi_gop_present_enable(&presenter) == YUDI_GOP_ERR_AUTH);
    CHECK(yudi_gop_present_close(&presenter) == YUDI_GOP_OK);
    CHECK(yudi_gop_present_ready(&presenter) == 0u);
    CHECK(yudi_gop_present_write_count(&presenter) == 0u);
}

int main(void)
{
    test_mode_and_frame_checks();
    test_open_refusals();
    test_double_buffer_and_flip();
    test_nonzero_status_is_terminal();
    test_copy_and_complete_failures();
    test_revocation_and_cleanup();
    printf("PASS: stage9 GOP handoff/double-buffer/flip contract\n");
    return 0;
}
