/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 production XNU platform provider.
 *
 * Resolves the weak provider consumed by yudi_gmu31_board_archive.c and
 * supplies the strict yudi-gmu31-xnu boot-arg callback.
 *
 * Stage5 selects the five GPU platform descriptor nodes by their
 * "unixnu,adt-name" value ("gpu", "gpu-rscc", "gmu", "gmu-pdc", "gmu-ao"),
 * never by a board constant and never by a diting-derived reg order. The
 * values are the ones recorded from this tablet's decoded stock FDT:
 *
 *   GPU 0x03d00000+0x40000, SPI 300; RSCC 0x03d50000+0x10000;
 *   GMU 0x03d68000+0x37000, HFI SPI 304, GMU SPI 305, gmu_gen70000.bin;
 *   GMU PDC 0x0b290000+0x10000; GMU AO 0x03d40000+0x10000;
 *   seven GMU clocks and the vddcx/vdd rails.
 *
 * Windows are translated through the arm-io ranges property, exactly like the
 * stage40 census and ICC release providers. The observed facts go to
 * yudi_gmu31_stage5_evaluate(), which validates them and reports one fixed
 * error code per missing or malformed node/value. A duplicated adt-name is
 * ambiguous: no node is selected and the provider fails closed.
 *
 * Owner readiness comes only from yudi_gmu31_ready_mask(). The CLOCK owner can
 * report 1<<2 from read-only observations (yudi_gmu31_clock_ready_xnu.cpp);
 * the other five owners report nothing, and stage5 requires all six bits, so
 * platform_prepared() stays 0 and the archive keeps failing closed with
 * ERR_NOT_PREPARED before any gate, CM3 write or HFI call.
 * stage31_request()/stage32_inputs() remain unimplemented.
 *
 * The same resolution publishes a read-only YudiGmu31Diag snapshot through
 * yudi_gmu31_xnu_platform_diag() and emits one diagnostic line per boot that
 * names the error codes, the missing node/attribute masks, ready_mask and
 * stage31=unwired. The line is best effort: it changes no return code, is not
 * emitted twice and cannot report an unprepared platform as prepared.
 *
 * The CLOCK read-only observation extension (yudi_gmu31_clk_read_ext_xnu.cpp)
 * runs at the same point behind the same inherited cx-read gate and only logs
 * three-sample observations; it has no report path.
 *
 * Compile assumptions to verify against a real XNU build (NOT verified here):
 *   - ADT properties are little-endian cells and exported arm-io children carry
 *     arm-io-relative reg offsets translated by the arm-io ranges property.
 *   - "interrupts" follows the parent GIC's specifier width, which this board
 *     declares as #interrupt-cells = 4: <type number flags 0>. The 3-cell
 *     <type number flags> and bare 1-cell forms stay accepted. The SPI number
 *     is cell[1] for 3/4 cells (type must be 0, and cell[3] must be 0 for 4)
 *     and cell[0] for 1 cell. The width of one entry is derived from the
 *     interrupt-names count, never assumed; a list containing an empty name
 *     slot is refused rather than re-indexed.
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

#include "yudi_cmd_db.h"
#include "yudi_cx_power.h"
#include "yudi_gmu31_board_archive.h"
#include "yudi_gmu31_icc_ready.h"
#include "yudi_icc_release_provider.h"
#include "yudi_rpmh_xnu.h"

extern "C" int yudi_icc_release_xnu_platform_read(
    YudiIccTopology *topology, const uint8_t **cmd_db, uint32_t *cmd_db_len);
#include "yudi_gmu31_cx_read.h"
#include "yudi_gmu31_diag.h"
#include "yudi_gmu31_platform.h"
#include "yudi_gmu31_stage5.h"

/* Read-only CX snapshot glue (yudi_gmu31_cx_read_xnu.cpp). Called from the
 * existing resolution point below; default-off boot argument, one attempt per
 * boot, no write and no effect on `prepared`. */
extern "C" void yudi_gmu31_cx_read_boot(uint32_t window_base,
                                        uint32_t window_size,
                                        unsigned window_valid);

/* Write-capable CX enable glue (yudi_gmu31_cx_enable_xnu.cpp). Same call site
 * and same boot argument, but it acts only on the exact value 2 and is off for
 * every other value, so the read-only path above keeps value 1. No new switch,
 * no effect on `prepared`. */
extern "C" void yudi_gmu31_cx_enable_boot(uint32_t window_base,
                                          uint32_t window_size,
                                          unsigned window_valid);

/* CLOCK owner readiness producer (yudi_gmu31_clock_ready_xnu.cpp). Read-only,
 * called once at the resolution point, and gated by the existing experimental
 * yudi-gmu31-cx-read argument (value 1 or 2) so a default boot performs none of
 * its reads. It reports YUDI_GMU31_READY_CLOCK only when every read-only
 * condition is proven; conditions 1/2 read the board GCC window read-only and
 * condition 6 still needs a measurement write, so the expected verdict is
 * ready=0. */
extern "C" void yudi_gmu31_clock_ready_boot(uint32_t window_base,
                                            uint32_t window_size,
                                            unsigned window_valid);

/* CLOCK read-only observation extension (yudi_gmu31_clk_read_ext_xnu.cpp).
 * Same call site and same inherited yudi-gmu31-cx-read gate (1|2), so a default
 * boot maps nothing and reads nothing. It samples GX GDSCR (+0x3105c), CX
 * HW_CTRL (+0x3153c) and GCC +0x62000 three times each and prints one line per
 * item plus a summary; it has no report path and cannot change ready_mask,
 * prepared, missing, an eligibility or release_ready(). */
extern "C" void yudi_gmu31_clk_read_ext_boot(uint32_t window_base,
                                             uint32_t window_size,
                                             unsigned window_valid);

/* Stage31 clock-tree write candidate (yudi_gmu31_clock_write_xnu.cpp). Same
 * window and same one-shot rule, but its own default-off boot argument, because
 * this sequence is not a CX operation. It touches neither prepared nor
 * ready_mask nor missing, and a completed sequence is a set of register requests
 * with their readbacks, not a clock rate. */
extern "C" void yudi_gmu31_clock_write_boot(uint32_t window_base,
                                            uint32_t window_size,
                                            unsigned window_valid);

/* Opt-in SMMU owner bring-up (YudiGpuClockProbe.cpp, yudi-gmu31-smmu=1).
 * Reuses the hardware-verified stage21 bank2/ASID5/SID5 context setup and
 * submits the real outcome to yudi_gmu31_smmu_ready_submit(). Weak so
 * standalone host tests link without YudiGpuClockProbe.cpp. */
extern "C" void yudi_gmu31_smmu_boot_once(void) __attribute__((weak_import));

namespace {

constexpr unsigned kMaxTreeNodes = 4096u;
constexpr unsigned kMaxTreeDepth = 12u;

/* gmu_clk, cxo_clk, axi_clk, memnoc_clk, ahb_clk, hub_clk, apb_pclk. */
constexpr const char *kClockNames[7] = {
    "gmu_clk", "cxo_clk", "axi_clk", "memnoc_clk",
    "ahb_clk", "hub_clk", "apb_pclk",
};

/* vddcx, vdd. */
constexpr const char *kPowerNames[2] = { "vddcx", "vdd" };

/* Exported arm-io children carry arm-io-relative reg offsets; the arm-io
 * ranges property gives the physical base used to translate them. */
struct ArmIoWindow {
    uint64_t child_base;
    uint64_t parent_base;
    uint64_t size;
    bool relative;
};

struct NodeSet {
    IORegistryEntry *gpu;
    IORegistryEntry *gmu;
    IORegistryEntry *rscc;
    IORegistryEntry *pdc;
    IORegistryEntry *ao;
    bool ambiguous;
};

static ArmIoWindow gArmIo;

static YudiGmu31PlatformStatus gCoreStatus;
static YudiGmu31Stage5Status gStage5Status;
static YudiGmu31Diag gDiag;
static bool gStatusResolved;
static int gCoreError = YUDI_GMU31_PLATFORM_ERR_INPUT;
static int gStage5Error = YUDI_GMU31_STAGE5_ERR_INPUT;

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

/* Exact match against one NUL-separated string property entry. */
static bool property_string_is(IORegistryEntry *entry, const char *name,
                               const char *want)
{
    const uint8_t *bytes = nullptr;
    size_t length = 0, start = 0, want_len;

    if (!entry || !name || !want) return false;
    if (!property_bytes(entry, name, &bytes, &length)) return false;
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

/* Interrupt specifier width for one entry, normalised to the SPI number.
 * The board GIC declares #interrupt-cells = 4, so the ADT carries
 * <type number flags 0>; <type number flags> and a bare u32 remain accepted. */
static bool interrupt_number(const uint8_t *bytes, size_t width,
                             size_t index, uint32_t *out_irq)
{
    const uint8_t *cell;

    if (!bytes || !out_irq || width == 0u) return false;
    cell = bytes + index * width * sizeof(uint32_t);
    if (width == 1u) {
        *out_irq = read_le32(cell);
        return true;
    }
    if (width == 3u || width == 4u) {
        if (read_le32(cell) != 0u) return false;
        if (width == 4u && read_le32(cell + 3u * sizeof(uint32_t)) != 0u)
            return false;
        *out_irq = read_le32(cell + sizeof(uint32_t));
        return true;
    }
    return false;
}

/* Reads the interrupt selected by interrupt-names. When the node carries one
 * interrupt and no names, that interrupt is used; more than one unnamed
 * interrupt cannot be attributed and fails. */
static bool interrupt_by_name(IORegistryEntry *entry, const char *want,
                              uint32_t *out_irq)
{
    const uint8_t *ints = nullptr;
    const uint8_t *names = nullptr;
    size_t ints_len = 0, names_len = 0;
    size_t cells = 0, names_count = 0, width = 0;
    int index = -1;
    size_t start = 0, word = 0, want_len;

    if (!entry || !want || !out_irq) return false;
    if (!property_bytes(entry, "interrupts", &ints, &ints_len) ||
        ints_len == 0u || ints_len % sizeof(uint32_t) != 0u)
        return false;
    cells = ints_len / sizeof(uint32_t);
    if (property_bytes(entry, "interrupt-names", &names, &names_len)) {
        want_len = strlen(want);
        word = 0;
        /* An empty slot between names has no specifier to name. Skipping it
         * would shift every later index onto the wrong interrupt, so the list
         * is refused (fail-closed). A trailing run of NUL bytes is padding
         * after the last name, not a slot. */
        while (start < names_len) {
            size_t end = start;

            while (end < names_len && names[end] != 0u) ++end;
            if (end == start) {
                for (size_t i = start; i < names_len; ++i) {
                    if (names[i] != 0u) return false;
                }
                break;
            }
            if (index < 0 && end - start == want_len &&
                memcmp(names + start, want, want_len) == 0)
                index = (int)word;
            ++word;
            start = end + 1u;
        }
        names_count = word;
        if (index < 0 || names_count == 0u || cells % names_count != 0u)
            return false;
        width = cells / names_count;
        if (width != 1u && width != 3u && width != 4u) return false;
        return interrupt_number(ints, width, (size_t)index, out_irq);
    }
    if (cells != 1u && cells != 3u && cells != 4u) return false;
    return interrupt_number(ints, cells, 0u, out_irq);
}

/* Maps a name list onto a bit mask. observed is false only when the property
 * is absent; unknown counts names the map does not contain. */
static bool name_mask(IORegistryEntry *entry, const char *property,
                      const char *const *names, unsigned name_count,
                      uint32_t *out_mask, uint32_t *out_unknown)
{
    const uint8_t *bytes = nullptr;
    size_t length = 0, start = 0;
    uint32_t mask = 0;
    uint32_t unknown = 0;

    if (!entry || !property || !names || !out_mask || !out_unknown)
        return false;
    if (!property_bytes(entry, property, &bytes, &length)) return false;
    for (size_t i = 0; i <= length; ++i) {
        bool matched = false;

        if (i == length || bytes[i] == 0u) {
            size_t word_len = i - start;
            if (word_len == 0u) {
                start = i + 1u;
                continue;
            }
            for (unsigned n = 0; n < name_count; ++n) {
                size_t want_len = strlen(names[n]);
                if (word_len == want_len &&
                    memcmp(bytes + start, names[n], want_len) == 0) {
                    mask |= 1u << n;
                    matched = true;
                    break;
                }
            }
            if (!matched) ++unknown;
            start = i + 1u;
        }
    }
    *out_mask = mask;
    *out_unknown = unknown;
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

static void collect_nodes(IORegistryEntry *entry, unsigned depth,
                          unsigned *visited, NodeSet *set)
{
    OSIterator *iterator;
    const char *adt_names[5] = { "gpu", "gpu-rscc", "gmu", "gmu-pdc", "gmu-ao" };
    IORegistryEntry **slots[5] = { &set->gpu, &set->rscc, &set->gmu,
                                   &set->pdc, &set->ao };

    if (!entry || !visited || !set) {
        if (set) set->ambiguous = true;
        return;
    }
    if (set->ambiguous) return;
    if (depth > kMaxTreeDepth || *visited >= kMaxTreeNodes) {
        set->ambiguous = true;
        return;
    }
    ++(*visited);
    for (unsigned i = 0; i < 5u; ++i) {
        if (!property_string_is(entry, "unixnu,adt-name", adt_names[i]))
            continue;
        if (*slots[i]) {
            set->ambiguous = true;
            return;
        }
        *slots[i] = entry;
    }
    iterator = entry->getChildIterator(gIODTPlane);
    if (!iterator) return;
    IORegistryEntry *child;
    while ((child = OSDynamicCast(IORegistryEntry,
                                  iterator->getNextObject())) != nullptr) {
        collect_nodes(child, depth + 1u, visited, set);
        if (set->ambiguous) break;
    }
    iterator->release();
}

static bool find_nodes(NodeSet *set)
{
    static const char *const kRootPaths[] = { "/arm-io", "/" };

    if (!set) return false;
    memset(set, 0, sizeof(*set));
    for (unsigned i = 0; i < sizeof(kRootPaths) / sizeof(kRootPaths[0]); ++i) {
        unsigned visited = 0;
        IORegistryEntry *root =
            IORegistryEntry::fromPath(kRootPaths[i], gIODTPlane);

        if (!root) continue;
        memset(&gArmIo, 0, sizeof(gArmIo));
        if (i == 0u && !read_arm_io_window(root)) {
            root->release();
            continue;
        }
        collect_nodes(root, 0u, &visited, set);
        root->release();
        if (set->ambiguous) {
            memset(set, 0, sizeof(*set));
            set->ambiguous = true;
            return false;
        }
        if (set->gpu || set->gmu || set->rscc || set->pdc || set->ao)
            return true;
    }
    return false;
}

/* Fill both records from the live device tree. Absent values stay unobserved
 * so each validator reports its exact missing fact. The node mask reports the
 * five ADT names the collector actually selected, which is a discovery fact
 * and not an inference from a parsed value. */
static void resolve_records(YudiGmu31Stage5Record *stage5, uint32_t *out_nodes)
{
    NodeSet nodes;
    uint32_t base = 0, size = 0, irq = 0;

    if (out_nodes) *out_nodes = 0u;
    if (!stage5) return;
    memset(stage5, 0, sizeof(*stage5));
    stage5->struct_version = YUDI_GMU31_STAGE5_VERSION;
    stage5->struct_size = (uint32_t)sizeof(*stage5);
    stage5->core.struct_version = YUDI_GMU31_PLATFORM_VERSION;
    stage5->core.struct_size = (uint32_t)sizeof(stage5->core);

    if (!find_nodes(&nodes)) {
        if (nodes.ambiguous) {
            stage5->ambiguous = 1u;
            stage5->core.ambiguous = 1u;
        }
        return;
    }

    if (out_nodes) {
        if (nodes.gpu) *out_nodes |= YUDI_GMU31_DIAG_NODE_GPU;
        if (nodes.gmu) *out_nodes |= YUDI_GMU31_DIAG_NODE_GMU;
        if (nodes.rscc) *out_nodes |= YUDI_GMU31_DIAG_NODE_RSCC;
        if (nodes.pdc) *out_nodes |= YUDI_GMU31_DIAG_NODE_PDC;
        if (nodes.ao) *out_nodes |= YUDI_GMU31_DIAG_NODE_AO;
    }

    if (nodes.gmu) {
        stage5->core.observed_mask |= YUDI_GMU31_PLATFORM_OBS_GMU_NODE;
        if (reg_base_size(nodes.gmu, &base, &size)) {
            stage5->core.observed_mask |= YUDI_GMU31_PLATFORM_OBS_GMU_WINDOW;
            stage5->core.gmu_base = base;
            stage5->core.gmu_size = size;
        }
        if (interrupt_by_name(nodes.gmu, "gmu", &irq)) {
            stage5->core.observed_mask |= YUDI_GMU31_PLATFORM_OBS_IRQ;
            stage5->core.irq = irq;
        }
        if (read_firmware_name(nodes.gmu, &stage5->core))
            stage5->core.observed_mask |= YUDI_GMU31_PLATFORM_OBS_FIRMWARE;
        if (interrupt_by_name(nodes.gmu, "hfi", &irq)) {
            stage5->observed_mask |= YUDI_GMU31_STAGE5_OBS_HFI_IRQ;
            stage5->hfi_irq = irq;
        }
        {
            uint32_t mask = 0, unknown = 0;

            if (name_mask(nodes.gmu, "unixnu,clock-names", kClockNames,
                          sizeof(kClockNames) / sizeof(kClockNames[0]), &mask,
                          &unknown)) {
                stage5->observed_mask |= YUDI_GMU31_STAGE5_OBS_CLOCK_NAMES;
                stage5->clock_name_mask = mask;
                stage5->clock_unknown = unknown;
            }
            mask = 0;
            unknown = 0;
            if (name_mask(nodes.gmu, "unixnu,power-domain-names", kPowerNames,
                          sizeof(kPowerNames) / sizeof(kPowerNames[0]), &mask,
                          &unknown)) {
                stage5->observed_mask |= YUDI_GMU31_STAGE5_OBS_POWER_NAMES;
                stage5->power_name_mask = mask;
                stage5->power_unknown = unknown;
            }
        }
    }

    if (nodes.gpu) {
        if (reg_base_size(nodes.gpu, &base, &size)) {
            stage5->core.observed_mask |= YUDI_GMU31_PLATFORM_OBS_GPU_WINDOW;
            stage5->core.gpu_base = base;
            stage5->core.gpu_size = size;
        }
        if (interrupt_by_name(nodes.gpu, "kgsl_3d0_irq", &irq)) {
            stage5->observed_mask |= YUDI_GMU31_STAGE5_OBS_GPU_IRQ;
            stage5->gpu_irq = irq;
        }
    }

    if (nodes.rscc) {
        if (reg_base_size(nodes.rscc, &base, &size)) {
            stage5->observed_mask |= YUDI_GMU31_STAGE5_OBS_RSCC;
            stage5->rscc_base = base;
            stage5->rscc_size = size;
        }
    }
    if (nodes.pdc) {
        if (reg_base_size(nodes.pdc, &base, &size)) {
            stage5->observed_mask |= YUDI_GMU31_STAGE5_OBS_PDC;
            stage5->pdc_base = base;
            stage5->pdc_size = size;
        }
    }
    if (nodes.ao) {
        if (reg_base_size(nodes.ao, &base, &size)) {
            stage5->observed_mask |= YUDI_GMU31_STAGE5_OBS_AO;
            stage5->ao_base = base;
            stage5->ao_size = size;
        }
    }
}

static void diag_log_sink(void *, const char *line)
{
    IOLog("%s\n", line);
}

/* One diagnostic line per boot, after the fixed platform line. Best effort by
 * contract: nothing here can change gStage5Error, and a failure (unavailable
 * sink, short buffer, malformed record) is silent instead of retried. */
static void emit_platform_diag(const YudiGmu31Stage5Record *record,
                               uint32_t node_mask)
{
    static char text[YUDI_GMU31_DIAG_MIN_BYTES];
    static unsigned emitted;

    /* stage31_wired is 0: stage31_request()/stage32_inputs() are not
     * implemented, so this boot cannot enter the gate or HFI. */
    if (yudi_gmu31_diag_build(node_mask, record, &gStage5Status, 0u, &gDiag) !=
        YUDI_GMU31_DIAG_OK)
        return;
    yudi_gmu31_diag_emit_once(&gDiag, &emitted, text, sizeof(text),
                              diag_log_sink, nullptr, nullptr);
}

/* Resolve once per boot. The status is stable afterwards: a retained session
 * must not re-probe the tree and must not report a different reason. */
/* One single DRV2 TCS0 transaction carrying:
 *   slot 0:    cx.lvl ARC (0x30000 = 6)        -> proves RPMH (0x02)
 *   slots 1-4: SH0/MC0/ACV/CN0 BCM commits     -> proves ICC_RELEASE (0x01)
 * Keeping them in one call respects YudiRpmhTransport's single-execute
 * (no-reentry) contract without loosening any transport guard. */
static void rpmh_and_icc_boot_once(void)
{
    YudiIccTopology topology;
    const uint8_t *cmd_db_bytes = nullptr;
    uint32_t cmd_db_len = 0;
    YudiCmdDb db;
    YudiCmdDbEntry entry;
    const char *names[4] = { "SH0", "MC0", "ACV", "CN0" };
    uint32_t addrs[4] = { 0u, 0u, 0u, 0u };
    uint32_t bcm_mask = 0u;
    uint32_t cmd_db_loaded = 0u;
    int icc_wanted = 0;
    int rpmh_wanted = 0;
    int v = 0;
    int rc;

    if (PE_parse_boot_argn("yudi-gmu31-rpmh", &v, sizeof(v)) && v == 1)
        rpmh_wanted = 1;
    v = 0;
    if (PE_parse_boot_argn("yudi-gmu31-icc", &v, sizeof(v)) && v == 1)
        icc_wanted = 1;
    if (!rpmh_wanted && !icc_wanted) return;

    if (icc_wanted) {
        rc = yudi_icc_release_xnu_platform_read(&topology, &cmd_db_bytes,
                                                &cmd_db_len);
        if (rc == YUDI_IRP_OK && cmd_db_bytes && cmd_db_len != 0u &&
            yudi_cmd_db_init(&db, cmd_db_bytes, cmd_db_len) == 0) {
            cmd_db_loaded = 1u;
            for (unsigned i = 0; i < 4u; ++i) {
                if (yudi_cmd_db_lookup(&db, names[i], &entry) == 0 &&
                    entry.slave == YUDI_CMD_DB_BCM && entry.address != 0u) {
                    addrs[i] = entry.address;
                    bcm_mask |= 1u << i;
                }
            }
        }
        IOLog("yudi-gmu31: icc: cmd_db=%u len=%u bcm_mask=0x%x sh0=0x%x "
              "mc0=0x%x acv=0x%x cn0=0x%x\n",
              (unsigned)cmd_db_loaded, (unsigned)cmd_db_len,
              (unsigned)bcm_mask, (unsigned)addrs[0], (unsigned)addrs[1],
              (unsigned)addrs[2], (unsigned)addrs[3]);
    }

    uint32_t committed = 0u;
    uint32_t lease_active = 0u;
    int commit_rc = -1;

    if (rpmh_wanted) {
        YudiRpmhXnuConfig config;
        YudiRpmhRegOps ops;
        YudiRpmhTcsPlatform platform;
        YudiRpmhCommand cmds[5];
        YudiRpmhResult result;
        unsigned count = 0u;

        memset(&config, 0, sizeof(config));
        config.struct_version = YUDI_RPMH_XNU_CONFIG_VERSION;
        config.struct_size = (uint32_t)sizeof(config);
        config.tcs_id = 0u;
        config.drv_wait_clear = YUDI_RSC_TCS_OFFSET + YUDI_RSC_WAIT_COMPLETE;
        config.drv_irq_status = YUDI_RSC_TCS_OFFSET + 0x04u;
        config.drv_irq_clear = YUDI_RSC_TCS_OFFSET + YUDI_RSC_IRQ_CLEAR;
        config.clear_timeout_us = 20000u;
        config.poll_interval_us = 50u;

        rc = yudi_rpmh_xnu_bind(&config, &ops, &platform);
        IOLog("yudi-gmu31: rpmh: bind rc=%d tcs=0x%x\n", rc,
              (unsigned)platform.tcs_offset);
        if (rc == YUDI_RPMH_XNU_OK) {
            memset(cmds, 0, sizeof(cmds));
            cmds[0].slot = 0u;
            cmds[0].msgid = YUDI_RSC_MSGID_WRITE_WAIT;
            cmds[0].address = YUDI_CX_CMD_DB_ADDR;
            cmds[0].data = YUDI_CX_HLVL_180;
            cmds[0].wait_complete = 1u;
            count = 1u;

            if (icc_wanted && cmd_db_loaded &&
                bcm_mask == YUDI_GMU31_ICC_BCM_ALL_MASK) {
                for (unsigned i = 0; i < 4u; ++i) {
                    cmds[1u + i].slot = 1u + i;
                    cmds[1u + i].msgid = YUDI_RSC_MSGID_WRITE_WAIT;
                    cmds[1u + i].address = addrs[i];
                    cmds[1u + i].data = 0x40000000u;
                    cmds[1u + i].wait_complete = 1u;
                }
                count = 5u;
            }

            rc = yudi_rpmh_xnu_execute(cmds, count, 20000u, &result);
            IOLog("yudi-gmu31: rpmh: exec rc=%d count=%u issued=0x%x "
                  "complete=0x%x irq=0x%x polls=%u idle=%u cleanup=%u "
                  "retained=%u\n",
                  rc, (unsigned)count, (unsigned)result.issued_mask,
                  (unsigned)result.complete_mask,
                  (unsigned)result.last_irq_status, (unsigned)result.polls,
                  (unsigned)result.idle_seen,
                  (unsigned)result.cleanup_complete,
                  (unsigned)result.retained);
            if (count == 5u) {
                commit_rc = rc;
                if (rc == YUDI_RPMH_OK && result.complete_mask == 0x1fu &&
                    result.idle_seen != 0u && result.cleanup_complete != 0u &&
                    result.retained == 0u) {
                    committed = 1u;
                    lease_active = 1u;
                }
            }
        }
    }

    if (icc_wanted) {
        YudiGmu31IccReadyFacts facts = {
            YUDI_GMU31_ICC_READY_VERSION,
            (uint32_t)sizeof(YudiGmu31IccReadyFacts),
            cmd_db_loaded,
            bcm_mask,
            committed,
            lease_active,
            (committed != 0u) ? 0 : commit_rc,
        };
        YudiGmu31IccReadyResult icc_result;
        int icc_rc = yudi_gmu31_icc_ready_submit(&facts, &icc_result);
        IOLog("yudi-gmu31: icc-ready: rc=%d fail=0x%02x report=%u\n", icc_rc,
              (unsigned)icc_result.fail_mask, (unsigned)icc_result.report);
    }
}

static int resolve_status(void)
{
    YudiGmu31Stage5Record record;
    uint32_t node_mask = 0;

    if (gStatusResolved) return gStage5Error;
    resolve_records(&record, &node_mask);
    /* CLOCK owner: read-only, one attempt, gated by the existing
     * yudi-gmu31-cx-read experiment (1|2), called at the resolution point and
     * before the stage5 status that consumes ready_mask(). It reports 1<<2 only
     * when all six read-only conditions are proven; condition 6 needs a
     * measurement write, so the expected verdict is ready=0. */
    yudi_gmu31_clock_ready_boot(record.core.gmu_base, record.core.gmu_size,
                                (record.core.observed_mask &
                                 YUDI_GMU31_PLATFORM_OBS_GMU_WINDOW) != 0u);
    /* CLOCK read-only observation extension: same window and same inherited
     * cx-read gate (1|2), one attempt, no write, no report. It samples the GX
     * GDSCR, CX HW_CTRL and the GCC GPLL0 branch word three times each, so the
     * log can tell a stable zero from a changing word or a failed read. */
    yudi_gmu31_clk_read_ext_boot(record.core.gmu_base, record.core.gmu_size,
                                 (record.core.observed_mask &
                                  YUDI_GMU31_PLATFORM_OBS_GMU_WINDOW) != 0u);
    /* Single opt-in DRV2 TCS0 transaction: cx.lvl + optional 4 BCM commits. */
    rpmh_and_icc_boot_once();
    /* Run CX read/enable and the clock-tree write candidate BEFORE the stage5
     * owner summary so POWER (from cx-enable readbacks) and CLOCK (from the
     * post-write probe) are reflected in ready_mask / missing_mask on the same
     * boot. */
    yudi_gmu31_cx_read_boot(record.core.gmu_base, record.core.gmu_size,
                            (record.core.observed_mask &
                             YUDI_GMU31_PLATFORM_OBS_GMU_WINDOW) != 0u);
    yudi_gmu31_cx_enable_boot(record.core.gmu_base, record.core.gmu_size,
                              (record.core.observed_mask &
                               YUDI_GMU31_PLATFORM_OBS_GMU_WINDOW) != 0u);
    yudi_gmu31_clock_write_boot(record.core.gmu_base, record.core.gmu_size,
                                (record.core.observed_mask &
                                 YUDI_GMU31_PLATFORM_OBS_GMU_WINDOW) != 0u);
    if (yudi_gmu31_smmu_boot_once) yudi_gmu31_smmu_boot_once();
    gCoreError = yudi_gmu31_platform_evaluate(&record.core, &gCoreStatus);
    gStage5Error = yudi_gmu31_stage5_evaluate(&record, &gStage5Status);
    gStatusResolved = true;
    IOLog("yudi-gmu31: platform %s core=%s missing=0x%x ready=0x%x prepared=%u\n",
          yudi_gmu31_stage5_error_name(gStage5Error),
          yudi_gmu31_platform_error_name(gStage5Status.core_error),
          (unsigned)gStage5Status.missing_mask,
          (unsigned)gStage5Status.ready_mask,
          (unsigned)gStage5Status.prepared);
    emit_platform_diag(&record, node_mask);
    return gStage5Error;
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
    /* Stage5 validates the real platform nodes, but no owner reports ready,
     * so this stays 0 and the archive fails closed. */
    return resolve_status() == YUDI_GMU31_STAGE5_OK &&
                   gStage5Status.prepared != 0u
               ? 1
               : 0;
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

/* Read-only v1 status export for the kernel log and diagnostics. */
extern "C" int yudi_gmu31_xnu_platform_status(
    const YudiGmu31PlatformStatus **out_status)
{
    int rc = resolve_status();

    (void)rc;
    if (out_status) *out_status = &gCoreStatus;
    return gCoreError;
}

/* Read-only stage5 status export: RSCC/PDC/AO windows, HFI/GPU interrupts,
 * clock/power name masks and the owner readiness mask. Resolving here has the
 * same fail-closed effect as platform_prepared(). */
extern "C" int yudi_gmu31_xnu_platform_stage5_status(
    const YudiGmu31Stage5Status **out_status)
{
    int rc = resolve_status();

    (void)rc;
    if (out_status) *out_status = &gStage5Status;
    return gStage5Error;
}

/* Read-only diagnostic export: error codes plus the missing node/attribute
 * masks and the readiness snapshot behind them. It is built once per boot at
 * the same resolution point, changes no return code and never reports
 * prepared=1 or a stage31 that is not wired. */
extern "C" int yudi_gmu31_xnu_platform_diag(const YudiGmu31Diag **out_diag)
{
    int rc = resolve_status();

    (void)rc;
    if (out_diag) *out_diag = &gDiag;
    return gStage5Error;
}
