/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef YUDI_ICC_SAMPLER_XNU_H
#define YUDI_ICC_SAMPLER_XNU_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* 0 = apps only; 1 = apps plus explicitly authorized display. */
int yudi_icc_sampling_run(unsigned include_display);
#ifdef __cplusplus
}
#endif
#endif
