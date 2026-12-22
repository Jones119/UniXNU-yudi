/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test for the GMU31 stage31 clock-tree write glue.
 *
 * What it proves that the core test cannot: the switch really gates the
 * mapping. With the boot argument absent, 0, 2 or -1 the glue returns before the
 * first IODeviceMemory::withRange, so no byte of either window is mapped and no
 * store can happen. With the argument at exactly 1 the glue maps the two windows
 * the sequence must write - a read-only view and a writable view for each - and
 * the only stores land inside the writable view at the documented offsets.
 *
 * The stub records every withRange/map call with its flags, so a read-only map
 * losing kIOMapReadOnly, a missing map, or a writable map created before the
 * boot argument was accepted is a hard failure.
 *
 * Host-only: the "windows" are heap buffers, not device memory, and nothing here
 * is evidence about the board. */
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cstdlib>

#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <pexpert/pexpert.h>

namespace {

struct Window {
    unsigned char *bytes;
    uint32_t base;
    uint32_t size;
};

Window gWindows[4];
unsigned gWindowCount = 0u;

/* The stub IODeviceMemory has no data members, so every object it hands out is
 * remembered here with the window it stands for. */
struct Allocation {
    IODeviceMemory *memory;
    unsigned char *bytes;
    uint32_t base;
    uint32_t size;
};

Allocation gAllocations[64];
unsigned gAllocationCount = 0u;

unsigned gMapCalls = 0u;
unsigned gMapReadOnly = 0u;
unsigned gMapWritable = 0u;
unsigned gMapFailAt = 0u;
uint32_t gMapBytes = 0u;

char gLog[4096];
size_t gLogLength = 0u;

int gArgPresent = 0;
int gArgValue = 0;
const char *gArgName = nullptr;

} // namespace

/* Host stand-ins for the two stub classes. A window that was registered by the
 * test is handed back as its own buffer, so a store is observable. */
IODeviceMemory *IODeviceMemory::withRange(uint32_t base, uint32_t size)
{
    for (unsigned i = 0; i < gWindowCount; ++i) {
        if (gWindows[i].base == base && gWindows[i].size == size) {
            IODeviceMemory *memory = new IODeviceMemory();

            if (gAllocationCount < 64u) {
                gAllocations[gAllocationCount].memory = memory;
                gAllocations[gAllocationCount].bytes = gWindows[i].bytes;
                gAllocations[gAllocationCount].base = base;
                gAllocations[gAllocationCount].size = size;
                ++gAllocationCount;
            }
            return memory;
        }
    }
    return nullptr;
}

IOMemoryMap *IODeviceMemory::map(unsigned flags)
{
    Allocation *allocation = nullptr;

    ++gMapCalls;
    if (gMapFailAt != 0u && gMapCalls == gMapFailAt) return nullptr;
    for (unsigned i = 0; i < gAllocationCount; ++i)
        if (gAllocations[i].memory == this) allocation = &gAllocations[i];
    if (!allocation) return nullptr;
    if ((flags & kIOMapReadOnly) != 0u)
        ++gMapReadOnly;
    else
        ++gMapWritable;
    IOMemoryMap *map = new IOMemoryMap();

    map->address = allocation->bytes;
    gMapBytes += allocation->size;
    return map;
}

void IODeviceMemory::release() {}

bool PE_parse_boot_argn(const char *name, void *out, int size)
{
    if (!gArgPresent || !gArgName || strcmp(name, gArgName) != 0) return false;
    if (size < (int)sizeof(int)) return false;
    memcpy(out, &gArgValue, sizeof(int));
    return true;
}

extern "C" void IOLog(const char *format, ...)
{
    va_list args;
    int written;

    va_start(args, format);
    written = vsnprintf(gLog + gLogLength, sizeof(gLog) - gLogLength, format,
                        args);
    va_end(args);
    if (written > 0) {
        size_t amount = (size_t)written;

        if (amount > sizeof(gLog) - gLogLength - 1u)
            amount = sizeof(gLog) - gLogLength - 1u;
        gLogLength += amount;
    }
}

extern "C" void IODelay(unsigned microseconds)
{
    (void)microseconds;
}

extern "C" void yudi_gmu31_clock_write_boot(uint32_t window_base,
                                            uint32_t window_size,
                                            unsigned window_valid);

namespace {

#define WINDOW_BASE 0x03d68000u
#define WINDOW_SIZE 0x37000u
#define GCC_BASE 0x00100000u
#define GCC_SIZE 0x1f4200u

int failures = 0;

void check(bool condition, const char *what, int line)
{
    if (!condition) {
        printf("FAIL: line %d: %s\n", line, what);
        ++failures;
    }
}

#define CHECK(cond) check((cond), #cond, __LINE__)

/* Seed the healthy baseline of both windows; every gate holds and every
 * register still needs its request. */
void seed_windows()
{
    static unsigned char gmu_bytes[WINDOW_SIZE];
    static unsigned char gcc_bytes[GCC_SIZE];

    memset(gmu_bytes, 0, sizeof(gmu_bytes));
    memset(gcc_bytes, 0, sizeof(gcc_bytes));

#define PUT_GMU(off, value) \
    do { \
        uint32_t v_ = (value); \
        memcpy(gmu_bytes + (off), &v_, sizeof(v_)); \
    } while (0)
#define PUT_GCC(off, value) \
    do { \
        uint32_t v_ = (value); \
        memcpy(gcc_bytes + (off), &v_, sizeof(v_)); \
    } while (0)

    PUT_GMU(0x3105cu, 0x0022f001u);
    PUT_GMU(0x3153cu, 0x80005ff4u);
    PUT_GMU(0x31318u, 0x80000000u);
    PUT_GMU(0x313ecu, 0x00000000u);
    PUT_GMU(0x3111cu, 0x80000000u);
    PUT_GCC(0x0u, 0xe0000005u);
    PUT_GCC(0x10u, 0x0000001fu);
    PUT_GCC(0x14u, 0x00004000u);
    PUT_GCC(0x18u, 0x02000000u);
    PUT_GCC(0x62000u, 0x00e0257fu);
    PUT_GCC(0x62018u, 0x00000001u);

#undef PUT_GMU
#undef PUT_GCC

    gWindows[0].bytes = gmu_bytes;
    gWindows[0].base = WINDOW_BASE;
    gWindows[0].size = WINDOW_SIZE;
    gWindows[1].bytes = gcc_bytes;
    gWindows[1].base = GCC_BASE;
    gWindows[1].size = GCC_SIZE;
    gWindowCount = 2u;
}

uint32_t read_u32(const unsigned char *bytes, uint32_t offset)
{
    uint32_t value = 0;

    memcpy(&value, bytes + offset, sizeof(value));
    return value;
}

void reset_counters()
{
    gMapCalls = 0u;
    gMapReadOnly = 0u;
    gMapWritable = 0u;
    gMapFailAt = 0u;
    gMapBytes = 0u;
    gLogLength = 0u;
    gLog[0] = '\0';
}

/* Switching off must not map anything: the decision is made before the first
 * allocation, so a default boot cannot even touch the window. */
void test_switch_off_maps_nothing()
{
    reset_counters();
    yudi_gmu31_clock_write_boot(WINDOW_BASE, WINDOW_SIZE, 1u);
    CHECK(gMapCalls == 0u);
    CHECK(gMapBytes == 0u);
    CHECK(gLogLength == 0u);
    /* The healthy baseline is untouched, byte for byte. */
    CHECK(read_u32(gWindows[0].bytes, 0x31318u) == 0x80000000u);
    CHECK(read_u32(gWindows[1].bytes, 0x62000u) == 0x00e0257fu);
}

void test_invalid_window_maps_nothing()
{
    reset_counters();
    gArgPresent = 1;
    gArgValue = 1;
    yudi_gmu31_clock_write_boot(WINDOW_BASE, WINDOW_SIZE, 0u);
    CHECK(gMapCalls == 0u);
    CHECK(gLogLength == 0u);

    /* A size that runs past 4 GiB is refused before any mapping. */
    reset_counters();
    yudi_gmu31_clock_write_boot(0xfffff000u, 0x2000u, 1u);
    CHECK(gMapCalls == 0u);
    CHECK(gLogLength == 0u);
}

void test_wrong_window_emits_rejected_line()
{
    reset_counters();
    gArgPresent = 1;
    gArgValue = 1;
    yudi_gmu31_clock_write_boot(0x03d70000u, WINDOW_SIZE, 1u);
    CHECK(gMapCalls == 0u);
    CHECK(strstr(gLog, "rejected expected-gmu=0x03d68000+0x00037000") != nullptr);
    CHECK(strstr(gLog, "writes=0") != nullptr);
    CHECK(strstr(gLog, "done") == nullptr);

    /* One attempt per boot: a second call maps nothing and logs nothing. */
    reset_counters();
    yudi_gmu31_clock_write_boot(WINDOW_BASE, WINDOW_SIZE, 1u);
    CHECK(gMapCalls == 0u);
    CHECK(gLogLength == 0u);
}

/* The stub has no hardware behind it: it cannot clear UPDATE after a write, so
 * this scenario stops at the S2 UPDATE poll exactly as the code should. What it
 * proves is the mapping discipline and the store placement: two read-only views
 * for reads, two writable views for the only stores, the GCC request and the GMU
 * ROOT_EN/CFG requests at their documented offsets, and no branch write at all. */
void test_run_maps_read_only_and_writable()
{
    unsigned char *gmu = gWindows[0].bytes;
    unsigned char *gcc = gWindows[1].bytes;

    reset_counters();
    seed_windows();
    /* ROOT_OFF already low so the documented root poll settles at once. */
    {
        uint32_t value = 0x00000000u;

        memcpy(gmu + 0x31318u, &value, sizeof(value));
    }
    gArgPresent = 1;
    gArgValue = 1;
    yudi_gmu31_clock_write_boot(WINDOW_BASE, WINDOW_SIZE, 1u);

    CHECK(gMapCalls == 4u);
    CHECK(gMapReadOnly == 2u);
    CHECK(gMapWritable == 2u);
    CHECK(gMapBytes == 2u * WINDOW_SIZE + 2u * GCC_SIZE);
    CHECK(strstr(gLog, "stopped step=2 reason=update-timeout keep_cx=1") !=
          nullptr);
    CHECK(strstr(gLog, "s1 gcc_62000=0x00e0257f write=0x00e1257f "
                       "readback=0x00e1257f state=done") != nullptr);
    CHECK(strstr(gLog, "cfg_after=0x00100602 cmd_after=UNREAD") != nullptr);

    /* Four stores happened before the UPDATE poll timed out, so the read-only
     * probe re-samples once and its summary names the outcome. The report is 0
     * because condition 6 needs a measurement write, which the line states
     * itself, so a 0 here cannot be read as "the stores failed". */
    CHECK(strstr(gLog, "phase=post-write probe writes=4 outcome=stopped") !=
          nullptr);
    CHECK(strstr(gLog, "cond6=unknown(write-required) note=observation-only "
                       "platform_state=unchanged") != nullptr);
    /* The line must not claim a platform value it never read: this board's real
     * platform line has missing=0x3f00, so a literal missing=0 would be false,
     * and prepared=1 later would make prepared=0 false too. */
    CHECK(strstr(gLog, "ready_mask=") == nullptr);
    CHECK(strstr(gLog, "prepared=") == nullptr);
    CHECK(strstr(gLog, "missing=") == nullptr);
    CHECK(strstr(gLog, "eligibility=") == nullptr);
    CHECK(strstr(gLog, "release_ready=") == nullptr);
    CHECK(strstr(gLog, "yudi-gmu31: clk-ready: phase=post-write window=") !=
          nullptr);
    CHECK(strstr(gLog, "phase=post-write cond=6 name=measured-tap state=unknown "
                       "reason=write-required") != nullptr);
    CHECK(strstr(gLog, "phase=post-write ready=0 report=0") != nullptr);

    /* S1 and the two GMU requests landed; the UPDATE request is the last store. */
    CHECK(read_u32(gcc, 0x62000u) == 0x00e1257fu);
    CHECK(read_u32(gmu, 0x3131cu) == 0x00100602u);
    CHECK(read_u32(gmu, 0x31318u) == 0x00000003u);
    /* The stop happened before S3/S4/S5, so those words are untouched. */
    CHECK(read_u32(gmu, 0x313f0u) == 0x00000000u);
    CHECK(read_u32(gmu, 0x3113cu) == 0x00000000u);
    CHECK(read_u32(gmu, 0x31144u) == 0x00000000u);
    CHECK(read_u32(gmu, 0x31148u) == 0x00000000u);
    CHECK(read_u32(gmu, 0x3111cu) == 0x80000000u);
    /* Read-only baselines and status words are never written. */
    CHECK(read_u32(gmu, 0x3142cu) == 0x00000000u);
    CHECK(read_u32(gmu, 0x31430u) == 0x00000000u);
    CHECK(read_u32(gmu, 0x3153cu) == 0x80005ff4u);
    CHECK(read_u32(gmu, 0x3105cu) == 0x0022f001u);
    CHECK(read_u32(gcc, 0x0u) == 0xe0000005u);
    CHECK(read_u32(gcc, 0x10u) == 0x0000001fu);
    CHECK(read_u32(gcc, 0x18u) == 0x02000000u);
    CHECK(read_u32(gcc, 0x62018u) == 0x00000001u);

    /* The single attempt is consumed: a second call maps nothing and logs
     * nothing, so a retained failure cannot be retried. */
    reset_counters();
    yudi_gmu31_clock_write_boot(WINDOW_BASE, WINDOW_SIZE, 1u);
    CHECK(gMapCalls == 0u);
    CHECK(gLogLength == 0u);
    CHECK(read_u32(gmu, 0x31318u) == 0x00000003u);
}

void test_already_on_maps_read_only_and_writes_nothing()
{
    unsigned char *gmu = gWindows[0].bytes;
    uint32_t value = 0x80100000u;

    reset_counters();
    memcpy(gmu + 0x3105cu, &value, sizeof(value));
    yudi_gmu31_clock_write_boot(WINDOW_BASE, WINDOW_SIZE, 1u);
    /* The skip is decided from read-only views: no store, hence no writable
     * mapping at all. */
    CHECK(gMapCalls == 2u);
    CHECK(gMapReadOnly == 2u);
    CHECK(gMapWritable == 0u);
    CHECK(strstr(gLog, "already-on gx_gdscr=0x80100000") != nullptr);
    CHECK(strstr(gLog, "skip writes=0") != nullptr);
    /* Zero stores: there is nothing to re-sample, so no post-write block. */
    CHECK(strstr(gLog, "post-write") == nullptr);
    /* Every writable byte is unchanged: this path never stores. */
    CHECK(read_u32(gmu, 0x31318u) == 0x80000000u);
    CHECK(read_u32(gmu, 0x3131cu) == 0x00000000u);
    CHECK(read_u32(gWindows[1].bytes, 0x62000u) == 0x00e0257fu);
}

void test_missing_read_only_map_writes_nothing()
{
    /* The GMU read-only map fails: the glue must stop before creating any
     * writable map, so no store can happen. */
    reset_counters();
    seed_windows();
    gMapFailAt = 1u;
    yudi_gmu31_clock_write_boot(WINDOW_BASE, WINDOW_SIZE, 1u);
    /* Both read-only views are attempted, then the glue stops: no writable map,
     * no store, no line. */
    CHECK(gMapCalls == 2u);
    CHECK(gMapWritable == 0u);
    CHECK(gMapReadOnly == 1u);
    CHECK(gLogLength == 0u);
    CHECK(read_u32(gWindows[0].bytes, 0x3131cu) == 0x00000000u);
    CHECK(read_u32(gWindows[1].bytes, 0x62000u) == 0x00e0257fu);
}

/* The writable view is created lazily on the first store, which is S1's GCC
 * request. When that map fails the store is refused, the core stops at step 1
 * and nothing else is written: the GMU window never even asks for write
 * permission. */
void test_write_map_fail_writes_nothing()
{
    reset_counters();
    seed_windows();
    gMapFailAt = 3u;
    yudi_gmu31_clock_write_boot(WINDOW_BASE, WINDOW_SIZE, 1u);
    CHECK(gMapCalls == 3u);
    CHECK(gMapReadOnly == 2u);
    /* The third call is the GCC writable view, and it failed. */
    CHECK(gMapWritable == 0u);
    CHECK(strstr(gLog, "stopped step=1 reason=write keep_cx=0") != nullptr);
    CHECK(strstr(gLog, "s1 gcc_62000=0x00e0257f write=none "
                       "readback=UNREAD state=stopped") != nullptr);
    CHECK(read_u32(gWindows[0].bytes, 0x3131cu) == 0x00000000u);
    CHECK(read_u32(gWindows[0].bytes, 0x3113cu) == 0x00000000u);
    CHECK(read_u32(gWindows[1].bytes, 0x62000u) == 0x00e0257fu);
}

/* A gate stop asks for no write permission: G6 refuses in the read-only phase,
 * so the writable views are never created. */
void test_gate_stop_never_maps_writable()
{
    uint32_t value = 0x00005ff4u; /* CX HW_CTRL without bit31 */

    reset_counters();
    seed_windows();
    {
        unsigned char *gmu = gWindows[0].bytes;

        memcpy(gmu + 0x3153cu, &value, sizeof(value));
    }
    yudi_gmu31_clock_write_boot(WINDOW_BASE, WINDOW_SIZE, 1u);
    CHECK(gMapCalls == 2u);
    CHECK(gMapReadOnly == 2u);
    CHECK(gMapWritable == 0u);
    CHECK(strstr(gLog, "gate=g6-cx-not-on stop writes=0") != nullptr);
    /* A gate stop is zero-write, so the post-write re-sample never runs. */
    CHECK(strstr(gLog, "post-write") == nullptr);
    CHECK(read_u32(gWindows[1].bytes, 0x62000u) == 0x00e0257fu);
}

/* G7 refuses in the read-only phase as well: a channel with CLK_DIS set stops
 * the whole sequence before the first store. */
void test_g7_clk_dis_never_maps_writable()
{
    uint32_t value = 0x00400001u; /* 0x9144 with CLK_DIS and CLK_EN */

    reset_counters();
    seed_windows();
    {
        unsigned char *gmu = gWindows[0].bytes;

        memcpy(gmu + 0x31144u, &value, sizeof(value));
    }
    yudi_gmu31_clock_write_boot(WINDOW_BASE, WINDOW_SIZE, 1u);
    CHECK(gMapCalls == 2u);
    CHECK(gMapWritable == 0u);
    CHECK(strstr(gLog, "gate=g7-branch-clk-dis stop writes=0") != nullptr);
    CHECK(strstr(gLog, "g7 branch_913c=0x00000000 branch_9144=0x00400001 "
                       "branch_9148=UNREAD branch_911c=UNREAD") != nullptr);
    CHECK(read_u32(gWindows[0].bytes, 0x31318u) == 0x80000000u);
    CHECK(read_u32(gWindows[1].bytes, 0x62000u) == 0x00e0257fu);
}

/* The GCC read-only view fails: the glue stops before the core runs, so no
 * writable view and no store exist. */
void test_gcc_read_map_fail_writes_nothing()
{
    reset_counters();
    seed_windows();
    gMapFailAt = 2u;
    yudi_gmu31_clock_write_boot(WINDOW_BASE, WINDOW_SIZE, 1u);
    CHECK(gMapCalls == 2u);
    CHECK(gMapReadOnly == 1u);
    CHECK(gMapWritable == 0u);
    CHECK(gLogLength == 0u);
    CHECK(read_u32(gWindows[0].bytes, 0x3131cu) == 0x00000000u);
    CHECK(read_u32(gWindows[1].bytes, 0x62000u) == 0x00e0257fu);
}

} // namespace

int main(int argc, char **argv)
{
    struct Case {
        const char *name;
        void (*run)();
    };
    static const Case kCases[] = {
        { "absent", test_switch_off_maps_nothing },
        { "zero", test_switch_off_maps_nothing },
        { "two", test_switch_off_maps_nothing },
        { "negative", test_switch_off_maps_nothing },
        { "no-window", test_invalid_window_maps_nothing },
        { "reject", test_wrong_window_emits_rejected_line },
        { "run", test_run_maps_read_only_and_writable },
        { "already-on", test_already_on_maps_read_only_and_writes_nothing },
        { "map-fail", test_missing_read_only_map_writes_nothing },
        { "write-map-fail", test_write_map_fail_writes_nothing },
        { "gate-stop", test_gate_stop_never_maps_writable },
        { "g7", test_g7_clk_dis_never_maps_writable },
        { "gcc-read-map-fail", test_gcc_read_map_fail_writes_nothing },
    };

    if (argc != 2) {
        printf("usage: %s <scenario>\n", argv[0]);
        return 2;
    }
    /* The boot argument name the glue must look for. */
    gArgName = "yudi-gmu31-clock-write";
    seed_windows();
    for (unsigned i = 0; i < sizeof(kCases) / sizeof(kCases[0]); ++i) {
        if (strcmp(argv[1], kCases[i].name) != 0) continue;
        if (strcmp(argv[1], "absent") == 0) {
            gArgPresent = 0;
            gArgValue = 1;
        } else if (strcmp(argv[1], "zero") == 0) {
            gArgPresent = 1;
            gArgValue = 0;
        } else if (strcmp(argv[1], "two") == 0) {
            gArgPresent = 1;
            gArgValue = 2;
        } else if (strcmp(argv[1], "negative") == 0) {
            gArgPresent = 1;
            gArgValue = -1;
        } else {
            gArgPresent = 1;
            gArgValue = 1;
        }
        kCases[i].run();
        if (failures != 0) {
            printf("--- log ---\n%s\n-----------\n", gLog);
            printf("FAIL: %d GMU31 clock-write glue checks failed\n", failures);
            return 1;
        }
        printf("PASS: %s GMU31 clock-write glue scenario (%u maps, %u "
               "read-only, %u writable)\n", argv[1], gMapCalls, gMapReadOnly,
               gMapWritable);
        return 0;
    }
    printf("FAIL: unknown scenario %s\n", argv[1]);
    return 2;
}
