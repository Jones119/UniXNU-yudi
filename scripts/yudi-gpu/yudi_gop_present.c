/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_gop_present.h"

static void gop_zero(void *destination, unsigned bytes)
{
    uint8_t *p = (uint8_t *)destination;
    for (unsigned i = 0; i < bytes; ++i) p[i] = 0;
}

static int gop_ranges_overlap(uint64_t a_address, uint64_t a_bytes,
                              uint64_t b_address, uint64_t b_bytes)
{
    uint64_t a_end, b_end;
    if (a_bytes == 0u || b_bytes == 0u) return 0;
    if (a_address > UINT64_MAX - a_bytes) return 1;
    if (b_address > UINT64_MAX - b_bytes) return 1;
    a_end = a_address + a_bytes;
    b_end = b_address + b_bytes;
    return a_address < b_end && b_address < a_end;
}

static int gop_backend_check(const YudiGopBackend *backend)
{
    if (!backend) return YUDI_GOP_ERR_NO_BACKEND;
    if (backend->magic != YUDI_GOP_BACKEND_MAGIC ||
        backend->version != YUDI_GOP_BACKEND_VERSION ||
        backend->struct_size != (uint32_t)sizeof(*backend) ||
        backend->reserved != 0u)
        return YUDI_GOP_ERR_NO_BACKEND;
    if (!backend->copy || !backend->complete) return YUDI_GOP_ERR_NO_BACKEND;
    return YUDI_GOP_OK;
}

static int gop_presenter_valid(const YudiGopPresenter *presenter)
{
    return presenter && presenter->magic == YUDI_GOP_PRESENT_MAGIC &&
           presenter->version == YUDI_GOP_PRESENT_VERSION;
}

int yudi_gop_mode_check(const YudiGopMode *mode)
{
    uint64_t row_bytes;
    if (!mode) return YUDI_GOP_ERR_INPUT;
    if (mode->version != YUDI_GOP_PRESENT_VERSION ||
        mode->format != YUDI_GOP_FORMAT_BGRA8888 || mode->reserved != 0u)
        return YUDI_GOP_ERR_MODE;
    if (mode->width == 0u || mode->width > YUDI_GOP_MAX_DIM ||
        mode->height == 0u || mode->height > YUDI_GOP_MAX_DIM)
        return YUDI_GOP_ERR_MODE;
    row_bytes = (uint64_t)mode->width * 4u;
    if (mode->stride < row_bytes || (mode->stride & 3u) != 0u)
        return YUDI_GOP_ERR_MODE;
    if (mode->height != 0u && mode->stride > UINT64_MAX / mode->height)
        return YUDI_GOP_ERR_MODE;
    if (mode->bytes < mode->stride * mode->height)
        return YUDI_GOP_ERR_MODE;
    if ((mode->bytes & (YUDI_GOP_PAGE_BYTES - 1u)) != 0u)
        return YUDI_GOP_ERR_MODE;
    if ((mode->address & (YUDI_GOP_PAGE_BYTES - 1u)) != 0u)
        return YUDI_GOP_ERR_MODE;
    if (mode->address > UINT64_MAX - mode->bytes)
        return YUDI_GOP_ERR_MODE;
    return YUDI_GOP_OK;
}

int yudi_gop_frame_check(const YudiGopMode *mode, const YudiGopFrame *frame)
{
    uint64_t row_bytes;
    int status = yudi_gop_mode_check(mode);
    if (status != YUDI_GOP_OK) return YUDI_GOP_ERR_MODE;
    if (!frame) return YUDI_GOP_ERR_INPUT;
    if (frame->format != mode->format || frame->width != mode->width ||
        frame->height != mode->height)
        return YUDI_GOP_ERR_FRAME;
    if (frame->flags != 0u || frame->reserved != 0u ||
        frame->source_id == 0u || frame->fence_target == 0u)
        return YUDI_GOP_ERR_FRAME;
    row_bytes = (uint64_t)frame->width * 4u;
    if (frame->stride < row_bytes || (frame->stride & 3u) != 0u)
        return YUDI_GOP_ERR_FRAME;
    if (frame->height != 0u && frame->stride > UINT64_MAX / frame->height)
        return YUDI_GOP_ERR_FRAME;
    if (frame->bytes < frame->stride * frame->height)
        return YUDI_GOP_ERR_FRAME;
    if ((frame->bytes & (YUDI_GOP_PAGE_BYTES - 1u)) != 0u)
        return YUDI_GOP_ERR_FRAME;
    if ((frame->address & (YUDI_GOP_PAGE_BYTES - 1u)) != 0u)
        return YUDI_GOP_ERR_FRAME;
    if (frame->address > UINT64_MAX - frame->bytes)
        return YUDI_GOP_ERR_FRAME;
    if (gop_ranges_overlap(frame->address, frame->bytes, mode->address,
                           mode->bytes))
        return YUDI_GOP_ERR_OVERLAP;
    return YUDI_GOP_OK;
}

int yudi_gop_present_open(YudiGopPresenter *presenter,
                          const YudiGopMode *mode,
                          const YudiGopBackend *backend,
                          const YudiGpuStage9Gate *gate)
{
    int status;
    if (!presenter || !mode || !gate) return YUDI_GOP_ERR_INPUT;
    if (!yudi_stage9_gate_domain(gate, YUDI_STAGE9_DOMAIN_PRESENT))
        return YUDI_GOP_ERR_AUTH;
    status = yudi_gop_mode_check(mode);
    if (status != YUDI_GOP_OK) return status;
    status = gop_backend_check(backend);
    if (status != YUDI_GOP_OK) return status;
    /* A stamped presenter is terminal; zero-initialize a new object. */
    if (presenter->magic == YUDI_GOP_PRESENT_MAGIC)
        return YUDI_GOP_ERR_STATE;
    gop_zero(presenter, (unsigned)sizeof(*presenter));
    presenter->magic = YUDI_GOP_PRESENT_MAGIC;
    presenter->version = YUDI_GOP_PRESENT_VERSION;
    presenter->state = YUDI_GOP_STATE_OPEN;
    presenter->enabled = 0u;
    presenter->front = 0u;
    presenter->back = 1u;
    presenter->mode = *mode;
    presenter->backend = backend;
    presenter->gate = gate;
    return YUDI_GOP_OK;
}

int yudi_gop_present_enable(YudiGopPresenter *presenter)
{
    if (!presenter) return YUDI_GOP_ERR_INPUT;
    if (!gop_presenter_valid(presenter)) return YUDI_GOP_ERR_STATE;
    if (presenter->state != YUDI_GOP_STATE_OPEN || presenter->retained)
        return YUDI_GOP_ERR_STATE;
    if (!presenter->gate ||
        !yudi_stage9_gate_domain(presenter->gate, YUDI_STAGE9_DOMAIN_PRESENT))
        return YUDI_GOP_ERR_AUTH;
    if (presenter->enabled) return YUDI_GOP_ERR_STATE;
    if (!presenter->backend) return YUDI_GOP_ERR_NO_BACKEND;
    presenter->enabled = 1u;
    return YUDI_GOP_OK;
}

int yudi_gop_present_disable(YudiGopPresenter *presenter)
{
    if (!presenter) return YUDI_GOP_ERR_INPUT;
    if (!gop_presenter_valid(presenter)) return YUDI_GOP_ERR_STATE;
    if (presenter->state != YUDI_GOP_STATE_OPEN) return YUDI_GOP_ERR_STATE;
    if (presenter->pending) return YUDI_GOP_ERR_BUSY;
    presenter->enabled = 0u;
    return YUDI_GOP_OK;
}

int yudi_gop_present_submit(YudiGopPresenter *presenter,
                            const YudiGopFrame *frame, uint32_t *out_sequence)
{
    uint32_t slot, other;
    int status;
    if (!presenter || !frame || !out_sequence) return YUDI_GOP_ERR_INPUT;
    *out_sequence = 0u;
    if (!gop_presenter_valid(presenter)) return YUDI_GOP_ERR_STATE;
    if (presenter->state != YUDI_GOP_STATE_OPEN || presenter->retained)
        return YUDI_GOP_ERR_STATE;
    if (!presenter->gate ||
        !yudi_stage9_gate_domain(presenter->gate, YUDI_STAGE9_DOMAIN_PRESENT))
        return YUDI_GOP_ERR_AUTH;
    if (!presenter->enabled) return YUDI_GOP_ERR_STATE;
    if (presenter->pending) return YUDI_GOP_ERR_BUSY;
    if (!presenter->backend) return YUDI_GOP_ERR_NO_BACKEND;
    status = yudi_gop_frame_check(&presenter->mode, frame);
    if (status != YUDI_GOP_OK) return status;
    slot = presenter->back;
    other = 1u - slot;
    if (presenter->have_front &&
        gop_ranges_overlap(frame->address, frame->bytes,
                           presenter->slots[other].address,
                           presenter->slots[other].bytes))
        return YUDI_GOP_ERR_OVERLAP;
    if (presenter->issued_sequence == UINT64_MAX)
        return YUDI_GOP_ERR_STATE;
    presenter->slots[slot] = *frame;
    presenter->pending_slot = slot;
    presenter->pending_sequence = presenter->issued_sequence + 1u;
    presenter->pending_fence = frame->fence_target;
    presenter->issued_sequence = presenter->pending_sequence;
    presenter->pending = 1u;
    ++presenter->write_count;
    if (presenter->backend->copy(presenter->backend->cookie, frame,
                                 &presenter->mode) != 0) {
        presenter->pending = 0u;
        presenter->pending_fence = 0u;
        presenter->retained = 1u;
        presenter->state = YUDI_GOP_STATE_FAILED;
        return YUDI_GOP_ERR_IO;
    }
    *out_sequence = presenter->pending_sequence;
    return YUDI_GOP_OK;
}

int yudi_gop_present_complete(YudiGopPresenter *presenter, uint64_t sequence,
                              uint32_t status, uint64_t observed_fence)
{
    uint32_t slot;
    if (!presenter) return YUDI_GOP_ERR_INPUT;
    if (!gop_presenter_valid(presenter)) return YUDI_GOP_ERR_STATE;
    if (presenter->state != YUDI_GOP_STATE_OPEN || presenter->retained)
        return YUDI_GOP_ERR_STATE;
    if (!presenter->gate ||
        !yudi_stage9_gate_domain(presenter->gate, YUDI_STAGE9_DOMAIN_PRESENT))
        return YUDI_GOP_ERR_AUTH;
    if (!presenter->pending) return YUDI_GOP_ERR_STATE;
    if (sequence != presenter->pending_sequence) return YUDI_GOP_ERR_STALE;
    if (status != 0u) {
        /* A failed GPU completion is terminal for this presenter: drop the
         * pending frame, retain the object and never flip or retry. */
        presenter->pending = 0u;
        presenter->pending_fence = 0u;
        presenter->retained = 1u;
        presenter->state = YUDI_GOP_STATE_FAILED;
        return YUDI_GOP_ERR_IO;
    }
    if (observed_fence == 0u || observed_fence != presenter->pending_fence)
        return YUDI_GOP_ERR_FENCE;
    if (!presenter->backend) return YUDI_GOP_ERR_NO_BACKEND;
    if (presenter->backend->complete(presenter->backend->cookie, sequence,
                                     status) != 0) {
        presenter->retained = 1u;
        presenter->state = YUDI_GOP_STATE_FAILED;
        return YUDI_GOP_ERR_IO;
    }
    slot = presenter->pending_slot;
    presenter->front = slot;
    presenter->back = 1u - slot;
    presenter->have_front = 1u;
    presenter->last_sequence = sequence;
    presenter->pending = 0u;
    presenter->pending_fence = 0u;
    ++presenter->completed_count;
    return YUDI_GOP_OK;
}

int yudi_gop_present_abort(YudiGopPresenter *presenter)
{
    if (!presenter) return YUDI_GOP_ERR_INPUT;
    if (!gop_presenter_valid(presenter)) return YUDI_GOP_ERR_STATE;
    if (presenter->state != YUDI_GOP_STATE_OPEN) return YUDI_GOP_ERR_STATE;
    if (!presenter->pending) return YUDI_GOP_ERR_STATE;
    presenter->pending = 0u;
    presenter->pending_fence = 0u;
    presenter->pending_sequence = 0u;
    presenter->pending_slot = 0u;
    return YUDI_GOP_OK;
}

int yudi_gop_present_close(YudiGopPresenter *presenter)
{
    if (!presenter) return YUDI_GOP_ERR_INPUT;
    if (!gop_presenter_valid(presenter)) return YUDI_GOP_ERR_STATE;
    if (presenter->retained) return YUDI_GOP_ERR_RETAINED;
    if (presenter->state != YUDI_GOP_STATE_OPEN) return YUDI_GOP_ERR_STATE;
    if (presenter->pending) return YUDI_GOP_ERR_BUSY;
    presenter->enabled = 0u;
    presenter->state = YUDI_GOP_STATE_CLOSED;
    presenter->backend = 0;
    presenter->gate = 0;
    return YUDI_GOP_OK;
}

unsigned yudi_gop_present_ready(const YudiGopPresenter *presenter)
{
    if (!gop_presenter_valid(presenter)) return 0u;
    return presenter->state == YUDI_GOP_STATE_OPEN && presenter->enabled &&
                   !presenter->retained
               ? 1u
               : 0u;
}

uint32_t yudi_gop_present_write_count(const YudiGopPresenter *presenter)
{
    if (!gop_presenter_valid(presenter)) return 0u;
    return presenter->write_count;
}
