#ifndef YUDI_GX_H
#define YUDI_GX_H

#include "yudi_cx_power.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* yudi GX GDSC registers from the runtime FDT:
 * gdsc@3d9905c, domain-addr 3d99504, sw-reset 3d99058/3d99358/3d9958c. */
enum {
    YUDI_GX_GDSCR_OFFSET = 0x905c,
    YUDI_GX_DOMAIN_OFFSET = 0x9504,
    YUDI_GX_BCR_GX = 0x9058,
    YUDI_GX_BCR_ACD = 0x9358,
    YUDI_GX_BCR_GMEM = 0x958c
};

enum {
    YUDI_GX_POLL_LIMIT = 500,
    YUDI_GX_TIMEOUT_US = 1
};

enum {
    YUDI_GX_OK = 0,
    YUDI_GX_INVALID = -1,
    YUDI_GX_BUSY = -2,
    YUDI_GX_TIMEOUT = -3
};

typedef struct {
    uint32_t gdscr_original;
    uint32_t domain_original;
    unsigned hw_control;
    unsigned timed_out;
    unsigned enabled;
} YudiGxState;

/* Follow the stock gdsc-regulator sequence: reject HW control, pulse the three
 * BCRs, pulse GMEM_RESET, de-assert CLAMP_IO, clear SW_COLLAPSE, poll PWR_ON
 * for at most 500 us, then set RETAIN_FF_ENABLE. Writes are RMW; other bits are
 * preserved. No ICC/regulator/clock vote is performed by this module. */
int yudi_gx_enable(const YudiMmio *gpucc, YudiGxState *out);

/* Assert SW_COLLAPSE, poll PWR_ON low for at most 500 us, then assert
 * CLAMP_IO. The caller must have a successful enable state. */
int yudi_gx_disable(const YudiMmio *gpucc, YudiGxState *out);

#ifdef __cplusplus
}
#endif
#endif
