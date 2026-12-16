/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * ICC/transport release-source binding. No MMIO, RPMh, SMMU/CP or CM3 access.
 * Authoritative state, per-source secrets and the release authorization bit
 * are module-private; the public handle cannot authorize anything.
 */
#include "yudi_icc_release_source.h"

#define YUDI_IRS_WRITER_OBSERVATIONS 3u

typedef struct {
    unsigned used;
    uint64_t cookie;
    uint8_t secret[YUDI_IRS_HASH_BYTES];

    uint8_t boot_session[YUDI_IRS_SESSION_BYTES];
    uint64_t boot_session_generation;

    uint32_t provider_attached;
    YudiIccReleaseSnapshotOps provider;

    uint32_t plan_installed;
    uint32_t domain;
    uint32_t drv;
    uint32_t tcs;
    uint32_t topology_revision;
    uint32_t cmd_db_revision;
    uint64_t software_ledger_generation;
    YudiIccLeaseCommand commands[YUDI_IRS_MAX_COMMANDS];
    uint32_t command_count;
    uint8_t plan_hash[YUDI_IRS_HASH_BYTES];
    uint8_t topology_hash[YUDI_IRS_HASH_BYTES];
    uint8_t cmd_db_hash[YUDI_IRS_HASH_BYTES];
    uint64_t authority_seal;

    uint32_t read_seen;
    uint64_t first_read_sequence;
    uint64_t last_read_sequence;
    uint64_t observed_software_generation;

    uint32_t transport_attached;
    YudiIccReleaseTransportOps transport;

    uint32_t execute_started;
    uint32_t execute_finished;
    uint32_t retained;
    uint32_t tcs_blocked;
    uint64_t observation_serial;
    YudiIccReleaseExecuteResult last_result;

    uint32_t expected_emitted;
    YudiIccReleaseExpected expected;
    uint32_t binding_emitted;
    YudiIccReleaseBinding binding;

    /* Never set by any public API in this round. */
    uint32_t release_authorized;

    uint32_t rejected_caller_sources;
    uint32_t rejected_seals;
} IrsSlot;

typedef struct {
    uint32_t drv;
    uint32_t tcs;
} IrsBlockedTcs;

static IrsSlot g_irs_slots[YUDI_IRS_MAX_SOURCES];
static IrsBlockedTcs g_irs_blocked[YUDI_IRS_MAX_SOURCES];
static unsigned g_irs_blocked_count;
static uint64_t g_irs_cookie;
static uint64_t g_irs_boot_generation;
static uint32_t g_irs_provider_calls;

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

static unsigned irs_same(const void *a, const void *b, unsigned bytes)
{
    const unsigned char *pa = (const unsigned char *)a;
    const unsigned char *pb = (const unsigned char *)b;
    unsigned char diff = 0;
    for (unsigned i = 0; i < bytes; ++i) diff |= (unsigned char)(pa[i] ^ pb[i]);
    return diff == 0;
}

static unsigned irs_any_nonzero(const uint8_t *bytes, size_t length)
{
    uint8_t bits = 0;
    for (size_t i = 0; i < length; ++i) bits |= bytes[i];
    return bits != 0;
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

static uint64_t irs_authority_seal(const IrsSlot *s)
{
    uint8_t serialized[320];
    IrsWriter w;
    w.buf = serialized;
    w.cap = sizeof(serialized);
    w.len = 0;
    w.ok = 1;
    iw_bytes(&w, s->secret, sizeof(s->secret));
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

static uint64_t irs_binding_seal(const IrsSlot *s,
                                 const YudiIccReleaseBinding *b)
{
    uint8_t serialized[512];
    IrsWriter w;
    w.buf = serialized;
    w.cap = sizeof(serialized);
    w.len = 0;
    w.ok = 1;
    iw_bytes(&w, s->secret, sizeof(s->secret));
    iw_u64(&w, s->authority_seal);
    iw_u64(&w, s->observation_serial);
    iw_binding_fields(&w, b);
    return w.ok ? irs_seal_from(serialized, w.len) : 0;
}

static uint64_t irs_expected_seal(const IrsSlot *s,
                                  const YudiIccReleaseExpected *e)
{
    uint8_t serialized[320];
    IrsWriter w;
    w.buf = serialized;
    w.cap = sizeof(serialized);
    w.len = 0;
    w.ok = 1;
    iw_bytes(&w, s->secret, sizeof(s->secret));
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

static int irs_plan_transaction(const IrsSlot *s, uint64_t lease_id,
                                uint64_t *out)
{
    uint8_t serialized[192];
    IrsWriter w;
    if (!out || !lease_id) return YUDI_IRS_ERR_INPUT;
    w.buf = serialized;
    w.cap = sizeof(serialized);
    w.len = 0;
    w.ok = 1;
    iw_bytes(&w, s->secret, sizeof(s->secret));
    iw_u64(&w, s->authority_seal);
    iw_bytes(&w, s->plan_hash, sizeof(s->plan_hash));
    iw_u32(&w, s->domain);
    iw_u32(&w, s->drv);
    iw_u32(&w, s->tcs);
    iw_u64(&w, s->software_ledger_generation);
    iw_u64(&w, lease_id);
    if (!w.ok) return YUDI_IRS_ERR_STATE;
    *out = irs_seal_from(serialized, w.len);
    return YUDI_IRS_OK;
}

/* ------------------------------------------------------------------ */
/* Private slot and boot-state lookup.                                */
/* ------------------------------------------------------------------ */

static IrsSlot *irs_slot(const YudiIccReleaseSource *source)
{
    IrsSlot *slot;
    if (!source || source->magic != YUDI_IRS_MAGIC ||
        source->slot >= YUDI_IRS_MAX_SOURCES)
        return NULL;
    slot = &g_irs_slots[source->slot];
    if (!slot->used || slot->cookie != source->cookie) return NULL;
    return slot;
}

static unsigned irs_tcs_blocked(uint32_t drv, uint32_t tcs)
{
    for (unsigned i = 0; i < g_irs_blocked_count; ++i) {
        if (g_irs_blocked[i].drv == drv && g_irs_blocked[i].tcs == tcs)
            return 1;
    }
    return 0;
}

static void irs_block_tcs(uint32_t drv, uint32_t tcs)
{
    if (irs_tcs_blocked(drv, tcs)) return;
    if (g_irs_blocked_count >= YUDI_IRS_MAX_SOURCES) return;
    g_irs_blocked[g_irs_blocked_count].drv = drv;
    g_irs_blocked[g_irs_blocked_count].tcs = tcs;
    ++g_irs_blocked_count;
}

static uint64_t irs_next_cookie(const IrsSlot *slot)
{
    uint8_t material[8 + 8];
    IrsWriter w;
    uint8_t digest[YUDI_IRS_HASH_BYTES];
    uint64_t value = 0;
    w.buf = material;
    w.cap = sizeof(material);
    w.len = 0;
    w.ok = 1;
    g_irs_cookie += 0x9e3779b97f4a7c15ull;
    iw_u64(&w, g_irs_cookie);
    iw_u64(&w, (uint64_t)(uintptr_t)slot);
    if (!w.ok) return 0;
    (void)yudi_irs_digest(material, w.len, digest);
    for (unsigned i = 0; i < 8; ++i) value |= (uint64_t)digest[i] << (i * 8u);
    return value ? value : 1u;
}

static void irs_make_secret(IrsSlot *slot, const uint8_t *session)
{
    uint8_t material[8 + 16 + 8 + 8];
    IrsWriter w;
    w.buf = material;
    w.cap = sizeof(material);
    w.len = 0;
    w.ok = 1;
    iw_u64(&w, slot->cookie);
    iw_bytes(&w, session, YUDI_IRS_SESSION_BYTES);
    iw_u64(&w, (uint64_t)(uintptr_t)slot);
    iw_u64(&w, g_irs_cookie);
    if (w.ok) (void)yudi_irs_digest(material, w.len, slot->secret);
}

int yudi_irs_begin(YudiIccReleaseSource *source)
{
    unsigned index;
    IrsSlot *slot = NULL;
    uint64_t generation;

    if (!source) return YUDI_IRS_ERR_INPUT;
    if (source->magic == YUDI_IRS_MAGIC) return YUDI_IRS_ERR_STATE;
    for (index = 0; index < YUDI_IRS_MAX_SOURCES; ++index) {
        if (!g_irs_slots[index].used) {
            slot = &g_irs_slots[index];
            break;
        }
    }
    if (!slot) return YUDI_IRS_ERR_STATE;

    irs_zero(slot, sizeof(*slot));
    slot->used = 1;
    generation = ++g_irs_boot_generation;
    if (!generation) generation = ++g_irs_boot_generation;
    slot->boot_session_generation = generation;
    slot->cookie = irs_next_cookie(slot);
    if (!slot->cookie) {
        slot->used = 0;
        return YUDI_IRS_ERR_STATE;
    }

    irs_zero(source, sizeof(*source));
    source->magic = YUDI_IRS_MAGIC;
    source->initialized = 1;
    source->slot = index;
    source->cookie = slot->cookie;
    return YUDI_IRS_OK;
}

#if defined(YUDI_IRS_TRUSTED_PLATFORM)
int yudi_irs_attach_snapshot_source(YudiIccReleaseSource *source,
                                    const YudiIccReleaseSnapshotOps *ops)
{
    IrsSlot *slot = irs_slot(source);
    if (!slot) return YUDI_IRS_ERR_STATE;
    if (!ops || !ops->snapshot) return YUDI_IRS_ERR_INPUT;
    if (slot->provider_attached || slot->plan_installed ||
        slot->read_seen || slot->execute_started)
        return YUDI_IRS_ERR_STATE;
    slot->provider = *ops;
    slot->provider_attached = 1;
    return YUDI_IRS_OK;
}
#endif

static int plan_valid(const YudiIccReleasePlanSource *plan)
{
    if (!plan) return 0;
    if (!irs_any_nonzero(plan->boot_session, YUDI_IRS_SESSION_BYTES)) return 0;
    if (plan->domain != YUDI_IRS_DOMAIN_APPS) return 0;
    if (plan->tcs >= YUDI_IL_TCS_COUNT) return 0;
    if (plan->drv != YUDI_RSC_DRV_APPS) return 0;
    if (!plan->topology_revision || !plan->cmd_db_revision ||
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

int yudi_irs_install_plan(YudiIccReleaseSource *source)
{
    IrsSlot *slot = irs_slot(source);
    YudiIccReleasePlanSource plan;
    uint8_t plan_hash[YUDI_IRS_HASH_BYTES];
    uint8_t topology_hash[YUDI_IRS_HASH_BYTES];
    uint8_t cmd_db_hash[YUDI_IRS_HASH_BYTES];
    int rc;

    if (!slot) return YUDI_IRS_ERR_STATE;
    if (!slot->provider_attached) {
        ++slot->rejected_caller_sources;
        return YUDI_IRS_ERR_SOURCE;
    }
    if (slot->plan_installed || slot->read_seen || slot->execute_started)
        return YUDI_IRS_ERR_STATE;

    irs_zero(&plan, sizeof(plan));
    ++g_irs_provider_calls;
    rc = slot->provider.snapshot(slot->provider.ctx, &plan);
    if (rc) {
        ++slot->rejected_caller_sources;
        return YUDI_IRS_ERR_SOURCE;
    }
    if (!plan_valid(&plan)) {
        ++slot->rejected_caller_sources;
        return YUDI_IRS_ERR_TOPOLOGY;
    }
    if (irs_plan_digest(&plan, plan_hash) != YUDI_IRS_OK ||
        yudi_irs_digest(plan.topology_snapshot, plan.topology_bytes,
                        topology_hash) != YUDI_IRS_OK ||
        yudi_irs_digest(plan.cmd_db_snapshot, plan.cmd_db_bytes,
                        cmd_db_hash) != YUDI_IRS_OK)
        return YUDI_IRS_ERR_INPUT;
    if (!irs_any_nonzero(plan_hash, sizeof(plan_hash)) ||
        !irs_any_nonzero(topology_hash, sizeof(topology_hash)) ||
        !irs_any_nonzero(cmd_db_hash, sizeof(cmd_db_hash)))
        return YUDI_IRS_ERR_TOPOLOGY;

    slot->domain = plan.domain;
    slot->drv = plan.drv;
    slot->tcs = plan.tcs;
    irs_copy(slot->boot_session, plan.boot_session,
             sizeof(slot->boot_session));
    irs_make_secret(slot, slot->boot_session);
    if (!irs_any_nonzero(slot->secret, sizeof(slot->secret)))
        return YUDI_IRS_ERR_SESSION;
    slot->topology_revision = plan.topology_revision;
    slot->cmd_db_revision = plan.cmd_db_revision;
    slot->software_ledger_generation = plan.software_ledger_generation;
    slot->command_count = plan.command_count;
    irs_copy(slot->commands, plan.commands,
             (unsigned)(sizeof(plan.commands[0]) * plan.command_count));
    irs_copy(slot->plan_hash, plan_hash, sizeof(plan_hash));
    irs_copy(slot->topology_hash, topology_hash, sizeof(topology_hash));
    irs_copy(slot->cmd_db_hash, cmd_db_hash, sizeof(cmd_db_hash));
    slot->authority_seal = irs_authority_seal(slot);
    slot->plan_installed = 1;
    return slot->authority_seal ? YUDI_IRS_OK : YUDI_IRS_ERR_TOPOLOGY;
}

int yudi_irs_observe_read(YudiIccReleaseSource *source, uint64_t sequence,
                          uint64_t ledger_generation,
                          uint64_t observed_generation)
{
    IrsSlot *slot = irs_slot(source);
    if (!slot) return YUDI_IRS_ERR_STATE;
    if (!slot->plan_installed || slot->execute_started)
        return YUDI_IRS_ERR_STATE;
    if (!ledger_generation || ledger_generation != observed_generation ||
        ledger_generation != slot->software_ledger_generation)
        return YUDI_IRS_ERR_GENERATION;
    if (!sequence) return YUDI_IRS_ERR_SEQUENCE;
    if (slot->read_seen && sequence <= slot->last_read_sequence)
        return YUDI_IRS_ERR_SEQUENCE;
    if (!slot->read_seen) slot->first_read_sequence = sequence;
    slot->last_read_sequence = sequence;
    slot->observed_software_generation = observed_generation;
    slot->read_seen = 1;
    return YUDI_IRS_OK;
}

int yudi_irs_expected(const YudiIccReleaseSource *source,
                      YudiIccReleaseExpected *out)
{
    IrsSlot *slot = irs_slot(source);
    YudiIccReleaseExpected expected;
    if (!slot || !out) return YUDI_IRS_ERR_INPUT;
    if (!slot->plan_installed || !slot->read_seen)
        return YUDI_IRS_ERR_STATE;
    irs_zero(&expected, sizeof(expected));
    expected.struct_version = YUDI_IRS_VERSION;
    expected.struct_size = (uint32_t)sizeof(expected);
    irs_copy(expected.boot_session, slot->boot_session,
             sizeof(expected.boot_session));
    expected.boot_session_generation = slot->boot_session_generation;
    expected.minimum_read_sequence = slot->first_read_sequence;
    expected.software_ledger_generation = slot->software_ledger_generation;
    expected.topology_revision = slot->topology_revision;
    expected.cmd_db_revision = slot->cmd_db_revision;
    irs_copy(expected.plan_hash, slot->plan_hash, sizeof(expected.plan_hash));
    irs_copy(expected.topology_hash, slot->topology_hash,
             sizeof(expected.topology_hash));
    irs_copy(expected.cmd_db_hash, slot->cmd_db_hash,
             sizeof(expected.cmd_db_hash));
    expected.authority_seal = irs_expected_seal(slot, &expected);
    if (!expected.authority_seal) return YUDI_IRS_ERR_SEAL;
    irs_copy(&slot->expected, &expected, sizeof(expected));
    slot->expected_emitted = 1;
    irs_copy(out, &expected, sizeof(expected));
    return YUDI_IRS_OK;
}

int yudi_irs_expected_validate(const YudiIccReleaseSource *source,
                               const YudiIccReleaseExpected *expected)
{
    IrsSlot *slot = irs_slot(source);
    if (!slot || !expected) return YUDI_IRS_ERR_INPUT;
    if (!slot->plan_installed) return YUDI_IRS_ERR_STATE;
    if (expected->struct_version != YUDI_IRS_VERSION ||
        expected->struct_size != sizeof(*expected))
        return YUDI_IRS_ERR_INPUT;
    if (!irs_same(expected->boot_session, slot->boot_session,
                  sizeof(expected->boot_session)) ||
        expected->boot_session_generation != slot->boot_session_generation)
        return YUDI_IRS_ERR_SESSION;
    if (!slot->expected_emitted ||
        !irs_same(expected, &slot->expected, sizeof(*expected)))
        return YUDI_IRS_ERR_SEAL;
    if (!expected->authority_seal ||
        expected->authority_seal != irs_expected_seal(slot, expected))
        return YUDI_IRS_ERR_SEAL;
    return YUDI_IRS_OK;
}

int yudi_irs_transaction_hash(const YudiIccReleaseSource *source,
                              uint64_t lease_id, uint64_t *out)
{
    IrsSlot *slot = irs_slot(source);
    if (!slot || !out || !lease_id) return YUDI_IRS_ERR_INPUT;
    if (!slot->plan_installed) return YUDI_IRS_ERR_STATE;
    return irs_plan_transaction(slot, lease_id, out);
}

int yudi_irs_attach_transport(YudiIccReleaseSource *source,
                              const YudiIccReleaseTransportOps *ops)
{
    IrsSlot *slot = irs_slot(source);
    if (!slot) return YUDI_IRS_ERR_STATE;
    if (!ops) return YUDI_IRS_ERR_INPUT;
    if (slot->transport_attached || slot->execute_started)
        return YUDI_IRS_ERR_STATE;
    if (ops->backend == YUDI_IRS_BACKEND_REAL_RPMH)
        return YUDI_IRS_ERR_UNSUPPORTED;
    if (ops->backend != YUDI_IRS_BACKEND_FAKE_HOST || !ops->execute)
        return YUDI_IRS_ERR_INPUT;
    slot->transport = *ops;
    slot->transport_attached = 1;
    return YUDI_IRS_OK;
}

static int writers_current(const IrsSlot *slot,
                           const YudiRscRegistrySnapshot *writers)
{
    if (!writers) return 0;
    if (writers->init_state != YUDI_RSC_RUNTIME_READY ||
        writers->unregistered_known_writers != 0)
        return 0;
    for (unsigned i = 0; i < YUDI_IRS_WRITER_OBSERVATIONS; ++i) {
        if (!writers->writers[i].registered || !writers->writers[i].same_lock)
            return 0;
        if (writers->writers[i].drv != slot->drv) return 0;
    }
    return 1;
}

static int lease_current(const IrsSlot *slot, const YudiIccRuntime *runtime,
                         uint64_t now)
{
    uint64_t transaction;
    if (!runtime) return 0;
    if (!runtime->initialized ||
        runtime->purpose != YUDI_IL_PURPOSE_ICC_TRANSPORT_EVIDENCE)
        return 0;
    if (runtime->state != YUDI_IL_LEASE_HELD) return 0;
    if (!runtime->lease_id || !runtime->owner_id) return 0;
    if (runtime->drv != slot->drv || runtime->tcs != slot->tcs) return 0;
    if (runtime->tcs >= YUDI_IL_TCS_COUNT ||
        runtime->tcs_blocked[runtime->tcs])
        return 0;
    if (irs_tcs_blocked(slot->drv, slot->tcs)) return 0;
    if (!irs_same(runtime->session, slot->boot_session,
                  sizeof(runtime->session)))
        return 0;
    if (runtime->software_generation != slot->software_ledger_generation)
        return 0;
    if (irs_plan_transaction(slot, runtime->lease_id, &transaction) !=
            YUDI_IRS_OK ||
        runtime->transaction_hash != transaction)
        return 0;
    if (!now || !runtime->expires_at || runtime->expires_at == UINT64_MAX ||
        now >= runtime->expires_at)
        return 0;
    return 1;
}

static void arrived_binding(const IrsSlot *slot,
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
    irs_copy(b->boot_session, slot->boot_session, sizeof(b->boot_session));
    b->boot_session_generation = slot->boot_session_generation;
    b->read_sequence = slot->last_read_sequence;
    b->software_ledger_generation = slot->software_ledger_generation;
    b->observed_software_generation = slot->observed_software_generation;
    b->generation_before = runtime->software_generation;
    b->generation_after = result->generation_after;
    b->topology_revision = slot->topology_revision;
    b->cmd_db_revision = slot->cmd_db_revision;
    irs_copy(b->plan_hash, slot->plan_hash, sizeof(b->plan_hash));
    irs_copy(b->topology_hash, slot->topology_hash, sizeof(b->topology_hash));
    irs_copy(b->cmd_db_hash, slot->cmd_db_hash, sizeof(b->cmd_db_hash));
    b->lease_id = runtime->lease_id;
    b->owner_id = runtime->owner_id;
    b->tcs = slot->tcs;
    b->domain = slot->domain;
    b->drv = slot->drv;
    b->lease_state = (uint32_t)runtime->state;
    b->transport_state = transport_state;
    b->ddr_state = ddr_state;
    b->cleanup_state = cleanup_state;
    b->source_kind = YUDI_IRS_SOURCE_PLATFORM_SNAPSHOT;
    b->backend = slot->transport.backend;
    b->submission = result->submission;
    b->writer_registry_verified = 1;
    b->same_drv_unregistered_writers = writers->unregistered_known_writers;
    b->registered_writers_lock_bound = 1;
    /* The shared registry covers known XNU writers only. */
    b->other_writers_state = YUDI_IRS_OTHER_WRITERS_PRESENT;
    b->global_owner = 0;
    b->cross_voter_order = 0;
    /* Diagnostic only. Readiness uses slot->release_authorized. */
    b->authenticated = 0;
    b->host_only = slot->transport.backend == YUDI_IRS_BACKEND_FAKE_HOST;
    b->retained = retained ? 1u : 0u;
    b->partial_seen = partial_seen ? 1u : 0u;
    b->generation_changed = generation_changed ? 1u : 0u;
    b->command_count = slot->command_count;
}

static int classify(const IrsSlot *slot,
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
        result->generation_after == slot->software_ledger_generation;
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
                     YudiIccRuntime *lease_runtime,
                     const YudiRscRegistrySnapshot *writers, uint64_t now,
                     uint32_t timeout_us, YudiIccReleaseBinding *out)
{
    IrsSlot *slot = irs_slot(source);
    YudiIccReleaseExecute request;
    YudiIccReleaseExecuteResult result;
    YudiIccReleaseBinding binding;
    uint32_t transport_state, ddr_state, cleanup_state;
    unsigned retained = 0, partial_seen = 0, generation_changed = 0;
    int adapter_rc;
    int rc;

    if (!slot || !lease_runtime || !writers || !out)
        return YUDI_IRS_ERR_INPUT;
    irs_zero(out, sizeof(*out));
    if (!slot->plan_installed || !slot->read_seen ||
        !slot->transport_attached)
        return YUDI_IRS_ERR_STATE;
    if (slot->retained) return YUDI_IRS_ERR_RETAINED;
    if (slot->execute_started) return YUDI_IRS_ERR_STATE;
    if (!writers_current(slot, writers)) return YUDI_IRS_ERR_WRITERS;
    if (!lease_current(slot, lease_runtime, now))
        return YUDI_IRS_ERR_RUNTIME;
    if (!timeout_us || timeout_us > YUDI_IRS_MAX_TIMEOUT_US)
        return YUDI_IRS_ERR_INPUT;

    slot->execute_started = 1;
    ++slot->observation_serial;

    irs_zero(&request, sizeof(request));
    request.timeout_us = timeout_us;
    request.tcs = slot->tcs;
    request.command_count = slot->command_count;
    request.commands = slot->commands;
    irs_copy(request.plan_hash, slot->plan_hash, sizeof(request.plan_hash));
    request.lease_id = lease_runtime->lease_id;
    request.owner_id = lease_runtime->owner_id;
    request.software_ledger_generation = slot->software_ledger_generation;
    request.read_sequence = slot->last_read_sequence;
    request.generation_before = lease_runtime->software_generation;

    irs_zero(&result, sizeof(result));
    adapter_rc = slot->transport.execute(slot->transport.ctx, &request,
                                         &result);
    slot->last_result = result;

    if (classify(slot, &result, adapter_rc, &transport_state, &ddr_state,
                 &cleanup_state, &retained, &partial_seen,
                 &generation_changed) != YUDI_IRS_OK)
        return YUDI_IRS_ERR_STATE;

    if (retained) {
        slot->retained = 1;
        slot->tcs_blocked = 1;
        irs_block_tcs(slot->drv, slot->tcs);
        (void)yudi_il_runtime_quarantine_tcs(lease_runtime, slot->tcs);
    }
    slot->execute_finished = 1;
    /* No current adapter can authorize a release. */
    slot->release_authorized = 0;

    arrived_binding(slot, lease_runtime, writers, &result, transport_state,
                    ddr_state, cleanup_state, retained, partial_seen,
                    generation_changed, &binding);
    binding.binding_seal = irs_binding_seal(slot, &binding);
    if (!binding.binding_seal) return YUDI_IRS_ERR_SEAL;
    irs_copy(&slot->binding, &binding, sizeof(binding));
    slot->binding_emitted = 1;
    irs_copy(out, &binding, sizeof(binding));

    rc = YUDI_IRS_OK;
    if (retained) rc = YUDI_IRS_ERR_RETAINED;
    return rc;
}

int yudi_irs_binding_validate(const YudiIccReleaseSource *source,
                              const YudiIccReleaseBinding *binding)
{
    IrsSlot *slot = irs_slot(source);
    if (!slot || !binding) return YUDI_IRS_ERR_INPUT;
    if (!slot->plan_installed || !slot->binding_emitted ||
        !slot->execute_finished)
        return YUDI_IRS_ERR_STATE;
    if (binding->struct_version != YUDI_IRS_VERSION ||
        binding->struct_size != sizeof(*binding))
        return YUDI_IRS_ERR_INPUT;
    if (!irs_same(binding->boot_session, slot->boot_session,
                  sizeof(binding->boot_session)) ||
        binding->boot_session_generation != slot->boot_session_generation)
        return YUDI_IRS_ERR_SESSION;
    if (!irs_same(binding, &slot->binding, sizeof(*binding))) {
        ++slot->rejected_seals;
        return YUDI_IRS_ERR_SEAL;
    }
    if (!binding->binding_seal ||
        binding->binding_seal != irs_binding_seal(slot, binding))
        return YUDI_IRS_ERR_SEAL;
    return YUDI_IRS_OK;
}

unsigned yudi_irs_release_ready(const YudiIccReleaseSource *source,
                                const YudiIccReleaseBinding *binding)
{
    IrsSlot *slot = irs_slot(source);
    if (!slot || !binding) return 0;
    /* Private authorization is never set by any API in this round. Public
     * binding fields cannot substitute for it. */
    if (!slot->release_authorized) return 0;
    if (yudi_irs_binding_validate(source, binding) != YUDI_IRS_OK) return 0;
    return binding->transport_state == YUDI_IRS_TRANSPORT_COMPLETE &&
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

int yudi_irs_diagnostics(const YudiIccReleaseSource *source,
                         YudiIccReleaseDiagnostics *out)
{
    IrsSlot *slot = irs_slot(source);
    if (!slot || !out) return YUDI_IRS_ERR_INPUT;
    irs_zero(out, sizeof(*out));
    out->plan_installed = slot->plan_installed;
    out->read_seen = slot->read_seen;
    out->retained = slot->retained;
    out->tcs_blocked = slot->tcs_blocked;
    out->expected_emitted = slot->expected_emitted;
    out->binding_emitted = slot->binding_emitted;
    out->release_authorized = slot->release_authorized;
    out->rejected_caller_sources = slot->rejected_caller_sources;
    out->rejected_seals = slot->rejected_seals;
    out->provider_calls = g_irs_provider_calls;
    out->boot_session_generation = slot->boot_session_generation;
    out->first_read_sequence = slot->first_read_sequence;
    out->last_read_sequence = slot->last_read_sequence;
    out->authority_seal = slot->authority_seal;
    out->domain = slot->domain;
    out->drv = slot->drv;
    out->tcs = slot->tcs;
    out->topology_revision = slot->topology_revision;
    out->cmd_db_revision = slot->cmd_db_revision;
    out->software_ledger_generation = slot->software_ledger_generation;
    irs_copy(out->plan_hash, slot->plan_hash, sizeof(out->plan_hash));
    irs_copy(out->topology_hash, slot->topology_hash,
             sizeof(out->topology_hash));
    irs_copy(out->cmd_db_hash, slot->cmd_db_hash, sizeof(out->cmd_db_hash));
    return YUDI_IRS_OK;
}
