/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef YUDI_TEST_IOKIT_IOLIB_H
#define YUDI_TEST_IOKIT_IOLIB_H
#include <cstdint>
extern "C" void IOLog(const char *format, ...);
extern "C" void IODelay(uint32_t microseconds);
extern "C" void IOSleep(uint32_t milliseconds);
#endif
