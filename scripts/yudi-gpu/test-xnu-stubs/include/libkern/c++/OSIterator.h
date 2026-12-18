/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host-only compile stub for yudi_stage40_platform_xnu.cpp. NOT real XNU. */
#ifndef YUDI_STAGE40_STUB_OSITERATOR_H
#define YUDI_STAGE40_STUB_OSITERATOR_H
#include <IOKit/IODeviceTreeSupport.h>

class OSIterator : public OSObject {
public:
    virtual OSObject *getNextObject();
};
#endif
