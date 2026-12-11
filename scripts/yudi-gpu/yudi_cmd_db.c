/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_cmd_db.h"

/* Freestanding helpers: the same C file is linked into XNU and host tests. */
static int bytes_equal(const uint8_t *a, const uint8_t *b, size_t n)
{
    size_t i;
    for (i = 0; i < n; ++i) if (a[i] != b[i]) return 0;
    return 1;
}

static void bytes_set(uint8_t *p, uint8_t value, size_t n)
{
    size_t i;
    for (i = 0; i < n; ++i) p[i] = value;
}

static void bytes_copy(uint8_t *dst, const uint8_t *src, size_t n)
{
    size_t i;
    for (i = 0; i < n; ++i) dst[i] = src[i];
}

static size_t string_length(const char *s, size_t limit)
{
    size_t n = 0;
    while (n < limit && s[n]) ++n;
    return n;
}

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int range_ok(size_t size, uint64_t offset, uint64_t length)
{
    return offset <= size && length <= size - (size_t)offset;
}

int yudi_cmd_db_init(YudiCmdDb *db, const void *bytes, size_t size)
{
    unsigned i;
    if (!db || !bytes || size < YUDI_CMD_DB_HEADER_BYTES) return -1;
    if (!bytes_equal((const uint8_t *)bytes + 4, (const uint8_t *)"\xdb\x30\x03\x0c", 4))
        return -1;
    db->bytes = (const uint8_t *)bytes;
    db->size = size;

    for (i = 0; i < YUDI_CMD_DB_SLAVES; ++i) {
        const uint8_t *hdr = db->bytes + 8 + i * YUDI_CMD_DB_RSC_HEADER_BYTES;
        uint16_t slave = rd16(hdr);
        uint16_t header_offset = rd16(hdr + 2);
        uint16_t data_offset = rd16(hdr + 4);
        uint16_t count = rd16(hdr + 6);
        uint64_t table_bytes = (uint64_t)count * YUDI_CMD_DB_ENTRY_BYTES;

        if (!slave) break;
        (void)data_offset; /* Auxiliary ranges are validated on lookup. */
        if ((header_offset & 3u) ||
            !range_ok(size, YUDI_CMD_DB_HEADER_BYTES + (uint64_t)header_offset,
                      table_bytes))
            return -1;
    }
    return 0;
}

static int name_bytes(const char *name, uint8_t query[8])
{
    size_t length;
    if (!name) return -2;
    length = string_length(name, 9);
    if (length == 0 || length > 8) return -2;
    bytes_set(query, 0, 8);
    bytes_copy(query, (const uint8_t *)name, length);
    return 0;
}

int yudi_cmd_db_slave(const YudiCmdDb *db, unsigned index, YudiCmdDbSlave *out)
{
    const uint8_t *hdr;
    if (!db || !out || index >= YUDI_CMD_DB_SLAVES) return -1;
    hdr = db->bytes + 8 + index * YUDI_CMD_DB_RSC_HEADER_BYTES;
    out->id = rd16(hdr);
    if (!out->id) return -1;
    out->header_offset = rd16(hdr + 2);
    out->data_offset = rd16(hdr + 4);
    out->count = rd16(hdr + 6);
    out->version = rd16(hdr + 8);
    return 0;
}

static int resource_at(const YudiCmdDb *db, const uint8_t *hdr, unsigned index,
                       YudiCmdDbEntry *out)
{
    uint16_t count = rd16(hdr + 6);
    uint16_t version = rd16(hdr + 8);
    uint16_t header_offset = rd16(hdr + 2);
    uint16_t data_offset = rd16(hdr + 4);
    uint64_t aux_base = (uint64_t)YUDI_CMD_DB_HEADER_BYTES + data_offset;
    const uint8_t *entry;
    uint16_t len, offset;
    unsigned i;

    if (index >= count) return -1;
    entry = db->bytes + YUDI_CMD_DB_HEADER_BYTES + header_offset +
            (uint64_t)index * YUDI_CMD_DB_ENTRY_BYTES;
    len = rd16(entry + 20);
    offset = rd16(entry + 22);
    if (!range_ok(db->size, aux_base + offset, len)) return -3;
    out->slave = rd16(hdr);
    out->address = rd32(entry + 16);
    out->version = version;
    out->aux = db->bytes + (size_t)(aux_base + offset);
    out->aux_bytes = len;
    for (i = 0; i < 8 && entry[i]; ++i) out->name[i] = (char)entry[i];
    out->name[i] = 0;
    return 0;
}

int yudi_cmd_db_resource(const YudiCmdDb *db, unsigned slave_index,
                        unsigned entry_index, YudiCmdDbEntry *out)
{
    const uint8_t *hdr;
    if (!db || !out || slave_index >= YUDI_CMD_DB_SLAVES) return -1;
    hdr = db->bytes + 8 + slave_index * YUDI_CMD_DB_RSC_HEADER_BYTES;
    if (!rd16(hdr)) return -1;
    return resource_at(db, hdr, entry_index, out);
}

int yudi_cmd_db_lookup(const YudiCmdDb *db, const char *name,
                       YudiCmdDbEntry *out)
{
    uint8_t query[8];
    unsigned i;
    if (!db || !out || name_bytes(name, query) != 0) return -2;

    for (i = 0; i < YUDI_CMD_DB_SLAVES; ++i) {
        const uint8_t *hdr = db->bytes + 8 + i * YUDI_CMD_DB_RSC_HEADER_BYTES;
        uint16_t slave = rd16(hdr);
        uint16_t header_offset = rd16(hdr + 2);
        uint16_t data_offset = rd16(hdr + 4);
        uint16_t count = rd16(hdr + 6);
        uint16_t version = rd16(hdr + 8);
        uint64_t aux_base;
        unsigned j;

        if (!slave) break;
        aux_base = (uint64_t)YUDI_CMD_DB_HEADER_BYTES + data_offset;
        for (j = 0; j < count; ++j) {
            const uint8_t *entry = db->bytes + YUDI_CMD_DB_HEADER_BYTES +
                                   header_offset + j * YUDI_CMD_DB_ENTRY_BYTES;
            uint16_t len = rd16(entry + 20);
            uint16_t offset = rd16(entry + 22);
            if (!bytes_equal(entry, query, 8)) continue;
            if (!range_ok(db->size, aux_base + offset, len)) return -3;
            out->slave = slave;
            out->address = rd32(entry + 16);
            out->version = version;
            out->aux = db->bytes + (size_t)(aux_base + offset);
            out->aux_bytes = len;
            for (i = 0; i < 8 && entry[i]; ++i) out->name[i] = (char)entry[i];
            out->name[i] = 0;
            return 0;
        }
    }
    return -1;
}

int yudi_cmd_db_read_u16(const YudiCmdDbEntry *entry, size_t byte_offset,
                         uint16_t *values, unsigned *count)
{
    unsigned available, i;
    if (!entry || !values || !count || byte_offset > entry->aux_bytes) return -1;
    available = (entry->aux_bytes - byte_offset) / 2;
    if (*count > available) return -1;
    for (i = 0; i < *count; ++i) {
        const uint8_t *p = entry->aux + byte_offset + i * 2;
        values[i] = (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
    }
    return 0;
}

int yudi_arc_dependency_vote(const uint16_t *primary, unsigned primary_count,
                             const uint16_t *secondary, unsigned secondary_count,
                             uint16_t requested, uint32_t *vote)
{
    unsigned p, s;
    uint16_t current;
    if (!primary || !secondary || !vote || !primary_count || !secondary_count)
        return -1;
    for (p = 0; p < primary_count; ++p) {
        if (primary[p] >= requested) break;
    }
    if (p == primary_count) return -1;
    current = primary[p];
    for (s = 0; s < secondary_count; ++s) {
        if (secondary[s] >= current || s + 1 == secondary_count) break;
    }
    if (s == secondary_count) s = 0;
    if (p > 0xff || s > 0xff) return -1;
    *vote = ((uint32_t)current << 16) | (s << 8) | p;
    return 0;
}

int yudi_arc_cx_hlvl(const uint16_t *cx, unsigned count,
                     uint32_t requested, uint32_t *hlvl)
{
    unsigned i;
    if (!hlvl || (!cx && count)) return -1;
    if (requested == 0xffffffffu) {
        *hlvl = requested;
        return 0;
    }
    if (!cx || !count || requested > 0xffffu) return -1;
    for (i = 0; i < count; ++i) {
        if (cx[i] >= requested) {
            if (i > 0xff) return -1;
            *hlvl = i;
            return 0;
        }
    }
    return -1;
}
