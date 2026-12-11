// SPDX-License-Identifier: BSD-2-Clause-Patent
// Read-only yudi AOP command-db snapshot. No RPMh/AOP message or MMIO write.
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

extern "C" {
#include "yudi_cmd_db.h"
}

namespace {
constexpr uint64_t kCmdDbBase = 0x80860000;
constexpr uint32_t kCmdDbSize = 0x20000;

struct Mapping {
    IOMemoryMap *map = nullptr;
    void *bytes = nullptr;
    bool mapWindow()
    {
        IODeviceMemory *memory = IODeviceMemory::withRange(kCmdDbBase, kCmdDbSize);
        if (!memory) return false;
        map = memory->map(kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly);
        memory->release();
        if (!map) return false;
        bytes = reinterpret_cast<void *>(map->getVirtualAddress());
        if (!bytes) {
            map->release();
            map = nullptr;
        }
        return bytes != nullptr;
    }
};

void logAux(const YudiCmdDbEntry &entry)
{
    char hex[3 * 32 + 1] = {};
    const unsigned limit = entry.aux_bytes < 32 ? entry.aux_bytes : 32;
    if (entry.aux_bytes != 32 && entry.aux_bytes != 8) return;
    for (unsigned i = 0; i < limit; ++i) {
        static const char digits[] = "0123456789abcdef";
        hex[i * 3] = digits[entry.aux[i] >> 4];
        hex[i * 3 + 1] = digits[entry.aux[i] & 15];
        hex[i * 3 + 2] = i + 1 == limit ? '\0' : ' ';
    }
    IOLog("yudi-cmddb:   aux=%.*s%s\n", limit ? 3 * limit - 1 : 0, hex,
          entry.aux_bytes > limit ? " ..." : "");
}
} // namespace

extern "C" kern_return_t yudi_cmddb_probe(void)
{
    unsigned stage = 0, delay = 25;
    if (!PE_parse_boot_argn("yudi-cmddb", &stage, sizeof(stage)) || !stage)
        return KERN_SUCCESS;
    if (stage != 1) {
        IOLog("yudi-cmddb: stage=%u unsupported (only stage=1 read-only)\n", stage);
        return KERN_INVALID_ARGUMENT;
    }
    PE_parse_boot_argn("yudi-cmddb-delay", &delay, sizeof(delay));
    IOSleep(delay * 1000);

    Mapping mapping;
    if (!mapping.mapWindow()) {
        IOLog("yudi-cmddb: map failed base=0x%llx size=0x%x\n", kCmdDbBase, kCmdDbSize);
        return KERN_FAILURE;
    }

    YudiCmdDb db;
    int status = yudi_cmd_db_init(&db, mapping.bytes, kCmdDbSize);
    IOLog("yudi-cmddb: base=0x%llx bytes=0x%x init=%d (read-only)\n",
          kCmdDbBase, kCmdDbSize, status);
    if (status) {
        const uint8_t *b = static_cast<const uint8_t *>(mapping.bytes);
        IOLog("yudi-cmddb: first16=%02x %02x %02x %02x %02x %02x %02x %02x "
              "%02x %02x %02x %02x %02x %02x %02x %02x\n",
              b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
              b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
        mapping.map->release();
        return KERN_INVALID_ARGUMENT;
    }

    for (unsigned index = 0; index < YUDI_CMD_DB_SLAVES; ++index) {
        YudiCmdDbSlave slave;
        if (yudi_cmd_db_slave(&db, index, &slave)) break;
        IOLog("yudi-cmddb: slave%u id=%u hdr=0x%x data=0x%x count=%u version=0x%04x\n",
              index, slave.id, slave.header_offset, slave.data_offset,
              slave.count, slave.version);
    }

    static const struct Query { const char *name; uint16_t slave; } queries[] = {
        {"cx.lvl", YUDI_CMD_DB_ARC},
        {"gfx.lvl", YUDI_CMD_DB_ARC},
        {"mx.lvl", YUDI_CMD_DB_ARC},
        {"mxc.lvl", YUDI_CMD_DB_ARC},
        {"cx.lvl", YUDI_CMD_DB_VRM},
        {"mx.lvl", YUDI_CMD_DB_VRM},
        {"SH0", YUDI_CMD_DB_BCM},
        {"MC0", YUDI_CMD_DB_BCM},
        {"ACV", YUDI_CMD_DB_BCM},
        {"CN0", YUDI_CMD_DB_BCM},
    };
    for (const Query &query : queries) {
        YudiCmdDbEntry entry = {};
        status = yudi_cmd_db_lookup(&db, query.name, &entry);
        if (status || entry.slave != query.slave) {
            IOLog("yudi-cmddb: %s slave=%u lookup=%d\n", query.name, query.slave, status);
            continue;
        }
        IOLog("yudi-cmddb: %s slave=%u addr=0x%08x version=0x%04x len=%u\n",
              query.name, entry.slave, entry.address, entry.version, entry.aux_bytes);
        if (entry.aux_bytes) logAux(entry);
    }

    // v3 enumerated the real directory. Keep v4 focused: no full directory and
    // no VRM 4-byte aux spam; the ten selected queries above print bounded aux.
    IOLog("yudi-cmddb: stage=1 complete; no RPMh/AOP message or write\n");
    mapping.map->release();
    return KERN_SUCCESS;
}
