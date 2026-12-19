/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Real XNU platform provider for the ICC release source snapshot.
 *
 * Supplies real platform data only: current boot session UUID parsed from
 * bootsessionuuid_string, apps RSC/cmd-db geometry extracted from the live
 * ADT /arm-io nodes (little-endian cells, arm-io ranges translation), real
 * command-db bytes copied from a read-only mapping, a boot-local monotonic
 * read sequence and software ledger generation. The ICC command plan is not
 * invented here: the caller must configure it before install_plan succeeds.
 *
 * Every snapshot additionally passes through the boot-lifetime authority
 * binding in the provider core: the first snapshot freezes the boot-session
 * digest and the topology/cmd-db hashes computed from the real bytes, and each
 * later snapshot must present a strictly larger read sequence, the same boot
 * session, the same ledger generation and byte-identical content. A missing
 * node, failed mapping, short/torn cmd-db, hash mismatch, generation change or
 * replayed sequence returns its own YUDI_IRP_ERR_* code and poisons the
 * binding until reboot. No RPMh send, CM3/HFI access or eligibility change is
 * performed. */

#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSIterator.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

#include "yudi_icc_release_provider.h"
#include "yudi_session_id.h"

extern "C" char bootsessionuuid_string[37];

extern "C" int yudi_irs_owner_epoch_produce(
    YudiIccReleaseSource *source, const YudiIccRuntime *runtime,
    const YudiRscRegistrySnapshot *writers, uint64_t *out_epoch);

namespace {

constexpr unsigned kMaxTreeNodes = 4096u;
constexpr unsigned kMaxTreeDepth = 12u;
constexpr unsigned kMaxCandidates = 4u;
constexpr uint32_t kDefaultWaitMask = 3u;

struct RegEntry {
    uint32_t base;
    uint32_t size;
};

struct Candidate {
    IORegistryEntry *entry;
    IORegistryEntry *parent;
    unsigned reg_count;
};

struct ArmIo {
    uint64_t child_base;
    uint64_t parent_base;
    uint64_t size;
    bool relative;
};

static ArmIo gArmIo;
static uint8_t gCmdDbBytes[YUDI_IRP_MAX_CMD_DB_BYTES];
static YudiIccTopology gTopology;
static YudiIccReleaseProvider gProvider;
static YudiIccReleaseAuthority gAuthority;
static YudiIccLeaseCommand gCommands[YUDI_IRP_MAX_COMMANDS];
static uint32_t gCommandCount;
static uint32_t gTcs;
static uint32_t gConfigured;
static uint64_t gReadSequence;
static uint64_t gSnapshotSequence;
static uint64_t gLedgerGeneration;
static int gLastError;

static uint32_t read_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t read_le64(const uint8_t *p)
{
    return (uint64_t)read_le32(p) | ((uint64_t)read_le32(p + 4u) << 32);
}

static bool property_bytes(IORegistryEntry *entry, const char *name,
                           const uint8_t **bytes, size_t *length)
{
    OSData *data;

    if (!entry || !name || !bytes || !length) return false;
    data = OSDynamicCast(OSData, entry->getProperty(name));
    if (!data || data->getLength() == 0 || !data->getBytesNoCopy())
        return false;
    *bytes = static_cast<const uint8_t *>(data->getBytesNoCopy());
    *length = data->getLength();
    return true;
}

static bool property_has_string(IORegistryEntry *entry, const char *name,
                                const char *want)
{
    const uint8_t *bytes = nullptr;
    size_t length = 0, start = 0, want_len;

    if (!want || !property_bytes(entry, name, &bytes, &length)) return false;
    want_len = strlen(want);
    for (size_t i = 0; i <= length; ++i) {
        if (i == length || bytes[i] == 0u) {
            if (i > start && i - start == want_len &&
                memcmp(bytes + start, want, want_len) == 0)
                return true;
            start = i + 1u;
        }
    }
    return false;
}

static bool property_u32(IORegistryEntry *entry, const char *name,
                         uint32_t *out)
{
    const uint8_t *bytes = nullptr;
    size_t length = 0;

    if (!out || !property_bytes(entry, name, &bytes, &length) ||
        length != sizeof(uint32_t))
        return false;
    *out = read_le32(bytes);
    return true;
}

static bool property_cells(IORegistryEntry *entry, const char *name,
                           uint32_t *out, unsigned count)
{
    const uint8_t *bytes = nullptr;
    size_t length = 0;

    if (!out || !property_bytes(entry, name, &bytes, &length) ||
        length != (size_t)count * sizeof(uint32_t))
        return false;
    for (unsigned i = 0; i < count; ++i)
        out[i] = read_le32(bytes + i * sizeof(uint32_t));
    return true;
}

static bool read_arm_io(IORegistryEntry *root)
{
    const uint8_t *bytes = nullptr;
    size_t length = 0;

    memset(&gArmIo, 0, sizeof(gArmIo));
    if (!root || !property_bytes(root, "ranges", &bytes, &length) ||
        length != 3u * sizeof(uint64_t))
        return false;
    gArmIo.child_base = read_le64(bytes);
    gArmIo.parent_base = read_le64(bytes + sizeof(uint64_t));
    gArmIo.size = read_le64(bytes + 2u * sizeof(uint64_t));
    if (!gArmIo.size) return false;
    gArmIo.relative = true;
    return true;
}

static bool translate_offset(uint64_t offset, uint64_t size, uint32_t *out)
{
    uint64_t relative, physical;

    if (!out || !size || size > 0xffffffffull) return false;
    if (!gArmIo.relative) {
        if (offset + size > 0x100000000ull) return false;
        *out = (uint32_t)offset;
        return true;
    }
    if (offset < gArmIo.child_base) return false;
    relative = offset - gArmIo.child_base;
    if (relative > gArmIo.size || size > gArmIo.size - relative)
        return false;
    physical = gArmIo.parent_base + relative;
    if (physical < gArmIo.parent_base || !physical ||
        physical > 0xffffffffull ||
        physical + size > 0x100000000ull)
        return false;
    *out = (uint32_t)physical;
    return true;
}

static bool reg_entries(IORegistryEntry *entry, RegEntry *out,
                        unsigned max_entries, unsigned *out_count)
{
    const uint8_t *bytes = nullptr;
    size_t length = 0;
    uint32_t count;

    if (!entry || !out || !out_count) return false;
    if (!property_bytes(entry, "reg", &bytes, &length)) return false;
    if (!length || length % (2u * sizeof(uint64_t))) return false;
    count = (uint32_t)(length / (2u * sizeof(uint64_t)));
    if (!count || count > max_entries) return false;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t *cursor = bytes + (size_t)i * 2u * sizeof(uint64_t);
        uint64_t offset = read_le64(cursor);
        uint64_t size = read_le64(cursor + sizeof(uint64_t));
        uint32_t base = 0;

        if (!size || size > 0xffffffffull) return false;
        if (!translate_offset(offset, size, &base)) return false;
        out[i].base = base;
        out[i].size = (uint32_t)size;
    }
    *out_count = count;
    return true;
}

static void collect_nodes(IORegistryEntry *entry, const char *compatible,
                          Candidate *out, unsigned *count, unsigned *visited,
                          unsigned depth, IORegistryEntry *parent,
                          bool *overflow)
{
    OSIterator *iterator;

    if (!overflow) return;
    if (!entry || !count || !visited) {
        *overflow = true;
        return;
    }
    if (*overflow) return;
    if (depth > kMaxTreeDepth || *visited >= kMaxTreeNodes) {
        *overflow = true;
        return;
    }
    ++(*visited);
    if (property_has_string(entry, "compatible", compatible)) {
        if (*count >= kMaxCandidates) {
            *overflow = true;
            return;
        }
        out[*count].entry = entry;
        out[*count].parent = parent;
        out[*count].reg_count = 0;
        ++(*count);
    }
    iterator = entry->getChildIterator(gIODTPlane);
    if (!iterator) return;
    IORegistryEntry *child;
    while ((child = OSDynamicCast(IORegistryEntry,
                                  iterator->getNextObject())) != nullptr) {
        collect_nodes(child, compatible, out, count, visited, depth + 1u,
                      entry, overflow);
        if (*overflow) break;
    }
    iterator->release();
}

static bool find_nodes(IORegistryEntry *root, const char *compatible,
                       Candidate *out, unsigned *count)
{
    unsigned visited = 0;
    bool overflow = false;

    if (!root || !out || !count) return false;
    *count = 0;
    collect_nodes(root, compatible, out, count, &visited, 0u, nullptr,
                  &overflow);
    return !overflow && *count != 0u;
}

static bool parse_rsc_candidate(const Candidate *candidate,
                                YudiIccTopology *out, unsigned *reg_count)
{
    RegEntry entries[8];
    unsigned count = 0;
    uint32_t drv_id = 0, tcs_offset = 0;
    uint64_t end;

    if (!candidate || !candidate->entry || !out || !reg_count) return false;
    if (!reg_entries(candidate->entry, entries, 8u, &count)) return false;
    if (!property_u32(candidate->entry, "qcom,drv-id", &drv_id) ||
        !property_u32(candidate->entry, "qcom,tcs-offset", &tcs_offset) ||
        !property_cells(candidate->entry, "qcom,tcs-config", out->tcs_config,
                        YUDI_IRP_TCS_CONFIG_CELLS))
        return false;
    if (drv_id > 3u || drv_id >= count) return false;
    end = (uint64_t)entries[count - 1u].base + entries[count - 1u].size;
    if (end < entries[0].base || end - entries[0].base > 0xffffffffull)
        return false;
    out->controller_base = entries[0].base;
    out->controller_size = (uint32_t)(end - entries[0].base);
    out->drv_window_base = entries[drv_id].base;
    out->drv_window_size = entries[drv_id].size;
    out->drv_id = drv_id;
    out->tcs_offset = tcs_offset;
    out->wait_mask = kDefaultWaitMask;
    out->total_tcs = 0;
    for (unsigned i = 0; i < 5u; ++i)
        out->total_tcs += out->tcs_config[i * 2u + 1u];
    *reg_count = count;
    return true;
}

static int read_topology(IORegistryEntry *root, YudiIccTopology *out)
{
    Candidate rsc[kMaxCandidates];
    Candidate cmd[kMaxCandidates];
    unsigned rsc_count = 0, cmd_count = 0;
    unsigned best_regs = 0;
    bool have_best = false;
    YudiIccTopology selected;

    if (!root || !out) return YUDI_IRP_ERR_INPUT;
    memset(&selected, 0, sizeof(selected));
    if (!find_nodes(root, "qcom,rpmh-rsc", rsc, &rsc_count))
        return YUDI_IRP_ERR_MISSING_NODE;
    for (unsigned i = 0; i < rsc_count; ++i) {
        YudiIccTopology geometry;
        unsigned reg_count = 0;
        memset(&geometry, 0, sizeof(geometry));
        if (!parse_rsc_candidate(&rsc[i], &geometry, &reg_count))
            return YUDI_IRP_ERR_TOPOLOGY;
        if (!have_best || reg_count > best_regs) {
            best_regs = reg_count;
            selected = geometry;
            have_best = true;
        } else if (reg_count == best_regs) {
            return YUDI_IRP_ERR_TOPOLOGY;
        }
    }
    if (!have_best) return YUDI_IRP_ERR_MISSING_NODE;
    if (!find_nodes(root, "qcom,cmd-db", cmd, &cmd_count) || cmd_count == 0u)
        return YUDI_IRP_ERR_MISSING_NODE;
    if (cmd_count != 1u) return YUDI_IRP_ERR_TOPOLOGY;
    {
        RegEntry entries[2];
        unsigned count = 0;
        if (!reg_entries(cmd[0].entry, entries, 2u, &count) || count != 1u)
            return YUDI_IRP_ERR_TOPOLOGY;
        selected.cmd_db_base = entries[0].base;
        selected.cmd_db_size = entries[0].size;
    }
    *out = selected;
    return YUDI_IRP_OK;
}

static int copy_cmd_db(const YudiIccTopology *topology)
{
    IODeviceMemory *memory;
    IOMemoryMap *map;
    volatile uint32_t *words;
    uint32_t size;

    if (!topology || !topology->cmd_db_base || !topology->cmd_db_size ||
        topology->cmd_db_size > sizeof(gCmdDbBytes) ||
        (topology->cmd_db_size & 3u))
        return YUDI_IRP_ERR_CMD_DB;
    memory = IODeviceMemory::withRange(topology->cmd_db_base,
                                       topology->cmd_db_size);
    if (!memory) return YUDI_IRP_ERR_CMD_DB;
    map = memory->map(kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly);
    memory->release();
    if (!map) return YUDI_IRP_ERR_CMD_DB;
    words = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
    if (!words) {
        map->release();
        return YUDI_IRP_ERR_CMD_DB;
    }
    size = topology->cmd_db_size;
    for (uint32_t offset = 0; offset < size; offset += 4u) {
        uint32_t word = words[offset >> 2];
        gCmdDbBytes[offset + 0u] = (uint8_t)(word & 0xffu);
        gCmdDbBytes[offset + 1u] = (uint8_t)((word >> 8) & 0xffu);
        gCmdDbBytes[offset + 2u] = (uint8_t)((word >> 16) & 0xffu);
        gCmdDbBytes[offset + 3u] = (uint8_t)((word >> 24) & 0xffu);
    }
    /* Second pass over the same mapping: any word that no longer matches the
     * copied bytes means the read was torn/partial. Refuse instead of feeding
     * half-old/half-new bytes into the plan hashes. */
    for (uint32_t offset = 0; offset < size; offset += 4u) {
        if (words[offset >> 2] != read_le32(gCmdDbBytes + offset)) {
            map->release();
            return YUDI_IRP_ERR_PARTIAL;
        }
    }
    map->release();
    return YUDI_IRP_OK;
}

static int release_platform_read(YudiIccTopology *topology,
                                 const uint8_t **cmd_db,
                                 uint32_t *cmd_db_len)
{
    IORegistryEntry *root;
    YudiIccTopology parsed;
    int rc;

    if (!topology) return YUDI_IRP_ERR_INPUT;
    root = IORegistryEntry::fromPath("/arm-io", gIODTPlane);
    if (!root) return YUDI_IRP_ERR_MISSING_NODE;
    if (!read_arm_io(root)) {
        root->release();
        return YUDI_IRP_ERR_TOPOLOGY;
    }
    rc = read_topology(root, &parsed);
    root->release();
    if (rc != YUDI_IRP_OK) return rc;
    rc = copy_cmd_db(&parsed);
    if (rc != YUDI_IRP_OK) return rc;
    gTopology = parsed;
    *topology = parsed;
    if (cmd_db) *cmd_db = gCmdDbBytes;
    if (cmd_db_len) *cmd_db_len = parsed.cmd_db_size;
    return YUDI_IRP_OK;
}

static int xnu_snapshot(void *ctx, YudiIccReleasePlanSource *out)
{
    uint8_t session[YUDI_IRS_SESSION_BYTES];
    YudiIccReleaseProviderInput input;
    YudiIccTopology topology;
    int rc;

    (void)ctx;
    if (!out || !gConfigured || !gLedgerGeneration) {
        gLastError = YUDI_IRP_ERR_UNBOUND;
        return gLastError;
    }
    if (yudi_irp_authority_poisoned(&gAuthority)) {
        gLastError = YUDI_IRP_ERR_POISONED;
        return gLastError;
    }
    if (yudi_session_id_parse(bootsessionuuid_string, session) !=
        YUDI_SESSION_OK) {
        gLastError = yudi_irp_authority_poison(&gAuthority,
                                               YUDI_IRP_ERR_SESSION);
        return gLastError;
    }
    rc = release_platform_read(&topology, nullptr, nullptr);
    if (rc != YUDI_IRP_OK) {
        gLastError = yudi_irp_authority_poison(&gAuthority, rc);
        return gLastError;
    }

    memset(&input, 0, sizeof(input));
    input.struct_version = YUDI_IRP_PROVIDER_VERSION;
    input.struct_size = (uint32_t)sizeof(input);
    memcpy(input.boot_session, session, sizeof(input.boot_session));
    input.tcs = gTcs;
    input.software_ledger_generation = gLedgerGeneration;
    input.topology = &gTopology;
    input.cmd_db_bytes = gCmdDbBytes;
    input.cmd_db_bytes_len = gTopology.cmd_db_size;
    input.commands = gCommands;
    input.command_count = gCommandCount;

    if (gSnapshotSequence == UINT64_MAX) {
        gLastError = yudi_irp_authority_poison(&gAuthority,
                                               YUDI_IRP_ERR_REPLAY);
        return gLastError;
    }
    ++gSnapshotSequence;
    if (gAuthority.armed) {
        rc = yudi_irp_authority_observe(&gAuthority, &input, gSnapshotSequence);
    } else {
        rc = yudi_irp_authority_arm(&gAuthority, &input, gSnapshotSequence);
    }
    if (rc != YUDI_IRP_OK) {
        gLastError = rc;
        return rc;
    }
    if (yudi_irp_provider_init(&gProvider, &input) != YUDI_IRP_OK) {
        gLastError = yudi_irp_authority_poison(&gAuthority, YUDI_IRP_ERR_INPUT);
        return gLastError;
    }
    rc = yudi_irp_provider_snapshot(&gProvider, out);
    if (rc != YUDI_IRP_OK) {
        gLastError = rc;
        return rc;
    }
    gLastError = 0;
    return YUDI_IRP_OK;
}

} // namespace

extern "C" int yudi_icc_release_xnu_platform_read(
    YudiIccTopology *topology, const uint8_t **cmd_db, uint32_t *cmd_db_len)
{
    return release_platform_read(topology, cmd_db, cmd_db_len);
}

extern "C" int yudi_icc_release_xnu_provider_attach(
    YudiIccReleaseSource *source)
{
    YudiIccReleaseSnapshotOps ops;

    if (!source) return YUDI_IRS_ERR_INPUT;
    if (!gLedgerGeneration) gLedgerGeneration = 1u;
    memset(&ops, 0, sizeof(ops));
    ops.snapshot = xnu_snapshot;
    ops.ctx = nullptr;
    return yudi_irs_attach_snapshot_source(source, &ops);
}

extern "C" int yudi_icc_release_xnu_configure(
    uint32_t tcs, const YudiIccLeaseCommand *commands, uint32_t command_count)
{
    if (tcs >= YUDI_IL_TCS_COUNT || !commands || !command_count ||
        command_count > YUDI_IRP_MAX_COMMANDS)
        return -1;
    for (uint32_t i = 0; i < command_count; ++i) {
        const YudiIccLeaseCommand *cmd = &commands[i];
        if (cmd->tcs != tcs || cmd->slot != 0u) return -1;
        if (!(cmd->msgid | cmd->address | cmd->data)) return -1;
    }
    memset(gCommands, 0, sizeof(gCommands));
    memcpy(gCommands, commands,
           (size_t)command_count * sizeof(YudiIccLeaseCommand));
    gCommandCount = command_count;
    gTcs = tcs;
    gConfigured = 1u;
    return 0;
}

extern "C" int yudi_icc_release_xnu_next_read_sequence(uint64_t *out)
{
    if (!out || gReadSequence == UINT64_MAX) return -1;
    ++gReadSequence;
    *out = gReadSequence;
    return 0;
}

extern "C" int yudi_icc_release_xnu_observe_read(
    YudiIccReleaseSource *source)
{
    uint64_t sequence = 0;
    int rc;

    if (!source || !gLedgerGeneration) return YUDI_IRS_ERR_INPUT;
    rc = yudi_icc_release_xnu_next_read_sequence(&sequence);
    if (rc != 0) return YUDI_IRS_ERR_SEQUENCE;
    return yudi_irs_observe_read(source, sequence, gLedgerGeneration,
                                 gLedgerGeneration);
}

extern "C" int yudi_icc_release_xnu_ledger_generation(uint64_t *out)
{
    if (!out || !gLedgerGeneration) return -1;
    *out = gLedgerGeneration;
    return 0;
}

extern "C" int yudi_icc_release_xnu_ledger_advance(uint64_t *out)
{
    if (!out || gLedgerGeneration == UINT64_MAX) return -1;
    if (!gLedgerGeneration) gLedgerGeneration = 1u;
    else ++gLedgerGeneration;
    /* A ledger generation change invalidates every frozen snapshot identity.
     * Once armed, the authority stays poisoned until reboot instead of letting
     * a later snapshot look consistent with the previous generation. */
    if (gAuthority.armed && !gAuthority.poisoned) {
        (void)yudi_irp_authority_poison(&gAuthority, YUDI_IRP_ERR_GENERATION);
        gLastError = YUDI_IRP_ERR_GENERATION;
    }
    *out = gLedgerGeneration;
    return 0;
}

extern "C" int yudi_icc_release_xnu_authority(YudiIccReleaseAuthority *out)
{
    if (!out) return YUDI_IRP_ERR_INPUT;
    *out = gAuthority;
    return YUDI_IRP_OK;
}

extern "C" int yudi_icc_release_xnu_last_error(void)
{
    return gLastError;
}

/* Owner-epoch producer bound to this provider: refuses to produce an epoch
 * before the real snapshot identity is frozen or after any poison, then
 * delegates to the release-source producer. It never accepts a caller epoch. */
extern "C" int yudi_icc_release_xnu_owner_epoch(
    YudiIccReleaseSource *source, const YudiIccRuntime *runtime,
    const YudiRscRegistrySnapshot *writers, uint64_t *out_epoch)
{
    if (!source || !runtime || !writers || !out_epoch)
        return YUDI_IRS_ERR_INPUT;
    if (yudi_irp_authority_poisoned(&gAuthority)) return YUDI_IRP_ERR_POISONED;
    if (!gAuthority.armed) return YUDI_IRP_ERR_UNBOUND;
    return yudi_irs_owner_epoch_produce(source, runtime, writers, out_epoch);
}
