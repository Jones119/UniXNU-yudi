/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stage40 XNU adapter: independent census domain, apps reads only. */
#include "yudi_icc_census_xnu.h"

#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <stdint.h>
#include <string.h>

#include "yudi_icc_census.h"
#include "yudi_icc_census_jsonl.h"
#include "yudi_icc_census_probe.h"
#include "yudi_icc_sampler.h"
#include "yudi_session_id.h"

/* Wire records use YUDI_ICC_CENSUS_DOMAIN through yudi_icc_census_jsonl.c. */

extern "C" char bootsessionuuid_string[37];
#ifdef YUDI_ICC_CENSUS_HOST_FAULTS
extern "C" int yudi_icc_census_host_read_fault(uint32_t offset);
extern "C" uint32_t yudi_icc_census_host_initial_sequence(void);
#endif

namespace {

constexpr uint32_t kHwConfigOffset = 0x0cu;

struct Window {
    IOMemoryMap *map = nullptr;
    volatile uint32_t *words = nullptr;

    bool open(uint32_t base)
    {
        IODeviceMemory *memory = IODeviceMemory::withRange(
            base, YUDI_IS_WINDOW_SIZE);
        if (!memory) return false;
        map = memory->map(kIOMapAnywhere | kIOMapInhibitCache |
                          kIOMapReadOnly);
        memory->release();
        if (!map) return false;
        words = reinterpret_cast<volatile uint32_t *>(
            map->getVirtualAddress());
        if (!words) {
            map->release();
            map = nullptr;
        }
        return words != nullptr;
    }

    void close()
    {
        if (map) map->release();
        map = nullptr;
        words = nullptr;
    }
};

struct Adapter {
    char session[37];
    Window window;
    YudiIccCensusProbe probe;
    int geometry_rc;
    uint8_t hw_status, bound;
};

static void format_session(Adapter *a, const uint8_t bytes[16])
{
    yudi_icc_census_jsonl_format_session(a->session, bytes);
}

static uint32_t next_seq(Adapter *a)
{
    return yudi_icc_census_probe_next_sequence(&a->probe);
}

/* All records, including summary, use this one allocator. A zero return means
 * uint32 exhaustion; callers stop rather than emitting an invalid record. */
static int begin_record(Adapter *a, uint32_t *seq)
{
    *seq = next_seq(a);
    if (!*seq) {
        a->probe.seq_overflow = 1;
        return -1;
    }
    return 0;
}

static int read_reg(void *ctx, uint32_t offset, uint32_t *value)
{
    Adapter *a = static_cast<Adapter *>(ctx);
    if (!a || !value || !a->window.words || !a->window.map ||
        offset >= YUDI_IS_WINDOW_SIZE || (offset & 3u))
        return -1;
#ifdef YUDI_ICC_CENSUS_HOST_FAULTS
    if (yudi_icc_census_host_read_fault(offset)) return -1;
#endif
    *value = a->window.words[offset >> 2];
    return 0;
}

static void log_run(Adapter *a, int session_rc)
{
    uint32_t seq;
    if (begin_record(a, &seq) != 0) return;
    yudi_icc_census_jsonl_run(a->session, seq, session_rc);
}

static void log_writer(Adapter *a, uint32_t id, uint32_t voter,
                       uint32_t kind, const char *name)
{
    uint32_t seq;
    if (begin_record(a, &seq) != 0) return;
    yudi_icc_census_jsonl_writer(a->session, seq, id, voter, kind, name);
}

static void log_lock(Adapter *a)
{
    uint32_t seq;
    if (begin_record(a, &seq) != 0) return;
    yudi_icc_census_jsonl_lock(a->session, seq);
}

static void log_floor(Adapter *a)
{
    uint32_t seq;
    if (begin_record(a, &seq) != 0) return;
    yudi_icc_census_jsonl_floor(a->session, seq);
}

static void log_geometry(Adapter *a, uint32_t hw_config, int cfg_attempted,
                         int cfg_rc)
{
    const YudiIccSamplerVoterConfig *v = &a->probe.config;
    uint32_t seq;

    if (begin_record(a, &seq) != 0) return;
    yudi_icc_census_jsonl_geometry(
        a->session, seq, v->controller_base, v->drv_window_base, v->drv_id,
        v->tcs_offset, v->wait_mask, hw_config, a->hw_status, cfg_attempted,
        cfg_rc, a->probe.parsed.max_tcs, a->probe.parsed.total_tcs);
}

static int sink_tcs(void *ctx, const YudiIccCensusProbeTcs *r)
{
    Adapter *a = static_cast<Adapter *>(ctx);
    if (r->seq == 0) return -1;
    yudi_icc_census_jsonl_tcs(
        a->session, r->seq, r->tcs, r->control, r->control_status,
        r->status, r->status_status, r->enabled, r->enabled_status,
        r->wait_mask, r->wait_status, r->complete_mask,
        r->cmd_status_ok_mask, r->masks_valid);
    return 0;
}

static int sink_cmd(void *ctx, const YudiIccCensusProbeCmd *r)
{
    Adapter *a = static_cast<Adapter *>(ctx);
    if (r->seq == 0) return -1;
    yudi_icc_census_jsonl_cmd(
        a->session, r->seq, r->tcs, r->slot, r->msgid, r->msgid_status,
        r->addr, r->addr_status, r->data, r->data_status, r->cmd_status,
        r->cmd_status_read);
    return 0;
}

static void log_summary(Adapter *a, int rc, uint32_t records,
                        uint32_t read_errors)
{
    uint32_t seq;
    (void)records;
    if (begin_record(a, &seq) != 0) return;
    yudi_icc_census_jsonl_summary(a->session, seq, rc,
                                  a->probe.tcs_records, a->probe.cmd_records,
                                  read_errors, a->bound);
}

} // namespace

extern "C" int yudi_icc_census_run(void)
{
    Adapter adapter = {};
    Adapter *a = &adapter;
    YudiIccCensusProbeIo io = {};
    YudiIccCensusProbeSink sink = {};
    YudiIccSamplerVoterConfig config = {};
    uint8_t session[16] = {};
    uint32_t hw_config = 0;
    int session_rc, rc = YUDI_ICP_OK, cfg_attempted = 0;

    a->session[0] = '\0';
    yudi_icc_census_probe_init(&a->probe);
#ifdef YUDI_ICC_CENSUS_HOST_FAULTS
    a->probe.next_sequence = yudi_icc_census_host_initial_sequence();
#endif
    session_rc = yudi_session_id_parse(bootsessionuuid_string, session);
    a->bound = session_rc == 0;
    if (session_rc == 0) format_session(a, session);
    else memcpy(a->session, "00000000-0000-0000-0000-000000000000", 37);
    log_run(a, session_rc);

    log_writer(a, YUDI_ICC_CENSUS_WRITER_KEYBOARD, 0,
               YUDI_ICC_CENSUS_WRITER_DIRECT_RPMH, "keyboard-ldo12-ldo13");
    log_writer(a, YUDI_ICC_CENSUS_WRITER_DISPLAY_VOTER1, 1,
               YUDI_ICC_CENSUS_WRITER_DISPLAY, "display-voter1");
    log_writer(a, YUDI_ICC_CENSUS_WRITER_GPU_DIAGNOSTIC, 0,
               YUDI_ICC_CENSUS_WRITER_READ_ONLY_DIAG, "gpu-rsc-diagnostic");
    log_writer(a, YUDI_ICC_CENSUS_WRITER_FUTURE_DDR, 0,
               YUDI_ICC_CENSUS_WRITER_FUTURE_ICC, "future-icc-ddr-commit");
    log_lock(a);
    log_floor(a);
    if (a->probe.seq_overflow) {
        rc = YUDI_ICP_ERR_INPUT;
        goto out;
    }

    if (session_rc != 0) {
        rc = YUDI_ICP_ERR_INPUT;
        goto out;
    }
    rc = yudi_icc_sampler_voter_config(0, &config);
    if (rc != 0) goto out;
    a->probe.config = config;
    if (!a->window.open(config.drv_window_base)) {
        rc = YUDI_ICP_ERR_READ;
        goto out;
    }
    a->hw_status = read_reg(a, kHwConfigOffset, &hw_config) == 0
        ? YUDI_IS_READ_OK : YUDI_IS_READ_ERROR;
    if (a->hw_status != YUDI_IS_READ_OK) ++a->probe.read_errors;
    if (a->hw_status == YUDI_IS_READ_OK) {
        cfg_attempted = 1;
        rc = yudi_icc_rsc_config_parse(config.cells, 10, config.drv_id,
                                       hw_config, &a->probe.parsed);
    } else {
        rc = YUDI_ICP_ERR_READ;
    }
    a->geometry_rc = rc;
    log_geometry(a, hw_config, cfg_attempted, rc);
    if (a->probe.seq_overflow) {
        rc = YUDI_ICP_ERR_INPUT;
        goto out;
    }
    if (a->hw_status != YUDI_IS_READ_OK) {
        rc = YUDI_ICP_ERR_READ;
        goto out;
    }
    if (rc != 0) {
        rc = YUDI_ICP_ERR_GEOMETRY;
        goto out;
    }

    io.read_reg = read_reg;
    io.ctx = a;
    sink.tcs = sink_tcs;
    sink.cmd = sink_cmd;
    rc = yudi_icc_census_probe_run(&a->probe, &io, &sink, a, hw_config);

out:
    a->window.close();
    if (!a->probe.seq_overflow)
        log_summary(a, rc, 0, a->probe.read_errors);
    if (a->probe.seq_overflow) rc = YUDI_ICP_ERR_INPUT;
    return rc;
}
