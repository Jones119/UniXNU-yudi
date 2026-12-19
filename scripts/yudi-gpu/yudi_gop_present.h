/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stage 9 GPU -> GOP presentation contract: surface/framebuffer handoff,
 * geometry/format checks and a two-slot flip lifecycle. No pixels are written
 * by this module: the only write is a caller-supplied copy callback, and it is
 * reachable only with YUDI_STAGE9_DOMAIN_PRESENT plus a complete backend. The
 * production configuration has no backend and therefore no write path.
 *
 * The existing CPU/GOP path (SweetFramebuffer.cpp and
 * build-gop-legacy-display.py) is unchanged and remains the reference display.
 * This contract describes the handoff a future GPU presenter must satisfy; it
 * does not replace, wrap or initialize that path.
 */
#ifndef YUDI_GOP_PRESENT_H
#define YUDI_GOP_PRESENT_H

#include <stdint.h>

#include "yudi_stage9_authority.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_GOP_PRESENT_MAGIC UINT32_C(0x59394750) /* "Y9GP" */
#define YUDI_GOP_PRESENT_VERSION 1u
#define YUDI_GOP_BACKEND_MAGIC UINT32_C(0x59394752) /* "Y9GR" */
#define YUDI_GOP_BACKEND_VERSION 1u

/* Only the format the existing GOP path publishes. */
#define YUDI_GOP_FORMAT_BGRA8888 1u
/* Offline sanity bound, not a panel geometry claim. */
#define YUDI_GOP_MAX_DIM 16384u
#define YUDI_GOP_PAGE_BYTES 4096u
#define YUDI_GOP_SLOTS 2u

enum {
    YUDI_GOP_OK = 0,
    YUDI_GOP_ERR_INPUT = -530,
    YUDI_GOP_ERR_AUTH = -531,
    YUDI_GOP_ERR_STATE = -532,
    YUDI_GOP_ERR_MODE = -533,
    YUDI_GOP_ERR_FRAME = -534,
    YUDI_GOP_ERR_OVERLAP = -535,
    YUDI_GOP_ERR_NO_BACKEND = -536,
    YUDI_GOP_ERR_IO = -537,
    YUDI_GOP_ERR_STALE = -538,
    YUDI_GOP_ERR_RETAINED = -539,
    YUDI_GOP_ERR_BUSY = -540,
    YUDI_GOP_ERR_FENCE = -541
};

enum {
    YUDI_GOP_STATE_CLOSED = 0,
    YUDI_GOP_STATE_OPEN = 1,
    YUDI_GOP_STATE_FAILED = 2
};

typedef struct {
    uint32_t version;
    uint32_t format;
    uint32_t width;
    uint32_t height;
    uint32_t reserved;
    uint64_t address; /* firmware scanout base */
    uint64_t stride;  /* bytes per row */
    uint64_t bytes;   /* whole scanout extent */
} YudiGopMode;

typedef struct {
    uint64_t address;
    uint64_t bytes;
    uint64_t stride;
    uint64_t fence_target;
    uint32_t width;
    uint32_t height;
    uint32_t format;
    uint32_t source_id; /* kernel generation, never a recyclable address */
    uint32_t flags;     /* must stay 0 until documented */
    uint32_t reserved;
} YudiGopFrame;

/* Caller-supplied presenter backend. copy is the only pixel write; complete
 * retires the swap after the GPU fence was observed.
 *
 * Lifetime: the backend and its cookie are caller-owned and must stay valid
 * until yudi_gop_present_close() returns (or the presenter is abandoned). The
 * presenter stores the pointer without copying. */
typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t struct_size;
    uint32_t reserved;
    void *cookie;
    int (*copy)(void *cookie, const YudiGopFrame *frame,
                const YudiGopMode *mode);
    int (*complete)(void *cookie, uint64_t sequence, uint32_t status);
} YudiGopBackend;

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t state;
    uint32_t enabled;
    uint32_t front;
    uint32_t back;
    uint32_t have_front;
    uint32_t pending;
    uint32_t retained;
    uint32_t write_count;
    uint32_t completed_count;
    uint32_t reserved;
    uint64_t issued_sequence;
    uint64_t last_sequence;
    uint64_t pending_sequence;
    uint64_t pending_fence;
    uint32_t pending_slot;
    uint32_t pending_reserved;
    YudiGopMode mode;
    YudiGopFrame slots[YUDI_GOP_SLOTS];
    const YudiGopBackend *backend;
    const YudiGpuStage9Gate *gate;
} YudiGopPresenter;

_Static_assert(sizeof(YudiGopMode) == 48u, "GOP mode size");
_Static_assert(sizeof(YudiGopFrame) == 56u, "GOP frame size");

/* Geometry and range checks; both never touch a pointer-sized buffer. */
int yudi_gop_mode_check(const YudiGopMode *mode);
int yudi_gop_frame_check(const YudiGopMode *mode, const YudiGopFrame *frame);

/* Opens the contract but leaves it disabled. The caller must zero-initialize
 * the presenter first: a stamped presenter is terminal. Requires PRESENT
 * authorization, a valid mode and a backend with both callbacks. No callback
 * runs here. The gate is caller-owned and must outlive the presenter. */
int yudi_gop_present_open(YudiGopPresenter *presenter,
                          const YudiGopMode *mode,
                          const YudiGopBackend *backend,
                          const YudiGpuStage9Gate *gate);

/* Enabling is a second explicit step and re-checks PRESENT authorization. */
int yudi_gop_present_enable(YudiGopPresenter *presenter);
int yudi_gop_present_disable(YudiGopPresenter *presenter);

/* Copies into the back slot. Success only means the backend accepted one
 * copy; the front slot is unchanged until completion. */
int yudi_gop_present_submit(YudiGopPresenter *presenter,
                            const YudiGopFrame *frame,
                            uint32_t *out_sequence);

/* Requires the exact pending sequence, status 0 and the observed GPU fence.
 * A nonzero status is terminal: the pending frame is dropped, the presenter is
 * retained and no flip or retry is possible. */
int yudi_gop_present_complete(YudiGopPresenter *presenter, uint64_t sequence,
                              uint32_t status, uint64_t observed_fence);

/* Drops a pending frame without flipping the front slot. */
int yudi_gop_present_abort(YudiGopPresenter *presenter);

int yudi_gop_present_close(YudiGopPresenter *presenter);

/* Contract readiness and diagnostic counter. Both are offline facts only. */
unsigned yudi_gop_present_ready(const YudiGopPresenter *presenter);
uint32_t yudi_gop_present_write_count(const YudiGopPresenter *presenter);

#ifdef __cplusplus
}
#endif
#endif
