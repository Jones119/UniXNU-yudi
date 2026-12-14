/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef YUDI_TEST_PEXPERT_H
#define YUDI_TEST_PEXPERT_H
#include <cstdint>
#include <cstdlib>
inline bool PE_parse_boot_argn(const char *name, void *out, int size)
{
    const char *value = getenv(name);
    if (!value || size < static_cast<int>(sizeof(uint32_t))) return false;
    *static_cast<uint32_t *>(out) = static_cast<uint32_t>(strtoul(value, nullptr, 0));
    return true;
}
#endif
