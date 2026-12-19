/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host tests for the ZAP ELF32/layout/SCM contract. Synthetic ELF only; an
 * optional argv[1] path validates a local firmware copy read-only. */
#include "yudi_zap.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static void make_elf(uint8_t *elf, size_t cap, uint32_t phnum,
                     uint32_t filesz, uint32_t memsz, uint32_t align)
{
    memset(elf, 0, cap);
    elf[0] = 0x7f; elf[1] = 'E'; elf[2] = 'L'; elf[3] = 'F';
    elf[4] = 1; elf[5] = 1;
    put16(elf + 16, 2); /* ET_EXEC */
    put16(elf + 18, 40); /* EM_ARM */
    put32(elf + 20, 1);
    put32(elf + 28, 52); /* e_phoff */
    put16(elf + 42, 32); /* e_phentsize */
    put16(elf + 44, (uint16_t)phnum);
    for (uint32_t i = 0; i < phnum; ++i) {
        uint8_t *ph = elf + 52 + i * 32;
        put32(ph + 0, 1); /* PT_LOAD */
        put32(ph + 4, 0x1000u);
        put32(ph + 8, 0);
        put32(ph + 16, filesz);
        put32(ph + 20, memsz);
        put32(ph + 24, 5);
        put32(ph + 28, align);
    }
}

typedef struct {
    unsigned init_calls, reloc_calls, auth_calls;
    int fail_call; /* 0 none, 1 init, 2 reloc, 3 auth */
    int32_t transport;
    int32_t secure;
    const uint8_t *expected_metadata;
} FakeOps;

static int fake_init(void *ctx, uint64_t phys, const uint8_t *bytes,
                     uint32_t len, int32_t *transport, int32_t *secure)
{
    FakeOps *f = (FakeOps *)ctx;
    (void)phys; (void)len; (void)bytes;
    ++f->init_calls;
    *transport = f->fail_call == 1 ? f->transport : 0;
    *secure = f->fail_call == 1 ? f->secure : 0;
    return (f->fail_call == 1 && f->transport) ? -22 : 0;
}

static int fake_reloc(void *ctx, uint64_t phys, uint32_t len,
                      int32_t *transport, int32_t *secure)
{
    FakeOps *f = (FakeOps *)ctx;
    (void)phys; (void)len;
    ++f->reloc_calls;
    *transport = f->fail_call == 2 ? f->transport : 0;
    *secure = f->fail_call == 2 ? f->secure : 0;
    return (f->fail_call == 2 && f->transport) ? -22 : 0;
}

static int fake_auth(void *ctx, uint32_t pas, int32_t *transport,
                     int32_t *secure)
{
    FakeOps *f = (FakeOps *)ctx;
    (void)pas;
    ++f->auth_calls;
    *transport = f->fail_call == 3 ? f->transport : 0;
    *secure = f->fail_call == 3 ? f->secure : 0;
    return (f->fail_call == 3 && f->transport) ? -22 : 0;
}

static void make_ops(YudiZapOps *ops, FakeOps *fake)
{
    memset(ops, 0, sizeof(*ops));
    ops->ctx = fake;
    ops->pas_init_image = fake_init;
    ops->pas_set_reloc = fake_reloc;
    ops->pas_auth_reset = fake_auth;
}

int main(int argc, char **argv)
{
    uint8_t elf[256];
    uint8_t metadata[0x1000];
    YudiZapPlan plan;
    YudiZapConfig config;
    YudiZapState state;
    YudiZapOps ops;
    FakeOps fake;

    make_elf(elf, sizeof(elf), 1u, 16u, 0x100u, 0x1000u);
    CHECK(yudi_zap_parse_elf(elf, sizeof(elf), &plan) == YUDI_ZAP_OK);
    CHECK(plan.load_count == 1u && plan.load_offset == 0x1000u);
    CHECK(plan.load_filesz == 16u && plan.load_memsz == 0x100u);
    CHECK(plan.required_span == 0x1000u);

    /* ELF negatives. */
    {
        uint8_t bad[256];
        memcpy(bad, elf, sizeof(bad));
        bad[4] = 2;
        CHECK(yudi_zap_parse_elf(bad, sizeof(bad), &plan) == YUDI_ZAP_ERR_ELF);
        memcpy(bad, elf, sizeof(bad));
        put16(bad + 44, 0);
        CHECK(yudi_zap_parse_elf(bad, sizeof(bad), &plan) == YUDI_ZAP_ERR_ELF);
        memcpy(bad, elf, sizeof(bad));
        put16(bad + 44, 2);
        put32(bad + 52 + 32, 1);
        CHECK(yudi_zap_parse_elf(bad, sizeof(bad), &plan) == YUDI_ZAP_ERR_ELF);
        make_elf(bad, sizeof(bad), 1u, 16u, 16u, 0x3000u);
        CHECK(yudi_zap_parse_elf(bad, sizeof(bad), &plan) == YUDI_ZAP_ERR_ELF);
        make_elf(bad, sizeof(bad), 1u, 16u, 8u, 0x1000u);
        CHECK(yudi_zap_parse_elf(bad, sizeof(bad), &plan) == YUDI_ZAP_ERR_ELF);
        make_elf(bad, sizeof(bad), 1u, 0x200u, 0x100u, 0x1000u);
        CHECK(yudi_zap_parse_elf(bad, sizeof(bad), &plan) == YUDI_ZAP_ERR_ELF);
    }
    make_elf(elf, sizeof(elf), 1u, 16u, 0x100u, 0x1000u);
    CHECK(yudi_zap_parse_elf(elf, sizeof(elf), &plan) == YUDI_ZAP_OK);

    memset(metadata, 0, sizeof(metadata));
    memcpy(metadata, elf, sizeof(elf));
    memset(&config, 0, sizeof(config));
    config.pas_id = 13u;
    config.platform_ready = 1u;
    config.metadata_phys = 0x100000u;
    config.metadata_bytes = sizeof(metadata);
    config.reserved_phys = 0x8b91a000u;
    config.reserved_bytes = 0x2000u;
    config.image_span = 0x1000u;
    CHECK(yudi_zap_config_validate(&config, &plan) == YUDI_ZAP_OK);
    {
        YudiZapConfig bad = config;
        bad.metadata_phys = 0x8b91a000u;
        CHECK(yudi_zap_config_validate(&bad, &plan) == YUDI_ZAP_ERR_LAYOUT);
        bad = config;
        bad.image_span = 0x3000u;
        CHECK(yudi_zap_config_validate(&bad, &plan) == YUDI_ZAP_ERR_LAYOUT);
        bad = config;
        bad.reserved_phys = 0x8b91a001u;
        CHECK(yudi_zap_config_validate(&bad, &plan) == YUDI_ZAP_ERR_LAYOUT);
        bad = config;
        bad.pas_id = 0;
        CHECK(yudi_zap_config_validate(&bad, &plan) == YUDI_ZAP_ERR_INPUT);
    }

    /* platform_ready==0 is a precondition: no attempt, no poison, resumable. */
    memset(&fake, 0, sizeof(fake));
    make_ops(&ops, &fake);
    memset(&state, 0, sizeof(state));
    CHECK(yudi_zap_init(&state) == YUDI_ZAP_OK);
    {
        YudiZapConfig not_ready = config;
        not_ready.platform_ready = 0;
        CHECK(yudi_zap_execute(&state, &not_ready, &plan, &ops, metadata,
                               sizeof(metadata)) == YUDI_ZAP_ERR_PREREQ);
        CHECK(fake.init_calls == 0u && state.attempted == 0u &&
              state.poisoned == 0u);

        /* Success path consumes the one-shot attempt. */
        CHECK(yudi_zap_execute(&state, &config, &plan, &ops, metadata,
                               sizeof(metadata)) == YUDI_ZAP_OK);
        CHECK(fake.init_calls == 1u && fake.reloc_calls == 1u &&
              fake.auth_calls == 1u);
        CHECK(state.ready == 1u && state.published == 1u &&
              state.attempted == 1u && state.poisoned == 0u);
        CHECK(yudi_zap_execute(&state, &config, &plan, &ops, metadata,
                               sizeof(metadata)) == YUDI_ZAP_ERR_STATE);
        CHECK(yudi_zap_init(&state) == YUDI_ZAP_ERR_RETAINED);
    }

    /* Any SCM failure poisons/retains and rejects retry/re-init. */
    for (int fail = 1; fail <= 3; ++fail) {
        memset(&fake, 0, sizeof(fake));
        fake.fail_call = fail;
        fake.transport = -5;
        fake.secure = 0;
        make_ops(&ops, &fake);
        memset(&state, 0, sizeof(state));
        CHECK(yudi_zap_init(&state) == YUDI_ZAP_OK);
        CHECK(yudi_zap_execute(&state, &config, &plan, &ops, metadata,
                               sizeof(metadata)) == YUDI_ZAP_ERR_TRANSPORT);
        CHECK(state.poisoned == 1u && state.retained == 1u &&
              state.ready == 0u && state.failures == 1u);
        CHECK(yudi_zap_execute(&state, &config, &plan, &ops, metadata,
                               sizeof(metadata)) == YUDI_ZAP_ERR_RETAINED);
        CHECK(yudi_zap_init(&state) == YUDI_ZAP_ERR_RETAINED);
        if (fail == 3) CHECK(fake.auth_calls == 1u);
    }
    {
        memset(&fake, 0, sizeof(fake));
        fake.fail_call = 3;
        fake.transport = 0;
        fake.secure = -9;
        make_ops(&ops, &fake);
        memset(&state, 0, sizeof(state));
        CHECK(yudi_zap_init(&state) == YUDI_ZAP_OK);
        CHECK(yudi_zap_execute(&state, &config, &plan, &ops, metadata,
                               sizeof(metadata)) == YUDI_ZAP_ERR_SECURE);
        CHECK(state.poisoned == 1u && state.retained == 1u);
    }

    /* Optional local firmware parse (read-only, no device). */
    if (argc > 1) {
        FILE *fp = fopen(argv[1], "rb");
        uint8_t *buf;
        long size;
        if (!fp) return 2;
        CHECK(fseek(fp, 0, SEEK_END) == 0);
        size = ftell(fp);
        CHECK(size > 0);
        rewind(fp);
        buf = (uint8_t *)malloc((size_t)size);
        CHECK(buf != NULL);
        CHECK(fread(buf, 1, (size_t)size, fp) == (size_t)size);
        fclose(fp);
        CHECK(yudi_zap_parse_elf(buf, (size_t)size, &plan) == YUDI_ZAP_OK);
        CHECK(plan.required_span > 0u &&
              (plan.required_span & 0xfffu) == 0u &&
              plan.required_span <= 0x2000u);
        printf("real ELF: filesz=%u memsz=%u span=0x%x\n",
               plan.load_filesz, plan.load_memsz, plan.required_span);
        free(buf);
    }
    printf("PASS: yudi ZAP ELF/layout/SCM contract\n");
    return 0;
}
