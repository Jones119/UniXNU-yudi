/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host-only power probe kernel stubs. Not compiled into the device archive. */
#ifndef YUDI_POWER_TEST_IOLIB_H
#define YUDI_POWER_TEST_IOLIB_H
#include <stdint.h>
#include <mach/kern_return.h>

#ifdef __cplusplus
extern "C" {
#endif
void IOLog(const char *format, ...);
void IODelay(uint32_t microseconds);
void IOSleep(uint32_t milliseconds);
#ifdef __cplusplus
}
#endif
#endif
