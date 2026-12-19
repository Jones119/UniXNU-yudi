/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test for the real XNU RPMh/RSC MMIO backend (yudi_rpmh_xnu.cpp) over a
 * synthetic ADT tree and a synthetic DRV window.
 *
 * NOT real XNU and NOT hardware evidence: the IOKit surface is implemented
 * below over an in-process fake device tree, the mapped DRV window is plain
 * host memory, and time is virtual. The test proves the bind/error contract
 * (missing node, failed mapping, bad geometry, double bind, unbound execute),
 * that read32/write32 act on the mapped bytes, and that the bounded completion
 * wait refuses to report success on a busy TCS, a timeout, an incomplete ACK
 * mask or complete status bits without the driver IRQ. The ACK-success path
 * through the same transport is covered separately by
 * test_yudi_icc_commit_rpmh.c. No MMIO, RPMH send, DDR, CM3 or eligibility is
 * touched. */
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSIterator.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "yudi_cx_power.h"
#include "yudi_rpmh_xnu.h"

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)

namespace {

constexpr unsigned kMaxNodes = 8u;
constexpr unsigned kMaxProps = 8u;
constexpr unsigned kMaxChildren = 4u;
constexpr unsigned kPoolBytes = 4096u;
constexpr uint32_t kArmIoParentBase = 0x10000000u;
constexpr uint32_t kRscOffset = 0x1000u;
constexpr uint32_t kRscSize = 0x1000u;
constexpr uint32_t kDrvOffset = 0x8000u;
constexpr uint32_t kDrvSize = 0x4000u;
constexpr uint32_t kCmdDbOffset = 0x200000u;
constexpr uint32_t kCmdDbSize = 0x1000u;
constexpr uint32_t kCmdDbPhysical = kArmIoParentBase + kCmdDbOffset;
constexpr uint32_t kDrvPhysical = kArmIoParentBase + kDrvOffset;
constexpr unsigned kDrvWords = kDrvSize / 4u;
constexpr uint32_t kWindowPattern = 0xdeadbeefu;

/* One caller-selected TCS inside the window. */
constexpr uint32_t kTcsId = 1u;
constexpr uint32_t kTcsBit = 1u << kTcsId;
constexpr uint32_t kTcsBase = kTcsId * YUDI_RSC_TCS_STRIDE;
constexpr uint32_t kWaitClear = 0x10u;
constexpr uint32_t kIrqStatus = 0x14u;
constexpr uint32_t kIrqClear = 0x18u;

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
IOMemoryMap gMap;

/* Fake platform knobs; each case runs in its own fork. */
bool gMapFails;
int gDrvId = 1;
uint32_t gDrvWindowSize = kDrvSize;

uint32_t gWords[kDrvWords];
uint8_t gCmdDb[kCmdDbSize];

/* Virtual monotonic time shared by mach_absolute_time/IODelay. */
uint64_t gNowNs;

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

bool add_u32(int node, const char *name, uint32_t value)
{
    uint8_t bytes[4];
    for (unsigned i = 0; i < 4u; ++i)
        bytes[i] = (uint8_t)((value >> (i * 8u)) & 0xffu);
    return add_prop(node, name, bytes, sizeof(bytes));
}

bool add_cells(int node, const char *name, const uint32_t *cells,
               unsigned count)
{
    uint8_t bytes[10 * 4];
    if (count > 10u) return false;
    for (unsigned i = 0; i < count; ++i)
        for (unsigned w = 0; w < 4u; ++w)
            bytes[i * 4u + w] = (uint8_t)((cells[i] >> (w * 8u)) & 0xffu);
    return add_prop(node, name, bytes, (size_t)count * 4u);
}

bool add_reg(int node, const uint64_t *pairs, unsigned count)
{
    uint8_t bytes[16 * 16];
    if (count > 16u) return false;
    for (unsigned i = 0; i < count; ++i)
        for (unsigned w = 0; w < 8u; ++w) {
            bytes[i * 16u + w] =
                (uint8_t)((pairs[i * 2u] >> (w * 8u)) & 0xffu);
            bytes[i * 16u + 8u + w] =
                (uint8_t)((pairs[i * 2u + 1u] >> (w * 8u)) & 0xffu);
        }
    return add_prop(node, "reg", bytes, (size_t)count * 16u);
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

bool build_tree(bool with_rsc, bool with_cmd_db)
{
    static const uint32_t cells[10] = {2, 3, 0, 2, 1, 2, 3, 0, 4, 1};
    uint64_t rsc_regs[4] = {kRscOffset, kRscSize, kDrvOffset, kDrvSize};
    uint64_t cmd_regs[2] = {kCmdDbOffset, kCmdDbSize};
    int root = new_node(-1);
    int node;

    if (root < 0) return false;
    {
        uint8_t ranges[24];
        const uint64_t values[3] = {0u, kArmIoParentBase, 0x40000000u};
        for (unsigned i = 0; i < 3u; ++i)
            for (unsigned w = 0; w < 8u; ++w)
                ranges[i * 8u + w] =
                    (uint8_t)((values[i] >> (w * 8u)) & 0xffu);
        if (!add_prop(root, "ranges", ranges, sizeof(ranges))) return false;
    }
    if (with_rsc) {
        node = new_node(root);
        if (node < 0) return false;
        if (!add_prop(node, "compatible", "qcom,rpmh-rsc", 14u)) return false;
        rsc_regs[3] = gDrvWindowSize;
        if (!add_reg(node, rsc_regs, 2u)) return false;
        if (!add_u32(node, "qcom,drv-id", (uint32_t)gDrvId)) return false;
        if (!add_u32(node, "qcom,tcs-offset", 0u)) return false;
        if (!add_cells(node, "qcom,tcs-config", cells, 10u)) return false;
    }
    if (with_cmd_db) {
        node = new_node(root);
        if (node < 0) return false;
        if (!add_prop(node, "compatible", "qcom,cmd-db", 12u)) return false;
        if (!add_reg(node, cmd_regs, 1u)) return false;
    }
    return true;
}

void reset_window(uint32_t status)
{
    for (unsigned i = 0; i < kDrvWords; ++i) gWords[i] = kWindowPattern;
    /* Driver registers start clear: a stale IRQ would fail the pre-clear. */
    gWords[kWaitClear >> 2] = 0u;
    gWords[kIrqStatus >> 2] = 0u;
    gWords[kIrqClear >> 2] = 0u;
    gWords[(kTcsBase + YUDI_RSC_STATUS) >> 2] = status;
    gWords[(kTcsBase + YUDI_RSC_CONTROL) >> 2] = 0u;
}

uint32_t word_at(uint32_t offset)
{
    return gWords[offset >> 2];
}

void command_status(unsigned slot, uint32_t value)
{
    gWords[(kTcsBase + YUDI_RSC_CMD_STATUS +
            slot * YUDI_RSC_CMD_STRIDE) >> 2] = value;
}

YudiRpmhXnuConfig make_config(void)
{
    YudiRpmhXnuConfig config;

    memset(&config, 0, sizeof(config));
    config.struct_version = YUDI_RPMH_XNU_CONFIG_VERSION;
    config.struct_size = (uint32_t)sizeof(config);
    config.tcs_id = kTcsId;
    config.drv_wait_clear = kWaitClear;
    config.drv_irq_status = kIrqStatus;
    config.drv_irq_clear = kIrqClear;
    config.clear_timeout_us = 500u;
    config.poll_interval_us = 5u;
    return config;
}

void make_commands(YudiRpmhCommand commands[2])
{
    memset(commands, 0, sizeof(YudiRpmhCommand) * 2u);
    commands[0].slot = 0u;
    commands[0].msgid = 8u | (1u << 16);
    commands[0].address = 0x50004u;
    commands[0].data = 0x180u;
    commands[1].slot = 1u;
    commands[1].msgid = YUDI_RSC_MSGID_WRITE_WAIT;
    commands[1].address = 0x50000u;
    commands[1].data = 0x10u;
    commands[1].wait_complete = 1u;
}

bool prepare(bool with_rsc, bool with_cmd_db)
{
    memset(gCmdDb, 0, sizeof(gCmdDb));
    gCmdDb[4] = 0xdb;
    gCmdDb[5] = 0x30;
    memset(gWords, 0, sizeof(gWords));
    return build_tree(with_rsc, with_cmd_db);
}

int bind_ok(YudiRpmhRegOps *ops, YudiRpmhTcsPlatform *platform)
{
    YudiRpmhXnuConfig config = make_config();

    CHECK(yudi_rpmh_xnu_bind(&config, ops, platform) == YUDI_RPMH_XNU_OK);
    CHECK(yudi_rpmh_xnu_bound() == 1);
    CHECK(yudi_rpmh_xnu_last_error() == YUDI_RPMH_XNU_OK);
    return 0;
}

/* Bind maps the window read-write and touches no register. */
int case_bind_success(void)
{
    YudiRpmhRegOps ops;
    YudiRpmhTcsPlatform platform;
    YudiRpmhAdapterOps adapter;
    YudiRpmhTcsDesc desc;
    const YudiRpmhRegOps *desc_ops = nullptr;
    uint32_t snapshot[kDrvWords];

    CHECK(prepare(true, true));
    reset_window(1u);
    memcpy(snapshot, gWords, sizeof(gWords));
    CHECK(bind_ok(&ops, &platform) == 0);
    CHECK(memcmp(snapshot, gWords, sizeof(gWords)) == 0);
    CHECK(ops.read32 && ops.write32 && ops.barrier && ops.now_us &&
          ops.delay_us);
    CHECK(platform.tcs_id == kTcsId && platform.tcs_stride ==
          YUDI_RSC_TCS_STRIDE);
    CHECK(platform.tcs_offset == 0u && platform.rsc_base == 0u);
    CHECK(platform.drv_wait_clear == kWaitClear);
    CHECK(platform.drv_irq_status == kIrqStatus);
    CHECK(platform.drv_irq_clear == kIrqClear);

    CHECK(yudi_rpmh_xnu_adapter_ops(&adapter) == YUDI_RPMH_XNU_OK);
    CHECK(adapter.backend == YUDI_RPMH_BACKEND_PLATFORM);
    CHECK(adapter.reg_ops != nullptr);
    CHECK(yudi_rpmh_xnu_platform(&desc, &desc_ops) == YUDI_RPMH_XNU_OK);
    CHECK(desc.tcs_id == kTcsId && desc.tcs_bit == kTcsBit);
    CHECK(desc.tcs_base == kTcsBase);
    CHECK(desc_ops != nullptr);
    CHECK(yudi_rpmh_xnu_platform(nullptr, &desc_ops) ==
          YUDI_RPMH_XNU_ERR_INPUT);
    return 0;
}

int case_missing_rsc(void)
{
    YudiRpmhRegOps ops;
    YudiRpmhTcsPlatform platform;
    YudiRpmhXnuConfig config = make_config();

    CHECK(prepare(false, true));
    CHECK(yudi_rpmh_xnu_bind(&config, &ops, &platform) ==
          YUDI_RPMH_XNU_ERR_NODE);
    CHECK(yudi_rpmh_xnu_last_error() == YUDI_RPMH_XNU_ERR_NODE);
    CHECK(yudi_rpmh_xnu_bound() == 0);
    CHECK(yudi_rpmh_xnu_adapter_ops(nullptr) == YUDI_RPMH_XNU_ERR_INPUT);
    return 0;
}

int case_missing_cmd_db(void)
{
    YudiRpmhRegOps ops;
    YudiRpmhTcsPlatform platform;
    YudiRpmhXnuConfig config = make_config();

    CHECK(prepare(true, false));
    CHECK(yudi_rpmh_xnu_bind(&config, &ops, &platform) ==
          YUDI_RPMH_XNU_ERR_NODE);
    CHECK(yudi_rpmh_xnu_last_error() == YUDI_RPMH_XNU_ERR_NODE);
    CHECK(yudi_rpmh_xnu_bound() == 0);
    return 0;
}

/* A failed RSC DRV mapping is its own error, never a fake binding. */
int case_map_failure(void)
{
    YudiRpmhRegOps ops;
    YudiRpmhTcsPlatform platform;
    YudiRpmhXnuConfig config = make_config();
    YudiRpmhAdapterOps adapter;

    CHECK(prepare(true, true));
    gMapFails = true;
    CHECK(yudi_rpmh_xnu_bind(&config, &ops, &platform) ==
          YUDI_RPMH_XNU_ERR_MAP);
    CHECK(yudi_rpmh_xnu_last_error() == YUDI_RPMH_XNU_ERR_MAP);
    CHECK(yudi_rpmh_xnu_bound() == 0);
    CHECK(yudi_rpmh_xnu_adapter_ops(&adapter) == YUDI_RPMH_XNU_ERR_UNBOUND);
    return 0;
}

int case_bad_config(void)
{
    YudiRpmhRegOps ops;
    YudiRpmhTcsPlatform platform;
    YudiRpmhXnuConfig config = make_config();

    CHECK(prepare(true, true));
    config = make_config();
    config.tcs_id = 40u;
    CHECK(yudi_rpmh_xnu_bind(&config, &ops, &platform) ==
          YUDI_RPMH_XNU_ERR_CONFIG);
    config = make_config();
    config.drv_irq_status = kIrqStatus + 2u;
    CHECK(yudi_rpmh_xnu_bind(&config, &ops, &platform) ==
          YUDI_RPMH_XNU_ERR_CONFIG);
    config = make_config();
    config.clear_timeout_us = 0u;
    CHECK(yudi_rpmh_xnu_bind(&config, &ops, &platform) ==
          YUDI_RPMH_XNU_ERR_CONFIG);
    config = make_config();
    config.struct_version = 2u;
    CHECK(yudi_rpmh_xnu_bind(&config, &ops, &platform) ==
          YUDI_RPMH_XNU_ERR_INPUT);
    config = make_config();
    config.struct_size -= 4u;
    CHECK(yudi_rpmh_xnu_bind(&config, &ops, &platform) ==
          YUDI_RPMH_XNU_ERR_INPUT);
    CHECK(yudi_rpmh_xnu_bound() == 0);
    return 0;
}

int case_tcs_out_of_range(void)
{
    YudiRpmhRegOps ops;
    YudiRpmhTcsPlatform platform;
    YudiRpmhXnuConfig config = make_config();

    CHECK(prepare(true, true));
    config.tcs_id = 9u; /* ADT tcs-config totals 8 */
    CHECK(yudi_rpmh_xnu_bind(&config, &ops, &platform) ==
          YUDI_RPMH_XNU_ERR_GEOMETRY);
    CHECK(yudi_rpmh_xnu_last_error() == YUDI_RPMH_XNU_ERR_GEOMETRY);
    CHECK(yudi_rpmh_xnu_bound() == 0);
    return 0;
}

int case_double_bind(void)
{
    YudiRpmhRegOps ops;
    YudiRpmhTcsPlatform platform;
    YudiRpmhXnuConfig config = make_config();

    CHECK(prepare(true, true));
    CHECK(bind_ok(&ops, &platform) == 0);
    CHECK(yudi_rpmh_xnu_bind(&config, &ops, &platform) ==
          YUDI_RPMH_XNU_ERR_BOUND);
    CHECK(yudi_rpmh_xnu_bound() == 1);
    return 0;
}

int case_execute_unbound(void)
{
    YudiRpmhCommand commands[2];
    YudiRpmhResult result;
    uint32_t snapshot[kDrvWords];

    CHECK(prepare(true, true));
    reset_window(1u);
    memcpy(snapshot, gWords, sizeof(gWords));
    make_commands(commands);
    CHECK(yudi_rpmh_xnu_execute(commands, 2u, 500u, &result) ==
          YUDI_RPMH_XNU_ERR_UNBOUND);
    CHECK(result.error == YUDI_RPMH_XNU_ERR_UNBOUND);
    CHECK(memcmp(snapshot, gWords, sizeof(gWords)) == 0);
    CHECK(yudi_rpmh_xnu_execute(nullptr, 2u, 500u, &result) ==
          YUDI_RPMH_XNU_ERR_UNBOUND);
    return 0;
}

/* A busy TCS is refused before the first write. */
int case_execute_busy(void)
{
    YudiRpmhRegOps ops;
    YudiRpmhTcsPlatform platform;
    YudiRpmhCommand commands[2];
    YudiRpmhResult result;
    uint32_t snapshot[kDrvWords];

    CHECK(prepare(true, true));
    CHECK(bind_ok(&ops, &platform) == 0);
    reset_window(0u);
    memcpy(snapshot, gWords, sizeof(gWords));
    make_commands(commands);
    CHECK(yudi_rpmh_xnu_execute(commands, 2u, 500u, &result) ==
          YUDI_RPMH_ERR_TCS_BUSY);
    CHECK(result.retained == 0u);
    CHECK(memcmp(snapshot, gWords, sizeof(gWords)) == 0);
    return 0;
}

/* The bounded completion wait times out and retains; it never reports OK. */
int case_execute_timeout(void)
{
    YudiRpmhRegOps ops;
    YudiRpmhTcsPlatform platform;
    YudiRpmhCommand commands[2];
    YudiRpmhResult result;

    CHECK(prepare(true, true));
    CHECK(bind_ok(&ops, &platform) == 0);
    reset_window(1u);
    command_status(0u, 0u);
    command_status(1u, 0u);
    make_commands(commands);
    CHECK(yudi_rpmh_xnu_execute(commands, 2u, 500u, &result) ==
          YUDI_RPMH_ERR_TIMEOUT);
    CHECK(result.retained == 1u);
    CHECK(result.cleanup_complete == 0u);
    CHECK(yudi_rpmh_xnu_last_error() == YUDI_RPMH_ERR_TIMEOUT);
    /* The write path really programmed the mapped bytes. */
    CHECK(word_at(kTcsBase + YUDI_RSC_CMD_MSGID) == commands[0].msgid);
    CHECK(word_at(kTcsBase + YUDI_RSC_CMD_ADDR) == commands[0].address);
    CHECK(word_at(kTcsBase + YUDI_RSC_CMD_DATA) == commands[0].data);
    CHECK(word_at(kTcsBase + YUDI_RSC_WAIT_COMPLETE) == 2u);
    CHECK(word_at(kTcsBase + YUDI_RSC_CMD_ENABLE) == 3u);
    /* Retained after a write attempt: further calls are refused. */
    CHECK(yudi_rpmh_xnu_execute(commands, 2u, 500u, &result) ==
          YUDI_RPMH_ERR_RETAINED);
    return 0;
}

/* Complete status bits without the driver IRQ are unconfirmed, not success. */
int case_execute_unconfirmed(void)
{
    YudiRpmhRegOps ops;
    YudiRpmhTcsPlatform platform;
    YudiRpmhCommand commands[2];
    YudiRpmhResult result;

    CHECK(prepare(true, true));
    CHECK(bind_ok(&ops, &platform) == 0);
    reset_window(1u);
    command_status(0u, YUDI_RPMH_CMD_STATUS_DONE_MASK);
    command_status(1u, YUDI_RPMH_CMD_STATUS_DONE_MASK);
    make_commands(commands);
    CHECK(yudi_rpmh_xnu_execute(commands, 2u, 500u, &result) ==
          YUDI_RPMH_ERR_UNCONFIRMED);
    CHECK(result.retained == 1u);
    CHECK(result.complete_mask == 3u && result.issued_mask == 3u);
    CHECK(result.last_irq_status == 0u);
    return 0;
}

/* Only ISSUED status is a partial completion, never a success. */
int case_execute_partial(void)
{
    YudiRpmhRegOps ops;
    YudiRpmhTcsPlatform platform;
    YudiRpmhCommand commands[2];
    YudiRpmhResult result;

    CHECK(prepare(true, true));
    CHECK(bind_ok(&ops, &platform) == 0);
    reset_window(1u);
    command_status(0u, YUDI_RPMH_CMD_STATUS_ISSUED);
    command_status(1u, YUDI_RPMH_CMD_STATUS_ISSUED);
    make_commands(commands);
    CHECK(yudi_rpmh_xnu_execute(commands, 2u, 500u, &result) ==
          YUDI_RPMH_ERR_PARTIAL);
    CHECK(result.retained == 1u);
    CHECK(result.complete_mask == 0u && result.issued_mask == 3u);
    return 0;
}

typedef int (*CaseFn)(void);

struct Case {
    const char *name;
    CaseFn fn;
};

const Case kCases[] = {
    {"bind-success", case_bind_success},
    {"bind-missing-rsc", case_missing_rsc},
    {"bind-missing-cmd-db", case_missing_cmd_db},
    {"bind-map-failure", case_map_failure},
    {"bind-bad-config", case_bad_config},
    {"bind-tcs-out-of-range", case_tcs_out_of_range},
    {"bind-twice", case_double_bind},
    {"execute-unbound", case_execute_unbound},
    {"execute-busy-tcs", case_execute_busy},
    {"execute-timeout", case_execute_timeout},
    {"execute-unconfirmed", case_execute_unconfirmed},
    {"execute-partial", case_execute_partial},
};

} // namespace

/* Fake IOKit implementation used by yudi_rpmh_xnu.cpp / release provider. */
IORegistryPlane *gIODTPlane = nullptr;

extern "C" char bootsessionuuid_string[37] =
    "01234567-89ab-cdef-0123-456789abcdef";

extern "C" uint64_t mach_absolute_time(void)
{
    return gNowNs;
}

extern "C" void absolutetime_to_nanoseconds(uint64_t abstime, uint64_t *nsecs)
{
    if (nsecs) *nsecs = abstime;
}

extern "C" void IODelay(unsigned int microseconds)
{
    gNowNs += (uint64_t)microseconds * 1000ull;
}

extern "C" void IOLog(const char *, ...)
{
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

namespace {
/* The last withRange request selects the backing store for map(). */
bool gPendingIsDrv;
} // namespace

IODeviceMemory *IODeviceMemory::withRange(uint32_t base, uint32_t size)
{
    if (base == kDrvPhysical && size == gDrvWindowSize) {
        if (gMapFails) return nullptr;
        gPendingIsDrv = true;
        return new IODeviceMemory();
    }
    if (base == kCmdDbPhysical && size == kCmdDbSize) {
        gPendingIsDrv = false;
        return new IODeviceMemory();
    }
    return nullptr;
}

IOMemoryMap *IODeviceMemory::map(unsigned)
{
    gMap.address = gPendingIsDrv ? (void *)gWords : (void *)gCmdDb;
    return &gMap;
}

void IODeviceMemory::release()
{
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
            int rc = c.fn();
            fflush(stdout);
            fflush(stderr);
            _exit(rc);
        }
        int status = 0;
        if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) ||
            WEXITSTATUS(status) != 0) {
            fprintf(stderr, "FAIL: %s\n", c.name);
            ++failures;
        }
        ++ran;
    }
    if (failures) {
        fprintf(stderr, "%u/%u RPMh XNU host cases failed\n", failures, ran);
        return 1;
    }
    printf("PASS: %u RPMh XNU MMIO backend host cases\n", ran);
    return 0;
}
