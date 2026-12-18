/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stage40 XNU platform glue: ADT device-tree lookup + read-only IO mappings.
 *
 * This file contains no board address, TCS layout or diting/yudi constant. RSC
 * and command-db windows, drv-id, tcs-offset, tcs-config and wait mask are
 * read from the UniXNU device tree. The mapping adapter only exposes map
 * read-only + read32 callbacks; no write callback is passed to the census.
 *
 * Compile assumptions (verify against the local UniXNU/XNU tree):
 *   - UniXNU ADT properties use big-endian 32-bit cells at IOKit gIODTPlane.
 *   - The RSC node is identified by compatible "qcom,rpmh-rsc", the command-db
 *     reserved-memory node by compatible "qcom,cmd-db".
 *   - The RSC node reg property uses its parent's #address-cells/#size-cells.
 *   - The apps voter is the RSC candidate with the most reg entries; a tie,
 *     malformed candidate or any node/candidate/depth truncation fails closed.
 *     If UniXNU exposes an explicit voter selector property, replace
 *     read_rsc_geometry() only.
 *   - bcm_voter child qcom,tcs-wait is used when present; absent means the
 *     Linux ACTIVE_ONLY default (3).
 */
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSIterator.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

#include "yudi_stage40_board_archive.h"
#include "yudi_stage40_census_adapter.h"

namespace {

constexpr uint32_t kMaxTreeNodes = 4096u;
constexpr unsigned kMaxTreeDepth = 12u;
constexpr unsigned kMaxRscCandidates = 4u;

struct RegEntry {
    uint32_t base;
    uint32_t size;
};

struct RscCandidate {
    IORegistryEntry *entry;
    IORegistryEntry *parent;
    unsigned reg_count;
};

struct XnuMapping {
    IOMemoryMap *maps[YUDI_STAGE40_WINDOW_COUNT];
    volatile uint32_t *words[YUDI_STAGE40_WINDOW_COUNT];
    uint32_t bases[YUDI_STAGE40_WINDOW_COUNT];
    uint32_t sizes[YUDI_STAGE40_WINDOW_COUNT];
    unsigned open_mask;
    bool in_use;
};

static XnuMapping gMapping;

/* ADT properties are little-endian cells and reg pairs pack two little-endian
 * 64-bit values. Exported arm-io children carry arm-io-relative reg offsets;
 * the arm-io ranges property gives the physical base to translate them. */
struct ArmIoWindow {
    uint64_t child_base;
    uint64_t parent_base;
    uint64_t size;
    bool relative;
};

static ArmIoWindow gArmIo;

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

static bool read_arm_io_window(IORegistryEntry *root)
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
    if (gArmIo.size == 0u) return false;
    gArmIo.relative = true;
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
    if (length == 0u || length % (2u * sizeof(uint64_t)) != 0u)
        return false;
    count = (uint32_t)(length / (2u * sizeof(uint64_t)));
    if (count == 0u || count > max_entries) return false;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t *cursor = bytes + (size_t)i * 2u * sizeof(uint64_t);
        uint64_t offset = read_le64(cursor);
        uint64_t size = read_le64(cursor + sizeof(uint64_t));
        uint64_t base = offset;

        if (size == 0u || size > UINT32_MAX) return false;
        if (gArmIo.relative) {
            uint64_t relative;
            if (offset < gArmIo.child_base) return false;
            relative = offset - gArmIo.child_base;
            if (relative > gArmIo.size || size > gArmIo.size - relative)
                return false;
            base = gArmIo.parent_base + relative;
            if (base < gArmIo.parent_base) return false;
        }
        if (base == 0u || base > UINT32_MAX) return false;
        out[i].base = (uint32_t)base;
        out[i].size = (uint32_t)size;
    }
    *out_count = count;
    return true;
}

static void collect_nodes(IORegistryEntry *entry, const char *compatible,
                          RscCandidate *out, unsigned *count,
                          unsigned *visited, unsigned depth,
                          IORegistryEntry *parent, bool *overflow)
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
        if (*count >= kMaxRscCandidates) {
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

static bool find_nodes_in_root(IORegistryEntry *root, const char *compatible,
                               RscCandidate *out, unsigned *out_count,
                               bool *overflow)
{
    unsigned visited = 0;

    if (!root || !out || !out_count || !overflow) return false;
    *out_count = 0;
    *overflow = false;
    collect_nodes(root, compatible, out, out_count, &visited, 0u, nullptr,
                  overflow);
    return !*overflow && *out_count != 0u;
}

static bool find_nodes(const char *compatible, RscCandidate *out,
                       unsigned *out_count)
{
    static const char *const kRootPaths[] = {
        "/arm-io",
        "/",
    };

    if (!compatible || !out || !out_count) return false;
    *out_count = 0;
    for (unsigned i = 0; i < sizeof(kRootPaths) / sizeof(kRootPaths[0]); ++i) {
        IORegistryEntry *root = IORegistryEntry::fromPath(kRootPaths[i],
                                                         gIODTPlane);
        bool overflow = false;
        if (!root) continue;
        memset(&gArmIo, 0, sizeof(gArmIo));
        if (i == 0u && !read_arm_io_window(root)) {
            root->release();
            continue;
        }
        bool found = find_nodes_in_root(root, compatible, out, out_count,
                                        &overflow);
        root->release();
        if (overflow) return false;
        if (found) return true;
    }
    return false;
}

static bool child_wait_mask(IORegistryEntry *entry, uint32_t *out)
{
    OSIterator *iterator = entry ? entry->getChildIterator(gIODTPlane)
                                 : nullptr;
    bool found = false;

    if (!iterator || !out) return false;
    IORegistryEntry *child;
    while ((child = OSDynamicCast(IORegistryEntry,
                                  iterator->getNextObject())) != nullptr) {
        uint32_t value = 0;
        if (property_u32(child, "qcom,tcs-wait", &value)) {
            *out = value;
            found = true;
            break;
        }
    }
    iterator->release();
    return found;
}

struct RscGeometry {
    uint32_t controller_base;
    uint32_t controller_size;
    uint32_t drv_window_base;
    uint32_t drv_window_size;
    uint32_t drv_id;
    uint32_t tcs_offset;
    uint32_t wait_mask;
    uint32_t tcs_config[YUDI_STAGE40_TCS_CONFIG_CELLS];
    unsigned reg_count;
};

static bool parse_rsc_candidate(const RscCandidate *candidate,
                                RscGeometry *out)
{
    RegEntry entries[8];
    unsigned count = 0;
    uint32_t drv_id = 0, tcs_offset = 0, wait_mask = 0;
    uint64_t end;

    if (!candidate || !candidate->entry || !candidate->parent || !out)
        return false;
    if (!reg_entries(candidate->entry, entries, 8u, &count))
        return false;
    if (!property_u32(candidate->entry, "qcom,drv-id", &drv_id) ||
        !property_u32(candidate->entry, "qcom,tcs-offset", &tcs_offset) ||
        !property_cells(candidate->entry, "qcom,tcs-config", out->tcs_config,
                        YUDI_STAGE40_TCS_CONFIG_CELLS))
        return false;
    if (drv_id > 3u || drv_id >= count) return false;
    if (!child_wait_mask(candidate->entry, &wait_mask))
        wait_mask = YUDI_STAGE40_RSC_DEFAULT_WAIT_MASK;
    end = (uint64_t)entries[count - 1u].base + entries[count - 1u].size;
    if (end < entries[0].base || end - entries[0].base > UINT32_MAX)
        return false;
    out->controller_base = entries[0].base;
    out->controller_size = (uint32_t)(end - entries[0].base);
    out->drv_window_base = entries[drv_id].base;
    out->drv_window_size = entries[drv_id].size;
    out->drv_id = drv_id;
    out->tcs_offset = tcs_offset;
    out->wait_mask = wait_mask;
    out->reg_count = count;
    return true;
}

static bool read_rsc_geometry(RscGeometry *best)
{
    RscCandidate candidates[kMaxRscCandidates];
    unsigned count = 0, parsed = 0;
    RscGeometry selected;
    bool have_selected = false;

    if (!find_nodes("qcom,rpmh-rsc", candidates, &count) || count == 0u)
        return false;
    for (unsigned i = 0; i < count; ++i) {
        RscGeometry geometry;
        memset(&geometry, 0, sizeof(geometry));
        if (!parse_rsc_candidate(&candidates[i], &geometry)) return false;
        ++parsed;
        if (!have_selected || geometry.reg_count > selected.reg_count) {
            selected = geometry;
            have_selected = true;
        } else if (geometry.reg_count == selected.reg_count) {
            return false;
        }
    }
    if (!have_selected || parsed != count) return false;
    *best = selected;
    return true;
}

static bool read_cmd_db_geometry(uint32_t *out_base, uint32_t *out_size)
{
    RscCandidate candidates[kMaxRscCandidates];
    RegEntry entries[2];
    unsigned count = 0, entries_count = 0;

    if (!out_base || !out_size) return false;
    if (!find_nodes("qcom,cmd-db", candidates, &count) || count != 1u)
        return false;
    if (!reg_entries(candidates[0].entry, entries, 2u, &entries_count) ||
        entries_count == 0u)
        return false;
    *out_base = entries[0].base;
    *out_size = entries[0].size;
    return true;
}

static bool read_platform_geometry(YudiStage40Geometry *out_geometry)
{
    YudiStage40PlatformProperties properties;
    RscGeometry rsc;
    uint32_t cmd_base = 0, cmd_size = 0;

    if (!out_geometry) return false;
    memset(&properties, 0, sizeof(properties));
    memset(&rsc, 0, sizeof(rsc));
    if (!read_rsc_geometry(&rsc)) return false;
    if (!read_cmd_db_geometry(&cmd_base, &cmd_size)) return false;
    properties.struct_version = YUDI_STAGE40_PLATFORM_VERSION;
    properties.struct_size = (uint32_t)sizeof(properties);
    properties.source = YUDI_STAGE40_SOURCE_ADT;
    properties.voter_index = 0u;
    properties.controller_base = rsc.controller_base;
    properties.controller_size = rsc.controller_size;
    properties.drv_window_base = rsc.drv_window_base;
    properties.drv_window_size = rsc.drv_window_size;
    properties.cmd_db_base = cmd_base;
    properties.cmd_db_size = cmd_size;
    properties.drv_id = rsc.drv_id;
    properties.tcs_offset = rsc.tcs_offset;
    properties.wait_mask = rsc.wait_mask;
    memcpy(properties.tcs_config, rsc.tcs_config,
           sizeof(properties.tcs_config));
    return yudi_stage40_geometry_from_properties(&properties, out_geometry) ==
           YUDI_STAGE40_OK;
}

static int map_read_only(void *ctx, unsigned window, uint32_t base,
                         uint32_t size)
{
    XnuMapping *mapping = static_cast<XnuMapping *>(ctx);
    IODeviceMemory *memory;
    IOMemoryMap *map;

    if (!mapping || mapping != &gMapping ||
        window >= YUDI_STAGE40_WINDOW_COUNT || base == 0u || size == 0u)
        return -1;
    if (mapping->open_mask & (1u << window)) return -1;
    memory = IODeviceMemory::withRange(base, size);
    if (!memory) return -1;
    map = memory->map(kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly);
    memory->release();
    if (!map) return -1;
    volatile uint32_t *words =
        reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
    if (!words) {
        map->release();
        return -1;
    }
    mapping->maps[window] = map;
    mapping->words[window] = words;
    mapping->bases[window] = base;
    mapping->sizes[window] = size;
    mapping->open_mask |= (1u << window);
    return 0;
}

static void unmap_window(void *ctx, unsigned window)
{
    XnuMapping *mapping = static_cast<XnuMapping *>(ctx);

    if (!mapping || mapping != &gMapping ||
        window >= YUDI_STAGE40_WINDOW_COUNT)
        return;
    if ((mapping->open_mask & (1u << window)) == 0u) return;
    if (mapping->maps[window]) mapping->maps[window]->release();
    mapping->maps[window] = nullptr;
    mapping->words[window] = nullptr;
    mapping->bases[window] = 0;
    mapping->sizes[window] = 0;
    mapping->open_mask &= ~(1u << window);
}

static int read32_window(void *ctx, unsigned window, uint32_t offset,
                         uint32_t *value)
{
    XnuMapping *mapping = static_cast<XnuMapping *>(ctx);

    if (!mapping || mapping != &gMapping || !value ||
        window >= YUDI_STAGE40_WINDOW_COUNT)
        return -1;
    if ((mapping->open_mask & (1u << window)) == 0u ||
        !mapping->words[window])
        return -1;
    if ((offset & 3u) != 0u ||
        (uint64_t)offset + 4u > (uint64_t)mapping->sizes[window])
        return -1;
    *value = mapping->words[window][offset >> 2];
    return 0;
}

static int boot_arg_enabled(void *)
{
    int value = 0;

    if (!PE_parse_boot_argn(YUDI_STAGE40_BOARD_BOOT_ARG, &value,
                            sizeof(value)))
        return 0;
    return value == 1 ? 1 : 0;
}

static int platform_acquire(void *, YudiStage40Geometry *out_geometry,
                            YudiStage40PlatformMap *out_map)
{
    if (!out_geometry || !out_map) return -1;
    memset(&gMapping, 0, sizeof(gMapping));
    if (!read_platform_geometry(out_geometry)) {
        IOLog("yudi-stage40: platform geometry unavailable; fail closed\n");
        return -1;
    }
    gMapping.in_use = true;
    memset(out_map, 0, sizeof(*out_map));
    out_map->struct_version = YUDI_STAGE40_PLATFORM_VERSION;
    out_map->struct_size = (uint32_t)sizeof(*out_map);
    out_map->ctx = &gMapping;
    out_map->map_read_only = map_read_only;
    out_map->unmap = unmap_window;
    out_map->read32 = read32_window;
    return 0;
}

static void platform_release(void *)
{
    unmap_window(&gMapping, YUDI_STAGE40_RSC_WINDOW);
    unmap_window(&gMapping, YUDI_STAGE40_CMD_DB_WINDOW);
    memset(&gMapping, 0, sizeof(gMapping));
}

static int census_run(void *, const YudiStage40Geometry *geometry,
                      const YudiStage40ReadOps *read_ops)
{
    return yudi_stage40_census_adapter_run(geometry, read_ops);
}

static YudiStage40BoardBackend gBackend = {
    YUDI_STAGE40_BOARD_BACKEND_VERSION,
    (uint32_t)sizeof(YudiStage40BoardBackend),
    &gMapping,
    boot_arg_enabled,
    platform_acquire,
    platform_release,
    census_run,
};

} // namespace

extern "C" int yudi_stage40_xnu_platform_backend(
    const YudiStage40BoardBackend **out)
{
    if (!out) return -1;
    *out = &gBackend;
    return 0;
}
