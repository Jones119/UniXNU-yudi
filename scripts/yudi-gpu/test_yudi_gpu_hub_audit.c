/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_gpu_hub_audit.h"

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
    unsigned reads;
    unsigned writes;
    uint32_t last_offset;
    uint32_t value;
} Fake;

static uint32_t fake_read(void *ctx, uint32_t offset)
{
    Fake *f = ctx;
    ++f->reads;
    f->last_offset = offset;
    return f->value + offset;
}

static void fake_write(void *ctx, uint32_t offset, uint32_t value)
{
    Fake *f = ctx;
    (void)offset;
    (void)value;
    ++f->writes;
}

static YudiMmio io_of(Fake *f)
{
    YudiMmio io = {0};
    io.read = fake_read;
    io.write = fake_write;
    io.ctx = f;
    return io;
}

static void test_table_shape(void)
{
    CHECK(yudi_gpu_hub_audit_count() == 28u);

    /* Reset/BCR addresses from the vendor qcom_reset_map. */
    int seen_cx_bcr = 0, seen_fast_hub_bcr = 0, seen_gx_bcr = 0;
    int seen_hub_ahb_div = 0, seen_ahb = 0, seen_gcc_vote = 0;
    for (unsigned i = 0; i < yudi_gpu_hub_audit_count(); ++i) {
        const char *name = yudi_gpu_hub_audit_name(i);
        const uint32_t off = yudi_gpu_hub_audit_offset(i);
        CHECK(name != NULL);
        if (!name)
            continue;
        if (strcmp(name, "cx_bcr") == 0)
            seen_cx_bcr = yudi_gpu_hub_audit_window(i) ==
                              YUDI_HUB_AUDIT_GPUCC &&
                          off == 0x9104u;
        if (strcmp(name, "fast_hub_bcr") == 0)
            seen_fast_hub_bcr = yudi_gpu_hub_audit_window(i) ==
                                    YUDI_HUB_AUDIT_GPUCC &&
                                off == 0x93e4u;
        if (strcmp(name, "gx_bcr") == 0)
            seen_gx_bcr = yudi_gpu_hub_audit_window(i) ==
                              YUDI_HUB_AUDIT_GPUCC &&
                          off == 0x9058u;
        if (strcmp(name, "hub_ahb_div") == 0)
            seen_hub_ahb_div = yudi_gpu_hub_audit_window(i) ==
                                   YUDI_HUB_AUDIT_GPUCC &&
                               off == 0x9430u;
        if (strcmp(name, "ahb_cbcr") == 0)
            seen_ahb = yudi_gpu_hub_audit_window(i) ==
                           YUDI_HUB_AUDIT_GPUCC &&
                       off == 0x911cu;
        if (strcmp(name, "gpll0_vote") == 0)
            seen_gcc_vote = yudi_gpu_hub_audit_window(i) ==
                                YUDI_HUB_AUDIT_GCC &&
                            off == 0x62018u;
    }
    CHECK(seen_cx_bcr == 1);
    CHECK(seen_fast_hub_bcr == 1);
    CHECK(seen_gx_bcr == 1);
    CHECK(seen_hub_ahb_div == 1);
    CHECK(seen_ahb == 1);
    CHECK(seen_gcc_vote == 1);

    CHECK(yudi_gpu_hub_audit_name(yudi_gpu_hub_audit_count()) == NULL);
}

static void test_reads_dispatch_and_never_write(void)
{
    Fake gpucc = {0}, gcc = {0};
    gpucc.value = 0x1000u;
    gcc.value = 0x2000u;
    YudiMmio gpu_io = io_of(&gpucc), gcc_io = io_of(&gcc);
    uint32_t value = 0;
    int gpucc_reads = 0, gcc_reads = 0;

    for (unsigned i = 0; i < yudi_gpu_hub_audit_count(); ++i) {
        const YudiHubAuditWindow window = yudi_gpu_hub_audit_window(i);
        const uint32_t off = yudi_gpu_hub_audit_offset(i);
        const unsigned before_gpu = gpucc.reads;
        const unsigned before_gcc = gcc.reads;
        CHECK(yudi_gpu_hub_audit_read(i, &gpu_io, &gcc_io, &value) ==
              YUDI_HUB_AUDIT_OK);
        if (window == YUDI_HUB_AUDIT_GPUCC) {
            CHECK(gpucc.reads == before_gpu + 1u);
            CHECK(gcc.reads == before_gcc);
            CHECK(gpucc.last_offset == off);
            CHECK(value == 0x1000u + off);
            ++gpucc_reads;
        } else {
            CHECK(gcc.reads == before_gcc + 1u);
            CHECK(gpucc.reads == before_gpu);
            CHECK(gcc.last_offset == off);
            CHECK(value == 0x2000u + off);
            ++gcc_reads;
        }
    }
    CHECK(gpucc_reads > 0);
    CHECK(gcc_reads == 2);
    /* Read-only promise: no write callback may ever run. */
    CHECK(gpucc.writes == 0u);
    CHECK(gcc.writes == 0u);
}

static void test_invalid_inputs(void)
{
    Fake gpucc = {0}, gcc = {0};
    YudiMmio gpu_io = io_of(&gpucc), gcc_io = io_of(&gcc);
    uint32_t value = 0;

    CHECK(yudi_gpu_hub_audit_read(yudi_gpu_hub_audit_count(), &gpu_io,
                                  &gcc_io, &value) ==
          YUDI_HUB_AUDIT_INVALID);
    CHECK(yudi_gpu_hub_audit_read(0, NULL, &gcc_io, &value) ==
          YUDI_HUB_AUDIT_INVALID);
    CHECK(yudi_gpu_hub_audit_read(0, &gpu_io, NULL, &value) ==
          YUDI_HUB_AUDIT_INVALID);
    CHECK(yudi_gpu_hub_audit_read(0, &gpu_io, &gcc_io, NULL) ==
          YUDI_HUB_AUDIT_INVALID);

    YudiMmio no_read = io_of(&gcc);
    no_read.read = NULL;
    CHECK(yudi_gpu_hub_audit_read(0, &no_read, &gcc_io, &value) ==
          YUDI_HUB_AUDIT_INVALID);
    CHECK(yudi_gpu_hub_audit_read(0, &gpu_io, &no_read, &value) ==
          YUDI_HUB_AUDIT_INVALID);
}

int main(void)
{
    test_table_shape();
    test_reads_dispatch_and_never_write();
    test_invalid_inputs();
    if (failures) {
        printf("FAIL: yudi gpu hub audit (%d checks)\n", failures);
        return 1;
    }
    printf("PASS: yudi gpu hub audit\n");
    return 0;
}
