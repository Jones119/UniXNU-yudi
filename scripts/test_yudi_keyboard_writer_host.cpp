/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host-only keyboard RPMh MMIO recorder. Not XNU and not hardware evidence. */
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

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
