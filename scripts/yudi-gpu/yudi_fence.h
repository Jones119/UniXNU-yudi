/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* CPU-observed timestamp fence for a CP-written 32-bit sequence.
 *
 * The CP writes the submission number to a dword in owned, device-mapped
 * memory.  The CPU invalidates that line before every read and treats the
 * value as a wrapping sequence.  Waiting is polling-only: no IRQ, scheduler
 * or allocation is involved.  A timeout is a normal negative result and does
 * not poison; an I/O/cache failure does, because the observed value is then
 * untrustworthy.
 */
#ifndef YUDI_FENCE_H
#define YUDI_FENCE_H

#include <stdint.h>

#include "yudi_gpu_bo.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    void *cookie;
    uint64_t (*now_us)(void *cookie);
} YudiFenceClock;

typedef enum {
    YUDI_FENCE_COMPLETE = 0,
    YUDI_FENCE_TIMEOUT = 1,
    YUDI_FENCE_POISONED = 2,
    YUDI_FENCE_INVALID = 3
} YudiFenceStatus;

typedef struct {
    YudiGpuBo *page;   /* mapped fence page */
    uint32_t offset;   /* byte offset of the timestamp dword */
    uint32_t target;
    uint32_t observed;
    uint32_t waits;
    uint32_t timeouts;
    unsigned armed;
    unsigned poisoned;
} YudiFence;

/* page must already be mapped; offset is 4-byte aligned and leaves room for
 * one dword. */
int yudi_fence_init(YudiFence *fence, YudiGpuBo *page, uint32_t offset);

/* Arm a new target.  Zero is reserved for "no fence". */
int yudi_fence_arm(YudiFence *fence, uint32_t target);

/* Invalidate and read the CP-written value without waiting. */
int yudi_fence_value(YudiFence *fence, uint32_t *value);

/* Poll until target is observed or timeout_us elapses.  The observation
 * count is deterministic:
 *   - clock == NULL: read once, then return COMPLETE or TIMEOUT;
 *   - clock != NULL and timeout_us == 0: read once; if the target is not
 *     reached, return TIMEOUT immediately without calling the clock again
 *     to extend the wait;
 *   - clock != NULL and timeout_us > 0: read once, then poll according to
 *     clock until the target is reached or the timeout expires.
 * timeout_us is unused when clock == NULL. */
YudiFenceStatus yudi_fence_wait(YudiFence *fence, const YudiFenceClock *clock,
                                uint32_t timeout_us, uint32_t *observed);

/* Observe an earlier fence without arming this object; only a value that
 * reaches target counts as complete.  It uses the same single-read versus
 * timed-polling rules as yudi_fence_wait(). */
YudiFenceStatus yudi_fence_observe(YudiFence *fence, uint32_t target,
                                   const YudiFenceClock *clock,
                                   uint32_t timeout_us, uint32_t *observed);

#ifdef __cplusplus
}
#endif
#endif
