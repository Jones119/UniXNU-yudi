/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Shared in-process fake device tree for the GMU31 XNU platform glue host
 * tests. NOT XNU and NOT hardware evidence: it implements only the IOKit
 * surface yudi_gmu31_platform_xnu.cpp uses (fromPath, getProperty,
 * getChildIterator, OSData bytes, gIODTPlane) over static storage.
 *
 * One translation unit per test binary; the caller supplies IOLog and
 * PE_parse_boot_argn, which differ per test (line capture vs silence). */
#ifndef YUDI_TEST_GMU31_XNU_FAKE_TREE_H
#define YUDI_TEST_GMU31_XNU_FAKE_TREE_H

#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSIterator.h>

#include <stdint.h>
#include <string.h>

namespace fake_adt {

constexpr unsigned kMaxNodes = 8u;
constexpr unsigned kMaxProps = 8u;
constexpr unsigned kMaxChildren = 6u;
constexpr unsigned kPoolBytes = 4096u;
constexpr uint32_t kArmIoSize = 0x40000000u;

class FakeData : public OSData {
public:
    const void *bytes = nullptr;
    size_t length = 0;
    const void *getBytesNoCopy() const override { return bytes; }
    size_t getLength() const override { return length; }
};

struct Prop {
    const char *name;
    FakeData data;
};

struct Node {
    Prop props[kMaxProps];
    unsigned prop_count;
    int children[kMaxChildren];
    unsigned child_count;
};

static Node gNodes[kMaxNodes];
static IORegistryEntry gEntries[kMaxNodes];
static unsigned gNodeCount;
static uint8_t gPool[kPoolBytes];
static unsigned gPoolUsed;

class FakeIterator : public OSIterator {
public:
    unsigned index = 0;
    int node = -1;
    OSObject *getNextObject() override
    {
        if (node < 0 || (unsigned)node >= gNodeCount) return nullptr;
        const Node &n = gNodes[node];
        if (index >= n.child_count) return nullptr;
        return &gEntries[n.children[index++]];
    }
};

static FakeIterator gIterators[kMaxNodes];

inline int node_index(const IORegistryEntry *entry)
{
    for (unsigned i = 0; i < gNodeCount; ++i) {
        if (&gEntries[i] == entry) return (int)i;
    }
    return -1;
}

inline bool add_prop(int node, const char *name, const void *bytes, size_t length)
{
    Node &n = gNodes[node];
    if (n.prop_count >= kMaxProps || gPoolUsed + length > kPoolBytes)
        return false;
    void *copy = gPool + gPoolUsed;
    memcpy(copy, bytes, length);
    gPoolUsed += (unsigned)length;
    n.props[n.prop_count].name = name;
    n.props[n.prop_count].data.bytes = copy;
    n.props[n.prop_count].data.length = length;
    ++n.prop_count;
    return true;
}

inline bool add_cells(int node, const char *name, const uint32_t *cells,
                      unsigned count)
{
    uint8_t bytes[16 * 4];
    if (count > 16u) return false;
    for (unsigned i = 0; i < count; ++i)
        for (unsigned w = 0; w < 4u; ++w)
            bytes[i * 4u + w] = (uint8_t)((cells[i] >> (w * 8u)) & 0xffu);
    return add_prop(node, name, bytes, (size_t)count * 4u);
}

/* ADT strings keep their NUL terminators; the parser reads either form. */
inline bool add_strings(int node, const char *name, const char *text,
                        size_t length)
{
    return add_prop(node, name, text, length);
}

inline bool add_reg(int node, uint64_t base, uint64_t size)
{
    uint8_t bytes[16];
    for (unsigned w = 0; w < 8u; ++w) {
        bytes[w] = (uint8_t)((base >> (w * 8u)) & 0xffu);
        bytes[8u + w] = (uint8_t)((size >> (w * 8u)) & 0xffu);
    }
    return add_prop(node, "reg", bytes, sizeof(bytes));
}

inline bool add_ranges(int node)
{
    const uint64_t ranges[3] = { 0u, 0u, kArmIoSize };
    uint8_t bytes[24];
    for (unsigned i = 0; i < 3u; ++i)
        for (unsigned w = 0; w < 8u; ++w)
            bytes[i * 8u + w] = (uint8_t)((ranges[i] >> (w * 8u)) & 0xffu);
    return add_prop(node, "ranges", bytes, sizeof(bytes));
}

inline int new_node(int parent)
{
    if (gNodeCount >= kMaxNodes) return -1;
    int index = (int)gNodeCount++;
    gNodes[index] = Node();
    if (parent >= 0) {
        Node &p = gNodes[parent];
        if (p.child_count >= kMaxChildren) return -1;
        p.children[p.child_count++] = index;
    }
    return index;
}

} // namespace fake_adt

/* Fake IOKit implementation used by yudi_gmu31_platform_xnu.cpp. These are
 * global on purpose: the glue resolves them with C++ linkage. */
IORegistryPlane *gIODTPlane;

const void *OSData::getBytesNoCopy() const
{
    return nullptr;
}

size_t OSData::getLength() const
{
    return 0u;
}

OSObject *OSIterator::getNextObject()
{
    return nullptr;
}

IORegistryEntry *IORegistryEntry::fromPath(const char *, const IORegistryPlane *)
{
    if (fake_adt::gNodeCount == 0u) return nullptr;
    return &fake_adt::gEntries[0];
}

OSObject *IORegistryEntry::getProperty(const char *name) const
{
    int index = fake_adt::node_index(this);
    if (index < 0 || !name) return nullptr;
    const fake_adt::Node &n = fake_adt::gNodes[index];
    for (unsigned i = 0; i < n.prop_count; ++i) {
        if (strcmp(n.props[i].name, name) == 0)
            return const_cast<fake_adt::FakeData *>(&n.props[i].data);
    }
    return nullptr;
}

OSIterator *IORegistryEntry::getChildIterator(const IORegistryPlane *)
{
    int index = fake_adt::node_index(this);
    if (index < 0) return nullptr;
    fake_adt::gIterators[index].index = 0u;
    fake_adt::gIterators[index].node = index;
    return &fake_adt::gIterators[index];
}

#endif
