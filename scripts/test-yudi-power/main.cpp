/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host harness for the real YudiGpuPowerProbe.cpp. No device or XNU build. */
#include <algorithm>
#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <pthread.h>
#include <sched.h>
#include <string>
#include <unistd.h>
#include <vector>

#include "yudi_cx_power.h"
#include "yudi_rsc_runtime.h"

extern "C" int yudi_gpupwr_probe(void);
extern "C" char bootsessionuuid_string[37];
char bootsessionuuid_string[37] = "123e4567-e89b-12d3-a456-426614174000";

namespace {
constexpr uint32_t kCcBase = 0x03d90000;
constexpr uint32_t kRscBase = 0x17a20000;
constexpr uint32_t kCcWords = 0xa000 / 4;
constexpr uint32_t kRscWords = 0x10000 / 4;

struct Access { char kind; uint32_t window, offset, value; };
std::vector<Access> accesses;
std::vector<uint32_t> delays, sleeps;
std::vector<std::string> logs;
uint32_t cc[kCcWords], rsc[kRscWords];
pthread_mutex_t rsc_mutex = PTHREAD_MUTEX_INITIALIZER;
pthread_t rsc_holder;
bool rsc_locked;
unsigned lock_calls, unlock_calls, have_calls, map_releases;
int fail_have_call;
int bind_fault_after, release_fault_after, register_fault_id;
int acquire_faults, init_fault;
unsigned preblocked;
const char *mode;
std::vector<std::string> events;
pthread_mutex_t event_mutex = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t event_cond = PTHREAD_COND_INITIALIZER;
unsigned power_enter_count, keyboard_enter_count;

static void event(const char *name)
{
    pthread_mutex_lock(&event_mutex);
    events.push_back(name + std::string(":mmio=") + std::to_string(accesses.size()) +
                     ":delay=" + std::to_string(delays.size()) +
                     ":sleep=" + std::to_string(sleeps.size()));
    pthread_cond_broadcast(&event_cond);
    pthread_mutex_unlock(&event_mutex);
}

bool is_status(uint32_t offset)
{
    for (unsigned tcs = 0; tcs < 3; ++tcs) {
        const uint32_t base = 0xd00 + tcs * 0x2a0 + 0x30 + 0x0c;
        if (offset == base) return true;
    }
    return false;
}
}

extern "C" uint32_t *yudi_power_host_cc_words(void) { return cc; }
extern "C" uint32_t *yudi_power_host_rsc_words(void) { return rsc; }
extern "C" void yudi_power_host_map_release(const void *) { ++map_releases; }

extern "C" void IOLog(const char *fmt, ...)
{
    char buffer[8192];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buffer, sizeof(buffer), fmt, ap);
    va_end(ap);
    std::fputs(buffer, stdout);
    logs.emplace_back(buffer);
}
extern "C" void IODelay(uint32_t us) { delays.push_back(us); }
extern "C" void IOSleep(uint32_t ms)
{
    sleeps.push_back(ms);
    if (ms == 5000) event("sleep-5000");
}

static void host_lock(void *)
{
    ++lock_calls;
    assert(pthread_mutex_lock(&rsc_mutex) == 0);
    rsc_holder = pthread_self();
    rsc_locked = true;
}
static void host_unlock(void *)
{
    assert(rsc_locked);
    rsc_locked = false;
    ++unlock_calls;
    assert(pthread_mutex_unlock(&rsc_mutex) == 0);
}
static unsigned host_have_lock(void *)
{
    ++have_calls;
    if (fail_have_call > 0 && have_calls == static_cast<unsigned>(fail_have_call))
        return 0;
    return rsc_locked && pthread_equal(rsc_holder, pthread_self());
}

extern "C" int yudi_rsc_platform_lock_alloc(YudiIccRuntimeOps *ops)
{
    if (init_fault) return YUDI_IL_ERR_RUNTIME_UNINITIALIZED;
    ops->context = nullptr;
    ops->lock = host_lock;
    ops->unlock = host_unlock;
    ops->have_lock = host_have_lock;
    return 0;
}

/* Link wrapping preserves the real probe and runtime call sites while allowing
 * deterministic owner/registration/release fault injection. */
extern "C" int __real_yudi_rsc_runtime_bind(uint32_t owner, uint32_t tcs);
extern "C" int __wrap_yudi_rsc_runtime_bind(uint32_t owner, uint32_t tcs)
{
    event(("bind-enter:owner=" + std::to_string(owner) +
           ":tcs=" + std::to_string(tcs)).c_str());
    return __real_yudi_rsc_runtime_bind(owner, tcs);
}
extern "C" int __real_yudi_rsc_runtime_release(uint32_t owner, unsigned complete);
extern "C" int __wrap_yudi_rsc_runtime_release(uint32_t owner, unsigned complete)
{
    const int rc = __real_yudi_rsc_runtime_release(owner, complete);
    event(complete ? "release-clean" : "release-retain");
    return rc;
}
extern "C" int __real_yudi_rsc_runtime_acquire(const YudiIccLeaseAcquire *a);
extern "C" int __real_yudi_rsc_runtime_register_writer(uint32_t id, uint32_t drv,
                                                        unsigned same);
extern "C" int __wrap_yudi_rsc_runtime_acquire(const YudiIccLeaseAcquire *a)
{
    event(a && a->owner_id == YUDI_RSC_WRITER_KEYBOARD ?
          "keyboard-acquire-enter" : "power-acquire-enter");
    if (a && a->owner_id == YUDI_RSC_WRITER_KEYBOARD) ++keyboard_enter_count;
    if (a && a->owner_id == YUDI_RSC_WRITER_GPU_POWER) ++power_enter_count;
    if (acquire_faults > 0) {
        --acquire_faults;
        return YUDI_IL_ERR_RUNTIME_OWNER;
    }
    return __real_yudi_rsc_runtime_acquire(a);
}
extern "C" int __real_yudi_rsc_runtime_register_writer(uint32_t id, uint32_t drv,
                                                        unsigned same);
extern "C" int __wrap_yudi_rsc_runtime_register_writer(uint32_t id, uint32_t drv,
                                                        unsigned same)
{
    if (register_fault_id == static_cast<int>(id))
        return YUDI_IL_ERR_RUNTIME_OWNER;
    return __real_yudi_rsc_runtime_register_writer(id, drv, same);
}

extern "C" uint32_t yudi_power_host_read(uint32_t base, uint32_t offset,
                                         uint32_t value)
{
    assert(base == kCcBase || base == kRscBase);
    if (base == kCcBase && offset == YUDI_CX_HW_CTRL_OFFSET &&
        !(cc[YUDI_CX_GDSCR_OFFSET / 4] & YUDI_CX_SW_COLLAPSE))
        value |= YUDI_CX_PWR_ON;
    if (base == kRscBase && is_status(offset) && std::strcmp(mode, "timeout"))
        value |= YUDI_RSC_CMD_STATUS_COMPLETE;
    accesses.push_back({'R', base, offset, value});
    return value;
}

extern "C" void yudi_power_host_write(uint32_t base, uint32_t offset,
                                      uint32_t value)
{
    accesses.push_back({'W', base, offset, value});
}

static void reset_model(const char *stage, const char *lock)
{
    std::memset(cc, 0, sizeof(cc));
    std::memset(rsc, 0, sizeof(rsc));
    cc[YUDI_CX_GDSCR_OFFSET / 4] = 0x0022f001;
    cc[YUDI_CX_HW_CTRL_OFFSET / 4] = 0;
    accesses.clear(); delays.clear(); sleeps.clear(); logs.clear();
    lock_calls = unlock_calls = have_calls = map_releases = 0;
    rsc_locked = false;
    bind_fault_after = release_fault_after = register_fault_id = -1;
    fail_have_call = 0;
    acquire_faults = init_fault = 0;
    preblocked = 0;
    events.clear();
    setenv("yudi-gpupwr", stage, 1);
    setenv("yudi-gpupwr-delay", "0", 1);
    if (lock) setenv("yudi-rsc-lock", lock, 1);
    else unsetenv("yudi-rsc-lock");
    if (const char *fault = getenv("YUDI_POWER_FAULT")) {
        if (!std::strcmp(fault, "bind")) fail_have_call = 3;
        if (!std::strcmp(fault, "release")) fail_have_call = 4;
        if (!std::strcmp(fault, "register")) register_fault_id = YUDI_RSC_WRITER_GPU_POWER;
        if (!std::strcmp(fault, "acquire")) acquire_faults = 1;
        if (!std::strcmp(fault, "init")) init_fault = 1;
        if (!std::strcmp(fault, "all-busy")) {
            for (unsigned tcs = 0; tcs < 3; ++tcs)
                rsc[(0xd00 + tcs * 0x2a0 + YUDI_RSC_CMD_ENABLE) / 4] = 1;
        }
        if (!std::strncmp(fault, "preblock", 8)) {
            const unsigned tcs = static_cast<unsigned>(std::atoi(fault + 8));
            if (tcs < 3) preblocked |= 1u << tcs;
        }
    }
}

static std::string json_accesses()
{
    std::string out = "[";
    for (size_t i = 0; i < accesses.size(); ++i) {
        char item[192];
        std::snprintf(item, sizeof(item),
                      "%s{\"kind\":\"%c\",\"window\":%u,\"offset\":%u,\"value\":%u}",
                      i ? "," : "", accesses[i].kind, accesses[i].window,
                      accesses[i].offset, accesses[i].value);
        out += item;
    }
    return out + "]";
}

struct RaceWriter { uint32_t owner; int acquire_rc, release_rc, sole_holder; };

static YudiIccLeaseAcquire race_acquire(uint32_t owner, uint32_t tcs)
{
    YudiIccLeaseAcquire a = {};
    for (unsigned i = 0; i < YUDI_IL_SESSION_BYTES; ++i) a.session[i] = i + 1;
    a.purpose = YUDI_IL_PURPOSE_BOOT_LOCAL_MUTEX;
    a.drv = 2; a.owner_id = owner; a.software_generation = 1;
    a.tcs = tcs; a.now = 0; a.expires_at = UINT64_MAX;
    return a;
}

static void *race_writer(void *ctx)
{
    RaceWriter *w = static_cast<RaceWriter *>(ctx);
    YudiIccLeaseAcquire a = race_acquire(w->owner, YUDI_IL_TCS_ANY);
    w->acquire_rc = yudi_rsc_runtime_acquire(&a);
    if (!w->acquire_rc) {
        const YudiIccRuntime *rt = yudi_rsc_runtime_snapshot();
        w->sole_holder = rt->owner_id == w->owner &&
                         rt->state == YUDI_IL_LEASE_HELD;
        if (w->owner == YUDI_RSC_WRITER_KEYBOARD) {
            assert(yudi_rsc_runtime_bind(w->owner, 0) == 0);
            sched_yield();
            w->release_rc = yudi_rsc_runtime_release(w->owner, 0);
        } else {
            assert(yudi_rsc_runtime_bind(w->owner, 1) == 0);
            w->release_rc = yudi_rsc_runtime_release(w->owner, 1);
        }
    }
    return nullptr;
}

static int race_main(void)
{
    assert(yudi_rsc_runtime_initialize() == 0);
    assert(yudi_rsc_runtime_register_writer(YUDI_RSC_WRITER_KEYBOARD, 2, 1) == 0);
    assert(yudi_rsc_runtime_register_writer(YUDI_RSC_WRITER_GPU_POWER, 2, 1) == 0);
    pthread_t keyboard, power;
    RaceWriter k = {YUDI_RSC_WRITER_KEYBOARD, 0, 0, 0};
    RaceWriter p = {YUDI_RSC_WRITER_GPU_POWER, 0, 0, 0};
    assert(pthread_create(&keyboard, nullptr, race_writer, &k) == 0);
    usleep(2000);
    assert(pthread_create(&power, nullptr, race_writer, &p) == 0);
    assert(pthread_join(keyboard, nullptr) == 0);
    assert(pthread_join(power, nullptr) == 0);
    assert(k.acquire_rc == 0 && p.acquire_rc == 0);
    assert(k.release_rc == 0 && p.release_rc == 0);
    assert(k.sole_holder && p.sole_holder);
    assert(!yudi_rsc_runtime_tcs_available(0));
    YudiIccLeaseAcquire blocked = race_acquire(YUDI_RSC_WRITER_GPU_POWER, 0);
    assert(yudi_rsc_runtime_acquire(&blocked) == YUDI_IL_ERR_RUNTIME_TCS_RETAINED);
    std::puts("PASS: keyboard/power shared singleton race and retained TCS");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !std::strcmp(argv[1], "race")) return race_main();
    if (argc != 4) {
        std::fprintf(stderr, "usage: %s <stage> <lock 0|1|-> <success|timeout>\n", argv[0]);
        return 2;
    }
    mode = argv[3];
    reset_model(argv[1], argv[2][0] == '-' ? nullptr : argv[2]);
    if (preblocked) {
        assert(yudi_rsc_runtime_initialize() == 0);
        assert(yudi_rsc_runtime_register_writer(YUDI_RSC_WRITER_KEYBOARD, 2, 1) == 0);
        for (unsigned tcs = 0; tcs < 3; ++tcs) {
            if (!(preblocked & (1u << tcs))) continue;
            YudiIccLeaseAcquire a = {};
            for (unsigned i = 0; i < YUDI_IL_SESSION_BYTES; ++i) a.session[i] = i + 1;
            a.purpose = YUDI_IL_PURPOSE_BOOT_LOCAL_MUTEX;
            a.drv = 2; a.owner_id = YUDI_RSC_WRITER_KEYBOARD;
            a.software_generation = 1; a.tcs = YUDI_IL_TCS_ANY;
            a.now = 0; a.expires_at = UINT64_MAX;
            assert(yudi_rsc_runtime_acquire(&a) == 0);
            assert(yudi_rsc_runtime_bind(YUDI_RSC_WRITER_KEYBOARD, tcs) == 0);
            assert(yudi_rsc_runtime_release(YUDI_RSC_WRITER_KEYBOARD, 0) == 0);
        }
    }
    const int rc = yudi_gpupwr_probe();
    const unsigned probe_locks = lock_calls, probe_unlocks = unlock_calls;
    int post_acquire_rc = 0;
    if (getenv("YUDI_POWER_POST_ACQUIRE")) {
        YudiIccLeaseAcquire a = {};
        for (unsigned i = 0; i < YUDI_IL_SESSION_BYTES; ++i) a.session[i] = i + 1;
        a.purpose = YUDI_IL_PURPOSE_BOOT_LOCAL_MUTEX;
        a.drv = 2; a.owner_id = YUDI_RSC_WRITER_GPU_POWER;
        a.software_generation = 1; a.tcs = 0;
        a.now = 0; a.expires_at = UINT64_MAX;
        post_acquire_rc = __real_yudi_rsc_runtime_acquire(&a);
    }
    const YudiIccRuntime *rt = yudi_rsc_runtime_snapshot();
    std::fprintf(stderr, "HARNESS_RC=%d\n", rc);
    std::fprintf(stderr, "HARNESS_JSON={\"rc\":%d,\"mmio\":%s,\"delays\":[",
                 rc, json_accesses().c_str());
    for (size_t i = 0; i < delays.size(); ++i)
        std::fprintf(stderr, "%s%u", i ? "," : "", delays[i]);
    std::fprintf(stderr, "],\"sleeps\":[");
    for (size_t i = 0; i < sleeps.size(); ++i)
        std::fprintf(stderr, "%s%u", i ? "," : "", sleeps[i]);
    YudiRscWriterInfo power = {}, clock = {};
    YudiRscRegistrySnapshot registry = {};
    (void)yudi_rsc_runtime_writer_info(YUDI_RSC_WRITER_GPU_POWER, &power);
    (void)yudi_rsc_runtime_writer_info(YUDI_RSC_WRITER_GPU_CLOCK, &clock);
    const int registry_rc = yudi_rsc_runtime_registry_snapshot(&registry);
    std::fprintf(stderr,
                 "],\"lock_calls\":%u,\"unlock_calls\":%u,\"have_calls\":%u,"
                 "\"locked\":%u,\"map_releases\":%u,\"lease_state\":%u,"
                 "\"owner\":%u,\"tcs\":%u,\"releases\":%u,\"retained\":%u,"
                 "\"failed_acquire\":%u,\"blocked0\":%u,\"blocked1\":%u,"
                 "\"blocked2\":%u,\"power_registered\":%u,\"power_same\":%u,"
                 "\"clock_registered\":%u,\"clock_same\":%u,"
                 "\"unregistered\":%u,\"init_state\":%u,\"post_acquire_rc\":%d,"
                 "\"registry_rc\":%d,\"keyboard_registered\":%u,"
                 "\"keyboard_same\":%u,\"last_release_owner\":%u,"
                 "\"last_release_tcs\":%u,\"last_release_cleanup\":%u,"
                 "\"last_release_rc\":%d,\"events\":[",
                 probe_locks, probe_unlocks, have_calls, rsc_locked, map_releases,
                 rt->state, rt->owner_id, rt->tcs, rt->release_count,
                 rt->retained_count, rt->failed_acquire,
                 rt->tcs_blocked[0], rt->tcs_blocked[1], rt->tcs_blocked[2],
                 power.registered, power.uses_same_lock_entry,
                 clock.registered, clock.uses_same_lock_entry,
                 yudi_rsc_runtime_same_drv_unregistered_count(),
                 yudi_rsc_runtime_init_state(), post_acquire_rc,
                 registry_rc,
                 registry.writers[YUDI_RSC_WRITER_KEYBOARD - 1].registered,
                 registry.writers[YUDI_RSC_WRITER_KEYBOARD - 1].same_lock,
                 registry.last_release_owner, registry.last_release_tcs,
                 registry.last_release_cleanup_complete,
                 registry.last_release_rc);
    for (size_t i = 0; i < events.size(); ++i) {
        std::fprintf(stderr, "%s\"%s\"", i ? "," : "", events[i].c_str());
    }
    std::fprintf(stderr, "]}\n");
    return 0;
}
