/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host-only compile stub for yudi_stage40_platform_xnu.cpp. NOT real XNU. */
#ifndef YUDI_STAGE40_STUB_IOLIB_H
#define YUDI_STAGE40_STUB_IOLIB_H

extern "C" void IOLog(const char *format, ...);
/* Microsecond busy delay used by the CX enable glue. The host tests supply a
 * counting no-op so the requested delay sequence can be asserted. */
extern "C" void IODelay(unsigned microseconds);
#endif
