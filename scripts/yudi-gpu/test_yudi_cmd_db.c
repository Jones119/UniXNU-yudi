/* Synthetic cmd-db format tests. No device data is embedded or claimed. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "yudi_cmd_db.h"

static void put16(uint8_t *p, unsigned v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

enum {
    DB_SIZE = 1024,
    ARC_TABLE = 144,
    GFX_ENTRY = 168,
    BCM_TABLE = 192,
    ARC_AUX = 384,
    GFX_AUX = 400,
    BCM_AUX = 480
};

static unsigned make_db(uint8_t db[DB_SIZE], int malformed)
{
    memset(db, 0, DB_SIZE);
    put32(db + 0, 0x00010000);
    db[4] = 0xdb; db[5] = 0x30; db[6] = 0x03; db[7] = 0x0c;

    /* rsc_hdr: slave id, header offset, data offset, count, version, reserved */
    put16(db + 8 + 0, YUDI_CMD_DB_ARC);   /* ARC */
    put16(db + 8 + 2, ARC_TABLE - 144);
    put16(db + 8 + 4, ARC_AUX - 144);
    put16(db + 8 + 6, 2);
    put16(db + 8 + 8, 0x0102);

    put16(db + 24 + 0, YUDI_CMD_DB_BCM);  /* BCM: second 16-byte rsc_hdr */
    put16(db + 24 + 2, BCM_TABLE - 144);
    put16(db + 24 + 4, BCM_AUX - 144);
    put16(db + 24 + 6, 1);
    put16(db + 24 + 8, 0x0100);

    uint8_t *cx = db + ARC_TABLE;
    memcpy(cx, "cx.lvl", 6);
    put32(cx + 16, 0x00030000);           /* addr */
    put16(cx + 20, 8);                    /* aux bytes */
    put16(cx + 22, 0);                    /* aux offset */
    put16(db + ARC_AUX + 0, 0x10);
    put16(db + ARC_AUX + 2, 0x20);
    put16(db + ARC_AUX + 4, 0x30);
    put16(db + ARC_AUX + 6, 0x40);

    uint8_t *gfx = db + GFX_ENTRY;
    memcpy(gfx, "gfx.lvl", 7);
    put32(gfx + 16, 0x00030001);
    put16(gfx + 20, 4);
    put16(gfx + 22, GFX_AUX - ARC_AUX);

    uint8_t *bcm = db + BCM_TABLE;
    memcpy(bcm, "SH0", 3);
    put32(bcm + 16, 0x00050010);
    put16(bcm + 20, 8);
    put16(bcm + 22, 0);
    put32(db + BCM_AUX + 0, 12345);        /* unit */
    put16(db + BCM_AUX + 4, 16);          /* width */
    db[BCM_AUX + 6] = 2;                  /* vcd */

    if (malformed == 1)
        db[4] = 0;
    if (malformed == 2)
        put16(db + 8 + 6, 60000);
    if (malformed == 3)
        put16(cx + 20, 0xffff);
    if (malformed == 4)
        put16(cx + 22, 0xfff0);
    return DB_SIZE;
}

static void test_valid_queries(void)
{
    uint8_t db[DB_SIZE];
    YudiCmdDb parser;
    YudiCmdDbEntry entry;
    uint16_t levels[4];
    unsigned count = 4;

    make_db(db, 0);
    assert(yudi_cmd_db_init(&parser, db, sizeof(db)) == 0);
    assert(yudi_cmd_db_lookup(&parser, "cx.lvl", &entry) == 0);
    assert(entry.slave == YUDI_CMD_DB_ARC);
    assert(entry.address == 0x30000);
    assert(entry.aux_bytes == 8);
    assert(yudi_cmd_db_read_u16(&entry, 0, levels, &count) == 0);
    assert(count == 4 && levels[0] == 0x10 && levels[3] == 0x40);
    assert(yudi_cmd_db_lookup(&parser, "gfx.lvl", &entry) == 0);
    assert(yudi_cmd_db_lookup(&parser, "SH0", &entry) == 0);
    assert(strcmp(entry.name, "SH0") == 0);
    assert(entry.slave == YUDI_CMD_DB_BCM && entry.address == 0x50010);
    assert(yudi_cmd_db_lookup(&parser, "missing", &entry) == -1);
    assert(yudi_cmd_db_lookup(&parser, "cx.lvl.long", &entry) == -2);

    /* A zero-count nonterminal slave is skipped, not a fatal malformed DB. */
    make_db(db, 0);
    put16(db + 8 + 6, 0);
    assert(yudi_cmd_db_init(&parser, db, sizeof(db)) == 0);
    assert(yudi_cmd_db_lookup(&parser, "SH0", &entry) == 0);

    make_db(db, 0);
    assert(yudi_cmd_db_init(&parser, db, sizeof(db)) == 0);
    YudiCmdDbSlave slave;
    assert(yudi_cmd_db_slave(&parser, 0, &slave) == 0);
    assert(slave.id == YUDI_CMD_DB_ARC && slave.count == 2 && slave.version == 0x0102);
    assert(yudi_cmd_db_slave(&parser, 1, &slave) == 0);
    assert(slave.id == YUDI_CMD_DB_BCM && slave.count == 1);
    assert(yudi_cmd_db_slave(&parser, 2, &slave) == -1);

    assert(yudi_cmd_db_resource(&parser, 0, 0, &entry) == 0);
    assert(strcmp(entry.name, "cx.lvl") == 0);
    assert(entry.address == 0x30000 && entry.aux_bytes == 8);
    assert(yudi_cmd_db_resource(&parser, 0, 1, &entry) == 0);
    assert(strcmp(entry.name, "gfx.lvl") == 0);
    assert(entry.address == 0x30001 && entry.aux_bytes == 4);
    assert(yudi_cmd_db_resource(&parser, 0, 2, &entry) == -1);
    assert(yudi_cmd_db_resource(&parser, 1, 0, &entry) == 0);
    assert(strcmp(entry.name, "SH0") == 0 && entry.slave == YUDI_CMD_DB_BCM);
    assert(yudi_cmd_db_resource(&parser, 2, 0, &entry) == -1);
    assert(yudi_cmd_db_resource(&parser, 0, 65535, &entry) == -1);
}

static void test_malformed(void)
{
    uint8_t db[DB_SIZE];
    YudiCmdDb parser;
    YudiCmdDbEntry entry;

    make_db(db, 1);
    assert(yudi_cmd_db_init(&parser, db, sizeof(db)) == -1);
    make_db(db, 2);
    assert(yudi_cmd_db_init(&parser, db, sizeof(db)) == -1);
    make_db(db, 3);
    assert(yudi_cmd_db_init(&parser, db, sizeof(db)) == 0);
    assert(yudi_cmd_db_lookup(&parser, "cx.lvl", &entry) == -3);
    make_db(db, 4);
    assert(yudi_cmd_db_init(&parser, db, sizeof(db)) == 0);
    assert(yudi_cmd_db_lookup(&parser, "cx.lvl", &entry) == -3);
    assert(yudi_cmd_db_resource(&parser, 0, 0, &entry) == -3);
    assert(yudi_cmd_db_init(&parser, db, 8) == -1);
    assert(yudi_cmd_db_init(NULL, db, sizeof(db)) == -1);
}

static void test_arc_vote_encoding(void)
{
    static const uint16_t primary[] = {0x10, 0x30, 0x60, 0x120, 0x180};
    static const uint16_t secondary[] = {0x30, 0x100, 0x180};
    uint32_t vote = 0;
    uint32_t hlvl = 0;

    assert(yudi_arc_dependency_vote(primary, 5, secondary, 3, 0x50, &vote) == 0);
    assert(vote == 0x00600102u); /* cur=0x60, sec=1, pri=2 */
    assert(yudi_arc_dependency_vote(primary, 5, secondary, 3, 0x10, &vote) == 0);
    assert(vote == 0x00100000u);
    assert(yudi_arc_dependency_vote(primary, 5, secondary, 3, 0x180, &vote) == 0);
    assert(vote == 0x01800204u);
    assert(yudi_arc_dependency_vote(primary, 5, secondary, 3, 0x200, &vote) == -1);
    assert(yudi_arc_dependency_vote(primary, 0, secondary, 3, 0x10, &vote) == -1);
    assert(yudi_arc_dependency_vote(primary, 5, NULL, 0, 0x10, &vote) == -1);

    assert(yudi_arc_cx_hlvl(primary, 5, 0x60, &hlvl) == 0 && hlvl == 2);
    assert(yudi_arc_cx_hlvl(primary, 5, 0x61, &hlvl) == 0 && hlvl == 3);
    assert(yudi_arc_cx_hlvl(primary, 5, 0xffffffffu, &hlvl) == 0 &&
           hlvl == 0xffffffffu);
    assert(yudi_arc_cx_hlvl(primary, 5, 0x200, &hlvl) == -1);
}

int main(void)
{
    test_valid_queries();
    test_malformed();
    test_arc_vote_encoding();
    puts("PASS: synthetic cmd-db header/resource/aux bounds, queries and ARC votes");
    return 0;
}
