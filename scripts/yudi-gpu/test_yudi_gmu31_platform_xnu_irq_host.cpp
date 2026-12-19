/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test for the GMU31 ADT provider's interrupt specifier parsing.
 *
 * Drives the real yudi_gmu31_platform_xnu.cpp over an in-process fake device
 * tree. The board GIC declares #interrupt-cells = 4, so the ADT carries
 * <type number flags 0> entries; the 3-cell <type number flags> and bare
 * 1-cell forms must stay accepted, and a names list containing an empty slot
 * is refused. Each case differs only in the GMU
 * "interrupts"/"interrupt-names" properties, and the observed result is the
 * fixed validator code the provider reports:
 *
 *   -12 owner-not-ready: every fact before the owner gate parsed, including
 *       the GMU/GMU-HFI/GPU SPI numbers (305/304/300). This is the only
 *       reachable "parsed" state, because no owner reports ready.
 *    -9 irq-mismatch: the named entry was found but is not the recorded SPI.
 *    -8 irq-missing: stage5 could not attribute the HFI interrupt.
 *    -2 core error with core_error -6 (irq-missing): the v1 record never saw a
 *       GMU interrupt, so the specifier was rejected.
 *
 * NOT real XNU and NOT hardware evidence: the IOKit surface below is a
 * synthetic tree, no MMIO, no CM3/HFI access, no eligibility change. */
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSIterator.h>
#include <pexpert/pexpert.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "yudi_gmu31_platform.h"
#include "yudi_gmu31_stage5.h"
#include "yudi_gmu_platform.h"

extern "C" int yudi_gmu31_xnu_platform_status(
    const YudiGmu31PlatformStatus **out_status);
extern "C" int yudi_gmu31_xnu_platform_stage5_status(
    const YudiGmu31Stage5Status **out_status);

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)

namespace {

constexpr unsigned kMaxNodes = 6u;
constexpr unsigned kMaxProps = 8u;
constexpr unsigned kMaxChildren = 5u;
constexpr unsigned kPoolBytes = 4096u;
constexpr uint32_t kArmIoSize = 0x40000000u;

/* Board windows recorded from the decoded stock FDT. */
constexpr uint64_t kGpuBase = YUDI_GMU_PLATFORM_GPU_BASE;
constexpr uint64_t kGpuSize = YUDI_GMU_PLATFORM_GPU_SIZE;
constexpr uint64_t kGmuBase = YUDI_GMU_PLATFORM_GMU_BASE;
constexpr uint64_t kGmuSize = YUDI_GMU_PLATFORM_GMU_SIZE;

const char kFirmwareName[] = "gmu_gen70000.bin";
const char kClockNames[] = "gmu_clk\0cxo_clk\0axi_clk\0memnoc_clk"
                           "\0ahb_clk\0hub_clk\0apb_pclk";
const char kPowerNames[] = "vddcx\0vdd";
const char kGpuIrqName[] = "kgsl_3d0_irq";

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

Node gNodes[kMaxNodes];
IORegistryEntry gEntries[kMaxNodes];
unsigned gNodeCount;
uint8_t gPool[kPoolBytes];
unsigned gPoolUsed;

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

FakeIterator gIterators[kMaxNodes];

int node_index(const IORegistryEntry *entry)
{
    for (unsigned i = 0; i < gNodeCount; ++i) {
        if (&gEntries[i] == entry) return (int)i;
    }
    return -1;
}

bool add_prop(int node, const char *name, const void *bytes, size_t length)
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

bool add_cells(int node, const char *name, const uint32_t *cells,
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
bool add_strings(int node, const char *name, const char *text, size_t length)
{
    return add_prop(node, name, text, length);
}

bool add_reg(int node, uint64_t base, uint64_t size)
{
    uint8_t bytes[16];
    for (unsigned w = 0; w < 8u; ++w) {
        bytes[w] = (uint8_t)((base >> (w * 8u)) & 0xffu);
        bytes[8u + w] = (uint8_t)((size >> (w * 8u)) & 0xffu);
    }
    return add_prop(node, "reg", bytes, sizeof(bytes));
}

int new_node(int parent)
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

/* One GMU interrupt layout per case. */
struct Case {
    const char *name;
    const uint32_t *gmu_cells;
    unsigned gmu_cell_count;
    const char *gmu_names; /* nullptr: no interrupt-names property */
    size_t gmu_names_len;
    const uint32_t *gpu_cells;
    unsigned gpu_cell_count;
    int expect_stage5_error;
    int expect_core_error;
};

const uint32_t kCells4HfiGmu[8] = { 0u, 304u, 4u, 0u, 0u, 305u, 4u, 0u };
const uint32_t kCells4GmuHfi[8] = { 0u, 305u, 4u, 0u, 0u, 304u, 4u, 0u };
const uint32_t kCells4Three[12] = { 0u, 304u, 4u, 0u, 0u, 305u, 4u, 0u,
                                    0u, 306u, 4u, 0u };
const uint32_t kCells4One[4] = { 0u, 305u, 4u, 0u };
const uint32_t kCells4TypeNonSpi[8] = { 0u, 304u, 4u, 0u, 1u, 305u, 4u, 0u };
const uint32_t kCells4FlagNonZero[8] = { 0u, 304u, 4u, 0u, 0u, 305u, 4u, 1u };
const uint32_t kCells3HfiGmu[6] = { 0u, 304u, 4u, 0u, 305u, 4u };
const uint32_t kCells1HfiGmu[2] = { 304u, 305u };
const uint32_t kCells4Gpu[4] = { 0u, 300u, 4u, 0u };
const uint32_t kCells3Gpu[3] = { 0u, 300u, 4u };
const uint32_t kCells1Gpu[1] = { 300u };

const char kNamesHfiGmu[] = "hfi\0gmu\0";
const char kNamesGmuHfi[] = "gmu\0hfi\0";
/* Empty slot between the two names. */
const char kNamesEmptySlot[] = "hfi\0\0gmu\0";

const Case kCases[] = {
    /* 4-cell <type number flags 0>: the board encoding. */
    { "cells4-hfi-gmu", kCells4HfiGmu, 8u, kNamesHfiGmu, sizeof(kNamesHfiGmu),
      kCells4Gpu, 4u, YUDI_GMU31_STAGE5_ERR_OWNER_NOT_READY,
      YUDI_GMU31_PLATFORM_OK },
    /* Name order decides the index; gmu is the first specifier here. Reading
     * a fixed slot or cell[0] would report 0 or 304 instead of 305. */
    { "cells4-gmu-first", kCells4GmuHfi, 8u, kNamesGmuHfi,
      sizeof(kNamesGmuHfi), kCells4Gpu, 4u,
      YUDI_GMU31_STAGE5_ERR_OWNER_NOT_READY, YUDI_GMU31_PLATFORM_OK },
    /* Same data with the names in the other order: the entry named "gmu" is
     * now 304, so the recorded-SPI check must reject it. This is the name
     * index misalignment regression. */
    { "cells4-names-swapped", kCells4GmuHfi, 8u, kNamesHfiGmu,
      sizeof(kNamesHfiGmu), kCells4Gpu, 4u,
      YUDI_GMU31_STAGE5_ERR_IRQ_MISMATCH, YUDI_GMU31_PLATFORM_OK },
    /* 3-cell <type number flags> and 1-cell forms stay accepted. */
    { "cells3-hfi-gmu", kCells3HfiGmu, 6u, kNamesHfiGmu, sizeof(kNamesHfiGmu),
      kCells3Gpu, 3u, YUDI_GMU31_STAGE5_ERR_OWNER_NOT_READY,
      YUDI_GMU31_PLATFORM_OK },
    { "cells1-hfi-gmu", kCells1HfiGmu, 2u, kNamesHfiGmu, sizeof(kNamesHfiGmu),
      kCells1Gpu, 1u, YUDI_GMU31_STAGE5_ERR_OWNER_NOT_READY,
      YUDI_GMU31_PLATFORM_OK },
    /* A 4-cell entry that is not an SPI (type != 0) or carries a nonzero
     * fourth cell is rejected, not reinterpreted as several 1-cell values. */
    { "cells4-type-not-spi", kCells4TypeNonSpi, 8u, kNamesHfiGmu,
      sizeof(kNamesHfiGmu), kCells4Gpu, 4u, YUDI_GMU31_STAGE5_ERR_CORE,
      YUDI_GMU31_PLATFORM_ERR_IRQ_MISSING },
    { "cells4-flag-nonzero", kCells4FlagNonZero, 8u, kNamesHfiGmu,
      sizeof(kNamesHfiGmu), kCells4Gpu, 4u, YUDI_GMU31_STAGE5_ERR_CORE,
      YUDI_GMU31_PLATFORM_ERR_IRQ_MISSING },
    /* Three specifiers against two names has no integral width. */
    { "cells4-count-mismatch", kCells4Three, 12u, kNamesHfiGmu,
      sizeof(kNamesHfiGmu), kCells4Gpu, 4u, YUDI_GMU31_STAGE5_ERR_CORE,
      YUDI_GMU31_PLATFORM_ERR_IRQ_MISSING },
    /* Without interrupt-names only a single 1/3/4-cell specifier is usable.
     * That lone entry answers every name, so the HFI lookup reports 305 and
     * fails the recorded-SPI check instead of going missing. */
    { "cells4-no-names", kCells4One, 4u, nullptr, 0u, kCells4Gpu, 4u,
      YUDI_GMU31_STAGE5_ERR_IRQ_MISMATCH, YUDI_GMU31_PLATFORM_OK },
    { "cells1-no-names-multi", kCells1HfiGmu, 2u, nullptr, 0u, kCells1Gpu, 1u,
      YUDI_GMU31_STAGE5_ERR_CORE, YUDI_GMU31_PLATFORM_ERR_IRQ_MISSING },
    /* An empty name slot would shift every later index onto the wrong
     * specifier, so the list is refused instead of remapped. */
    { "cells4-empty-name-slot", kCells4HfiGmu, 8u, kNamesEmptySlot,
      sizeof(kNamesEmptySlot), kCells4Gpu, 4u, YUDI_GMU31_STAGE5_ERR_CORE,
      YUDI_GMU31_PLATFORM_ERR_IRQ_MISSING },
};

bool build_tree(const Case &c)
{
    int root = new_node(-1);
    int node;

    if (root < 0) return false;
    {
        const uint64_t ranges[3] = { 0u, 0u, kArmIoSize };
        uint8_t bytes[24];
        for (unsigned i = 0; i < 3u; ++i)
            for (unsigned w = 0; w < 8u; ++w)
                bytes[i * 8u + w] =
                    (uint8_t)((ranges[i] >> (w * 8u)) & 0xffu);
        if (!add_prop(root, "ranges", bytes, sizeof(bytes))) return false;
    }

    node = new_node(root);
    if (node < 0) return false;
    if (!add_strings(node, "unixnu,adt-name", "gpu", 3u)) return false;
    if (!add_reg(node, kGpuBase, kGpuSize)) return false;
    if (!add_cells(node, "interrupts", c.gpu_cells, c.gpu_cell_count))
        return false;
    if (!add_strings(node, "interrupt-names", kGpuIrqName,
                     sizeof(kGpuIrqName))) return false;

    node = new_node(root);
    if (node < 0) return false;
    if (!add_strings(node, "unixnu,adt-name", "gmu", 3u)) return false;
    if (!add_reg(node, kGmuBase, kGmuSize)) return false;
    if (!add_cells(node, "interrupts", c.gmu_cells, c.gmu_cell_count))
        return false;
    if (c.gmu_names &&
        !add_strings(node, "interrupt-names", c.gmu_names, c.gmu_names_len))
        return false;
    if (!add_strings(node, "firmware-name", kFirmwareName,
                     sizeof(kFirmwareName))) return false;
    if (!add_strings(node, "unixnu,clock-names", kClockNames,
                     sizeof(kClockNames))) return false;
    if (!add_strings(node, "unixnu,power-domain-names", kPowerNames,
                     sizeof(kPowerNames))) return false;

    node = new_node(root);
    if (node < 0) return false;
    if (!add_strings(node, "unixnu,adt-name", "gpu-rscc", 8u)) return false;
    if (!add_reg(node, YUDI_GMU31_STAGE5_RSCC_BASE, YUDI_GMU31_STAGE5_RSCC_SIZE))
        return false;

    node = new_node(root);
    if (node < 0) return false;
    if (!add_strings(node, "unixnu,adt-name", "gmu-pdc", 7u)) return false;
    if (!add_reg(node, YUDI_GMU31_STAGE5_PDC_BASE, YUDI_GMU31_STAGE5_PDC_SIZE))
        return false;

    node = new_node(root);
    if (node < 0) return false;
    if (!add_strings(node, "unixnu,adt-name", "gmu-ao", 6u)) return false;
    if (!add_reg(node, YUDI_GMU31_STAGE5_AO_BASE, YUDI_GMU31_STAGE5_AO_SIZE))
        return false;
    return true;
}

int run_case(const Case &c)
{
    const YudiGmu31Stage5Status *stage5 = nullptr;
    int rc;

    CHECK(build_tree(c));
    rc = yudi_gmu31_xnu_platform_stage5_status(&stage5);
    CHECK(stage5 != nullptr);
    CHECK(rc == c.expect_stage5_error);
    CHECK(stage5->error == c.expect_stage5_error);
    CHECK(stage5->core_error == c.expect_core_error);
    CHECK(stage5->prepared == 0u);
    return 0;
}

} // namespace

/* Fake IOKit implementation used by yudi_gmu31_platform_xnu.cpp. */
IORegistryPlane *gIODTPlane = nullptr;

extern "C" void IOLog(const char *, ...)
{
}

bool PE_parse_boot_argn(const char *, void *, int)
{
    return false;
}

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
    if (gNodeCount == 0u) return nullptr;
    return &gEntries[0];
}

OSObject *IORegistryEntry::getProperty(const char *name) const
{
    int index = node_index(this);
    if (index < 0 || !name) return nullptr;
    const Node &n = gNodes[index];
    for (unsigned i = 0; i < n.prop_count; ++i) {
        if (strcmp(n.props[i].name, name) == 0)
            return const_cast<FakeData *>(&n.props[i].data);
    }
    return nullptr;
}

OSIterator *IORegistryEntry::getChildIterator(const IORegistryPlane *)
{
    int index = node_index(this);
    if (index < 0) return nullptr;
    gIterators[index].index = 0u;
    gIterators[index].node = index;
    return &gIterators[index];
}

int main(void)
{
    unsigned failures = 0;
    unsigned ran = 0;

    for (const Case &c : kCases) {
        fflush(stdout);
        pid_t pid = fork();
        if (pid < 0) {
            fprintf(stderr, "fork failed for %s\n", c.name);
            return 1;
        }
        if (pid == 0) {
            int rc = run_case(c);
            fflush(stdout);
            fflush(stderr);
            _exit(rc);
        }
        int status = 0;
        if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) ||
            WEXITSTATUS(status) != 0) {
            fprintf(stderr, "FAIL: %s\n", c.name);
            ++failures;
        } else {
            printf("PASS: %s -> %s\n", c.name,
                   yudi_gmu31_stage5_error_name(c.expect_stage5_error));
        }
        ++ran;
    }
    if (failures) {
        fprintf(stderr, "%u/%u GMU31 interrupt specifier host cases failed\n",
                failures, ran);
        return 1;
    }
    printf("PASS: %u GMU31 interrupt specifier host cases\n", ran);
    return 0;
}
