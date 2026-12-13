/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stage30 XNU adapter: session-bound, read-only RSC register evidence. */
#include "yudi_icc_sampler_xnu.h"

#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include <stdint.h>

#include "yudi_icc_sampler.h"
#include "yudi_session_id.h"

extern "C" char bootsessionuuid_string[37];

namespace {

constexpr uint32_t kHwConfigOffset = 0x0cu;

struct Window {
    IOMemoryMap *map = nullptr;
    volatile uint32_t *words = nullptr;

    bool open(uint32_t base)
    {
        IODeviceMemory *memory =
            IODeviceMemory::withRange(base, YUDI_IS_WINDOW_SIZE);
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
    YudiIccSamplerVoterConfig configs[YUDI_IS_MAX_VOTERS];
    Window windows[YUDI_IS_MAX_VOTERS];
};

static YudiIccSampler sampler;

void format_session(Adapter *adapter,
                    const uint8_t bytes[YUDI_SESSION_ID_BYTES])
{
    static const char hex[] = "0123456789abcdef";
    unsigned out = 0;

    for (unsigned i = 0; i < YUDI_SESSION_ID_BYTES; ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10)
            adapter->session[out++] = '-';
        adapter->session[out++] = hex[(bytes[i] >> 4) & 0xfu];
        adapter->session[out++] = hex[bytes[i] & 0xfu];
    }
    adapter->session[out] = '\0';
}

int read_window(void *ctx, unsigned voter, uint32_t offset, uint32_t *value)
{
    Adapter *adapter = static_cast<Adapter *>(ctx);

    if (!adapter || !value || voter >= YUDI_IS_MAX_VOTERS ||
        !adapter->windows[voter].words ||
        !adapter->windows[voter].map ||
        offset >= YUDI_IS_WINDOW_SIZE || (offset & 3u) != 0)
        return -1;
    *value = adapter->windows[voter].words[offset >> 2];
    return 0;
}

int sample_time(void *, uint64_t *value)
{
    uint64_t nanoseconds = 0;

    if (!value) return YUDI_IS_TIME_ERROR;
    absolutetime_to_nanoseconds(mach_absolute_time(), &nanoseconds);
    *value = nanoseconds;
    return 0;
}

void log_run(const Adapter *adapter, unsigned include_display)
{
    IOLog("yudi-is "
          R"JSON({"kind":"run","schema":1,"domain":"yudi-icc-sampler-v1","session":"%s",)JSON"
          R"JSON("stage":30,"rounds":%u,"interval_us":%u,"include_display":%u,)JSON"
          R"JSON("geometry_source":"stock_fdt","xnu_runtime_enumerated":0,)JSON"
          R"JSON("owner":"unknown","generation":"unknown","lock_unified":0,)JSON"
          R"JSON("commit_eligible":0,"send_allowed":0})JSON" "\n",
          adapter->session, YUDI_IS_ROUNDS, YUDI_IS_INTERVAL_US,
          include_display);
}

void log_geometry(const Adapter *adapter, unsigned voter,
                  uint32_t hw_config, uint8_t hw_read_status, int cfg_rc,
                  const YudiIccRscConfig *cfg)
{
    const YudiIccSamplerVoterConfig *v = &adapter->configs[voter];
    uint32_t group_offset[YUDI_ICC_TCS_TYPES] = {};
    uint32_t group_count[YUDI_ICC_TCS_TYPES] = {};
    uint32_t cursor = 0;

    /* Geometry retains the FDT-order cursor even for a zero-count group.
     * TCS event group_offset values still come from the sampler core. */
    for (unsigned i = 0; i < YUDI_ICC_TCS_TYPES; ++i) {
        uint32_t type = v->cells[i * 2];
        uint32_t count = v->cells[i * 2 + 1];

        if (type < YUDI_ICC_TCS_TYPES) {
            group_offset[type] = cursor;
            group_count[type] = count;
        }
        cursor += count;
    }

    IOLog("yudi-is "
          R"JSON({"kind":"geometry","schema":1,"domain":"yudi-icc-sampler-v1","session":"%s",)JSON"
          R"JSON("voter":%u,"controller_base":%u,"drv_window_base":%u,)JSON"
          R"JSON("drv_index":%u,"drv_id":%u,"tcs_offset":%u,"wait_mask":%u,)JSON"
          R"JSON("hw_config":%u,"hw_read_status":%u,"cfg_rc":%d,)JSON"
          R"JSON("max_tcs":%u,"total_tcs":%u,)JSON"
          R"JSON("groups":[[0,%u,%u],[1,%u,%u],[2,%u,%u],[3,%u,%u],[4,%u,%u]],)JSON"
          R"JSON("cells":[%u,%u,%u,%u,%u,%u,%u,%u,%u,%u]})JSON" "\n",
          adapter->session, voter, v->controller_base, v->drv_window_base,
          v->drv_index, v->drv_id, v->tcs_offset, v->wait_mask,
          hw_config, hw_read_status, cfg_rc, cfg->max_tcs, cfg->total_tcs,
          group_offset[0], group_count[0],
          group_offset[1], group_count[1],
          group_offset[2], group_count[2],
          group_offset[3], group_count[3],
          group_offset[4], group_count[4],
          v->cells[0], v->cells[1], v->cells[2], v->cells[3],
          v->cells[4], v->cells[5], v->cells[6], v->cells[7],
          v->cells[8], v->cells[9]);
}

int log_drv(void *ctx, const YudiIccSamplerDrvRecord *rec)
{
    const Adapter *adapter = static_cast<const Adapter *>(ctx);

    if (!adapter || !rec) return YUDI_IS_ERR_INPUT;
    IOLog("yudi-is "
          R"JSON({"kind":"drv","schema":1,"domain":"yudi-icc-sampler-v1","session":"%s",)JSON"
          R"JSON("seq":%u,"round":%u,"voter":%u,"start_ns":%llu,"end_ns":%llu,)JSON"
          R"JSON("irq_enable":%u,"irq_enable_status":%u,)JSON"
          R"JSON("irq_status":%u,"irq_status_status":%u})JSON" "\n",
          adapter->session, rec->seq, rec->round, rec->voter,
          (unsigned long long)rec->start_ns,
          (unsigned long long)rec->end_ns, rec->irq_enable,
          rec->irq_enable_status, rec->irq_status,
          rec->irq_status_status);
    return 0;
}

int log_tcs(void *ctx, const YudiIccSamplerTcsRecord *rec)
{
    const Adapter *adapter = static_cast<const Adapter *>(ctx);

    if (!adapter || !rec) return YUDI_IS_ERR_INPUT;
    IOLog("yudi-is "
          R"JSON({"kind":"tcs","schema":1,"domain":"yudi-icc-sampler-v1","session":"%s",)JSON"
          R"JSON("seq":%u,"drv_seq":%u,"round":%u,"voter":%u,"tcs":%u,)JSON"
          R"JSON("group":%u,"group_offset":%u,"start_ns":%llu,"end_ns":%llu,)JSON"
          R"JSON("control":%u,"control_status":%u,"status":%u,"status_status":%u,)JSON"
          R"JSON("enabled":%u,"enabled_status":%u,"wait_mask":%u,"wait_status":%u,)JSON"
          R"JSON("complete_mask":%u,"cmd_status_ok_mask":%u,"freshness":%u})JSON" "\n",
          adapter->session, rec->seq, rec->drv_seq, rec->round,
          rec->voter, rec->tcs, rec->group, rec->group_offset,
          (unsigned long long)rec->start_ns,
          (unsigned long long)rec->end_ns, rec->control,
          rec->control_status, rec->status, rec->status_status,
          rec->enabled, rec->enabled_status, rec->wait_mask,
          rec->wait_status, rec->complete_mask,
          rec->cmd_status_ok_mask, rec->freshness);
    return 0;
}

int log_cmd(void *ctx, const YudiIccSamplerCmdRecord *rec)
{
    const Adapter *adapter = static_cast<const Adapter *>(ctx);

    if (!adapter || !rec) return YUDI_IS_ERR_INPUT;
    IOLog("yudi-is "
          R"JSON({"kind":"cmd","schema":1,"domain":"yudi-icc-sampler-v1","session":"%s",)JSON"
          R"JSON("seq":%u,"drv_seq":%u,"round":%u,"voter":%u,"tcs":%u,"slot":%u,)JSON"
          R"JSON("msgid":%u,"msgid_status":%u,"addr":%u,"addr_status":%u,)JSON"
          R"JSON("data":%u,"data_status":%u,"cmd_status":%u,"cmd_status_read":%u})JSON" "\n",
          adapter->session, rec->seq, rec->drv_seq, rec->round,
          rec->voter, rec->tcs, rec->slot, rec->msgid,
          rec->msgid_status, rec->addr, rec->addr_status, rec->data,
          rec->data_status, rec->cmd_status, rec->cmd_status_read);
    return 0;
}

void log_summary(const Adapter *adapter, int rc, uint32_t rounds_completed,
                 uint32_t drv_records, uint32_t tcs_records,
                 uint32_t cmd_records, uint32_t read_errors,
                 uint32_t sequence)
{
    IOLog("yudi-is "
          R"JSON({"kind":"summary","schema":1,"domain":"yudi-icc-sampler-v1","session":"%s",)JSON"
          R"JSON("rc":%d,"rounds_completed":%u,"drv_records":%u,)JSON"
          R"JSON("tcs_records":%u,"cmd_records":%u,"read_errors":%u,"sequence":%u,)JSON"
          R"JSON("owner":"unknown","generation":"unknown","lock_unified":0,)JSON"
          R"JSON("freshness_scope":"read_stable_only",)JSON"
          R"JSON("commit_eligible":0,"send_allowed":0})JSON" "\n",
          adapter->session, rc, rounds_completed, drv_records,
          tcs_records, cmd_records, read_errors, sequence);
}

void close_windows(Adapter *adapter, unsigned voter_count)
{
    for (unsigned voter = 0; voter < voter_count; ++voter)
        adapter->windows[voter].close();
}

} // namespace

extern "C" int yudi_icc_sampling_run(unsigned include_display)
{
    Adapter adapter = {};
    YudiIccSamplerIo io = {};
    YudiIccSamplerSink sink = {};
    uint8_t session[YUDI_SESSION_ID_BYTES] = {};
    uint32_t rounds_completed = 0, drv_records = 0, tcs_records = 0;
    uint32_t cmd_records = 0, read_errors = 0, sequence = 0;
    const unsigned voter_count = include_display ? 2u : 1u;
    bool init_attempted = false;
    int rc;

    if (include_display > 1) return YUDI_IS_ERR_INPUT;

    adapter.session[0] = '\0';
    rc = yudi_session_id_parse(bootsessionuuid_string, session);
    if (rc == YUDI_SESSION_OK) format_session(&adapter, session);
    log_run(&adapter, include_display);
    if (rc != YUDI_SESSION_OK) goto out;

    for (unsigned voter = 0; voter < voter_count; ++voter) {
        YudiIccRscConfig cfg = {};
        uint32_t hw_config = 0;
        uint32_t value = 0;
        int hw_rc;
        int cfg_rc;

        rc = yudi_icc_sampler_voter_config(voter, &adapter.configs[voter]);
        if (rc != YUDI_IS_OK) goto out;
        if (!adapter.windows[voter].open(
                adapter.configs[voter].drv_window_base)) {
            rc = YUDI_IS_ERR_STATE;
            goto out;
        }

        hw_rc = read_window(&adapter, voter, kHwConfigOffset, &value);
        if (hw_rc == 0) hw_config = value;
        adapter.configs[voter].hw_config = hw_config;
        cfg_rc = yudi_icc_rsc_config_parse(
            adapter.configs[voter].cells, 10,
            adapter.configs[voter].drv_id, hw_config, &cfg);
        log_geometry(&adapter, voter, hw_config,
                     hw_rc == 0 ? YUDI_IS_READ_OK : YUDI_IS_READ_ERROR,
                     cfg_rc, &cfg);
        if (hw_rc != 0) {
            rc = YUDI_IS_ERR_READ;
            ++read_errors;
            goto out;
        }
        if (cfg_rc != 0) {
            rc = YUDI_IS_ERR_GEOMETRY;
            goto out;
        }
    }

    io.read_reg = read_window;
    io.now_ns = sample_time;
    io.ctx = &adapter;
    sink.drv = log_drv;
    sink.tcs = log_tcs;
    sink.cmd = log_cmd;
    init_attempted = true;
    rc = yudi_icc_sampler_init(&sampler, session, adapter.configs,
                               voter_count, YUDI_IS_ROUNDS, &io, &sink,
                               &adapter);
    if (rc != YUDI_IS_OK) goto out;

    for (unsigned round = 0; round < YUDI_IS_ROUNDS; ++round) {
        rc = yudi_icc_sampler_round(&sampler, round);
        if (rc != YUDI_IS_OK) goto out;
        if (round == 0) IODelay(YUDI_IS_INTERVAL_US);
    }
    rc = YUDI_IS_OK;

out:
    close_windows(&adapter, voter_count);
    if (init_attempted) {
        rounds_completed = sampler.next_round;
        drv_records = sampler.drv_records;
        tcs_records = sampler.tcs_records;
        cmd_records = sampler.cmd_records;
        read_errors += sampler.read_errors;
        sequence = sampler.sequence;
    }
    if (rc == YUDI_IS_OK && read_errors != 0) rc = YUDI_IS_ERR_READ;
    log_summary(&adapter, rc, rounds_completed, drv_records, tcs_records,
                cmd_records, read_errors, sequence);
    return rc;
}
