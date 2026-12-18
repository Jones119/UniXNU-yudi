/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host-only compile stub for yudi_stage40_platform_xnu.cpp. NOT real XNU. */
#ifndef YUDI_STAGE40_STUB_IODEVICETREESUPPORT_H
#define YUDI_STAGE40_STUB_IODEVICETREESUPPORT_H
#include <stddef.h>

class OSObject {
public:
    virtual ~OSObject() {}
    virtual void retain() {}
    virtual void release() {}
};

class OSData;
class OSIterator;
struct IORegistryPlane;

extern IORegistryPlane *gIODTPlane;

class IORegistryEntry : public OSObject {
public:
    static IORegistryEntry *fromPath(const char *, const IORegistryPlane *);
    OSObject *getProperty(const char *) const;
    OSIterator *getChildIterator(const IORegistryPlane *);
};

#define OSDynamicCast(type, object) (static_cast<type *>(object))
#endif
