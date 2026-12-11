/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Read-only Qualcomm AOP command-db parser. No RPMh request is issued. */
#ifndef YUDI_CMD_DB_H
#define YUDI_CMD_DB_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum {
    /* Xiaomi yudi-t-oss 202c7eaa include/soc/qcom/cmd-db.h and
     * the 7EDD8F5B hardware directory: ARC=3, VRM=4, BCM=5. */
    YUDI_CMD_DB_ARC = 3,
    YUDI_CMD_DB_VRM = 4,
    YUDI_CMD_DB_BCM = 5,
    YUDI_CMD_DB_SLAVES = 8,
    YUDI_CMD_DB_HEADER_BYTES = 144,
    YUDI_CMD_DB_RSC_HEADER_BYTES = 16,
    YUDI_CMD_DB_ENTRY_BYTES = 24
};

typedef struct {
    const uint8_t *bytes;
    size_t size;
} YudiCmdDb;

typedef struct {
    uint16_t slave;
    uint32_t address;
    uint16_t version;
    const uint8_t *aux;
    uint16_t aux_bytes;
    char name[9];
} YudiCmdDbEntry;

typedef struct {
    uint16_t id, header_offset, data_offset, count, version;
} YudiCmdDbSlave;

/* -1 bad header/size/table; lookup: 0 found, -1 absent, -2 name too long,
 * -3 malformed entry/aux range. Initialization validates all slave tables. */
int yudi_cmd_db_init(YudiCmdDb *, const void *bytes, size_t size);
int yudi_cmd_db_lookup(const YudiCmdDb *, const char *name, YudiCmdDbEntry *);
/* Enumerate one entry by physical slave-header and per-slave table index.
 * Returns 0, -1 after the end/invalid slave, or -3 for malformed aux. */
int yudi_cmd_db_resource(const YudiCmdDb *, unsigned slave_index, unsigned entry_index,
                        YudiCmdDbEntry *);
/* Read raw slave metadata by physical header index; -1 after terminator. */
int yudi_cmd_db_slave(const YudiCmdDb *, unsigned index, YudiCmdDbSlave *);

/* Copy up to *count little-endian u16 values; require exact fit when
 * *count equals aux_bytes/2. Currently intended for ARC level tables. */
int yudi_cmd_db_read_u16(const YudiCmdDbEntry *, size_t byte_offset,
                         uint16_t *values, unsigned *count);

/* Pure HFI DCVS vote encoding from adreno_gen7_rpmh.c. No RPMh I/O.
 * The tables must be sorted ascending; number of levels is bounded by caller. */
int yudi_arc_dependency_vote(const uint16_t *primary, unsigned primary_count,
                             const uint16_t *secondary, unsigned secondary_count,
                             uint16_t requested, uint32_t *vote);
int yudi_arc_cx_hlvl(const uint16_t *cx, unsigned count,
                     uint32_t requested, uint32_t *hlvl);

#ifdef __cplusplus
}
#endif
#endif
