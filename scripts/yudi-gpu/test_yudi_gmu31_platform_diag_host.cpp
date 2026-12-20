/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test for the GMU31 platform-resolution diagnostics.
 *
 * Drives the real yudi_gmu31_platform_xnu.cpp over an in-process fake device
 * tree (test_yudi_gmu31_xnu_fake_tree.h) and checks the read-only view it
 * publishes: which of the five ADT nodes were found, which of the five property
 * classes were usable, and that nothing else moved.
 *
 *   - one missing node, several missing nodes, one missing attribute, several
 *     missing attributes, no nodes at all and a duplicated adt-name;
 *   - every case keeps prepared=0, ready_mask=0, stage31=unwired and the same
 *     fixed validator code the stage5 status export reports;
 *   - the diagnostic kmsg line is emitted exactly once per boot, also when the
 *     export is called twice;
 *   - the formatter is all-or-nothing and the emitter never retries a failed
 *     attempt (a kernel log line must not loop).
 *
 * NOT real XNU and NOT hardware evidence: no MMIO, no CM3/HFI access, no
 * eligibility or release_ready() change. */
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSIterator.h>
#include <pexpert/pexpert.h>

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "test_yudi_gmu31_xnu_fake_tree.h"
#include "yudi_gmu31_diag.h"
#include "yudi_gmu31_platform.h"
#include "yudi_gmu31_ready.h"
#include "yudi_gmu31_stage5.h"
#include "yudi_gmu_platform.h"

using namespace fake_adt;

extern "C" int yudi_gmu31_xnu_platform_stage5_status(
    const YudiGmu31Stage5Status **out_status);
extern "C" int yudi_gmu31_xnu_platform_diag(const YudiGmu31Diag **out_diag);

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)

namespace {

constexpr uint64_t kGpuBase = YUDI_GMU_PLATFORM_GPU_BASE;
constexpr uint64_t kGpuSize = YUDI_GMU_PLATFORM_GPU_SIZE;
constexpr uint64_t kGmuBase = YUDI_GMU_PLATFORM_GMU_BASE;
constexpr uint64_t kGmuSize = YUDI_GMU_PLATFORM_GMU_SIZE;

const char kFirmwareName[] = "gmu_gen70000.bin";
const char kClockNames[] = "gmu_clk\0cxo_clk\0axi_clk\0memnoc_clk"
                           "\0ahb_clk\0hub_clk\0apb_pclk";
const char kPowerNames[] = "vddcx\0vdd";
const char kGpuIrqName[] = "kgsl_3d0_irq";
const char kGmuIrqNames[] = "hfi\0gmu\0";
const uint32_t kGmuCells4[8] = { 0u, 304u, 4u, 0u, 0u, 305u, 4u, 0u };
const uint32_t kGpuCells4[4] = { 0u, 300u, 4u, 0u };

/* Line capture: only the yudi-gmu31 diagnostics are counted, so the fixed
 * platform line the glue also prints cannot mask a missing/extra diag line. */
unsigned gDiagLines;
char gLastDiag[256];

struct Case {
    const char *name;
    unsigned nodes;
    unsigned attrs;
    bool duplicate_gmu;
    int expect_stage5;
    int expect_core;
    uint32_t expect_node_missing;
    uint32_t expect_attr_missing;
};

int add_named_node(int parent, const char *adt_name)
{
    int node = new_node(parent);

    if (node < 0) return -1;
    if (!add_strings(node, "unixnu,adt-name", adt_name, strlen(adt_name) + 1u))
        return -1;
    return node;
}

bool build_tree(const Case &c)
{
    int root = new_node(-1);
    int node;

    if (root < 0 || !add_ranges(root)) return false;

    if (c.nodes & YUDI_GMU31_DIAG_NODE_GPU) {
        node = add_named_node(root, "gpu");
        if (node < 0) return false;
        if ((c.attrs & YUDI_GMU31_DIAG_ATTR_REG) &&
            !add_reg(node, kGpuBase, kGpuSize))
            return false;
        if (c.attrs & YUDI_GMU31_DIAG_ATTR_INTERRUPTS) {
            if (!add_cells(node, "interrupts", kGpuCells4, 4u)) return false;
            if (!add_strings(node, "interrupt-names", kGpuIrqName,
                             sizeof(kGpuIrqName)))
                return false;
        }
    }

    for (unsigned copy = 0; copy < (c.duplicate_gmu ? 2u : 1u); ++copy) {
        if (!(c.nodes & YUDI_GMU31_DIAG_NODE_GMU)) break;
        node = add_named_node(root, "gmu");
        if (node < 0) return false;
        if ((c.attrs & YUDI_GMU31_DIAG_ATTR_REG) &&
            !add_reg(node, kGmuBase, kGmuSize))
            return false;
        if (c.attrs & YUDI_GMU31_DIAG_ATTR_INTERRUPTS) {
            if (!add_cells(node, "interrupts", kGmuCells4, 8u)) return false;
            if (!add_strings(node, "interrupt-names", kGmuIrqNames,
                             sizeof(kGmuIrqNames)))
                return false;
        }
        if ((c.attrs & YUDI_GMU31_DIAG_ATTR_FIRMWARE) &&
            !add_strings(node, "firmware-name", kFirmwareName,
                         sizeof(kFirmwareName)))
            return false;
        if ((c.attrs & YUDI_GMU31_DIAG_ATTR_CLOCK) &&
            !add_strings(node, "unixnu,clock-names", kClockNames,
                         sizeof(kClockNames)))
            return false;
        if ((c.attrs & YUDI_GMU31_DIAG_ATTR_POWER) &&
            !add_strings(node, "unixnu,power-domain-names", kPowerNames,
                         sizeof(kPowerNames)))
            return false;
    }

    if (c.nodes & YUDI_GMU31_DIAG_NODE_RSCC) {
        node = add_named_node(root, "gpu-rscc");
        if (node < 0) return false;
        if ((c.attrs & YUDI_GMU31_DIAG_ATTR_REG) &&
            !add_reg(node, YUDI_GMU31_STAGE5_RSCC_BASE,
                     YUDI_GMU31_STAGE5_RSCC_SIZE))
            return false;
    }
    if (c.nodes & YUDI_GMU31_DIAG_NODE_PDC) {
        node = add_named_node(root, "gmu-pdc");
        if (node < 0) return false;
        if ((c.attrs & YUDI_GMU31_DIAG_ATTR_REG) &&
            !add_reg(node, YUDI_GMU31_STAGE5_PDC_BASE,
                     YUDI_GMU31_STAGE5_PDC_SIZE))
            return false;
    }
    if (c.nodes & YUDI_GMU31_DIAG_NODE_AO) {
        node = add_named_node(root, "gmu-ao");
        if (node < 0) return false;
        if ((c.attrs & YUDI_GMU31_DIAG_ATTR_REG) &&
            !add_reg(node, YUDI_GMU31_STAGE5_AO_BASE,
                     YUDI_GMU31_STAGE5_AO_SIZE))
            return false;
    }
    return true;
}

int run_case(const Case &c)
{
    const YudiGmu31Stage5Status *stage5 = nullptr;
    const YudiGmu31Diag *diag = nullptr;
    int rc;

    CHECK(build_tree(c));
    /* First export resolves and emits; the second one must be a pure read. */
    rc = yudi_gmu31_xnu_platform_diag(&diag);
    CHECK(diag != nullptr);
    CHECK(rc == c.expect_stage5);
    CHECK(diag->error == c.expect_stage5);
    CHECK(diag->core_error == c.expect_core);
    CHECK(diag->node_missing == c.expect_node_missing);
    CHECK(diag->attr_missing == c.expect_attr_missing);
    CHECK((diag->node_missing & ~YUDI_GMU31_DIAG_NODE_ALL) == 0u);
    CHECK((diag->attr_missing & ~YUDI_GMU31_DIAG_ATTR_ALL) == 0u);
    /* The honest path: no owner reported, so nothing may look prepared. */
    CHECK(diag->ready_mask == 0u);
    CHECK(diag->ready_required == yudi_gmu31_ready_required());
    CHECK(diag->prepared == 0u);
    CHECK(diag->stage31_wired == 0u);
    CHECK(gDiagLines == 1u);
    CHECK(strstr(gLastDiag, "prepared=0") != nullptr);
    CHECK(strstr(gLastDiag, "ready_mask=0") != nullptr);
    CHECK(strstr(gLastDiag, "stage31=unwired") != nullptr);

    CHECK(yudi_gmu31_xnu_platform_stage5_status(&stage5) == c.expect_stage5);
    CHECK(stage5 != nullptr && stage5->prepared == 0u);
    CHECK(gDiagLines == 1u);
    return 0;
}

const unsigned kAllNodes = YUDI_GMU31_DIAG_NODE_ALL;
const unsigned kAllAttrs = YUDI_GMU31_DIAG_ATTR_ALL;

const Case kCases[] = {
    { "all-nodes-all-attrs", kAllNodes, kAllAttrs, false,
      YUDI_GMU31_STAGE5_ERR_OWNER_NOT_READY, YUDI_GMU31_PLATFORM_OK, 0u, 0u },
    /* One node missing also removes the attribute class it carried. */
    { "missing-pdc-node", kAllNodes & ~YUDI_GMU31_DIAG_NODE_PDC, kAllAttrs,
      false, YUDI_GMU31_STAGE5_ERR_PDC_MISSING, YUDI_GMU31_PLATFORM_OK,
      YUDI_GMU31_DIAG_NODE_PDC, YUDI_GMU31_DIAG_ATTR_REG },
    /* Two missing nodes: the GPU window fails the v1 core first, so the stage5
     * code is CORE and the exact v1 code is carried in core_error. */
    { "missing-gpu-and-ao",
      kAllNodes & ~(YUDI_GMU31_DIAG_NODE_GPU | YUDI_GMU31_DIAG_NODE_AO),
      kAllAttrs, false, YUDI_GMU31_STAGE5_ERR_CORE,
      YUDI_GMU31_PLATFORM_ERR_REG_MISSING,
      YUDI_GMU31_DIAG_NODE_GPU | YUDI_GMU31_DIAG_NODE_AO,
      YUDI_GMU31_DIAG_ATTR_REG | YUDI_GMU31_DIAG_ATTR_INTERRUPTS },
    /* Nodes complete, one attribute class absent. */
    { "missing-clock-attr", kAllNodes, kAllAttrs & ~YUDI_GMU31_DIAG_ATTR_CLOCK,
      false, YUDI_GMU31_STAGE5_ERR_CLOCK_NAMES, YUDI_GMU31_PLATFORM_OK, 0u,
      YUDI_GMU31_DIAG_ATTR_CLOCK },
    { "missing-firmware-and-power", kAllNodes,
      kAllAttrs & ~(YUDI_GMU31_DIAG_ATTR_FIRMWARE | YUDI_GMU31_DIAG_ATTR_POWER),
      false, YUDI_GMU31_STAGE5_ERR_CORE,
      YUDI_GMU31_PLATFORM_ERR_FIRMWARE_MISSING, 0u,
      YUDI_GMU31_DIAG_ATTR_FIRMWARE | YUDI_GMU31_DIAG_ATTR_POWER },
    /* No node selected at all: every bit is missing, nothing is inferred. */
    { "no-nodes", 0u, 0u, false, YUDI_GMU31_STAGE5_ERR_CORE,
      YUDI_GMU31_PLATFORM_ERR_NODE_MISSING, YUDI_GMU31_DIAG_NODE_ALL,
      YUDI_GMU31_DIAG_ATTR_ALL },
    /* Duplicated adt-name: no window can be attributed, so the masks stay
     * empty instead of picking one of the two nodes. */
    { "duplicate-gmu-name", kAllNodes, kAllAttrs, true,
      YUDI_GMU31_STAGE5_ERR_AMBIGUOUS, YUDI_GMU31_PLATFORM_OK,
      YUDI_GMU31_DIAG_NODE_ALL, YUDI_GMU31_DIAG_ATTR_ALL },
};

/* Synthetic record/status pair for the formatter and emitter checks; the shape
 * is the same one the glue hands over, no device is involved. */
void synthetic_diag(YudiGmu31Diag *diag)
{
    YudiGmu31Stage5Record record;
    YudiGmu31Stage5Status status;

    memset(&record, 0, sizeof(record));
    memset(&status, 0, sizeof(status));
    record.struct_version = YUDI_GMU31_STAGE5_VERSION;
    record.struct_size = (uint32_t)sizeof(record);
    record.core.struct_version = YUDI_GMU31_PLATFORM_VERSION;
    record.core.struct_size = (uint32_t)sizeof(record.core);
    record.core.observed_mask = YUDI_GMU31_PLATFORM_OBS_GMU_NODE |
                                YUDI_GMU31_PLATFORM_OBS_GMU_WINDOW |
                                YUDI_GMU31_PLATFORM_OBS_GPU_WINDOW |
                                YUDI_GMU31_PLATFORM_OBS_IRQ |
                                YUDI_GMU31_PLATFORM_OBS_FIRMWARE;
    record.observed_mask = YUDI_GMU31_STAGE5_OBS_RSCC | YUDI_GMU31_STAGE5_OBS_PDC |
                           YUDI_GMU31_STAGE5_OBS_AO | YUDI_GMU31_STAGE5_OBS_HFI_IRQ |
                           YUDI_GMU31_STAGE5_OBS_GPU_IRQ |
                           YUDI_GMU31_STAGE5_OBS_CLOCK_NAMES |
                           YUDI_GMU31_STAGE5_OBS_POWER_NAMES;
    status.struct_version = YUDI_GMU31_STAGE5_VERSION;
    status.struct_size = (uint32_t)sizeof(status);
    status.error = YUDI_GMU31_STAGE5_ERR_OWNER_NOT_READY;
    status.core_error = YUDI_GMU31_PLATFORM_OK;
    if (yudi_gmu31_diag_build(YUDI_GMU31_DIAG_NODE_ALL, &record, &status, 0u,
                              diag) != YUDI_GMU31_DIAG_OK) {
        fprintf(stderr, "synthetic diag build failed\n");
    }
}

struct SinkCount {
    unsigned calls;
    char line[YUDI_GMU31_DIAG_MIN_BYTES];
};

void counting_sink(void *context, const char *line)
{
    SinkCount *sink = static_cast<SinkCount *>(context);

    ++sink->calls;
    snprintf(sink->line, sizeof(sink->line), "%s", line);
}

int run_unit_checks(void)
{
    YudiGmu31Diag diag;
    char buffer[YUDI_GMU31_DIAG_MIN_BYTES];
    char small[8];
    char line[YUDI_GMU31_DIAG_MIN_BYTES];
    size_t length = 0;
    unsigned state = 0, emitted = 0;
    SinkCount sink = { 0u, { 0 } };
    unsigned ran = 0;

    synthetic_diag(&diag);
    CHECK(diag.node_missing == 0u);
    CHECK(diag.attr_missing == 0u);
    CHECK(diag.ready_mask == 0u);
    CHECK(diag.prepared == 0u);
    ++ran;

    /* A short destination is all-or-nothing: zeroed, no partial line. */
    memset(small, 'x', sizeof(small));
    CHECK(yudi_gmu31_diag_format(&diag, small, sizeof(small), &length) ==
          YUDI_GMU31_DIAG_ERR_SPACE);
    CHECK(length == 0u);
    for (unsigned i = 0; i < sizeof(small); ++i) CHECK(small[i] == '\0');
    ++ran;

    CHECK(yudi_gmu31_diag_format(&diag, buffer, sizeof(buffer), &length) ==
          YUDI_GMU31_DIAG_OK);
    CHECK(length == strlen(buffer));
    CHECK(length < YUDI_GMU31_DIAG_MIN_BYTES);
    CHECK(strncmp(buffer, "yudi-gmu31: diag ", 17) == 0);
    CHECK(strstr(buffer, "error=owner-not-ready") != nullptr);
    CHECK(strstr(buffer, "core=ok") != nullptr);
    CHECK(strstr(buffer, "node_missing=0x00000000") != nullptr);
    CHECK(strstr(buffer, "attr_missing=0x00000000") != nullptr);
    CHECK(strstr(buffer, "ready_mask=0") != nullptr);
    CHECK(strstr(buffer, "stage31=unwired") != nullptr);
    ++ran;

    /* One line per state word, never two. */
    snprintf(line, sizeof(line), "%s", buffer);
    CHECK(yudi_gmu31_diag_emit_once(&diag, &state, buffer, sizeof(buffer),
                                    counting_sink, &sink, &emitted) ==
          YUDI_GMU31_DIAG_OK);
    CHECK(emitted == 1u);
    CHECK(sink.calls == 1u);
    CHECK(strcmp(sink.line, line) == 0);
    ++ran;

    CHECK(yudi_gmu31_diag_emit_once(&diag, &state, buffer, sizeof(buffer),
                                    counting_sink, &sink, &emitted) ==
          YUDI_GMU31_DIAG_OK);
    CHECK(emitted == 0u);
    CHECK(sink.calls == 1u);
    ++ran;

    /* A missing sink is silent, not an error the caller could gate on. */
    state = 0u;
    CHECK(yudi_gmu31_diag_emit_once(&diag, &state, buffer, sizeof(buffer),
                                    nullptr, nullptr, &emitted) ==
          YUDI_GMU31_DIAG_OK);
    CHECK(emitted == 0u);
    CHECK(state == 0u);
    ++ran;

    /* A failed attempt is consumed: a retry with a larger buffer stays silent,
     * so a short buffer cannot become a per-entry log loop. */
    CHECK(yudi_gmu31_diag_emit_once(&diag, &state, small, sizeof(small),
                                    counting_sink, &sink, &emitted) ==
          YUDI_GMU31_DIAG_OK);
    CHECK(emitted == 0u);
    CHECK(state == 1u);
    CHECK(yudi_gmu31_diag_emit_once(&diag, &state, buffer, sizeof(buffer),
                                    counting_sink, &sink, &emitted) ==
          YUDI_GMU31_DIAG_OK);
    CHECK(emitted == 0u);
    CHECK(sink.calls == 1u);
    ++ran;

    printf("PASS: %u GMU31 platform diag unit checks\n", ran);
    return 0;
}

} // namespace

extern "C" void IOLog(const char *format, ...)
{
    char line[256];
    va_list args;

    va_start(args, format);
    vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    if (strncmp(line, "yudi-gmu31: diag ", 17) == 0) {
        ++gDiagLines;
        snprintf(gLastDiag, sizeof(gLastDiag), "%s", line);
    }
}

bool PE_parse_boot_argn(const char *, void *, int)
{
    return false;
}

/* The CX enable glue links into this binary as part of the same archive. Its
 * boot argument is absent here, so the delay is never requested. */
extern "C" void IODelay(unsigned)
{
}

/* The CX read-only glue links into this binary as part of the same archive. It
 * is default-off here (no boot argument) so it never asks for memory; the stub
 * returns none, which the glue treats as a silent no-op. */
IODeviceMemory *IODeviceMemory::withRange(uint32_t, uint32_t)
{
    return nullptr;
}

IOMemoryMap *IODeviceMemory::map(unsigned)
{
    return nullptr;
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
            printf("PASS: %s -> %s node_missing=0x%08x attr_missing=0x%08x\n",
                   c.name, yudi_gmu31_stage5_error_name(c.expect_stage5),
                   (unsigned)c.expect_node_missing,
                   (unsigned)c.expect_attr_missing);
        }
        ++ran;
    }
    if (failures) {
        fprintf(stderr, "%u/%u GMU31 platform diag host cases failed\n",
                failures, ran);
        return 1;
    }
    printf("PASS: %u GMU31 platform diag host cases\n", ran);
    if (run_unit_checks() != 0) return 1;
    return 0;
}
