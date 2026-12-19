/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_zap.h"

#define YUDI_ZAP_PT_LOAD 1u
#define YUDI_ZAP_PAGE 4096u
#define YUDI_ZAP_LIMIT (UINT64_C(1) << 48)

static void zap_zero(void *destination, size_t bytes)
{
    uint8_t *p = (uint8_t *)destination;
    for (size_t i = 0; i < bytes; ++i) p[i] = 0;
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

static int range_ok(size_t total, uint64_t offset, uint64_t length)
{
    return offset <= total && length <= (uint64_t)total - offset;
}

static int power_of_two(uint32_t value)
{
    return value && (value & (value - 1u)) == 0u;
}

static int region_ok(uint64_t addr, uint32_t bytes)
{
    return addr && bytes && (addr & (YUDI_ZAP_PAGE - 1u)) == 0u &&
           (bytes & (YUDI_ZAP_PAGE - 1u)) == 0u &&
           addr < YUDI_ZAP_LIMIT && addr <= YUDI_ZAP_LIMIT - bytes;
}

static int overlap(uint64_t a, uint32_t an, uint64_t b, uint32_t bn)
{
    uint64_t a1 = a + an, b1 = b + bn;
    return a < b1 && b < a1;
}

int yudi_zap_init(YudiZapState *state)
{
    if (!state) return YUDI_ZAP_ERR_INPUT;
    if (state->magic == YUDI_ZAP_MAGIC) {
        if (state->poisoned || state->retained || state->attempted ||
            state->ready)
            return YUDI_ZAP_ERR_RETAINED;
        return YUDI_ZAP_ERR_STATE;
    }
    zap_zero(state, sizeof(*state));
    state->magic = YUDI_ZAP_MAGIC;
    state->version = YUDI_ZAP_VERSION;
    state->in_use = 1u;
    return YUDI_ZAP_OK;
}

int yudi_zap_parse_elf(const uint8_t *elf, size_t elf_len, YudiZapPlan *plan)
{
    uint32_t phoff, phentsize, phnum, i;
    uint32_t loads = 0;
    YudiZapPlan result;

    if (!elf || !plan || elf_len < 52u) return YUDI_ZAP_ERR_INPUT;
    if (elf[0] != 0x7fu || elf[1] != 'E' || elf[2] != 'L' || elf[3] != 'F' ||
        elf[4] != 1u || elf[5] != 1u)
        return YUDI_ZAP_ERR_ELF;
    phoff = rd32(elf + 28u);
    phentsize = rd16(elf + 42u);
    phnum = rd16(elf + 44u);
    if (phentsize != 32u || !phnum || phnum > 64u ||
        !range_ok(elf_len, phoff, (uint64_t)phnum * phentsize))
        return YUDI_ZAP_ERR_ELF;
    zap_zero(&result, sizeof(result));
    for (i = 0; i < phnum; ++i) {
        const uint8_t *ph = elf + phoff + (size_t)i * 32u;
        uint32_t type = rd32(ph);
        if (type != YUDI_ZAP_PT_LOAD) continue;
        if (loads) return YUDI_ZAP_ERR_ELF;
        loads = 1u;
        result.load_count = 1u;
        result.load_offset = rd32(ph + 4u);
        result.load_vaddr = rd32(ph + 8u);
        result.load_filesz = rd32(ph + 16u);
        result.load_memsz = rd32(ph + 20u);
        {
            uint32_t align = rd32(ph + 28u);
            uint64_t end;
            if (!result.load_filesz || !result.load_memsz ||
                result.load_memsz < result.load_filesz ||
                (result.load_offset & (YUDI_ZAP_PAGE - 1u)) != 0u)
                return YUDI_ZAP_ERR_ELF;
            /* Qualcomm MDT stores headers only; segment data lives in the
             * companion bNN files, so p_offset is not bounded by MDT size.
             * The alignment must still be a sane power of two. */
            if (align && (align > 0x100000u || !power_of_two(align)))
                return YUDI_ZAP_ERR_ELF;
            end = (uint64_t)result.load_vaddr + result.load_memsz;
            if (end > 0xffffffffull) return YUDI_ZAP_ERR_ELF;
            result.required_span =
                (uint32_t)((end + YUDI_ZAP_PAGE - 1u) & ~(YUDI_ZAP_PAGE - 1u));
            if (!result.required_span) return YUDI_ZAP_ERR_ELF;
        }
    }
    if (loads != 1u) return YUDI_ZAP_ERR_ELF;
    *plan = result;
    return YUDI_ZAP_OK;
}

int yudi_zap_config_validate(const YudiZapConfig *config,
                             const YudiZapPlan *plan)
{
    if (!config || !plan) return YUDI_ZAP_ERR_INPUT;
    if (!config->pas_id || !plan->load_count ||
        !plan->required_span)
        return YUDI_ZAP_ERR_INPUT;
    if (!region_ok(config->metadata_phys, config->metadata_bytes) ||
        !region_ok(config->reserved_phys, config->reserved_bytes))
        return YUDI_ZAP_ERR_LAYOUT;
    if (overlap(config->metadata_phys, config->metadata_bytes,
                config->reserved_phys, config->reserved_bytes))
        return YUDI_ZAP_ERR_LAYOUT;
    if ((config->image_span & (YUDI_ZAP_PAGE - 1u)) != 0u ||
        config->image_span < plan->required_span ||
        config->image_span > config->reserved_bytes)
        return YUDI_ZAP_ERR_LAYOUT;
    return YUDI_ZAP_OK;
}

static int zap_fail(YudiZapState *state, int rc_reason, int raw_rc,
                    int32_t transport, int32_t secure_result)
{
    state->poisoned = 1u;
    state->retained = 1u;
    ++state->failures;
    state->last_rc = raw_rc;
    state->last_transport = transport;
    state->last_secure_result = secure_result;
    return rc_reason;
}

int yudi_zap_execute(YudiZapState *state, const YudiZapConfig *config,
                     const YudiZapPlan *plan, const YudiZapOps *ops,
                     const uint8_t *metadata, size_t metadata_len)
{
    int32_t transport = 0, secure = 0;
    int rc;

    if (!state || !config || !plan || !ops || !metadata ||
        metadata_len != config->metadata_bytes ||
        metadata_len > 0xffffffffu)
        return YUDI_ZAP_ERR_INPUT;
    if (state->magic != YUDI_ZAP_MAGIC || state->version != YUDI_ZAP_VERSION ||
        !state->in_use)
        return YUDI_ZAP_ERR_STATE;
    if (state->retained || state->poisoned) return YUDI_ZAP_ERR_RETAINED;
    if (state->attempted || state->ready) return YUDI_ZAP_ERR_STATE;
    if (!config->platform_ready) return YUDI_ZAP_ERR_PREREQ;
    rc = yudi_zap_config_validate(config, plan);
    if (rc != YUDI_ZAP_OK) return rc;
    if (!ops->pas_init_image || !ops->pas_set_reloc ||
        !ops->pas_auth_reset)
        return YUDI_ZAP_ERR_INPUT;

    state->attempted = 1u;
    rc = ops->pas_init_image(ops->ctx, config->metadata_phys, metadata,
                             (uint32_t)metadata_len, &transport, &secure);
    if (rc || transport || secure) {
        state->last_transport = transport;
        state->last_secure_result = secure;
        if (rc || transport)
            return zap_fail(state, YUDI_ZAP_ERR_TRANSPORT, rc, transport,
                            secure);
        return zap_fail(state, YUDI_ZAP_ERR_SECURE, rc, transport, secure);
    }
    transport = 0;
    secure = 0;
    rc = ops->pas_set_reloc(ops->ctx, config->metadata_phys,
                            (uint32_t)metadata_len, &transport, &secure);
    if (rc || transport || secure) {
        if (rc || transport)
            return zap_fail(state, YUDI_ZAP_ERR_TRANSPORT, rc, transport,
                            secure);
        return zap_fail(state, YUDI_ZAP_ERR_SECURE, rc, transport, secure);
    }
    transport = 0;
    secure = 0;
    rc = ops->pas_auth_reset(ops->ctx, config->pas_id, &transport, &secure);
    if (rc || transport || secure) {
        if (rc || transport)
            return zap_fail(state, YUDI_ZAP_ERR_TRANSPORT, rc, transport,
                            secure);
        return zap_fail(state, YUDI_ZAP_ERR_SECURE, rc, transport, secure);
    }
    state->ready = 1u;
    state->published = 1u;
    state->last_rc = 0;
    state->last_transport = 0;
    state->last_secure_result = 0;
    return YUDI_ZAP_OK;
}
