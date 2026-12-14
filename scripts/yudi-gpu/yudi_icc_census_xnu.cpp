/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stage40 XNU adapter: independent census domain, apps reads only. */
#include "yudi_icc_census_xnu.h"

#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <stdint.h>
#include <string.h>

#include "yudi_icc_census.h"
#include "yudi_icc_census_probe.h"
#include "yudi_icc_sampler.h"
#include "yudi_session_id.h"

extern "C" char bootsessionuuid_string[37];
#ifdef YUDI_ICC_CENSUS_HOST_FAULTS
extern "C" int yudi_icc_census_host_read_fault(uint32_t offset);
extern "C" uint32_t yudi_icc_census_host_initial_sequence(void);
#endif

namespace {

constexpr uint32_t kHwConfigOffset = 0x0cu;
constexpr const char *kDomain = YUDI_ICC_CENSUS_DOMAIN;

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
    static const char hex[] = "0123456789abcdef";
    unsigned out = 0;
    for (unsigned i = 0; i < 16; ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10)
            a->session[out++] = '-';
        a->session[out++] = hex[(bytes[i] >> 4) & 0xfu];
        a->session[out++] = hex[bytes[i] & 0xfu];
    }
    a->session[out] = '\0';
}

static uint32_t next_seq(Adapter *a)
{
    return yudi_icc_census_probe_next_sequence(&a->probe);
}

static void common(const Adapter *a, const char *kind, uint32_t seq);

/* All records, including summary, use this one allocator. A zero return means
 * uint32 exhaustion; callers stop rather than emitting an invalid record. */
static int begin_record(Adapter *a, const char *kind)
{
    uint32_t seq = next_seq(a);
    if (!seq) {
        a->probe.seq_overflow = 1;
        return -1;
    }
    common(a, kind, seq);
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

static void common(const Adapter *a, const char *kind, uint32_t seq)
{
    IOLog("yudi-icc-census "
          R"JSON({"kind":"%s","schema":1,"domain":"%s","session":"%s","seq":%u)JSON",
          kind, kDomain, a->session, seq);
}

static void log_run(Adapter *a, int session_rc)
{
    if (begin_record(a, "run") != 0) return;
    IOLog(R"JSON(,"stage":40,"voter":0,"domain_id":0,)JSON"
          R"JSON("geometry_source":"stock_fdt","xnu_runtime_enumerated":0,)JSON"
          R"JSON("session_parse_rc":%d,"display_visited":0,)JSON"
          R"JSON("read_only":1,"write_operations":0})JSON" "\n",
          session_rc);
}

static void log_writer(Adapter *a, uint32_t id, uint32_t voter,
                       uint32_t kind, const char *name)
{
    if (begin_record(a, "writer") != 0) return;
    IOLog(R"JSON(,"writer":%u,"rsc_domain":0,"voter":%u,"writer_kind":%u,)JSON"
          R"JSON("name":"%s","static_known":1,"runtime_observed":0,)JSON"
          R"JSON("selection":1,"msgid_write":1,"addr_write":1,"data_write":1,)JSON"
          R"JSON("command_enable":1,"wait_write":1,"trigger":1,)JSON"
          R"JSON("completion":1,"cleanup":1,"generation_current":0,)JSON"
          R"JSON("freshness":0,"retained":0,"safe_reject":0})JSON" "\n",
          id, voter, kind, name);
}

static void log_unknown_state(Adapter *a, const char *kind, uint32_t writer)
{
    if (begin_record(a, kind) != 0) return;
    IOLog(R"JSON(,"writer":%u,"rsc_domain":0,"voter":0,)JSON"
          R"JSON("ownership":0,"rsc_generation_valid":0,"rsc_generation":0,)JSON"
          R"JSON("unified_lock":0,"cross_voter_order":0,)JSON"
          R"JSON("all_writers_current":0,"unknown_writers_absent":0,)JSON"
          R"JSON("unknown_writer_present":0,"floor_ready":0})JSON" "\n",
          writer);
}

static void log_floor(Adapter *a)
{
    if (begin_record(a, "floor") != 0) return;
    IOLog(R"JSON(,"floor_evidence":1,"floor_source_ready":0,)JSON"
          R"JSON("floor_bound":0,"node_count":0,"runtime_nodes":0,)JSON"
          R"JSON("stock_zero_nodes":0,"unresolved_nodes":0})JSON" "\n");
}

static void value_or_null(uint32_t value, uint8_t status);

static void log_geometry(Adapter *a, uint32_t hw_config, int cfg_attempted,
                         int cfg_rc)
{
    const YudiIccSamplerVoterConfig *v = &a->probe.config;
    if (begin_record(a, "geometry") != 0) return;
    IOLog(R"JSON(,"controller_base":%u,"drv_window_base":%u,"drv_id":%u,)JSON"
          R"JSON("tcs_offset":%u,"wait_mask":%u,"hw_config":)JSON",
          v->controller_base, v->drv_window_base, v->drv_id,
          v->tcs_offset, v->wait_mask);
    value_or_null(hw_config, a->hw_status);
    IOLog(R"JSON(,"hw_read_status":%u,"cfg_attempted":%d,"cfg_rc":%d,)JSON"
          R"JSON("max_tcs":%u,"total_tcs":%u})JSON" "\n",
          a->hw_status, cfg_attempted, cfg_rc,
          a->probe.parsed.max_tcs, a->probe.parsed.total_tcs);
}

static void value_or_null(uint32_t value, uint8_t status)
{
    if (status == YUDI_IS_READ_OK) IOLog("%u", value);
    else IOLog("null");
}

static int sink_tcs(void *ctx, const YudiIccCensusProbeTcs *r)
{
    Adapter *a = static_cast<Adapter *>(ctx);
    if (r->seq == 0) return -1;
    common(a, "tcs", r->seq);
    IOLog(R"JSON(,"rsc_domain":0,"voter":0,"tcs":%u,"slot":0,)JSON"
          R"JSON("ledger_generation":0,"observed_generation":0,)JSON"
          R"JSON("rsc_generation":0,"rsc_generation_valid":0,"freshness":0,)JSON"
          R"JSON("control":)JSON", r->tcs);
    value_or_null(r->control, r->control_status);
    IOLog(R"JSON(,"control_status":%u,"status":)JSON", r->control_status);
    value_or_null(r->status, r->status_status);
    IOLog(R"JSON(,"status_status":%u,"enabled":)JSON", r->status_status);
    value_or_null(r->enabled, r->enabled_status);
    IOLog(R"JSON(,"enabled_status":%u,"wait_mask":)JSON", r->enabled_status);
    value_or_null(r->wait_mask, r->wait_status);
    IOLog(R"JSON(,"wait_status":%u,"complete_mask":%u,)JSON"
          R"JSON("cmd_status_ok_mask":%u,"masks_valid":%u})JSON" "\n",
          r->wait_status, r->complete_mask, r->cmd_status_ok_mask,
          r->masks_valid);
    return 0;
}

static int sink_cmd(void *ctx, const YudiIccCensusProbeCmd *r)
{
    Adapter *a = static_cast<Adapter *>(ctx);
    if (r->seq == 0) return -1;
    common(a, "cmd", r->seq);
    IOLog(R"JSON(,"rsc_domain":0,"voter":0,"tcs":%u,"slot":%u,)JSON"
          R"JSON("ledger_generation":0,"observed_generation":0,)JSON"
          R"JSON("rsc_generation":0,"rsc_generation_valid":0,"freshness":0,)JSON"
          R"JSON("msgid":)JSON", r->tcs, r->slot);
    value_or_null(r->msgid, r->msgid_status);
    IOLog(R"JSON(,"msgid_status":%u,"addr":)JSON", r->msgid_status);
    value_or_null(r->addr, r->addr_status);
    IOLog(R"JSON(,"addr_status":%u,"data":)JSON", r->addr_status);
    value_or_null(r->data, r->data_status);
    IOLog(R"JSON(,"data_status":%u,"cmd_status":)JSON", r->data_status);
    value_or_null(r->cmd_status, r->cmd_status_read);
    IOLog(R"JSON(,"cmd_status_read":%u})JSON" "\n", r->cmd_status_read);
    return 0;
}

static void log_summary(Adapter *a, int rc, uint32_t records,
                        uint32_t read_errors)
{
    if (begin_record(a, "summary") != 0) return;
    IOLog(R"JSON(,"rc":%d,"tcs_records":%u,"cmd_records":%u,"read_errors":%u,)JSON"
          R"JSON("bound":%u,"floor_bound":0,"unknown_writers":0,)JSON"
          R"JSON("ownership":0,"rsc_generation_valid":0,"unified_lock":0,)JSON"
          R"JSON("cross_voter_order":0,"all_writers_current":0,)JSON"
          R"JSON("unknown_writers_absent":0,"floor_evidence":1,)JSON"
          R"JSON("floor_source_ready":0,"commit_eligible":0,)JSON"
          R"JSON("send_allowed":0,"real_ddr_commit":0,)JSON"
          R"JSON("absolute_commit_allowed":0})JSON" "\n",
          rc, a->probe.tcs_records, a->probe.cmd_records, read_errors,
          a->bound);
    (void)records;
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
    log_unknown_state(a, "lock", YUDI_ICC_CENSUS_WRITER_UNKNOWN);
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
