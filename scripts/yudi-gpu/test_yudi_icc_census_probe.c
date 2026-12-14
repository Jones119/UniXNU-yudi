/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "yudi_icc_census_probe.h"

typedef struct {
    uint32_t reads, failures;
    uint32_t tcs_count, cmd_count, summaries;
    uint32_t last_seq;
    int saw_failed_read;
} Fake;

static int fake_read(void *ctx, uint32_t offset, uint32_t *value)
{
    Fake *f = ctx;
    ++f->reads;
    if ((offset & 0xffu) == 0xfcu && f->failures) {
        --f->failures;
        return -1;
    }
    *value = 0x1000u + (offset >> 2);
    if ((offset & 0x1cu) == YUDI_RSC_CMD_STATUS)
        *value = 0x00010001u;
    return 0;
}

static int on_tcs(void *ctx, const YudiIccCensusProbeTcs *r)
{
    Fake *f = ctx;
    assert(r->seq > f->last_seq);
    f->last_seq = r->seq;
    ++f->tcs_count;
    return 0;
}

static int on_cmd(void *ctx, const YudiIccCensusProbeCmd *r)
{
    Fake *f = ctx;
    assert(r->seq > f->last_seq);
    f->last_seq = r->seq;
    ++f->cmd_count;
    return 0;
}

static int on_summary(void *ctx, const YudiIccCensusProbeSummary *r)
{
    Fake *f = ctx;
    assert(r->seq > f->last_seq);
    f->last_seq = r->seq;
    ++f->summaries;
    assert(r->tcs_records == 8 && r->cmd_records == 128);
    return 0;
}

int main(void)
{
    YudiIccCensusProbe p;
    YudiIccCensusProbeIo io;
    YudiIccCensusProbeSink sink;
    Fake f;
    int rc;

    memset(&f, 0, sizeof(f));
    memset(&io, 0, sizeof(io));
    memset(&sink, 0, sizeof(sink));
    io.read_reg = fake_read;
    io.ctx = &f;
    sink.tcs = on_tcs;
    sink.cmd = on_cmd;
    sink.summary = on_summary;

    yudi_icc_census_probe_init(&p);
    p.next_sequence = 40;
    rc = yudi_icc_census_probe_run(&p, &io, &sink, &f, 8u << 12);
    assert(rc == 0);
    assert(f.tcs_count == 8 && f.cmd_count == 128 && f.summaries == 1);
    assert(p.read_errors == 0);
    assert(f.reads == 8 * (4 + 16 * 4));
    assert(f.last_seq == 40 + 8 * (1 + 16) + 1);

    memset(&f, 0, sizeof(f));
    f.failures = 1;
    yudi_icc_census_probe_init(&p);
    rc = yudi_icc_census_probe_run(&p, &io, &sink, &f, 8u << 12);
    assert(rc == YUDI_ICP_ERR_READ);
    assert(p.read_errors == 1);
    assert(f.tcs_count == 8 && f.cmd_count == 128 && f.summaries == 1);

    puts("PASS: stage40 census collector is read-only, complete and failure-aware");
    return 0;
}
