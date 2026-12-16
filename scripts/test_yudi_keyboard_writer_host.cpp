/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host-only keyboard RPMh MMIO recorder. Not XNU and not hardware evidence. */
#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <pthread.h>
#include <string>
#include <vector>
#include "yudi_rsc_runtime.h"

extern "C" char bootsessionuuid_string[37];
char bootsessionuuid_string[37] = "123e4567-e89b-12d3-a456-426614174000";
extern "C" void yudi_keyboard_cover_input(const uint8_t *, uint32_t) {}

namespace {
struct Op { char kind; uint32_t offset, value; };
std::vector<Op> ops;
std::vector<uint32_t> delays;
std::vector<std::string> logs;
bool timeout_mode;
uint32_t reads;
uint32_t writer_calls, writer_bad_calls;
uint32_t initial_sequence;
pthread_mutex_t rsc_lock = PTHREAD_MUTEX_INITIALIZER;
pthread_t rsc_holder;
bool rsc_locked;
uint32_t rsc_lock_calls, rsc_unlock_calls, rsc_have_calls;
}

static void host_rsc_lock(void *)
{
    ++rsc_lock_calls;
    assert(pthread_mutex_lock(&rsc_lock) == 0);
    rsc_holder = pthread_self();
    rsc_locked = true;
}

static void host_rsc_unlock(void *)
{
    assert(rsc_locked);
    rsc_locked = false;
    ++rsc_unlock_calls;
    assert(pthread_mutex_unlock(&rsc_lock) == 0);
}

static unsigned host_rsc_have_lock(void *)
{
    ++rsc_have_calls;
    /* acquire performs pre/post checks (1,2), bind checks at 3 and release at
     * 4.  Fault one owner check to prove the keyboard cannot ignore failure. */
    const char *fault = std::getenv("YUDI_KB_HOST_FAULT");
    if (fault && !std::strcmp(fault, "bind") && rsc_have_calls == 3) return 0;
    if (fault && !std::strcmp(fault, "release") && rsc_have_calls == 4) return 0;
    return rsc_locked && pthread_equal(rsc_holder, pthread_self());
}

extern "C" int yudi_rsc_platform_lock_alloc(YudiIccRuntimeOps *ops)
{
    if (!ops) return YUDI_IL_ERR_INPUT;
    ops->context = nullptr;
    ops->lock = host_rsc_lock;
    ops->unlock = host_rsc_unlock;
    ops->have_lock = host_rsc_have_lock;
    return YUDI_IL_OK;
}

extern "C" uint32_t yudi_keyboard_host_initial_sequence(void)
{
    return initial_sequence;
}

extern "C" void yudi_keyboard_host_record(char kind, uint32_t offset, uint32_t value)
{
    ops.push_back({kind, offset, value});
    if (kind == 'R') ++reads;
}

extern "C" uint32_t yudi_keyboard_host_read(uint32_t offset, uint32_t value)
{
    if (std::getenv("YUDI_KB_HOST_ALL_BUSY")) {
        for (unsigned tcs = 0; tcs < 3; ++tcs)
            if (offset == 0xd00 + tcs * 0x2a0 + 0x14)
                return value | (1u << 24);
    }
    if (!timeout_mode && offset == 0xd00 + 0x3c)
        return value | (1u << 16) | (1u << 8);
    return value;
}

extern "C" void yudi_keyboard_host_delay(uint32_t us)
{
    delays.push_back(us);
}

extern "C" void IOLog(const char *fmt, ...)
{
    char buffer[8192];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buffer, sizeof(buffer), fmt, ap);
    va_end(ap);
    if (std::strstr(buffer, "yudi-icc-writer ")) {
        ++writer_calls;
        if (std::getenv("YUDI_KB_HOST_INTERLEAVE")) {
            const char *noise =
                "void CoreAnalyticsHub::messageClients of 1 available events\n";
            std::fputs(noise, stdout);
            logs.emplace_back(noise);
        }
        const char *open = std::strchr(buffer, '{');
        if (!open || buffer[strlen(buffer) - 1] != '\n' ||
            buffer[strlen(buffer) - 2] != '}') ++writer_bad_calls;
    }
    std::fputs(buffer, stdout);
    logs.emplace_back(buffer);
}

extern "C" void IODelay(uint32_t us) { yudi_keyboard_host_delay(us); }
extern "C" void IOSleep(uint32_t) {}

struct IOMemoryMap {
    void *address;
    void *getVirtualAddress() const { return address; }
    void release() {}
};

struct IODeviceMemory {
    static inline unsigned char words[0x10000];
    void release() {}
    static IODeviceMemory *withRange(uint64_t, uint64_t size)
    {
        static IODeviceMemory memory;
        return size == sizeof(words) ? &memory : nullptr;
    }
    IOMemoryMap *map(unsigned)
    {
        static IOMemoryMap map;
        map.address = words;
        return &map;
    }
};

/* The production helpers call these through the volatile window. Intercepting
 * every access at this macro would be invasive, so the host provides a small
 * link-time wrapper via the macros below only in the test compilation unit. */
extern "C" int yudi_keyboard_writer_test_main(void);

int main(int argc, char **argv)
{
    if (argc != 3) return 2;
    timeout_mode = !std::strcmp(argv[1], "timeout");
    if (!std::strcmp(argv[1], "wrap")) initial_sequence = UINT32_MAX - 2;
    if (!std::strcmp(argv[1], "badsession"))
        std::strcpy(bootsessionuuid_string, "bad");
    setenv("yudi-kb-rpmh-trace", argv[2], 1);
    if (const char *lock = getenv("YUDI_KB_HOST_LOCK"))
        setenv("yudi-rsc-lock", lock, 1);
    setenv("YUDI_KB_TEST_MODE", argv[1], 1);
    int rc = yudi_keyboard_writer_test_main();
    if (!std::strcmp(argv[1], "timeout") || !std::strcmp(argv[1], "wrap"))
        rc = 0; /* expected fault injection / exhaustion scenario */
    std::fprintf(stderr, "HARNESS_RC=%d\n", rc);
    std::string json = "{\"mmio\":[";
    for (size_t i = 0; i < ops.size(); ++i) {
        char item[128];
        std::snprintf(item, sizeof(item), "%s{\"kind\":\"%c\",\"offset\":%u,\"value\":%u}",
                      i ? "," : "", ops[i].kind, ops[i].offset, ops[i].value);
        json += item;
    }
    json += "],\"delays\":[";
    for (size_t i = 0; i < delays.size(); ++i) {
        char item[32];
        std::snprintf(item, sizeof(item), "%s%u", i ? "," : "", delays[i]);
        json += item;
    }
    json += "],\"writer_calls\":" + std::to_string(writer_calls);
    json += ",\"writer_bad_calls\":" + std::to_string(writer_bad_calls);
    json += ",\"rsc_lock_calls\":" + std::to_string(rsc_lock_calls);
    json += ",\"rsc_unlock_calls\":" + std::to_string(rsc_unlock_calls);
    json += ",\"rsc_locked\":" + std::to_string(rsc_locked);
    const YudiIccRuntime *runtime = yudi_rsc_runtime_snapshot();
    json += ",\"rsc_init_state\":" + std::to_string(yudi_rsc_runtime_init_state());
    json += ",\"same_drv_unregistered_writers\":" +
            std::to_string(yudi_rsc_runtime_same_drv_unregistered_count());
    json += ",\"lease_state\":" + std::to_string(runtime->state);
    json += ",\"lease_releases\":" + std::to_string(runtime->release_count);
    json += ",\"lease_retained\":" + std::to_string(runtime->retained_count);
    json += ",\"lease_failed\":" + std::to_string(runtime->failed_acquire);
    YudiRscRegistrySnapshot registry = {};
    const int registry_rc = yudi_rsc_runtime_registry_snapshot(&registry);
    json += ",\"registry_rc\":" + std::to_string(registry_rc);
    json += ",\"keyboard_registered\":" + std::to_string(
        registry.writers[YUDI_RSC_WRITER_KEYBOARD - 1].registered);
    json += ",\"keyboard_same\":" + std::to_string(
        registry.writers[YUDI_RSC_WRITER_KEYBOARD - 1].same_lock);
    json += ",\"power_registered\":" + std::to_string(
        registry.writers[YUDI_RSC_WRITER_GPU_POWER - 1].registered);
    json += ",\"power_same\":" + std::to_string(
        registry.writers[YUDI_RSC_WRITER_GPU_POWER - 1].same_lock);
    json += ",\"clock_registered\":" + std::to_string(
        registry.writers[YUDI_RSC_WRITER_GPU_CLOCK - 1].registered);
    json += ",\"clock_same\":" + std::to_string(
        registry.writers[YUDI_RSC_WRITER_GPU_CLOCK - 1].same_lock);
    json += ",\"last_release_owner\":" +
            std::to_string(registry.last_release_owner);
    json += ",\"last_release_tcs\":" +
            std::to_string(registry.last_release_tcs);
    json += ",\"last_release_cleanup\":" +
            std::to_string(registry.last_release_cleanup_complete);
    json += ",\"last_release_rc\":" +
            std::to_string(registry.last_release_rc);
    json += ",\"legacy\":";
    unsigned legacy = 0;
    for (const auto &line : logs)
        if (line.find("yudi-keyboard: rpmh ") != std::string::npos) ++legacy;
    json += std::to_string(legacy);
    json += ",\"stdout\":";
    std::string all;
    for (const auto &line : logs) all += line;
    /* Minimal JSON string escaping for captured output. */
    json += "\"";
    for (unsigned char c : all) {
        if (c == '\"' || c == '\\') { json += '\\'; json += char(c); }
        else if (c == '\n') json += "\\n";
        else if (c == '\r') json += "\\r";
        else if (c == '\t') json += "\\t";
        else if (c >= 0x20) json += char(c);
    }
    json += "\"}";
    std::fprintf(stderr, "HARNESS_JSON=%s\n", json.c_str());
    return 0;
}
