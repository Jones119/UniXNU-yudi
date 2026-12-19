/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test for the real XNU ICC release provider glue with a synthetic ADT.
 *
 * NOT real XNU and NOT hardware evidence: the IOKit/ADT surface used by
 * yudi_icc_release_xnu.cpp is implemented below over an in-process fake device
 * tree and a fake read-only cmd-db mapping. The test proves the glue's
 * fail-closed behaviour (missing node, bad session, failed mapping, invalid
 * geometry, generation change, boot-lifetime poison) and that the frozen
 * boot-session digest/topology/cmd-db hashes are recomputed from those fake
 * bytes instead of constants. It performs no MMIO, no RPMh send and no CM3
 * access. */
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSIterator.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "yudi_icc_release_provider.h"
#include "yudi_icc_release_source.h"
#include "yudi_rsc_runtime.h"

extern "C" int yudi_icc_release_xnu_provider_attach(YudiIccReleaseSource *);
extern "C" int yudi_icc_release_xnu_configure(
    uint32_t tcs, const YudiIccLeaseCommand *commands, uint32_t command_count);
extern "C" int yudi_icc_release_xnu_platform_read(
    YudiIccTopology *topology, const uint8_t **cmd_db, uint32_t *cmd_db_len);
extern "C" int yudi_icc_release_xnu_authority(YudiIccReleaseAuthority *out);
extern "C" int yudi_icc_release_xnu_last_error(void);
extern "C" int yudi_icc_release_xnu_ledger_advance(uint64_t *out);
extern "C" int yudi_icc_release_xnu_owner_epoch(
    YudiIccReleaseSource *source, const YudiIccRuntime *runtime,
    const YudiRscRegistrySnapshot *writers, uint64_t *out_epoch);

extern "C" char bootsessionuuid_string[37];

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)
namespace {

constexpr unsigned kMaxNodes = 8u;
constexpr unsigned kMaxProps = 8u;
constexpr unsigned kMaxChildren = 4u;
constexpr unsigned kPoolBytes = 4096u;
/* Fake ADT geometry: /arm-io ranges translate child offsets by 0x10000000. */
constexpr uint32_t kArmIoParentBase = 0x10000000u;
constexpr uint32_t kRscOffset = 0x1000u;
constexpr uint32_t kRscSize = 0x1000u;
constexpr uint32_t kDrvOffset = 0x8000u;
constexpr uint32_t kDrvSize = 0x4000u;
constexpr uint32_t kCmdDbOffset = 0x200000u;
constexpr uint32_t kCmdDbSize = 0x1000u;
constexpr uint32_t kCmdDbPhysical = kArmIoParentBase + kCmdDbOffset;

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

/* Byte the fake cmd-db mapping exposes. */
uint8_t gPhysical[kCmdDbSize];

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
    /* /arm-io "ranges" is one 3-cell entry: child, parent, size. */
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

void make_cmd_db(void)
{
    memset(gPhysical, 0, sizeof(gPhysical));
    gPhysical[4] = 0xdb;
    gPhysical[5] = 0x30;
    gPhysical[6] = 0x03;
    gPhysical[7] = 0x0c;
}

int configure_commands(void)
{
    YudiIccLeaseCommand commands[2];
    memset(commands, 0, sizeof(commands));
    commands[0].tcs = 1u;
    commands[0].msgid = 0x10108u;
    commands[0].address = 0x12e00u;
    commands[0].data = 0x180u;
    commands[1].tcs = 1u;
    commands[1].msgid = 0x10108u;
    commands[1].address = 0x12e08u;
    commands[1].data = 3u;
    return yudi_icc_release_xnu_configure(1u, commands, 2u);
}

bool prepare(bool with_rsc, bool with_cmd_db)
{
    make_cmd_db();
    return build_tree(with_rsc, with_cmd_db);
}

int expect_install_ok(YudiIccReleaseSource *source)
{
    memset(source, 0, sizeof(*source));
    CHECK(yudi_irs_begin(source) == YUDI_IRS_OK);
    CHECK(yudi_icc_release_xnu_provider_attach(source) == YUDI_IRS_OK);
    {
        int rc = yudi_irs_install_plan(source);
        CHECK(rc == YUDI_IRS_OK);
    }
    return 0;
}

int expect_install_fails(YudiIccReleaseSource *source)
{
    memset(source, 0, sizeof(*source));
    CHECK(yudi_irs_begin(source) == YUDI_IRS_OK);
    CHECK(yudi_icc_release_xnu_provider_attach(source) == YUDI_IRS_OK);
    CHECK(yudi_irs_install_plan(source) != YUDI_IRS_OK);
    return 0;
}

void make_runtime(YudiIccRuntime *runtime, const uint8_t *session,
                  uint64_t transaction)
{
    memset(runtime, 0, sizeof(*runtime));
    runtime->initialized = 1u;
    runtime->purpose = YUDI_IL_PURPOSE_ICC_TRANSPORT_EVIDENCE;
    runtime->lock_domain = YUDI_RSC_LOCK_DOMAIN_APPS;
    runtime->drv = YUDI_RSC_DRV_APPS;
    runtime->state = YUDI_IL_LEASE_HELD;
    runtime->lease_id = 5u;
    runtime->owner_id = 7u;
    runtime->tcs = 1u;
    memcpy(runtime->session, session, YUDI_IRS_SESSION_BYTES);
    runtime->software_generation = 1u;
    runtime->expires_at = 10000u;
    runtime->transaction_hash = transaction;
}

void make_writers(YudiRscRegistrySnapshot *writers)
{
    memset(writers, 0, sizeof(*writers));
    writers->init_state = YUDI_RSC_RUNTIME_READY;
    for (unsigned i = 0; i < 3u; ++i) {
        writers->writers[i].registered = 1u;
        writers->writers[i].same_lock = 1u;
        writers->writers[i].drv = YUDI_RSC_DRV_APPS;
    }
}

/* Happy path: real ADT/cmd-db bytes, frozen digest/hashes, epoch producer. */
int case_success(void)
{
    YudiIccReleaseSource source;
    YudiIccReleaseAuthority authority;
    YudiIccReleaseDiagnostics diag;
    YudiIccTopology topology, expected_topology;
    const uint8_t *cmd_db = nullptr;
    uint32_t cmd_db_len = 0;
    YudiIccRuntime runtime;
    YudiRscRegistrySnapshot writers;
    uint64_t transaction = 0, epoch = 0;
    uint8_t digest[YUDI_IRS_HASH_BYTES];
    uint8_t topology_bytes[YUDI_IRP_TOPOLOGY_BYTES];
    static const uint32_t cells[10] = {2, 3, 0, 2, 1, 2, 3, 0, 4, 1};
    static const uint8_t expected_session[YUDI_IRS_SESSION_BYTES] = {
        0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef,
        0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef,
    };

    strcpy(bootsessionuuid_string, "01234567-89ab-cdef-0123-456789abcdef");
    CHECK(prepare(true, true));
    CHECK(configure_commands() == 0);
    CHECK(expect_install_ok(&source) == 0);
    CHECK(yudi_irs_observe_read(&source, 1u, 1u, 1u) == YUDI_IRS_OK);

    /* The platform read returns the copied bytes of the fake mapping. */
    CHECK(yudi_icc_release_xnu_platform_read(&topology, &cmd_db, &cmd_db_len) ==
          YUDI_IRP_OK);
    CHECK(cmd_db != nullptr && cmd_db_len == kCmdDbSize);
    CHECK(memcmp(cmd_db, gPhysical, kCmdDbSize) == 0);
    CHECK(cmd_db[4] == 0xdb && cmd_db[7] == 0x0c);

    /* ADT-derived geometry is the fake tree, not a board constant. */
    CHECK(topology.controller_base == kArmIoParentBase + kRscOffset);
    CHECK(topology.controller_size ==
          (kDrvOffset + kDrvSize) - kRscOffset);
    CHECK(topology.drv_window_base == kArmIoParentBase + kDrvOffset);
    CHECK(topology.drv_window_size == kDrvSize);
    CHECK(topology.cmd_db_base == kCmdDbPhysical);
    CHECK(topology.cmd_db_size == kCmdDbSize);
    CHECK(topology.drv_id == 1u && topology.tcs_offset == 0u);
    CHECK(topology.total_tcs == 8u);

    CHECK(yudi_icc_release_xnu_authority(&authority) == YUDI_IRP_OK);
    CHECK(authority.armed == 1u && authority.poisoned == 0u);
    CHECK(authority.observations == 1u);
    CHECK(authority.first_read_sequence == 1u);
    CHECK(authority.last_read_sequence == 1u);
    CHECK(authority.software_ledger_generation == 1u);
    CHECK(memcmp(authority.boot_session, expected_session,
                 YUDI_IRS_SESSION_BYTES) == 0);
    CHECK(yudi_irs_digest(expected_session, YUDI_IRS_SESSION_BYTES, digest) ==
          YUDI_IRS_OK);
    CHECK(memcmp(authority.session_digest, digest,
                 YUDI_IRP_SESSION_DIGEST_BYTES) == 0);
    CHECK(yudi_irs_digest(gPhysical, kCmdDbSize, digest) == YUDI_IRS_OK);
    CHECK(memcmp(authority.cmd_db_hash, digest, YUDI_IRS_HASH_BYTES) == 0);

    /* Serialize the expected geometry independently and compare hashes. */
    memset(&expected_topology, 0, sizeof(expected_topology));
    expected_topology.controller_base = kArmIoParentBase + kRscOffset;
    expected_topology.controller_size = (kDrvOffset + kDrvSize) - kRscOffset;
    expected_topology.drv_window_base = kArmIoParentBase + kDrvOffset;
    expected_topology.drv_window_size = kDrvSize;
    expected_topology.cmd_db_base = kCmdDbPhysical;
    expected_topology.cmd_db_size = kCmdDbSize;
    expected_topology.drv_id = 1u;
    expected_topology.tcs_offset = 0u;
    expected_topology.wait_mask = 3u;
    expected_topology.total_tcs = 8u;
    for (unsigned i = 0; i < YUDI_IRP_TCS_CONFIG_CELLS; ++i)
        expected_topology.tcs_config[i] = cells[i];
    CHECK(yudi_irp_topology_serialize(&expected_topology, topology_bytes) == 0);
    CHECK(yudi_irs_digest(topology_bytes, sizeof(topology_bytes), digest) ==
          YUDI_IRS_OK);
    CHECK(memcmp(authority.topology_hash, digest, YUDI_IRS_HASH_BYTES) == 0);

    CHECK(yudi_irs_diagnostics(&source, &diag) == YUDI_IRS_OK);
    CHECK(memcmp(authority.topology_hash, diag.topology_hash,
                 YUDI_IRS_HASH_BYTES) == 0);
    CHECK(memcmp(authority.cmd_db_hash, diag.cmd_db_hash,
                 YUDI_IRS_HASH_BYTES) == 0);
    CHECK(yudi_icc_release_xnu_last_error() == YUDI_IRP_OK);

    /* The owner-epoch producer is bound to the frozen authority. */
    CHECK(yudi_irs_transaction_hash(&source, 5u, &transaction) == YUDI_IRS_OK);
    make_runtime(&runtime, authority.boot_session, transaction);
    make_writers(&writers);
    CHECK(yudi_icc_release_xnu_owner_epoch(&source, &runtime, &writers,
                                           &epoch) == YUDI_IRS_OK);
    CHECK(epoch != 0u);
    CHECK(yudi_icc_release_xnu_owner_epoch(nullptr, &runtime, &writers,
                                           &epoch) == YUDI_IRS_ERR_INPUT);
    return 0;
}

/* A missing cmd-db node fails with its own code and poisons the boot. */
int case_missing_cmd_db(void)
{
    YudiIccReleaseSource source, second;
    YudiIccReleaseAuthority authority;

    strcpy(bootsessionuuid_string, "01234567-89ab-cdef-0123-456789abcdef");
    CHECK(prepare(true, false));
    CHECK(configure_commands() == 0);
    CHECK(expect_install_fails(&source) == 0);
    CHECK(yudi_icc_release_xnu_last_error() == YUDI_IRP_ERR_MISSING_NODE);
    CHECK(yudi_icc_release_xnu_authority(&authority) == YUDI_IRP_OK);
    CHECK(authority.armed == 0u && authority.poisoned == 1u);
    CHECK(authority.poison_reason == YUDI_IRP_ERR_MISSING_NODE);
    /* Poison is boot-lifetime: a new source cannot turn it into success. */
    CHECK(expect_install_fails(&second) == 0);
    CHECK(yudi_icc_release_xnu_last_error() == YUDI_IRP_ERR_POISONED);
    return 0;
}

int case_missing_rsc(void)
{
    YudiIccReleaseSource source;

    strcpy(bootsessionuuid_string, "01234567-89ab-cdef-0123-456789abcdef");
    CHECK(prepare(false, true));
    CHECK(configure_commands() == 0);
    CHECK(expect_install_fails(&source) == 0);
    CHECK(yudi_icc_release_xnu_last_error() == YUDI_IRP_ERR_MISSING_NODE);
    return 0;
}

int case_bad_session(void)
{
    YudiIccReleaseSource source;
    YudiIccReleaseAuthority authority;

    strcpy(bootsessionuuid_string, "not-a-boot-session-uuid-value-000000");
    CHECK(prepare(true, true));
    CHECK(configure_commands() == 0);
    CHECK(expect_install_fails(&source) == 0);
    CHECK(yudi_icc_release_xnu_last_error() == YUDI_IRP_ERR_SESSION);
    CHECK(yudi_icc_release_xnu_authority(&authority) == YUDI_IRP_OK);
    CHECK(authority.poisoned == 1u &&
          authority.poison_reason == YUDI_IRP_ERR_SESSION);
    return 0;
}

int case_map_failure(void)
{
    YudiIccReleaseSource source;

    strcpy(bootsessionuuid_string, "01234567-89ab-cdef-0123-456789abcdef");
    CHECK(prepare(true, true));
    CHECK(configure_commands() == 0);
    gMapFails = true;
    CHECK(expect_install_fails(&source) == 0);
    CHECK(yudi_icc_release_xnu_last_error() == YUDI_IRP_ERR_CMD_DB);
    return 0;
}

int case_bad_geometry(void)
{
    YudiIccReleaseSource source;

    strcpy(bootsessionuuid_string, "01234567-89ab-cdef-0123-456789abcdef");
    gDrvId = 9;
    CHECK(prepare(true, true));
    CHECK(configure_commands() == 0);
    CHECK(expect_install_fails(&source) == 0);
    CHECK(yudi_icc_release_xnu_last_error() == YUDI_IRP_ERR_TOPOLOGY);
    return 0;
}

/* A ledger generation change after the snapshot poisons the authority. */
int case_generation_change(void)
{
    YudiIccReleaseSource source, second;
    YudiIccReleaseAuthority authority;
    uint64_t generation = 0;

    strcpy(bootsessionuuid_string, "01234567-89ab-cdef-0123-456789abcdef");
    CHECK(prepare(true, true));
    CHECK(configure_commands() == 0);
    CHECK(expect_install_ok(&source) == 0);
    CHECK(yudi_icc_release_xnu_ledger_advance(&generation) == 0);
    CHECK(generation == 2u);
    CHECK(yudi_icc_release_xnu_authority(&authority) == YUDI_IRP_OK);
    CHECK(authority.poisoned == 1u &&
          authority.poison_reason == YUDI_IRP_ERR_GENERATION);
    CHECK(yudi_icc_release_xnu_last_error() == YUDI_IRP_ERR_GENERATION);
    CHECK(expect_install_fails(&second) == 0);
    CHECK(yudi_icc_release_xnu_last_error() == YUDI_IRP_ERR_POISONED);
    return 0;
}

/* Without a configured command plan the provider still fails closed. */
int case_unconfigured(void)
{
    YudiIccReleaseSource source;

    strcpy(bootsessionuuid_string, "01234567-89ab-cdef-0123-456789abcdef");
    CHECK(prepare(true, true));
    CHECK(expect_install_fails(&source) == 0);
    CHECK(yudi_icc_release_xnu_last_error() == YUDI_IRP_ERR_UNBOUND);
    CHECK(yudi_icc_release_xnu_authority(nullptr) == YUDI_IRP_ERR_INPUT);
    return 0;
}

typedef int (*CaseFn)(void);

struct Case {
    const char *name;
    CaseFn fn;
};

const Case kCases[] = {
    {"success-and-epoch", case_success},
    {"missing-cmd-db", case_missing_cmd_db},
    {"missing-rsc", case_missing_rsc},
    {"bad-session", case_bad_session},
    {"cmd-db-map-failure", case_map_failure},
    {"bad-geometry", case_bad_geometry},
    {"generation-change", case_generation_change},
    {"unconfigured-plan", case_unconfigured},
};

} // namespace

/* Fake IOKit/ADT implementation used by yudi_icc_release_xnu.cpp. */
IORegistryPlane *gIODTPlane = nullptr;

/* The stub headers only declare these; the host test supplies the boot
 * session text and the base-class out-of-line virtuals (vtable/typeinfo). */
extern "C" char bootsessionuuid_string[37] =
    "01234567-89ab-cdef-0123-456789abcdef";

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

IODeviceMemory *IODeviceMemory::withRange(uint32_t base, uint32_t size)
{
    if (gMapFails) return nullptr;
    if (base != kCmdDbPhysical || size != kCmdDbSize) return nullptr;
    return new IODeviceMemory();
}

IOMemoryMap *IODeviceMemory::map(unsigned)
{
    gMap.address = gPhysical;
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
        fprintf(stderr, "%u/%u host ADT cases failed\n", failures, ran);
        return 1;
    }
    printf("PASS: %u ICC release XNU host ADT cases\n", ran);
    return 0;
}
