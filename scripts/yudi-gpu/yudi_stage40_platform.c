/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_stage40_platform.h"

#include "yudi_icc.h"

#define FDT_MAGIC 0xd00dfeedu
#define FDT_BEGIN_NODE 1u
#define FDT_END_NODE 2u
#define FDT_PROP 3u
#define FDT_NOP 4u
#define FDT_END 9u
#define FDT_MAX_DEPTH 16u

typedef struct {
    const uint8_t *blob;
    uint32_t totalsize;
    uint32_t off_struct;
    uint32_t size_struct;
    uint32_t off_strings;
    uint32_t size_strings;
    const void *selector;
    uint32_t rsc_matches;
    uint8_t rsc_found;
    uint8_t cmd_found;
    uint8_t error;
    YudiStage40PlatformProperties rsc;
    YudiStage40PlatformProperties cmd;
} FdtParser;

typedef struct {
    const char *name;
    uint32_t addr_cells;
    uint32_t size_cells;
    uint8_t has_addr_cells;
    uint8_t has_size_cells;
    uint8_t compatible_rsc;
    uint8_t compatible_cmd;
    uint8_t has_reg;
    uint8_t has_drv_id;
    uint8_t has_tcs_offset;
    uint8_t has_tcs_config;
    uint8_t has_wait;
    uint8_t child_wait_seen;
    uint8_t reg_addr_cells;
    uint8_t reg_size_cells;
    const uint8_t *reg;
    uint32_t reg_len;
    uint32_t drv_id;
    uint32_t tcs_offset;
    uint32_t tcs_config[YUDI_STAGE40_TCS_CONFIG_CELLS];
    uint32_t wait_mask;
    uint32_t child_wait_mask;
} FdtNode;

static void platform_zero(void *destination, size_t bytes)
{
    uint8_t *p = (uint8_t *)destination;

    for (size_t i = 0; i < bytes; ++i) p[i] = 0;
}

static void platform_copy(void *destination, const void *source, size_t bytes)
{
    uint8_t *d = (uint8_t *)destination;
    const uint8_t *s = (const uint8_t *)source;

    for (size_t i = 0; i < bytes; ++i) d[i] = s[i];
}

static uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static int range_in(uint32_t offset, uint32_t length, uint32_t total)
{
    return offset <= total && length <= total - offset;
}

static int range_in64(uint32_t base, uint32_t size, uint32_t limit_base,
                      uint32_t limit_size)
{
    uint64_t a = (uint64_t)base;
    uint64_t b = (uint64_t)base + (uint64_t)size;
    uint64_t c = (uint64_t)limit_base;
    uint64_t d = (uint64_t)limit_base + (uint64_t)limit_size;

    return size != 0u && a >= c && b <= d && b > a;
}

static int ranges_overlap(uint32_t a_base, uint32_t a_size, uint32_t b_base,
                          uint32_t b_size)
{
    uint64_t a0 = (uint64_t)a_base, a1 = a0 + (uint64_t)a_size;
    uint64_t b0 = (uint64_t)b_base, b1 = b0 + (uint64_t)b_size;

    return a0 < b1 && b0 < a1;
}

static int source_valid(uint8_t source)
{
    return source == YUDI_STAGE40_SOURCE_FDT ||
           source == YUDI_STAGE40_SOURCE_ADT ||
           source == YUDI_STAGE40_SOURCE_PLATFORM_DATA;
}

static int geometry_fields_valid(const YudiStage40Geometry *geometry)
{
    YudiIccRscConfig parsed;
    uint32_t last = 0;

    if (!geometry) return 0;
    if (geometry->struct_version != YUDI_STAGE40_PLATFORM_VERSION ||
        geometry->struct_size != (uint32_t)sizeof(*geometry))
        return 0;
    if (!source_valid(geometry->source)) return 0;
    if (geometry->voter_index > 1u) return 0;
    if (geometry->drv_id > 3u) return 0;
    if (geometry->wait_mask > 7u) return 0;

    if (geometry->controller_base == 0u || geometry->controller_size < 0x1000u ||
        (geometry->controller_base & 0xfffu) != 0u ||
        (geometry->controller_size & 0xfffu) != 0u)
        return 0;
    if (geometry->drv_window_base == 0u || geometry->drv_window_size < 0x1000u ||
        (geometry->drv_window_base & 0xfffu) != 0u ||
        (geometry->drv_window_size & 0xfffu) != 0u)
        return 0;
    if (!range_in64(geometry->drv_window_base, geometry->drv_window_size,
                    geometry->controller_base, geometry->controller_size))
        return 0;
    if (geometry->cmd_db_base == 0u || geometry->cmd_db_size < 0x1000u ||
        (geometry->cmd_db_base & 0xfffu) != 0u ||
        (geometry->cmd_db_size & 0xfffu) != 0u)
        return 0;
    if (geometry->cmd_db_size > YUDI_STAGE40_MAX_CMD_DB_SIZE)
        return 0;
    if ((uint64_t)geometry->cmd_db_base +
            (uint64_t)geometry->cmd_db_size > 0x100000000ull)
        return 0;
    if (ranges_overlap(geometry->controller_base, geometry->controller_size,
                       geometry->cmd_db_base, geometry->cmd_db_size))
        return 0;

    /* Reuse the existing S0 cell parser with a synthetic maximum so only
     * structural type/count/order rules are checked here. The real per-driver
     * max_tcs comes from the live HW_CONFIG read and must be checked by the
     * census adapter before any TCS access. */
    if (yudi_icc_rsc_config_parse(geometry->tcs_config,
                                  YUDI_STAGE40_TCS_CONFIG_CELLS,
                                  geometry->drv_id, UINT32_MAX, &parsed) != 0)
        return 0;
    if (parsed.total_tcs == 0u || parsed.total_tcs > YUDI_STAGE40_MAX_TCS)
        return 0;
    if (geometry->total_tcs != parsed.total_tcs) return 0;
    if ((geometry->tcs_offset & 3u) != 0u ||
        geometry->tcs_offset >= geometry->drv_window_size)
        return 0;
    if (yudi_icc_rsc_reg_offset(geometry->tcs_offset,
                                parsed.total_tcs - 1u,
                                YUDI_ICC_MAX_CMDS - 1u,
                                YUDI_RSC_CMD_STATUS, &last) != 0)
        return 0;
    if ((uint64_t)last + 4u > (uint64_t)geometry->drv_window_size) return 0;
    return 1;
}

int yudi_stage40_geometry_validate(const YudiStage40Geometry *geometry)
{
    if (!geometry) return YUDI_STAGE40_ERR_INPUT;
    return geometry_fields_valid(geometry) ? YUDI_STAGE40_OK
                                           : YUDI_STAGE40_ERR_GEOMETRY;
}

int yudi_stage40_geometry_from_properties(
    const YudiStage40PlatformProperties *properties,
    YudiStage40Geometry *out_geometry)
{
    YudiIccRscConfig parsed;
    YudiStage40Geometry geometry;

    if (!properties || !out_geometry) return YUDI_STAGE40_ERR_INPUT;
    if (properties->struct_version != YUDI_STAGE40_PLATFORM_VERSION ||
        properties->struct_size != (uint32_t)sizeof(*properties))
        return YUDI_STAGE40_ERR_INPUT;
    platform_zero(&geometry, sizeof(geometry));
    geometry.struct_version = YUDI_STAGE40_PLATFORM_VERSION;
    geometry.struct_size = (uint32_t)sizeof(geometry);
    geometry.source = properties->source;
    geometry.voter_index = properties->voter_index;
    geometry.controller_base = properties->controller_base;
    geometry.controller_size = properties->controller_size;
    geometry.drv_window_base = properties->drv_window_base;
    geometry.drv_window_size = properties->drv_window_size;
    geometry.cmd_db_base = properties->cmd_db_base;
    geometry.cmd_db_size = properties->cmd_db_size;
    geometry.tcs_offset = properties->tcs_offset;
    geometry.wait_mask = properties->wait_mask;
    for (unsigned i = 0; i < YUDI_STAGE40_TCS_CONFIG_CELLS; ++i)
        geometry.tcs_config[i] = properties->tcs_config[i];
    if (properties->drv_id > 3u) return YUDI_STAGE40_ERR_GEOMETRY;
    geometry.drv_id = (uint16_t)properties->drv_id;
    if (yudi_icc_rsc_config_parse(geometry.tcs_config,
                                  YUDI_STAGE40_TCS_CONFIG_CELLS,
                                  geometry.drv_id, UINT32_MAX, &parsed) != 0)
        return YUDI_STAGE40_ERR_GEOMETRY;
    geometry.total_tcs = parsed.total_tcs;
    if (yudi_stage40_geometry_validate(&geometry) != YUDI_STAGE40_OK)
        return YUDI_STAGE40_ERR_GEOMETRY;
    platform_copy(out_geometry, &geometry, sizeof(geometry));
    return YUDI_STAGE40_OK;
}

int yudi_stage40_tcs_offset(const YudiStage40Geometry *geometry, unsigned tcs,
                            unsigned command, uint32_t reg, uint32_t *out_offset)
{
    uint32_t offset = 0;

    if (!geometry || !out_offset) return YUDI_STAGE40_ERR_INPUT;
    if ((reg & 3u) != 0u || command > YUDI_ICC_MAX_CMDS)
        return YUDI_STAGE40_ERR_INPUT;
    if (yudi_stage40_geometry_validate(geometry) != YUDI_STAGE40_OK)
        return YUDI_STAGE40_ERR_GEOMETRY;
    if (tcs >= geometry->total_tcs) return YUDI_STAGE40_ERR_TCS;
    if (yudi_icc_rsc_reg_offset(geometry->tcs_offset, tcs, command, reg,
                                &offset) != 0)
        return YUDI_STAGE40_ERR_TCS;
    if ((uint64_t)offset + 4u > (uint64_t)geometry->drv_window_size)
        return YUDI_STAGE40_ERR_TCS;
    *out_offset = offset;
    return YUDI_STAGE40_OK;
}

/* ---- FDT blob extraction (standard DTB, no libc) ---- */

static int string_equals(const char *value, uint32_t length, const char *want)
{
    uint32_t i = 0;

    if (!value || !want) return 0;
    while (i < length && value[i] && want[i] && value[i] == want[i]) ++i;
    return i == length && want[i] == '\0';
}

static int compatible_contains(const uint8_t *value, uint32_t length,
                               const char *want)
{
    uint32_t start = 0;

    if (!value || !want) return 0;
    for (uint32_t i = 0; i <= length; ++i) {
        if (i == length || value[i] == 0u) {
            if (i > start &&
                string_equals((const char *)value + start, i - start, want))
                return 1;
            start = i + 1u;
        }
    }
    return 0;
}

static int cells_to_u32(const uint8_t *value, uint32_t length, uint32_t cells,
                        uint32_t *out)
{
    uint64_t accumulator = 0;

    if (!value || !out || cells == 0u || cells > 2u) return 0;
    if (length != cells * 4u) return 0;
    for (uint32_t i = 0; i < cells; ++i)
        accumulator = (accumulator << 32) | read_be32(value + i * 4u);
    if (accumulator > UINT32_MAX) return 0;
    *out = (uint32_t)accumulator;
    return 1;
}

static int decode_reg_entry(const uint8_t *reg, uint32_t reg_len,
                            uint32_t addr_cells, uint32_t size_cells,
                            uint32_t index, uint32_t *base, uint32_t *size,
                            uint32_t *entries)
{
    uint32_t cell_bytes, count;

    if (!reg || !base || !size) return 0;
    if (addr_cells == 0u || addr_cells > 2u || size_cells == 0u ||
        size_cells > 2u)
        return 0;
    cell_bytes = (addr_cells + size_cells) * 4u;
    if (cell_bytes == 0u || reg_len % cell_bytes != 0u) return 0;
    count = reg_len / cell_bytes;
    if (count == 0u || index >= count) return 0;
    if (!cells_to_u32(reg + index * cell_bytes, addr_cells * 4u, addr_cells,
                      base))
        return 0;
    if (!cells_to_u32(reg + index * cell_bytes + addr_cells * 4u,
                      size_cells * 4u, size_cells, size))
        return 0;
    if (entries) *entries = count;
    return 1;
}

static int parse_rsc_node(FdtParser *parser, const FdtNode *node,
                          const YudiStage40FdtSelector *selector)
{
    YudiStage40PlatformProperties props;
    uint32_t entries = 0, first_base = 0, first_size = 0;
    uint32_t last_base = 0, last_size = 0;
    uint32_t drv_base = 0, drv_size = 0;
    uint32_t controller_size = 0;
    uint32_t addr_cells = node->reg_addr_cells;
    uint32_t size_cells = node->reg_size_cells;

    if (!node->has_reg || !node->has_drv_id || !node->has_tcs_offset ||
        !node->has_tcs_config)
        return 0;
    if (!decode_reg_entry(node->reg, node->reg_len, addr_cells, size_cells, 0,
                          &first_base, &first_size, &entries))
        return 0;
    if (node->drv_id >= entries) return 0;
    if (!decode_reg_entry(node->reg, node->reg_len, addr_cells, size_cells,
                          node->drv_id, &drv_base, &drv_size, &entries))
        return 0;
    if (!decode_reg_entry(node->reg, node->reg_len, addr_cells, size_cells,
                          entries - 1u, &last_base, &last_size, &entries))
        return 0;
    (void)first_size;
    if ((uint64_t)last_base + last_size > (uint64_t)first_base + 0xffffffffu)
        return 0;
    controller_size = (uint32_t)((uint64_t)last_base + last_size -
                                 (uint64_t)first_base);
    if (controller_size == 0u) return 0;
    platform_zero(&props, sizeof(props));
    props.struct_version = YUDI_STAGE40_PLATFORM_VERSION;
    props.struct_size = (uint32_t)sizeof(props);
    props.source = selector->source;
    props.voter_index = 0u;
    props.controller_base = first_base;
    props.controller_size = controller_size;
    props.drv_window_base = drv_base;
    props.drv_window_size = drv_size;
    props.drv_id = node->drv_id;
    props.tcs_offset = node->tcs_offset;
    props.wait_mask = node->child_wait_seen
        ? node->child_wait_mask : YUDI_STAGE40_RSC_DEFAULT_WAIT_MASK;
    for (unsigned i = 0; i < YUDI_STAGE40_TCS_CONFIG_CELLS; ++i)
        props.tcs_config[i] = node->tcs_config[i];
    parser->rsc = props;
    return 1;
}

static int parse_cmd_db_node(FdtParser *parser, const FdtNode *node,
                             const YudiStage40FdtSelector *selector)
{
    uint32_t base = 0, size = 0, entries = 0;
    YudiStage40PlatformProperties *props = &parser->cmd;

    if (!node->has_reg) return 0;
    if (!decode_reg_entry(node->reg, node->reg_len, node->reg_addr_cells,
                          node->reg_size_cells, 0, &base, &size, &entries))
        return 0;
    platform_zero(props, sizeof(*props));
    props->struct_version = YUDI_STAGE40_PLATFORM_VERSION;
    props->struct_size = (uint32_t)sizeof(*props);
    props->source = selector->source;
    props->voter_index = 0u;
    props->cmd_db_base = base;
    props->cmd_db_size = size;
    return 1;
}

static int parse_fdt_node(FdtParser *parser, uint32_t *offset, unsigned depth,
                          const FdtNode *parent, FdtNode *node)
{
    const YudiStage40FdtSelector *selector =
        (const YudiStage40FdtSelector *)parser->selector;
    uint32_t pos = *offset;
    uint32_t name_start;
    const char *name;

    if (depth > FDT_MAX_DEPTH) return 0;
    if (!range_in(pos, 4u, parser->size_struct)) return 0;
    if (read_be32(parser->blob + parser->off_struct + pos) != FDT_BEGIN_NODE)
        return 0;
    pos += 4u;
    if (!range_in(pos, 1u, parser->size_struct)) return 0;
    name_start = pos;
    while (pos < parser->size_struct &&
           parser->blob[parser->off_struct + pos] != 0u)
        ++pos;
    if (pos >= parser->size_struct) return 0;
    name = (const char *)(parser->blob + parser->off_struct + name_start);
    pos = (pos + 1u + 3u) & ~3u;
    if (!range_in(pos, 0u, parser->size_struct)) return 0;

    platform_zero(node, sizeof(*node));
    node->name = name;
    node->addr_cells = 2u;
    node->size_cells = 1u;
    node->reg_addr_cells = (uint8_t)(parent ? parent->addr_cells : 2u);
    node->reg_size_cells = (uint8_t)(parent ? parent->size_cells : 1u);

    for (;;) {
        uint32_t token;
        if (!range_in(pos, 4u, parser->size_struct)) return 0;
        token = read_be32(parser->blob + parser->off_struct + pos);
        pos += 4u;
        if (token == FDT_END_NODE) {
            break;
        } else if (token == FDT_NOP) {
            continue;
        } else if (token == FDT_BEGIN_NODE) {
            FdtNode child;
            pos -= 4u;
            if (!parse_fdt_node(parser, &pos, depth + 1u, node, &child))
                return 0;
            if (child.has_wait && !node->child_wait_seen) {
                node->child_wait_seen = 1u;
                node->child_wait_mask = child.wait_mask;
            }
        } else if (token == FDT_PROP) {
            uint32_t len, nameoff, value_pos;
            const uint8_t *value;
            const char *prop_name;

            if (!range_in(pos, 8u, parser->size_struct)) return 0;
            len = read_be32(parser->blob + parser->off_struct + pos);
            nameoff = read_be32(parser->blob + parser->off_struct + pos + 4u);
            pos += 8u;
            if (!range_in(pos, len, parser->size_struct)) return 0;
            value_pos = pos;
            value = parser->blob + parser->off_struct + value_pos;
            pos = (pos + len + 3u) & ~3u;
            if (!range_in(pos, 0u, parser->size_struct)) return 0;
            if (nameoff >= parser->size_strings) return 0;
            prop_name = (const char *)parser->blob + parser->off_strings +
                        nameoff;
            if (!range_in(nameoff, 1u, parser->size_strings)) return 0;
            /* Property names are NUL terminated inside the strings block. */
            {
                uint32_t pn_len = 0;
                while (nameoff + pn_len < parser->size_strings &&
                       prop_name[pn_len] != '\0')
                    ++pn_len;
                if (nameoff + pn_len >= parser->size_strings) return 0;
                if (string_equals(prop_name, pn_len, "compatible")) {
                    if (compatible_contains(value, len,
                                            selector->rsc_compatible))
                        node->compatible_rsc = 1u;
                    if (compatible_contains(value, len,
                                            selector->cmd_db_compatible))
                        node->compatible_cmd = 1u;
                } else if (string_equals(prop_name, pn_len, "reg")) {
                    node->reg = value;
                    node->reg_len = len;
                    node->has_reg = 1u;
                } else if (string_equals(prop_name, pn_len, "qcom,drv-id")) {
                    if (len != 4u) return 0;
                    node->drv_id = read_be32(value);
                    node->has_drv_id = 1u;
                } else if (string_equals(prop_name, pn_len,
                                         "qcom,tcs-offset")) {
                    if (len != 4u) return 0;
                    node->tcs_offset = read_be32(value);
                    node->has_tcs_offset = 1u;
                } else if (string_equals(prop_name, pn_len,
                                         "qcom,tcs-config")) {
                    if (len != YUDI_STAGE40_TCS_CONFIG_CELLS * 4u) return 0;
                    for (unsigned i = 0; i < YUDI_STAGE40_TCS_CONFIG_CELLS;
                         ++i)
                        node->tcs_config[i] = read_be32(value + i * 4u);
                    node->has_tcs_config = 1u;
                } else if (string_equals(prop_name, pn_len,
                                         "qcom,tcs-wait")) {
                    if (len != 4u) return 0;
                    node->wait_mask = read_be32(value);
                    node->has_wait = 1u;
                } else if (string_equals(prop_name, pn_len,
                                         "#address-cells")) {
                    if (len != 4u) return 0;
                    node->addr_cells = read_be32(value);
                    node->has_addr_cells = 1u;
                    if (node->addr_cells == 0u || node->addr_cells > 2u)
                        return 0;
                } else if (string_equals(prop_name, pn_len,
                                         "#size-cells")) {
                    if (len != 4u) return 0;
                    node->size_cells = read_be32(value);
                    node->has_size_cells = 1u;
                    if (node->size_cells == 0u || node->size_cells > 2u)
                        return 0;
                }
            }
        } else {
            return 0;
        }
    }
    *offset = pos;

    if (node->compatible_rsc) {
        uint32_t match = parser->rsc_matches++;
        if (match == selector->rsc_match_index) {
            if (!parse_rsc_node(parser, node, selector)) return 0;
            parser->rsc_found = 1u;
        }
    }
    if (node->compatible_cmd) {
        if (parser->cmd_found) return 0;
        if (!parse_cmd_db_node(parser, node, selector)) return 0;
        parser->cmd_found = 1u;
    }
    return 1;
}

int yudi_stage40_platform_fdt_extract(const void *blob, size_t size,
                                      const YudiStage40FdtSelector *selector,
                                      YudiStage40PlatformProperties *out)
{
    FdtParser parser;
    FdtNode root;
    uint32_t offset = 0;
    uint32_t token;

    if (!blob || !selector || !out || !selector->rsc_compatible ||
        !selector->cmd_db_compatible || !source_valid(selector->source))
        return YUDI_STAGE40_ERR_INPUT;
    if (size < 40u || read_be32((const uint8_t *)blob) != FDT_MAGIC)
        return YUDI_STAGE40_ERR_FDT;

    platform_zero(&parser, sizeof(parser));
    parser.blob = (const uint8_t *)blob;
    parser.totalsize = read_be32(parser.blob + 4u);
    parser.off_struct = read_be32(parser.blob + 8u);
    parser.off_strings = read_be32(parser.blob + 12u);
    parser.size_strings = read_be32(parser.blob + 32u);
    parser.size_struct = read_be32(parser.blob + 36u);
    parser.selector = selector;
    if (parser.totalsize > size || !range_in(parser.off_struct,
                                             parser.size_struct,
                                             parser.totalsize) ||
        !range_in(parser.off_strings, parser.size_strings,
                  parser.totalsize))
        return YUDI_STAGE40_ERR_FDT;

    if (!parse_fdt_node(&parser, &offset, 0u, NULL, &root))
        return YUDI_STAGE40_ERR_FDT;
    if (!range_in(offset, 4u, parser.size_struct))
        return YUDI_STAGE40_ERR_FDT;
    token = read_be32(parser.blob + parser.off_struct + offset);
    if (token != FDT_END) return YUDI_STAGE40_ERR_FDT;
    if (!parser.rsc_found || !parser.cmd_found) return YUDI_STAGE40_ERR_FDT;

    parser.rsc.cmd_db_base = parser.cmd.cmd_db_base;
    parser.rsc.cmd_db_size = parser.cmd.cmd_db_size;
    platform_copy(out, &parser.rsc, sizeof(*out));
    return YUDI_STAGE40_OK;
}
