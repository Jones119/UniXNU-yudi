/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * ICC/transport release-source binding.  No MMIO, RPMh, SMMU/CP or CM3 access.
 * See the header for the provenance rules this file enforces.
 */
#include "yudi_icc_release_source.h"

#define YUDI_IRS_WRITER_OBSERVATIONS 3u

/* Module-assigned boot generation.  Begins are single-threaded boot-time
 * operations; this counter prevents one source from validating another
 * source's binding even when both use the same plan and session text. */
static uint64_t g_irs_boot_generation;

static void irs_zero(void *destination, unsigned bytes)
{
    unsigned char *p = (unsigned char *)destination;
    for (unsigned i = 0; i < bytes; ++i) p[i] = 0;
}

static void irs_copy(void *destination, const void *source, unsigned bytes)
{
    unsigned char *d = (unsigned char *)destination;
    const unsigned char *s = (const unsigned char *)source;
    for (unsigned i = 0; i < bytes; ++i) d[i] = s[i];
}

static unsigned irs_any_nonzero(const uint8_t *bytes, size_t length)
{
    uint8_t bits = 0;
    for (size_t i = 0; i < length; ++i) bits |= bytes[i];
    return bits != 0;
}

static unsigned irs_same(const uint8_t *a, const uint8_t *b, size_t length)
{
    uint8_t diff = 0;
    for (size_t i = 0; i < length; ++i) diff |= (uint8_t)(a[i] ^ b[i]);
    return diff == 0;
}

/* ------------------------------------------------------------------ */
/* SHA-256 (FIPS 180-4), implemented here so the module is freestanding. */
/* ------------------------------------------------------------------ */

typedef struct {
    uint32_t state[8];
    uint64_t bits;
    uint8_t block[64];
    size_t used;
} IrsSha256;

static const uint32_t irs_sha_k[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
    0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
    0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
    0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

static uint32_t irs_rotr(uint32_t value, unsigned shift)
{
    return (value >> shift) | (value << (32u - shift));
}

static void irs_sha_compress(IrsSha256 *c, const uint8_t *p)
{
    uint32_t w[64];
    uint32_t a, b, d, e, f, g, h, cc;
    for (unsigned i = 0; i < 16; ++i) {
        w[i] = ((uint32_t)p[i * 4] << 24) | ((uint32_t)p[i * 4 + 1] << 16) |
               ((uint32_t)p[i * 4 + 2] << 8) | (uint32_t)p[i * 4 + 3];
    }
    for (unsigned i = 16; i < 64; ++i) {
        uint32_t s0 = irs_rotr(w[i - 15], 7) ^ irs_rotr(w[i - 15], 18) ^
                      (w[i - 15] >> 3);
        uint32_t s1 = irs_rotr(w[i - 2], 17) ^ irs_rotr(w[i - 2], 19) ^
                      (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    a = c->state[0];
    b = c->state[1];
    cc = c->state[2];
    d = c->state[3];
    e = c->state[4];
    f = c->state[5];
    g = c->state[6];
    h = c->state[7];
    for (unsigned i = 0; i < 64; ++i) {
        uint32_t s1 = irs_rotr(e, 6) ^ irs_rotr(e, 11) ^ irs_rotr(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + s1 + ch + irs_sha_k[i] + w[i];
        uint32_t s0 = irs_rotr(a, 2) ^ irs_rotr(a, 13) ^ irs_rotr(a, 22);
        uint32_t maj = (a & b) ^ (a & cc) ^ (b & cc);
        uint32_t t2 = s0 + maj;
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = cc;
        cc = b;
        b = a;
        a = t1 + t2;
    }
    c->state[0] += a;
    c->state[1] += b;
    c->state[2] += cc;
    c->state[3] += d;
    c->state[4] += e;
    c->state[5] += f;
    c->state[6] += g;
    c->state[7] += h;
}

static void irs_sha_init(IrsSha256 *c)
{
    static const uint32_t initial[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
    };
    for (unsigned i = 0; i < 8; ++i) c->state[i] = initial[i];
    c->bits = 0;
    c->used = 0;
}

static void irs_sha_update(IrsSha256 *c, const uint8_t *p, size_t length)
{
    c->bits += (uint64_t)length * 8u;
    while (length) {
        size_t take = sizeof(c->block) - c->used;
        if (take > length) take = length;
        for (size_t i = 0; i < take; ++i) c->block[c->used + i] = p[i];
        c->used += take;
        p += take;
        length -= take;
        if (c->used == sizeof(c->block)) {
            irs_sha_compress(c, c->block);
            c->used = 0;
        }
    }
}

static void irs_sha_raw(IrsSha256 *c, uint8_t byte)
{
    c->block[c->used++] = byte;
    if (c->used == sizeof(c->block)) {
        irs_sha_compress(c, c->block);
        c->used = 0;
    }
}

static void irs_sha_final(IrsSha256 *c, uint8_t out[YUDI_IRS_HASH_BYTES])
{
    uint64_t bits = c->bits;
    irs_sha_raw(c, 0x80u);
    while (c->used != 56u) irs_sha_raw(c, 0u);
    for (unsigned i = 0; i < 8; ++i)
        irs_sha_raw(c, (uint8_t)(bits >> (56u - i * 8u)));
    for (unsigned word = 0; word < 8; ++word) {
        out[word * 4] = (uint8_t)(c->state[word] >> 24);
        out[word * 4 + 1] = (uint8_t)(c->state[word] >> 16);
        out[word * 4 + 2] = (uint8_t)(c->state[word] >> 8);
        out[word * 4 + 3] = (uint8_t)c->state[word];
    }
}

int yudi_irs_digest(const void *bytes, size_t length,
                    uint8_t out[YUDI_IRS_HASH_BYTES])
{
    IrsSha256 sha;
    if (!out || (!bytes && length)) return YUDI_IRS_ERR_INPUT;
    irs_sha_init(&sha);
    if (length) irs_sha_update(&sha, (const uint8_t *)bytes, length);
    irs_sha_final(&sha, out);
    return YUDI_IRS_OK;
}

/* ------------------------------------------------------------------ */
/* Canonical little-endian writers.                                   */
/* ------------------------------------------------------------------ */

typedef struct {
    uint8_t *buf;
    size_t cap;
    size_t len;
    unsigned ok;
} IrsWriter;

static void iw_bytes(IrsWriter *w, const void *source, size_t length)
{
    const uint8_t *p = (const uint8_t *)source;
    if (!w->ok || length > w->cap - w->len) {
        w->ok = 0;
        return;
    }
    for (size_t i = 0; i < length; ++i) w->buf[w->len + i] = p[i];
    w->len += length;
}

static void iw_u32(IrsWriter *w, uint32_t value)
{
    uint8_t bytes[4];
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
    bytes[2] = (uint8_t)(value >> 16);
    bytes[3] = (uint8_t)(value >> 24);
    iw_bytes(w, bytes, sizeof(bytes));
}

static void iw_u64(IrsWriter *w, uint64_t value)
{
    uint8_t bytes[8];
    for (unsigned i = 0; i < 8; ++i) bytes[i] = (uint8_t)(value >> (i * 8u));
    iw_bytes(w, bytes, sizeof(bytes));
}

static uint64_t irs_seal_from(const uint8_t *bytes, size_t length)
{
    uint8_t digest[YUDI_IRS_HASH_BYTES];
    uint64_t value = 0;
    (void)yudi_irs_digest(bytes, length, digest);
    for (unsigned i = 0; i < 8; ++i)
        value |= (uint64_t)digest[i] << (56u - i * 8u);
    return value ? value : 1u;
}

/* 24 bytes of scalar geometry plus 20 bytes per command. */
static int irs_plan_digest(const YudiIccReleasePlanSource *plan,
                           uint8_t out[YUDI_IRS_HASH_BYTES])
{
    uint8_t serialized[24u + 20u * YUDI_IRS_MAX_COMMANDS];
    IrsWriter w;
    w.buf = serialized;
    w.cap = sizeof(serialized);
    w.len = 0;
    w.ok = 1;
    iw_u32(&w, plan->domain);
    iw_u32(&w, plan->drv);
    iw_u32(&w, plan->tcs);
    iw_u32(&w, plan->topology_revision);
    iw_u32(&w, plan->cmd_db_revision);
    iw_u32(&w, plan->command_count);
    for (uint32_t i = 0; i < plan->command_count; ++i) {
        iw_u32(&w, plan->commands[i].tcs);
        iw_u32(&w, plan->commands[i].slot);
        iw_u32(&w, plan->commands[i].msgid);
        iw_u32(&w, plan->commands[i].address);
        iw_u32(&w, plan->commands[i].data);
    }
    if (!w.ok) return YUDI_IRS_ERR_INPUT;
    return yudi_irs_digest(serialized, w.len, out);
}

static uint64_t irs_authority_seal(const YudiIccReleaseSource *s)
{
    uint8_t serialized[256];
    IrsWriter w;
    w.buf = serialized;
    w.cap = sizeof(serialized);
    w.len = 0;
    w.ok = 1;
    iw_bytes(&w, s->boot_session, sizeof(s->boot_session));
    iw_u64(&w, s->boot_session_generation);
    iw_u32(&w, s->domain);
    iw_u32(&w, s->drv);
    iw_u32(&w, s->tcs);
    iw_u32(&w, s->topology_revision);
    iw_u32(&w, s->cmd_db_revision);
    iw_u64(&w, s->software_ledger_generation);
    iw_bytes(&w, s->plan_hash, sizeof(s->plan_hash));
    iw_bytes(&w, s->topology_hash, sizeof(s->topology_hash));
    iw_bytes(&w, s->cmd_db_hash, sizeof(s->cmd_db_hash));
    return w.ok ? irs_seal_from(serialized, w.len) : 0;
}

static void iw_binding_fields(IrsWriter *w,
                              const YudiIccReleaseBinding *b)
{
    iw_u32(w, b->struct_version);
    iw_u32(w, b->struct_size);
    iw_bytes(w, b->boot_session, sizeof(b->boot_session));
    iw_u64(w, b->boot_session_generation);
    iw_u64(w, b->read_sequence);
    iw_u64(w, b->software_ledger_generation);
    iw_u64(w, b->observed_software_generation);
    iw_u64(w, b->generation_before);
    iw_u64(w, b->generation_after);
    iw_u32(w, b->topology_revision);
    iw_u32(w, b->cmd_db_revision);
    iw_bytes(w, b->plan_hash, sizeof(b->plan_hash));
    iw_bytes(w, b->topology_hash, sizeof(b->topology_hash));
    iw_bytes(w, b->cmd_db_hash, sizeof(b->cmd_db_hash));
    iw_u64(w, b->lease_id);
    iw_u64(w, b->owner_id);
    iw_u32(w, b->tcs);
    iw_u32(w, b->domain);
    iw_u32(w, b->drv);
    iw_u32(w, b->lease_state);
    iw_u32(w, b->transport_state);
    iw_u32(w, b->ddr_state);
    iw_u32(w, b->cleanup_state);
    iw_u32(w, b->source_kind);
    iw_u32(w, b->backend);
    iw_u32(w, b->submission);
    iw_u32(w, b->writer_registry_verified);
    iw_u32(w, b->same_drv_unregistered_writers);
    iw_u32(w, b->registered_writers_lock_bound);
    iw_u32(w, b->other_writers_state);
    iw_u32(w, b->global_owner);
    iw_u32(w, b->cross_voter_order);
    iw_u32(w, b->authenticated);
    iw_u32(w, b->host_only);
    iw_u32(w, b->retained);
    iw_u32(w, b->partial_seen);
    iw_u32(w, b->generation_changed);
    iw_u32(w, b->command_count);
}

static uint64_t irs_binding_seal(const YudiIccReleaseSource *s,
                                 const YudiIccReleaseBinding *b)
{
    uint8_t serialized[512];
    IrsWriter w;
    w.buf = serialized;
    w.cap = sizeof(serialized);
    w.len = 0;
    w.ok = 1;
    iw_u64(&w, s->authority_seal);
    iw_u64(&w, s->observation_serial);
    iw_binding_fields(&w, b);
    return w.ok ? irs_seal_from(serialized, w.len) : 0;
}

static uint64_t irs_expected_seal(const YudiIccReleaseSource *s,
                                  const YudiIccReleaseExpected *e)
{
    uint8_t serialized[256];
    IrsWriter w;
    w.buf = serialized;
    w.cap = sizeof(serialized);
    w.len = 0;
    w.ok = 1;
    iw_u64(&w, s->authority_seal);
    iw_u32(&w, e->struct_version);
    iw_u32(&w, e->struct_size);
    iw_bytes(&w, e->boot_session, sizeof(e->boot_session));
    iw_u64(&w, e->boot_session_generation);
    iw_u64(&w, e->minimum_read_sequence);
    iw_u64(&w, e->software_ledger_generation);
    iw_u32(&w, e->topology_revision);
    iw_u32(&w, e->cmd_db_revision);
    iw_bytes(&w, e->plan_hash, sizeof(e->plan_hash));
    iw_bytes(&w, e->topology_hash, sizeof(e->topology_hash));
    iw_bytes(&w, e->cmd_db_hash, sizeof(e->cmd_db_hash));
    return w.ok ? irs_seal_from(serialized, w.len) : 0;
}

/* ------------------------------------------------------------------ */
/* Public state machine.                                              */
/* ------------------------------------------------------------------ */

int yudi_irs_begin(YudiIccReleaseSource *source,
                   const uint8_t boot_session[YUDI_IRS_SESSION_BYTES])
{
    uint64_t generation;
    if (!source || !boot_session) return YUDI_IRS_ERR_INPUT;
    if (source->magic == YUDI_IRS_MAGIC) return YUDI_IRS_ERR_STATE;
    if (!irs_any_nonzero(boot_session, YUDI_IRS_SESSION_BYTES))
        return YUDI_IRS_ERR_SESSION;
    irs_zero(source, sizeof(*source));
    irs_copy(source->boot_session, boot_session, sizeof(source->boot_session));
    generation = ++g_irs_boot_generation;
    if (!generation) generation = ++g_irs_boot_generation;
    source->boot_session_generation = generation;
    source->magic = YUDI_IRS_MAGIC;
    source->initialized = 1;
    return YUDI_IRS_OK;
}

static int plan_valid(const YudiIccReleasePlanSource *plan)
{
    if (!plan || !plan->topology_revision || !plan->cmd_db_revision ||
        !plan->software_ledger_generation)
        return 0;
    if (plan->command_count == 0 ||
        plan->command_count > YUDI_IRS_MAX_COMMANDS)
        return 0;
    if (!plan->topology_snapshot || !plan->topology_bytes ||
        !plan->cmd_db_snapshot || !plan->cmd_db_bytes)
        return 0;
    if (!irs_any_nonzero(plan->topology_snapshot, plan->topology_bytes) ||
        !irs_any_nonzero(plan->cmd_db_snapshot, plan->cmd_db_bytes))
        return 0;
    for (uint32_t i = 0; i < plan->command_count; ++i) {
        const YudiIccLeaseCommand *cmd = &plan->commands[i];
        if (cmd->tcs != plan->tcs || cmd->slot != 0) return 0;
        if (!(cmd->msgid | cmd->address | cmd->data)) return 0;
    }
    return 1;
}

int yudi_irs_install_plan(YudiIccReleaseSource *source,
                          const YudiIccReleasePlanSource *plan)
{
    uint8_t plan_hash[YUDI_IRS_HASH_BYTES];
    uint8_t topology_hash[YUDI_IRS_HASH_BYTES];
    uint8_t cmd_db_hash[YUDI_IRS_HASH_BYTES];
    if (!source || !plan) return YUDI_IRS_ERR_INPUT;
    if (source->magic != YUDI_IRS_MAGIC || !source->initialized)
        return YUDI_IRS_ERR_STATE;
    if (source->read_seen || source->execute_started)
        return YUDI_IRS_ERR_STATE;
    if (plan->source_kind != YUDI_IRS_SOURCE_PLATFORM_SNAPSHOT) {
        if (plan->source_kind == YUDI_IRS_SOURCE_CALLER_COPY)
            ++source->rejected_caller_sources;
        return YUDI_IRS_ERR_SOURCE;
    }
    if (!plan_valid(plan)) {
        if (!plan->topology_revision || !plan->cmd_db_revision ||
            !plan->topology_snapshot || !plan->cmd_db_snapshot)
            return YUDI_IRS_ERR_TOPOLOGY;
        return YUDI_IRS_ERR_INPUT;
    }
    if (irs_plan_digest(plan, plan_hash) != YUDI_IRS_OK ||
        yudi_irs_digest(plan->topology_snapshot, plan->topology_bytes,
                        topology_hash) != YUDI_IRS_OK ||
        yudi_irs_digest(plan->cmd_db_snapshot, plan->cmd_db_bytes,
                        cmd_db_hash) != YUDI_IRS_OK)
        return YUDI_IRS_ERR_INPUT;
    if (!irs_any_nonzero(plan_hash, sizeof(plan_hash)) ||
        !irs_any_nonzero(topology_hash, sizeof(topology_hash)) ||
        !irs_any_nonzero(cmd_db_hash, sizeof(cmd_db_hash)))
        return YUDI_IRS_ERR_TOPOLOGY;

    source->domain = plan->domain;
    source->drv = plan->drv;
    source->tcs = plan->tcs;
    source->topology_revision = plan->topology_revision;
    source->cmd_db_revision = plan->cmd_db_revision;
    source->software_ledger_generation = plan->software_ledger_generation;
    source->command_count = plan->command_count;
    irs_copy(source->commands, plan->commands,
             (unsigned)(sizeof(plan->commands[0]) * plan->command_count));
    irs_copy(source->plan_hash, plan_hash, sizeof(plan_hash));
    irs_copy(source->topology_hash, topology_hash, sizeof(topology_hash));
    irs_copy(source->cmd_db_hash, cmd_db_hash, sizeof(cmd_db_hash));
    source->authority_seal = irs_authority_seal(source);
    source->plan_installed = 1;
    return source->authority_seal ? YUDI_IRS_OK : YUDI_IRS_ERR_TOPOLOGY;
}

int yudi_irs_observe_read(YudiIccReleaseSource *source, uint64_t sequence,
                          uint64_t ledger_generation,
                          uint64_t observed_generation)
{
    if (!source) return YUDI_IRS_ERR_INPUT;
    if (source->magic != YUDI_IRS_MAGIC || !source->plan_installed)
        return YUDI_IRS_ERR_STATE;
    if (source->execute_started) return YUDI_IRS_ERR_STATE;
    if (!ledger_generation || ledger_generation != observed_generation ||
        ledger_generation != source->software_ledger_generation)
        return YUDI_IRS_ERR_GENERATION;
    if (!sequence) return YUDI_IRS_ERR_SEQUENCE;
    if (source->read_seen && sequence <= source->last_read_sequence)
        return YUDI_IRS_ERR_SEQUENCE;
    if (!source->read_seen) source->first_read_sequence = sequence;
    source->last_read_sequence = sequence;
    source->observed_software_generation = observed_generation;
    source->read_seen = 1;
    return YUDI_IRS_OK;
}

int yudi_irs_expected(const YudiIccReleaseSource *source,
                      YudiIccReleaseExpected *out)
{
    YudiIccReleaseExpected expected;
    if (!source || !out) return YUDI_IRS_ERR_INPUT;
    if (source->magic != YUDI_IRS_MAGIC || !source->plan_installed ||
        !source->read_seen)
        return YUDI_IRS_ERR_STATE;
    irs_zero(&expected, sizeof(expected));
    expected.struct_version = YUDI_IRS_VERSION;
    expected.struct_size = (uint32_t)sizeof(expected);
    irs_copy(expected.boot_session, source->boot_session,
             sizeof(expected.boot_session));
    expected.boot_session_generation = source->boot_session_generation;
    expected.minimum_read_sequence = source->first_read_sequence;
    expected.software_ledger_generation = source->software_ledger_generation;
    expected.topology_revision = source->topology_revision;
    expected.cmd_db_revision = source->cmd_db_revision;
    irs_copy(expected.plan_hash, source->plan_hash, sizeof(expected.plan_hash));
    irs_copy(expected.topology_hash, source->topology_hash,
             sizeof(expected.topology_hash));
    irs_copy(expected.cmd_db_hash, source->cmd_db_hash,
             sizeof(expected.cmd_db_hash));
    expected.authority_seal = irs_expected_seal(source, &expected);
    if (!expected.authority_seal) return YUDI_IRS_ERR_SEAL;
    irs_copy(out, &expected, sizeof(expected));
    return YUDI_IRS_OK;
}

int yudi_irs_expected_validate(const YudiIccReleaseSource *source,
                               const YudiIccReleaseExpected *expected)
{
    if (!source || !expected) return YUDI_IRS_ERR_INPUT;
    if (source->magic != YUDI_IRS_MAGIC || !source->plan_installed)
        return YUDI_IRS_ERR_STATE;
    if (expected->struct_version != YUDI_IRS_VERSION ||
        expected->struct_size != sizeof(*expected))
        return YUDI_IRS_ERR_INPUT;
    if (!irs_same(expected->boot_session, source->boot_session,
                  sizeof(expected->boot_session)) ||
        expected->boot_session_generation != source->boot_session_generation)
        return YUDI_IRS_ERR_SESSION;
    if (!expected->authority_seal ||
        expected->authority_seal != irs_expected_seal(source, expected))
        return YUDI_IRS_ERR_SEAL;
    return YUDI_IRS_OK;
}

int yudi_irs_attach_transport(YudiIccReleaseSource *source,
                              const YudiIccReleaseTransportOps *ops)
{
    if (!source || !ops) return YUDI_IRS_ERR_INPUT;
    if (source->magic != YUDI_IRS_MAGIC || !source->initialized)
        return YUDI_IRS_ERR_STATE;
    if (source->transport_attached || source->execute_started)
        return YUDI_IRS_ERR_STATE;
    if (ops->backend == YUDI_IRS_BACKEND_REAL_RPMH)
        return YUDI_IRS_ERR_UNSUPPORTED;
    if (ops->backend != YUDI_IRS_BACKEND_FAKE_HOST || !ops->execute)
        return YUDI_IRS_ERR_INPUT;
    source->transport = *ops;
    source->transport_attached = 1;
    return YUDI_IRS_OK;
}

static int writers_current(const YudiRscRegistrySnapshot *writers)
{
    if (!writers) return 0;
    if (writers->init_state != YUDI_RSC_RUNTIME_READY ||
        writers->unregistered_known_writers != 0)
        return 0;
    for (unsigned i = 0; i < YUDI_IRS_WRITER_OBSERVATIONS; ++i) {
        if (!writers->writers[i].registered || !writers->writers[i].same_lock)
            return 0;
        if (writers->writers[i].drv != YUDI_RSC_DRV_APPS) return 0;
    }
    return 1;
}

static int lease_current(const YudiIccReleaseSource *source,
                         const YudiIccRuntime *runtime, uint64_t now)
{
    if (!runtime) return 0;
    if (!runtime->initialized ||
        runtime->purpose != YUDI_IL_PURPOSE_ICC_TRANSPORT_EVIDENCE)
        return 0;
    if (runtime->state != YUDI_IL_LEASE_HELD) return 0;
    if (!runtime->lease_id || !runtime->owner_id) return 0;
    if (runtime->drv != source->drv || runtime->tcs != source->tcs) return 0;
    if (!irs_same(runtime->session, source->boot_session,
                  sizeof(runtime->session)))
        return 0;
    if (runtime->software_generation != source->software_ledger_generation ||
        !runtime->transaction_hash)
        return 0;
    if (!now || !runtime->expires_at || runtime->expires_at == UINT64_MAX ||
        now >= runtime->expires_at)
        return 0;
    return 1;
}

static void arrived_binding(const YudiIccReleaseSource *source,
                            const YudiIccRuntime *runtime,
                            const YudiRscRegistrySnapshot *writers,
                            const YudiIccReleaseExecuteResult *result,
                            uint32_t transport_state, uint32_t ddr_state,
                            uint32_t cleanup_state, unsigned retained,
                            unsigned partial_seen, unsigned generation_changed,
                            YudiIccReleaseBinding *b)
{
    irs_zero(b, sizeof(*b));
    b->struct_version = YUDI_IRS_VERSION;
    b->struct_size = (uint32_t)sizeof(*b);
    irs_copy(b->boot_session, source->boot_session, sizeof(b->boot_session));
    b->boot_session_generation = source->boot_session_generation;
    b->read_sequence = source->last_read_sequence;
    b->software_ledger_generation = source->software_ledger_generation;
    b->observed_software_generation = source->observed_software_generation;
    b->generation_before = runtime->software_generation;
    b->generation_after = result->generation_after;
    b->topology_revision = source->topology_revision;
    b->cmd_db_revision = source->cmd_db_revision;
    irs_copy(b->plan_hash, source->plan_hash, sizeof(b->plan_hash));
    irs_copy(b->topology_hash, source->topology_hash, sizeof(b->topology_hash));
    irs_copy(b->cmd_db_hash, source->cmd_db_hash, sizeof(b->cmd_db_hash));
    b->lease_id = runtime->lease_id;
    b->owner_id = runtime->owner_id;
    b->tcs = source->tcs;
    b->domain = source->domain;
    b->drv = source->drv;
    b->lease_state = (uint32_t)runtime->state;
    b->transport_state = transport_state;
    b->ddr_state = ddr_state;
    b->cleanup_state = cleanup_state;
    b->source_kind = YUDI_IRS_SOURCE_PLATFORM_SNAPSHOT;
    b->backend = source->transport.backend;
    b->submission = result->submission;
    b->writer_registry_verified = 1;
    b->same_drv_unregistered_writers = writers->unregistered_known_writers;
    b->registered_writers_lock_bound = 1;
    /* The shared registry covers known XNU writers only. */
    b->other_writers_state = YUDI_IRS_OTHER_WRITERS_PRESENT;
    b->global_owner = 0;
    b->cross_voter_order = 0;
    /* No authenticated transport adapter exists in this round. */
    b->authenticated = 0;
    b->host_only = source->transport.backend == YUDI_IRS_BACKEND_FAKE_HOST;
    b->retained = retained ? 1u : 0u;
    b->partial_seen = partial_seen ? 1u : 0u;
    b->generation_changed = generation_changed ? 1u : 0u;
    b->command_count = source->command_count;
}

static int classify(const YudiIccReleaseSource *source,
                    const YudiIccReleaseExecuteResult *result,
                    int adapter_rc, uint32_t *transport_state,
                    uint32_t *ddr_state, uint32_t *cleanup_state,
                    unsigned *retained, unsigned *partial_seen,
                    unsigned *generation_changed)
{
    uint32_t submission = result->submission;
    int transport_rc = result->transport_rc ? result->transport_rc
                                            : adapter_rc;
    unsigned cleanup_ok = result->cleanup_complete == 1 &&
                          result->cleanup_rc == 0;
    unsigned complete_ok = result->complete == 1 && transport_rc == 0 &&
                           cleanup_ok && adapter_rc == 0;
    unsigned generation_known = result->generation_after != 0;
    unsigned generation_ok =
        result->generation_after == source->software_ledger_generation;
    unsigned protocol = submission > YUDI_IRS_SUBMISSION_SUBMITTED;

    *retained = 0;
    *partial_seen = 0;
    *generation_changed = 0;

    if (submission == YUDI_IRS_SUBMISSION_NOT_SUBMITTED) {
        /* Valid only as a deterministic pre-write rejection. */
        if (result->complete || transport_rc == 0 || result->cleanup_rc)
            protocol = 1;
        if (generation_known && !generation_ok) protocol = 1;
        if (!protocol) {
            *transport_state = YUDI_IRS_TRANSPORT_NOT_RUN;
            *ddr_state = YUDI_IRS_DDR_REJECTED;
            *cleanup_state = YUDI_IRS_CLEANUP_NOT_RUN;
            return YUDI_IRS_OK;
        }
    } else if (submission == YUDI_IRS_SUBMISSION_SUBMITTED && complete_ok &&
               generation_ok && !protocol) {
        *transport_state = YUDI_IRS_TRANSPORT_COMPLETE;
        *ddr_state = YUDI_IRS_DDR_COMPLETE;
        *cleanup_state = YUDI_IRS_CLEANUP_COMPLETE;
        return YUDI_IRS_OK;
    } else if (submission == YUDI_IRS_SUBMISSION_SUBMITTED && !generation_ok) {
        protocol = 1;
    }

    *retained = 1;
    if (submission == YUDI_IRS_SUBMISSION_SUBMITTED && !result->complete)
        *partial_seen = 1;
    if (generation_known && !generation_ok) *generation_changed = 1;

    if (submission == YUDI_IRS_SUBMISSION_UNKNOWN || protocol)
        *transport_state = YUDI_IRS_TRANSPORT_UNKNOWN;
    else if (submission == YUDI_IRS_SUBMISSION_SUBMITTED && !result->complete)
        *transport_state = YUDI_IRS_TRANSPORT_PARTIAL;
    else if (transport_rc != 0)
        *transport_state = YUDI_IRS_TRANSPORT_FAILED;
    else if (!cleanup_ok || !generation_ok)
        *transport_state = YUDI_IRS_TRANSPORT_RETAINED;
    else
        *transport_state = YUDI_IRS_TRANSPORT_UNKNOWN;

    if (*transport_state == YUDI_IRS_TRANSPORT_FAILED)
        *ddr_state = YUDI_IRS_DDR_FAILED;
    else
        *ddr_state = YUDI_IRS_DDR_UNKNOWN;

    if (cleanup_ok)
        *cleanup_state = YUDI_IRS_CLEANUP_COMPLETE;
    else if (result->cleanup_rc)
        *cleanup_state = YUDI_IRS_CLEANUP_FAILED;
    else if (submission == YUDI_IRS_SUBMISSION_SUBMITTED)
        *cleanup_state = YUDI_IRS_CLEANUP_RETAINED;
    else
        *cleanup_state = YUDI_IRS_CLEANUP_UNKNOWN;
    return YUDI_IRS_OK;
}

int yudi_irs_execute(YudiIccReleaseSource *source,
                     const YudiIccRuntime *lease_runtime,
                     const YudiRscRegistrySnapshot *writers, uint64_t now,
                     uint32_t timeout_us, YudiIccReleaseBinding *out)
{
    YudiIccReleaseExecute request;
    YudiIccReleaseExecuteResult result;
    YudiIccReleaseBinding binding;
    uint32_t transport_state, ddr_state, cleanup_state;
    unsigned retained = 0, partial_seen = 0, generation_changed = 0;
    int adapter_rc;
    int rc;

    if (!source || !lease_runtime || !writers || !out)
        return YUDI_IRS_ERR_INPUT;
    irs_zero(out, sizeof(*out));
    if (source->magic != YUDI_IRS_MAGIC || !source->initialized ||
        !source->plan_installed || !source->read_seen ||
        !source->transport_attached)
        return YUDI_IRS_ERR_STATE;
    if (source->retained) return YUDI_IRS_ERR_RETAINED;
    if (source->execute_started) return YUDI_IRS_ERR_STATE;
    if (!writers_current(writers)) return YUDI_IRS_ERR_WRITERS;
    if (!lease_current(source, lease_runtime, now))
        return YUDI_IRS_ERR_RUNTIME;
    if (!timeout_us || timeout_us > YUDI_IRS_MAX_TIMEOUT_US)
        return YUDI_IRS_ERR_INPUT;

    source->execute_started = 1;
    ++source->observation_serial;

    irs_zero(&request, sizeof(request));
    request.timeout_us = timeout_us;
    request.tcs = source->tcs;
    request.command_count = source->command_count;
    request.commands = source->commands;
    irs_copy(request.plan_hash, source->plan_hash, sizeof(request.plan_hash));
    request.lease_id = lease_runtime->lease_id;
    request.owner_id = lease_runtime->owner_id;
    request.software_ledger_generation = source->software_ledger_generation;
    request.read_sequence = source->last_read_sequence;
    request.generation_before = lease_runtime->software_generation;

    irs_zero(&result, sizeof(result));
    adapter_rc = source->transport.execute(source->transport.ctx, &request,
                                           &result);
    source->last_result = result;

    if (classify(source, &result, adapter_rc, &transport_state, &ddr_state,
                 &cleanup_state, &retained, &partial_seen,
                 &generation_changed) != YUDI_IRS_OK)
        return YUDI_IRS_ERR_STATE;

    if (retained) {
        source->retained = 1;
        source->tcs_blocked = 1;
    }
    source->execute_finished = 1;

    arrived_binding(source, lease_runtime, writers, &result, transport_state,
                    ddr_state, cleanup_state, retained, partial_seen,
                    generation_changed, &binding);
    binding.binding_seal = irs_binding_seal(source, &binding);
    if (!binding.binding_seal) return YUDI_IRS_ERR_SEAL;
    irs_copy(&source->binding, &binding, sizeof(binding));
    source->binding_emitted = 1;
    irs_copy(out, &binding, sizeof(binding));

    rc = YUDI_IRS_OK;
    if (retained) rc = YUDI_IRS_ERR_RETAINED;
    return rc;
}

int yudi_irs_binding_validate(const YudiIccReleaseSource *source,
                              const YudiIccReleaseBinding *binding)
{
    if (!source || !binding) return YUDI_IRS_ERR_INPUT;
    if (source->magic != YUDI_IRS_MAGIC || !source->plan_installed ||
        !source->binding_emitted || !source->execute_finished)
        return YUDI_IRS_ERR_STATE;
    if (binding->struct_version != YUDI_IRS_VERSION ||
        binding->struct_size != sizeof(*binding))
        return YUDI_IRS_ERR_INPUT;
    if (!irs_same(binding->boot_session, source->boot_session,
                  sizeof(binding->boot_session)) ||
        binding->boot_session_generation != source->boot_session_generation)
        return YUDI_IRS_ERR_SESSION;
    if (!binding->binding_seal ||
        binding->binding_seal != irs_binding_seal(source, binding))
        return YUDI_IRS_ERR_SEAL;
    return YUDI_IRS_OK;
}

unsigned yudi_irs_release_ready(const YudiIccReleaseSource *source,
                                const YudiIccReleaseBinding *binding)
{
    if (!source || !binding) return 0;
    if (yudi_irs_binding_validate(source, binding) != YUDI_IRS_OK) return 0;
    return binding->authenticated == 1 && binding->host_only == 0 &&
                   binding->transport_state == YUDI_IRS_TRANSPORT_COMPLETE &&
                   binding->ddr_state == YUDI_IRS_DDR_COMPLETE &&
                   binding->cleanup_state == YUDI_IRS_CLEANUP_COMPLETE &&
                   !binding->retained && !binding->partial_seen &&
                   !binding->generation_changed &&
                   binding->writer_registry_verified == 1 &&
                   binding->same_drv_unregistered_writers == 0 &&
                   binding->generation_after == binding->generation_before
               ? 1u
               : 0u;
}
