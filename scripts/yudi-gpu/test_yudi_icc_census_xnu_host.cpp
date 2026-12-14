/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Drive the real stage40 XNU adapter against in-memory read-only IOKit stubs. */
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "IOKit/IODeviceMemory.h"
#include "yudi_icc_census_xnu.h"

extern "C" char bootsessionuuid_string[37];
char bootsessionuuid_string[37] = "123e4567-e89b-12d3-a456-426614174000";

static int fault_mode;
static uint32_t initial_sequence;

extern "C" uint32_t yudi_icc_census_host_initial_sequence(void)
{
    return initial_sequence;
}

extern "C" int yudi_icc_census_host_read_fault(uint32_t offset)
{
    if (fault_mode == 1 && offset == 0x0c) return 1;
    if (fault_mode == 2) {
        /* TCS0 base 0xd00, CMD0 STATUS = CMD base + 0x3c. */
        if (offset == 0xd00u + 0x3cu) return 1;
    }
    return 0;
}

extern "C" void IOLog(const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    std::vprintf(format, ap);
    va_end(ap);
}

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    if (!std::strcmp(argv[1], "badsession")) {
        std::strcpy(bootsessionuuid_string, "not-a-uuid");
    } else if (!std::strcmp(argv[1], "nowindow")) {
        IODeviceMemory::fail_open = true;
    } else if (!std::strcmp(argv[1], "hwfail")) {
        fault_mode = 1;
    } else if (!std::strcmp(argv[1], "cmdstatusfail")) {
        fault_mode = 2;
    } else if (!std::strcmp(argv[1], "wrap")) {
        initial_sequence = UINT32_MAX - 2;
    } else if (std::strcmp(argv[1], "success")) {
        return 2;
    }
    int rc = yudi_icc_census_run();
    std::fprintf(stderr, "HARNESS_RC=%d\n", rc);
    return 0;
}
