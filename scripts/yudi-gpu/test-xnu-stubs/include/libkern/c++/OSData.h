/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host-only compile stub for yudi_stage40_platform_xnu.cpp. NOT real XNU. */
#ifndef YUDI_STAGE40_STUB_OSDATA_H
#define YUDI_STAGE40_STUB_OSDATA_H
#include <IOKit/IODeviceTreeSupport.h>

class OSData : public OSObject {
public:
    virtual const void *getBytesNoCopy() const;
    virtual size_t getLength() const;
};
#endif
