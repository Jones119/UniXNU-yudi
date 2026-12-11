/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_gmu_prereq.h"

#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(x)                                                              \
    do {                                                                      \
        if (!(x)) {                                                           \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x);               \
            ++failures;                                                       \
        }                                                                     \
    } while (0)

typedef struct {
    uint32_t pdc[0x10000 / 4];
    uint32_t rscc[0x10000 / 4];
    uint32_t gmu[0x37000 / 4];
    int fail_index;
} Fake;

static uint32_t *words_for(Fake *fake, unsigned window)
{
    if (window == YUDI_GMU_PREREQ_WINDOW_PDC) return fake->pdc;
    if (window == YUDI_GMU_PREREQ_WINDOW_RSCC) return fake->rscc;
    if (window == YUDI_GMU_PREREQ_WINDOW_GMU_AO) return fake->gmu;
    return NULL;
}

static int fake_read(void *cookie, unsigned index, unsigned window,
                     uint32_t offset, uint32_t *value)
{
    Fake *fake = cookie;
    uint32_t *words;

    if (!value || index >= yudi_gmu_prereq_count()) return -1;
    if ((int)index == fake->fail_index) return -5;
    words = words_for(fake, window);
    if (!words || (offset & 3u) || offset >= yudi_gmu_prereq_window_size(window))
        return -1;
    *value = words[offset / 4];
    return 0;
}

static int entry_index(const char *name)
{
    for (unsigned i = 0; i < yudi_gmu_prereq_count(); ++i) {
        if (!strcmp(yudi_gmu_prereq_name(i), name)) return (int)i;
    }
    return -1;
}

static uint32_t *reg(Fake *fake, const char *name)
{
    int index = entry_index(name);
    if (index < 0) return NULL;
    return &words_for(fake, yudi_gmu_prereq_window((unsigned)index))[
        yudi_gmu_prereq_offset((unsigned)index) / 4];
}

static void set_reg(Fake *fake, const char *name, uint32_t value)
{
    uint32_t *word = reg(fake, name);
    if (word) *word = value;
}

static void test_table_offsets(void)
{
    struct Expected { const char *name; unsigned window; uint32_t offset; };
    static const struct Expected expected[] = {
        {"pdc_seq_start", YUDI_GMU_PREREQ_WINDOW_PDC, 0x4520u},
        {"pdc_enable", YUDI_GMU_PREREQ_WINDOW_PDC, 0x4500u},
        {"rsc_status0", YUDI_GMU_PREREQ_WINDOW_RSCC, 0x0010u},
        {"rsc_pdc_seq_start", YUDI_GMU_PREREQ_WINDOW_RSCC, 0x0020u},
        {"rsc_pdc_match_lo", YUDI_GMU_PREREQ_WINDOW_RSCC, 0x0024u},
        {"rsc_pdc_match_hi", YUDI_GMU_PREREQ_WINDOW_RSCC, 0x0028u},
        {"rsc_pdc_slave_id", YUDI_GMU_PREREQ_WINDOW_RSCC, 0x002cu},
        {"rsc_hidden_cmd0_addr", YUDI_GMU_PREREQ_WINDOW_RSCC, 0x0034u},
        {"rsc_hidden_cmd0_data", YUDI_GMU_PREREQ_WINDOW_RSCC, 0x0038u},
        {"rsc_hidden_cmd1_addr", YUDI_GMU_PREREQ_WINDOW_RSCC, 0x003cu},
        {"rsc_hidden_cmd1_data", YUDI_GMU_PREREQ_WINDOW_RSCC, 0x0040u},
        {"rsc_hidden_cmd2_addr", YUDI_GMU_PREREQ_WINDOW_RSCC, 0x0044u},
        {"rsc_hidden_cmd2_data", YUDI_GMU_PREREQ_WINDOW_RSCC, 0x0048u},
        {"rsc_override_start", YUDI_GMU_PREREQ_WINDOW_RSCC, 0x0400u},
        {"rsc_seq_busy", YUDI_GMU_PREREQ_WINDOW_RSCC, 0x0404u},
        {"rsc_seq_mem0", YUDI_GMU_PREREQ_WINDOW_RSCC, 0x0600u},
        {"rsc_seq_mem4", YUDI_GMU_PREREQ_WINDOW_RSCC, 0x0604u},
        {"rsc_seq_mem8", YUDI_GMU_PREREQ_WINDOW_RSCC, 0x0608u},
        {"rsc_seq_mem12", YUDI_GMU_PREREQ_WINDOW_RSCC, 0x060cu},
        {"rsc_seq_mem16", YUDI_GMU_PREREQ_WINDOW_RSCC, 0x0610u},
        {"rsc_tcs0_status", YUDI_GMU_PREREQ_WINDOW_RSCC, 0x0d18u},
        {"rsc_tcs1_status", YUDI_GMU_PREREQ_WINDOW_RSCC, 0x0fb8u},
        {"rsc_tcs2_status", YUDI_GMU_PREREQ_WINDOW_RSCC, 0x1258u},
        {"rsc_tcs3_status", YUDI_GMU_PREREQ_WINDOW_RSCC, 0x14f8u},
        {"rsc_tcs4_status", YUDI_GMU_PREREQ_WINDOW_RSCC, 0x1798u},
        {"rsc_tcs5_status", YUDI_GMU_PREREQ_WINDOW_RSCC, 0x1a38u},
        {"rsc_tcs6_status", YUDI_GMU_PREREQ_WINDOW_RSCC, 0x1cd8u},
        {"rsc_tcs7_status", YUDI_GMU_PREREQ_WINDOW_RSCC, 0x1f78u},
        {"rsc_tcs8_status", YUDI_GMU_PREREQ_WINDOW_RSCC, 0x2218u},
        {"rsc_tcs9_status", YUDI_GMU_PREREQ_WINDOW_RSCC, 0x24b8u},
        {"gmu_rscc_control_req", YUDI_GMU_PREREQ_WINDOW_GMU_AO, 0x26c1cu},
        {"gmu_rscc_control_ack", YUDI_GMU_PREREQ_WINDOW_GMU_AO, 0x26c20u},
        {"gmu_ao_spare_cntl", YUDI_GMU_PREREQ_WINDOW_GMU_AO, 0x26c58u},
    };

    CHECK(yudi_gmu_prereq_count() == 33u);
    CHECK(sizeof(expected) / sizeof(expected[0]) == 33u);
    CHECK(yudi_gmu_prereq_name(33) == NULL);
    CHECK(yudi_gmu_prereq_window(33) == YUDI_GMU_PREREQ_WINDOW_COUNT);
    CHECK(yudi_gmu_prereq_offset(33) == 0u);
    CHECK(yudi_gmu_prereq_window_base(YUDI_GMU_PREREQ_WINDOW_PDC) == 0x0b290000ull);
    CHECK(yudi_gmu_prereq_window_base(YUDI_GMU_PREREQ_WINDOW_RSCC) == 0x03d50000ull);
    CHECK(yudi_gmu_prereq_window_base(YUDI_GMU_PREREQ_WINDOW_GMU_AO) == 0x03d68000ull);
    CHECK(yudi_gmu_prereq_window_base(YUDI_GMU_PREREQ_WINDOW_COUNT) == 0ull);
    CHECK(yudi_gmu_prereq_window_size(YUDI_GMU_PREREQ_WINDOW_PDC) == 0x10000u);
    CHECK(yudi_gmu_prereq_window_size(YUDI_GMU_PREREQ_WINDOW_RSCC) == 0x10000u);
    CHECK(yudi_gmu_prereq_window_size(YUDI_GMU_PREREQ_WINDOW_GMU_AO) == 0x37000u);
    CHECK(yudi_gmu_prereq_window_size(YUDI_GMU_PREREQ_WINDOW_COUNT) == 0u);

    for (unsigned i = 0; i < sizeof(expected) / sizeof(expected[0]); ++i) {
        CHECK(!strcmp(yudi_gmu_prereq_name(i), expected[i].name));
        CHECK(yudi_gmu_prereq_window(i) == expected[i].window);
        CHECK(yudi_gmu_prereq_offset(i) == expected[i].offset);
        CHECK(!(yudi_gmu_prereq_offset(i) & 3u));
        CHECK(yudi_gmu_prereq_offset(i) <
              yudi_gmu_prereq_window_size(expected[i].window));
    }
}

static void program_stock_values(Fake *fake)
{
    set_reg(fake, "rsc_status0", 0x01000000u);
    set_reg(fake, "pdc_seq_start", 0);
    set_reg(fake, "pdc_enable", 0x80000001u);
    set_reg(fake, "rsc_pdc_slave_id", 1);
    set_reg(fake, "rsc_hidden_cmd0_data", 0);
    set_reg(fake, "rsc_hidden_cmd0_addr", 0);
    set_reg(fake, "rsc_hidden_cmd1_data", 0);
    set_reg(fake, "rsc_hidden_cmd1_addr", 0);
    set_reg(fake, "rsc_hidden_cmd2_data", 0x80000000u);
    set_reg(fake, "rsc_hidden_cmd2_addr", 0);
    set_reg(fake, "rsc_override_start", 0);
    set_reg(fake, "rsc_pdc_seq_start", 0x4520u);
    set_reg(fake, "rsc_pdc_match_lo", 0x4510u);
    set_reg(fake, "rsc_pdc_match_hi", 0x4514u);
    static const uint32_t ucode[5] = {
        0xeaaae5a0u, 0xe1a1ebabu, 0xa2e0a581u, 0xecac82e2u, 0x0020edadu,
    };
    for (unsigned i = 0; i < 5; ++i) {
        char name[32];
        snprintf(name, sizeof(name), "rsc_seq_mem%u", i * 4);
        set_reg(fake, name, ucode[i]);
    }
}

static void check_stock_match(const YudiGmuPrereqResult *result,
                             unsigned pdc, unsigned config, unsigned ucode)
{
    CHECK(result->pdc_stock_match == pdc);
    CHECK(result->rsc_config_match == config);
    CHECK(result->rsc_ucode_match == ucode);
    CHECK(result->ready_for_cm3 == 0u);
    CHECK(result->ready_for_hfi == 0u);
    CHECK(result->direct_aop_mailbox_accessed == 0u);
    CHECK(result->icc_voted == 0u);
}

static void test_run_and_match_are_observations_only(void)
{
    Fake fake = {.fail_index = -1};
    YudiGmuPrereqIo io = {&fake, fake_read};
    YudiGmuPrereqResult result;

    program_stock_values(&fake);
    set_reg(&fake, "rsc_status0", 0x01000000u | 0x123u);
    memset(&result, 0xa5, sizeof(result));
    CHECK(yudi_gmu_prereq_run(&io, &result) == 0);
    CHECK(result.complete == 1u);
    CHECK(result.reads == 33u);
    CHECK(result.failures == 0u);
    CHECK(result.failed_mask == 0u);
    check_stock_match(&result, 1, 1, 1);

    set_reg(&fake, "rsc_seq_mem8", 0);
    CHECK(yudi_gmu_prereq_run(&io, &result) == 0);
    check_stock_match(&result, 1, 1, 0);
}

static const unsigned kPdcIndices[] = {0, 1};
static const unsigned kConfigIndices[] = {
    2, 6, 7, 8, 9, 10, 11, 12, 13, 3, 4, 5,
};
static const unsigned kUcodeIndices[] = {15, 16, 17, 18, 19};

static void test_every_match_component_fails_closed(void)
{
    const struct Group { const unsigned *indices; unsigned count; unsigned kind; } groups[] = {
        {kPdcIndices, 2, 0},
        {kConfigIndices, 12, 1},
        {kUcodeIndices, 5, 2},
    };

    for (unsigned g = 0; g < 3; ++g) {
        for (unsigned n = 0; n < groups[g].count; ++n) {
            unsigned index = groups[g].indices[n];
            for (unsigned mode = 0; mode < 2; ++mode) {
                Fake fake = {.fail_index = -1};
                YudiGmuPrereqIo io = {&fake, fake_read};
                YudiGmuPrereqResult result;
                uint32_t *word;
                int rc;

                program_stock_values(&fake);
                if (mode == 0) {
                    fake.fail_index = (int)index;
                } else {
                    word = reg(&fake, yudi_gmu_prereq_name(index));
                    CHECK(word != NULL);
                    if (word) {
                        *word ^= index == 2 ? UINT32_C(0x01000000) : 1u;
                    }
                }
                rc = yudi_gmu_prereq_run(&io, &result);
                CHECK(rc == (mode == 0 ? -1 : 0));
                CHECK(result.reads == 33u);
                CHECK(result.complete == (mode == 0 ? 0u : 1u));
                CHECK(result.failures == (mode == 0 ? 1u : 0u));
                if (mode == 0)
                    CHECK(result.failed_mask == (UINT64_C(1) << index));
                check_stock_match(&result, g != 0, g != 1, g != 2);
            }
        }
    }
}

static void test_invalid_io(void)
{
    Fake fake = {.fail_index = -1};
    YudiGmuPrereqIo io = {&fake, fake_read};
    YudiGmuPrereqResult result;

    CHECK(yudi_gmu_prereq_run(NULL, &result) == -1);
    CHECK(yudi_gmu_prereq_run(&io, NULL) == -1);
    io.read32 = NULL;
    CHECK(yudi_gmu_prereq_run(&io, &result) == -1);
}

int main(void)
{
    test_table_offsets();
    test_run_and_match_are_observations_only();
    test_every_match_component_fails_closed();
    test_invalid_io();
    if (failures) {
        printf("FAIL: yudi gmu prereq (%d checks)\n", failures);
        return 1;
    }
    printf("PASS: yudi gmu prereq\n");
    return 0;
}
