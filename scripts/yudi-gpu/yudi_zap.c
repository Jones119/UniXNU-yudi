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

/* ---------------------------------------------------------------- firmware */

#define YUDI_ZAP_FW_LIVE_MAX 8u

typedef struct {
    YudiZapFirmware *fw;
    uint32_t generation;
} YudiZapFwLive;

static YudiZapFwLive zap_fw_live[YUDI_ZAP_FW_LIVE_MAX];
static uint32_t zap_fw_counter;

static int zap_fw_slot_find(const YudiZapFirmware *fw)
{
    for (unsigned i = 0; i < YUDI_ZAP_FW_LIVE_MAX; ++i)
        if (zap_fw_live[i].fw == fw) return (int)i;
    return -1;
}

static int zap_fw_slot_free(void)
{
    for (unsigned i = 0; i < YUDI_ZAP_FW_LIVE_MAX; ++i)
        if (!zap_fw_live[i].fw) return (int)i;
    return -1;
}

static uint32_t zap_fw_next_generation(void)
{
    ++zap_fw_counter;
    if (zap_fw_counter == 0) ++zap_fw_counter;
    return zap_fw_counter;
}

static int zap_fw_is_fresh(const YudiZapFirmware *fw)
{
    return !fw->magic && !fw->generation && !fw->state && !fw->poisoned &&
           !fw->retained && !fw->verified && !fw->loaded && !fw->failures &&
           !fw->gate && !fw->plan.phys;
}

unsigned yudi_zap_scm_state(const YudiZapOps *ops)
{
    if (!ops || !ops->pas_init_image || !ops->pas_set_reloc ||
        !ops->pas_auth_reset)
        return YUDI_ZAP_SCM_NOT_RUN;
    return YUDI_ZAP_SCM_INSTALLED;
}

unsigned yudi_zap_fw_run_state(const YudiZapFwOps *ops)
{
    if (!ops || !ops->copy_segment || !ops->zero_tail || !ops->verify_digest)
        return YUDI_ZAP_FW_NOT_RUN;
    return YUDI_ZAP_FW_INSTALLED;
}

int yudi_zap_fw_init(YudiZapFirmware *fw, YudiGpuStage8Gate *gate)
{
    int slot;

    if (!fw || !gate) return YUDI_ZAP_FW_ERR_INPUT;
    if (fw->magic == YUDI_ZAP_FW_MAGIC) return YUDI_ZAP_FW_ERR_STATE;
    if (!zap_fw_is_fresh(fw)) return YUDI_ZAP_FW_ERR_STATE;
    slot = zap_fw_slot_free();
    if (slot < 0) return YUDI_ZAP_FW_ERR_STATE;
    zap_zero(fw, sizeof(*fw));
    fw->magic = YUDI_ZAP_FW_MAGIC;
    fw->generation = zap_fw_next_generation();
    fw->gate = gate;
    fw->state = YUDI_ZAP_FW_STATE_FRESH;
    zap_fw_live[slot].fw = fw;
    zap_fw_live[slot].generation = fw->generation;
    return YUDI_ZAP_FW_OK;
}

int yudi_zap_fw_plan(const YudiZapConfig *config, const YudiZapPlan *plan,
                     uint32_t segment_len, YudiZapFwPlan *out)
{
    uint64_t phys, end, reserved_end;
    uint64_t span;

    if (!config || !plan || !out) return YUDI_ZAP_FW_ERR_INPUT;
    if (!segment_len || segment_len != plan->load_filesz)
        return YUDI_ZAP_FW_ERR_INPUT;
    if (!plan->load_memsz || plan->load_memsz < plan->load_filesz)
        return YUDI_ZAP_FW_ERR_INPUT;
    if (!region_ok(config->reserved_phys, config->reserved_bytes))
        return YUDI_ZAP_FW_ERR_LAYOUT;
    /* The segment plus its bss tail must fit the declared page span. */
    span = (uint64_t)plan->load_vaddr + plan->load_memsz;
    if (span > config->image_span || span > config->reserved_bytes)
        return YUDI_ZAP_FW_ERR_LAYOUT;
    phys = config->reserved_phys + plan->load_vaddr;
    if ((phys & (YUDI_ZAP_PAGE - 1u)) != 0u) return YUDI_ZAP_FW_ERR_LAYOUT;
    end = phys + plan->load_memsz;
    reserved_end = config->reserved_phys + config->reserved_bytes;
    if (end > reserved_end) return YUDI_ZAP_FW_ERR_LAYOUT;

    zap_zero(out, sizeof(*out));
    out->phys = phys;
    out->filesz = segment_len;
    out->memsz = plan->load_memsz;
    out->tail = plan->load_memsz - plan->load_filesz;
    return YUDI_ZAP_FW_OK;
}

static int zap_fw_live_ok(const YudiZapFirmware *fw, int *slot)
{
    int found;

    if (!fw || fw->magic != YUDI_ZAP_FW_MAGIC) return 0;
    found = zap_fw_slot_find(fw);
    if (found < 0) return 0;
    if (fw->generation != zap_fw_live[found].generation) return 0;
    if (slot) *slot = found;
    return 1;
}

int yudi_zap_fw_verify(YudiZapFirmware *fw, const YudiZapFwPlan *plan,
                       const uint8_t *segment, uint32_t segment_len,
                       const uint8_t digest[32], const YudiZapFwOps *ops)
{
    if (!fw || !plan || !segment || !digest || !ops)
        return YUDI_ZAP_FW_ERR_INPUT;
    if (!segment_len || segment_len != plan->filesz || !plan->memsz)
        return YUDI_ZAP_FW_ERR_INPUT;
    if (!zap_fw_live_ok(fw, NULL)) return YUDI_ZAP_FW_ERR_STATE;
    if (fw->poisoned || fw->retained) return YUDI_ZAP_FW_ERR_RETAINED;
    if (fw->loaded) return YUDI_ZAP_FW_ERR_STATE;
    if (fw->state != YUDI_ZAP_FW_STATE_FRESH &&
        fw->state != YUDI_ZAP_FW_STATE_PLANNED)
        return YUDI_ZAP_FW_ERR_STATE;
    if (!ops->verify_digest) return YUDI_ZAP_FW_ERR_NOT_RUN;
    if (ops->verify_digest(ops->cookie, segment, segment_len, digest)) {
        /* No device write happened: a mismatch is a clean rejection. */
        return YUDI_ZAP_FW_ERR_VERIFY;
    }
    fw->plan = *plan;
    for (uint32_t i = 0; i < 32u; ++i) fw->digest[i] = digest[i];
    fw->verified = 1u;
    fw->state = YUDI_ZAP_FW_STATE_VERIFIED;
    return YUDI_ZAP_FW_OK;
}

int yudi_zap_fw_load(YudiZapFirmware *fw, const YudiZapFwPlan *plan,
                     const uint8_t *segment, uint32_t segment_len,
                     const YudiZapFwOps *ops)
{
    if (!fw || !plan || !segment || !ops) return YUDI_ZAP_FW_ERR_INPUT;
    if (!zap_fw_live_ok(fw, NULL)) return YUDI_ZAP_FW_ERR_STATE;
    if (fw->poisoned || fw->retained) return YUDI_ZAP_FW_ERR_RETAINED;
    if (!fw->verified || fw->state != YUDI_ZAP_FW_STATE_VERIFIED)
        return YUDI_ZAP_FW_ERR_STATE;
    if (segment_len != fw->plan.filesz || plan->phys != fw->plan.phys ||
        plan->filesz != fw->plan.filesz || plan->memsz != fw->plan.memsz)
        return YUDI_ZAP_FW_ERR_STATE;
    if (!yudi_stage8_gate_domain(fw->gate, YUDI_STAGE8_DOMAIN_ZAP))
        return YUDI_ZAP_FW_ERR_AUTH;
    if (!ops->copy_segment) return YUDI_ZAP_FW_ERR_NOT_RUN;
    /* A tail that cannot be zeroed is missing information, not a write. */
    if (plan->tail && !ops->zero_tail) return YUDI_ZAP_FW_ERR_NOT_RUN;
    if (!ops->verify_digest) return YUDI_ZAP_FW_ERR_NOT_RUN;

    /* Only the verified bytes may be copied: re-derive the digest of this
     * buffer against the one verify() stored. A swap is a clean VERIFY with no
     * write and no state change. */
    if (ops->verify_digest(ops->cookie, segment, segment_len, fw->digest))
        return YUDI_ZAP_FW_ERR_VERIFY;

    if (ops->copy_segment(ops->cookie, plan->phys, segment, segment_len)) {
        fw->poisoned = 1u;
        fw->retained = 1u;
        ++fw->failures;
        return YUDI_ZAP_FW_ERR_IO;
    }
    if (plan->tail &&
        ops->zero_tail(ops->cookie, plan->phys + plan->filesz, plan->tail)) {
        fw->poisoned = 1u;
        fw->retained = 1u;
        ++fw->failures;
        return YUDI_ZAP_FW_ERR_IO;
    }
    fw->loaded = 1u;
    fw->state = YUDI_ZAP_FW_STATE_LOADED;
    return YUDI_ZAP_FW_OK;
}

int yudi_zap_fw_release(YudiZapFirmware *fw, uint32_t generation)
{
    int slot = -1;

    if (!fw) return YUDI_ZAP_FW_ERR_INPUT;
    if (!zap_fw_live_ok(fw, &slot) || generation == 0u ||
        generation != zap_fw_live[slot].generation)
        return YUDI_ZAP_FW_ERR_STATE;
    if (fw->poisoned || fw->retained) {
        /* The reserved region stays with the platform until a full reset. */
        return YUDI_ZAP_FW_ERR_RETAINED;
    }
    zap_zero(fw, sizeof(*fw));
    zap_fw_live[slot].fw = 0;
    zap_fw_live[slot].generation = 0;
    return YUDI_ZAP_FW_OK;
}

uint32_t yudi_zap_fw_generation(const YudiZapFirmware *fw)
{
    if (!fw || fw->magic != YUDI_ZAP_FW_MAGIC) return 0u;
    return fw->generation;
}
