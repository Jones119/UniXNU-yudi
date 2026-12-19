/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 production XNU platform provider.
 *
 * Resolves the weak provider consumed by yudi_gmu31_board_archive.c and
 * supplies the strict yudi-gmu31-xnu boot-arg callback.
 *
 * The platform sources are read from the UniXNU device tree, never from board
 * constants: the GMU node (compatible "qcom,adreno-gmu" or "qcom,gmu") gives
 * the GMU window from reg[0], its parent (the GPU node) gives the GPU window
 * from reg[0], "interrupts" gives the GMU interrupt and "firmware-name" gives
 * the firmware file name. Windows are translated through the arm-io ranges
 * property, exactly like the stage40 census and ICC release providers. The
 * observed values are handed to yudi_gmu31_platform.c, which validates them
 * against the recorded board evidence and returns one fixed error code per
 * missing or malformed node/value.
 *
 * The readiness of the owning subsystems (ICC release authority, RPMh, clock,
 * power, SMMU, GMU prepare) is reported by nobody yet, so the record carries
 * ready_mask = 0 and platform_prepared() stays 0: the archive keeps failing
 * closed with ERR_NOT_PREPARED before any gate, CM3 write or HFI call.
 * stage31_request()/stage32_inputs() are still unimplemented and fail closed.
 *
 * Compile assumptions to verify against a real XNU build (NOT verified here):
 *   - ADT properties are little-endian cells; exported arm-io children carry
 *     arm-io-relative reg offsets translated by the arm-io ranges property.
 *   - "interrupts" carries 1..8 32-bit cells and cell[0] is the GIC SPI.
 *   - "firmware-name" is a NUL-terminated file name without path separators.
 *
 * This file performs no MMIO, no CM3/HFI write, no RPMh/DDR/SMMU operation and
 * changes no eligibility or release_ready() state. */

#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSIterator.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

#include "yudi_gmu31_board_archive.h"
#include "yudi_gmu31_platform.h"

namespace {

constexpr unsigned kMaxTreeNodes = 4096u;
constexpr unsigned kMaxTreeDepth = 12u;
constexpr unsigned kMaxInterruptCells = 8u;

/* Exported arm-io children carry arm-io-relative reg offsets; the arm-io
 * ranges property gives the physical base used to translate them. */
struct ArmIoWindow {
    uint64_t child_base;
    uint64_t parent_base;
    uint64_t size;
    bool relative;
};

static ArmIoWindow gArmIo;

static YudiGmu31PlatformStatus gStatus;
static bool gStatusResolved;
static int gStatusError = YUDI_GMU31_PLATFORM_ERR_INPUT;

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

static bool property_has_string(IORegistryEntry *entry, const char *want)
{
    const uint8_t *bytes = nullptr;
    size_t length = 0, start = 0, want_len;

    if (!want || !property_bytes(entry, "compatible", &bytes, &length))
        return false;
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

static bool gmu_compatible(IORegistryEntry *entry)
{
    return property_has_string(entry, "qcom,adreno-gmu") ||
           property_has_string(entry, "qcom,gmu");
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

/* Read the first reg pair. A truncated entry is rejected instead of guessing
 * address/size cell counts from the parent node. */
static bool reg_base_size(IORegistryEntry *entry, uint32_t *out_base,
                          uint32_t *out_size)
{
    const uint8_t *bytes = nullptr;
    size_t length = 0;
    uint64_t offset, size, base, relative;

    if (!entry || !out_base || !out_size) return false;
    if (!property_bytes(entry, "reg", &bytes, &length)) return false;
    if (length < 2u * sizeof(uint64_t)) return false;
    offset = read_le64(bytes);
    size = read_le64(bytes + sizeof(uint64_t));
    if (size == 0u || size > UINT32_MAX) return false;
    base = offset;
    if (gArmIo.relative) {
        if (offset < gArmIo.child_base) return false;
        relative = offset - gArmIo.child_base;
        if (relative > gArmIo.size || size > gArmIo.size - relative)
            return false;
        base = gArmIo.parent_base + relative;
        if (base < gArmIo.parent_base) return false;
    }
    if (base == 0u || base > UINT32_MAX) return false;
    if (base + size > 0x100000000ull) return false;
    *out_base = (uint32_t)base;
    *out_size = (uint32_t)size;
    return true;
}

static bool read_interrupt(IORegistryEntry *entry, uint32_t *out_irq)
{
    const uint8_t *bytes = nullptr;
    size_t length = 0;

    if (!entry || !out_irq) return false;
    if (!property_bytes(entry, "interrupts", &bytes, &length)) return false;
    if (length < sizeof(uint32_t) ||
        length > kMaxInterruptCells * sizeof(uint32_t))
        return false;
    *out_irq = read_le32(bytes);
    return true;
}

/* An unterminated or oversized name is carried through so the validator
 * reports firmware-name instead of a generic missing value. */
static bool read_firmware_name(IORegistryEntry *entry,
                               YudiGmu31PlatformRecord *record)
{
    const uint8_t *bytes = nullptr;
    size_t length = 0, text_len = 0;

    if (!entry || !record) return false;
    if (!property_bytes(entry, "firmware-name", &bytes, &length)) return false;
    while (text_len < length && bytes[text_len] != 0u) ++text_len;
    if (text_len >= YUDI_GMU31_PLATFORM_MAX_FIRMWARE_NAME) {
        record->firmware_len = (uint32_t)text_len;
        return true;
    }
    if (text_len != 0u) memcpy(record->firmware, bytes, text_len);
    record->firmware[text_len] = '\0';
    record->firmware_len = (uint32_t)text_len;
    return true;
}

/* Collect the first GMU candidate and its parent. A second match, or a tree
 * that exceeds the node/depth bound, is ambiguous: no window is attributed. */
static void collect_gmu(IORegistryEntry *entry, unsigned depth,
                        unsigned *visited, IORegistryEntry *parent,
                        IORegistryEntry **out_gmu, IORegistryEntry **out_parent,
                        bool *ambiguous)
{
    OSIterator *iterator;

    if (!entry || !visited || !out_gmu || !out_parent || !ambiguous) {
        if (ambiguous) *ambiguous = true;
        return;
    }
    if (*ambiguous) return;
    if (depth > kMaxTreeDepth || *visited >= kMaxTreeNodes) {
        *ambiguous = true;
        return;
    }
    ++(*visited);
    if (gmu_compatible(entry)) {
        if (*out_gmu) {
            *ambiguous = true;
            return;
        }
        *out_gmu = entry;
        *out_parent = parent;
    }
    iterator = entry->getChildIterator(gIODTPlane);
    if (!iterator) return;
    IORegistryEntry *child;
    while ((child = OSDynamicCast(IORegistryEntry,
                                  iterator->getNextObject())) != nullptr) {
        collect_gmu(child, depth + 1u, visited, entry, out_gmu, out_parent,
                    ambiguous);
        if (*ambiguous) break;
    }
    iterator->release();
}

static bool find_gmu_node(IORegistryEntry **out_gmu,
                          IORegistryEntry **out_parent, bool *ambiguous)
{
    static const char *const kRootPaths[] = {"/arm-io", "/"};

    if (!out_gmu || !out_parent || !ambiguous) return false;
    *out_gmu = nullptr;
    *out_parent = nullptr;
    *ambiguous = false;
    for (unsigned i = 0; i < sizeof(kRootPaths) / sizeof(kRootPaths[0]); ++i) {
        unsigned visited = 0;
        bool tree_ambiguous = false;
        IORegistryEntry *root =
            IORegistryEntry::fromPath(kRootPaths[i], gIODTPlane);

        if (!root) continue;
        memset(&gArmIo, 0, sizeof(gArmIo));
        if (i == 0u && !read_arm_io_window(root)) {
            root->release();
            continue;
        }
        collect_gmu(root, 0u, &visited, nullptr, out_gmu, out_parent,
                    &tree_ambiguous);
        root->release();
        if (tree_ambiguous) {
            *ambiguous = true;
            *out_gmu = nullptr;
            *out_parent = nullptr;
            return false;
        }
        if (*out_gmu) return true;
    }
    return false;
}

/* Fill the record from the live device tree. The record is zeroed here, so the
 * caller only has to declare it; absent values stay unobserved so the validator
 * reports the exact missing fact. */
static void resolve_record(YudiGmu31PlatformRecord *record)
{
    IORegistryEntry *gmu = nullptr;
    IORegistryEntry *gpu = nullptr;
    bool ambiguous = false;
    uint32_t base = 0, size = 0, irq = 0;

    if (!record) return;
    memset(record, 0, sizeof(*record));
    record->struct_version = YUDI_GMU31_PLATFORM_VERSION;
    record->struct_size = (uint32_t)sizeof(*record);
    /* No subsystem reports readiness yet; never implied by this provider. */
    record->ready_mask = 0u;
    if (!find_gmu_node(&gmu, &gpu, &ambiguous)) {
        if (ambiguous) record->ambiguous = 1u;
        return;
    }
    record->observed_mask |= YUDI_GMU31_PLATFORM_OBS_GMU_NODE;
    if (reg_base_size(gmu, &base, &size)) {
        record->observed_mask |= YUDI_GMU31_PLATFORM_OBS_GMU_WINDOW;
        record->gmu_base = base;
        record->gmu_size = size;
    }
    if (gpu && reg_base_size(gpu, &base, &size)) {
        record->observed_mask |= YUDI_GMU31_PLATFORM_OBS_GPU_WINDOW;
        record->gpu_base = base;
        record->gpu_size = size;
    }
    if (read_interrupt(gmu, &irq)) {
        record->observed_mask |= YUDI_GMU31_PLATFORM_OBS_IRQ;
        record->irq = irq;
    }
    if (read_firmware_name(gmu, record))
        record->observed_mask |= YUDI_GMU31_PLATFORM_OBS_FIRMWARE;
}

/* Resolve once per boot. The status is stable afterwards: a retained session
 * must not re-probe the tree and must not report a different reason. */
static int resolve_status(void)
{
    YudiGmu31PlatformRecord record;

    if (gStatusResolved) return gStatusError;
    resolve_record(&record);
    gStatusError = yudi_gmu31_platform_evaluate(&record, &gStatus);
    gStatusResolved = true;
    IOLog("yudi-gmu31: platform %s missing=0x%x prepared=%u\n",
          yudi_gmu31_platform_error_name(gStatusError),
          (unsigned)gStatus.missing_mask, (unsigned)gStatus.prepared);
    return gStatusError;
}

static int boot_arg_enabled(void *)
{
    int value = 0;

    if (!PE_parse_boot_argn("yudi-gmu31-xnu", &value, sizeof(value)))
        return 0;
    return value == 1 ? 1 : 0;
}

static int platform_prepared(void *)
{
    /* The tree resolution above is real, but no prerequisite owner reports
     * ready yet, so this stays 0 and the archive fails closed. */
    return resolve_status() == YUDI_GMU31_PLATFORM_OK ? 1 : 0;
}

/* Gate inputs need the ICC release authority, RPMh transport, clock, power,
 * SMMU and GMU prepare providers; none is wired in this stage. */
static int stage31_request(void *, const YudiGmu31GateRequest **out_request)
{
    if (out_request) *out_request = nullptr;
    return -1;
}

static int stage32_inputs(void *, YudiGmu31ArchiveStage32Input *out_inputs)
{
    if (out_inputs) memset(out_inputs, 0, sizeof(*out_inputs));
    return -1;
}

static YudiGmu31ArchiveBackend gPlatformBackend = {
    YUDI_GMU31_ARCHIVE_BACKEND_VERSION,
    (uint32_t)sizeof(YudiGmu31ArchiveBackend),
    nullptr,
    boot_arg_enabled,
    platform_prepared,
    stage31_request,
    stage32_inputs,
};

} // namespace

extern "C" int yudi_gmu31_xnu_platform_backend(
    const YudiGmu31ArchiveBackend **out)
{
    if (!out) return -1;
    *out = &gPlatformBackend;
    return 0;
}

/* Read-only status export for the kernel log and diagnostics. Resolving here
 * has the same fail-closed effect as platform_prepared(). */
extern "C" int yudi_gmu31_xnu_platform_status(
    const YudiGmu31PlatformStatus **out_status)
{
    int rc = resolve_status();

    if (out_status) *out_status = &gStatus;
    return rc;
}
