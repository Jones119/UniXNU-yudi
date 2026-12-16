/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_icc_lease.h"

static void il_zero(void *destination, unsigned bytes)
{
    unsigned char *p = (unsigned char *)destination;
    for (unsigned i = 0; i < bytes; ++i) p[i] = 0;
}

static void il_copy(void *destination, const void *source, unsigned bytes)
{
    unsigned char *d = (unsigned char *)destination;
    const unsigned char *s = (const unsigned char *)source;
    for (unsigned i = 0; i < bytes; ++i) d[i] = s[i];
}

enum {
    YUDI_IL_UUID_TEXT_BYTES = 36,
};

static int uuid_hex(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int yudi_il_runtime_init(YudiIccRuntime *rt, uint32_t purpose,
                         uint32_t lock_domain, uint32_t drv,
                         const YudiIccRuntimeOps *ops)
{
    if (!rt || !ops || !ops->lock || !ops->unlock || !ops->have_lock ||
        (purpose != YUDI_IL_PURPOSE_BOOT_LOCAL_MUTEX &&
         purpose != YUDI_IL_PURPOSE_ICC_TRANSPORT_EVIDENCE))
        return YUDI_IL_ERR_PURPOSE;
    il_zero(rt, sizeof(*rt));
    rt->purpose = purpose;
    rt->lock_domain = lock_domain;
    rt->drv = drv;
    rt->ops = *ops;
    rt->state = YUDI_IL_LEASE_UNKNOWN;
    rt->tcs = YUDI_IL_TCS_ANY;
    rt->initialized = 1;
    return YUDI_IL_OK;
}

static int runtime_session_nonzero(const uint8_t session[YUDI_IL_SESSION_BYTES])
{
    uint8_t bits = 0;
    for (unsigned i = 0; i < YUDI_IL_SESSION_BYTES; ++i) bits |= session[i];
    return bits != 0;
}

int yudi_il_runtime_acquire(YudiIccRuntime *rt,
                            const YudiIccLeaseAcquire *a)
{
    if (!rt || !a) return YUDI_IL_ERR_INPUT;
    if (!rt->initialized) return YUDI_IL_ERR_RUNTIME_UNINITIALIZED;
    if (a->purpose == YUDI_IL_PURPOSE_NONE || a->purpose != rt->purpose)
        return YUDI_IL_ERR_PURPOSE;
    /* No authenticated ICC transport/evidence adapter exists yet. */
    if (a->purpose == YUDI_IL_PURPOSE_ICC_TRANSPORT_EVIDENCE)
        return YUDI_IL_ERR_UNSUPPORTED_TRANSPORT;
    if (a->drv != rt->drv) return YUDI_IL_ERR_RUNTIME_DOMAIN;
    if (a->owner_id == 0 || !runtime_session_nonzero(a->session) ||
        a->software_generation == 0)
        return YUDI_IL_ERR_INPUT;
    if (a->tcs != YUDI_IL_TCS_ANY && a->tcs >= YUDI_IL_TCS_COUNT)
        return YUDI_IL_ERR_RUNTIME_DOMAIN;

    /* Detect same-thread recursion before blocking on a non-recursive mutex. */
    if (rt->ops.have_lock(rt->ops.context)) {
        ++rt->duplicate_acquire;
        return YUDI_IL_ERR_RUNTIME_NESTED;
    }
    rt->ops.lock(rt->ops.context);
    if (rt->state == YUDI_IL_LEASE_HELD || rt->ops.have_lock(rt->ops.context) == 0) {
        rt->ops.unlock(rt->ops.context);
        ++rt->failed_acquire;
        return YUDI_IL_ERR_RUNTIME_NESTED;
    }
    if (a->conflicting) {
        ++rt->conflicts;
        ++rt->failed_acquire;
        rt->ops.unlock(rt->ops.context);
        return YUDI_IL_ERR_LEASE_CONFLICT;
    }
    if (a->now >= a->expires_at) {
        ++rt->expired_or_lost;
        ++rt->failed_acquire;
        rt->ops.unlock(rt->ops.context);
        return YUDI_IL_ERR_LEASE;
    }
    if (a->tcs != YUDI_IL_TCS_ANY && rt->tcs_blocked[a->tcs]) {
        ++rt->failed_acquire;
        rt->ops.unlock(rt->ops.context);
        return YUDI_IL_ERR_RUNTIME_TCS_RETAINED;
    }

    ++rt->lease_id;
    if (rt->lease_id == 0) ++rt->lease_id;
    rt->purpose = a->purpose;
    rt->state = YUDI_IL_LEASE_HELD;
    rt->owner_id = a->owner_id;
    rt->tcs = a->tcs;
    il_copy(rt->session, a->session, sizeof(rt->session));
    rt->software_generation = a->software_generation;
    rt->transaction_hash = a->transaction_hash;
    rt->expires_at = a->expires_at;
    return YUDI_IL_OK;
}

int yudi_il_runtime_bind_tcs(YudiIccRuntime *rt, uint32_t owner_id,
                             uint32_t tcs)
{
    if (!rt || !rt->initialized || tcs >= YUDI_IL_TCS_COUNT)
        return YUDI_IL_ERR_RUNTIME_DOMAIN;
    if (rt->state != YUDI_IL_LEASE_HELD || rt->owner_id != owner_id)
        return YUDI_IL_ERR_RUNTIME_OWNER;
    if (rt->tcs != YUDI_IL_TCS_ANY && rt->tcs != tcs)
        return YUDI_IL_ERR_RUNTIME_DOMAIN;
    /* Associate the candidate after owner validation but before the platform
     * ownership check, so failed bind + incomplete release quarantines it. */
    rt->tcs = tcs;
    if (!rt->ops.have_lock(rt->ops.context))
        return YUDI_IL_ERR_RUNTIME_OWNER;
    if (rt->tcs_blocked[tcs]) return YUDI_IL_ERR_RUNTIME_TCS_RETAINED;
    return YUDI_IL_OK;
}

unsigned yudi_il_runtime_tcs_available(const YudiIccRuntime *rt, uint32_t tcs)
{
    if (!rt || tcs >= YUDI_IL_TCS_COUNT) return 0;
    return !rt->tcs_blocked[tcs];
}

int yudi_il_runtime_release(YudiIccRuntime *rt, uint32_t owner_id,
                            unsigned cleanup_complete)
{
    uint32_t tcs;
    if (!rt || !rt->initialized) return YUDI_IL_ERR_RUNTIME_UNINITIALIZED;
    if (rt->state != YUDI_IL_LEASE_HELD || rt->owner_id != owner_id ||
        !rt->ops.have_lock(rt->ops.context))
        return YUDI_IL_ERR_RUNTIME_RELEASE;
    tcs = rt->tcs;
    if (cleanup_complete) {
        rt->state = YUDI_IL_LEASE_RELEASED;
        ++rt->release_count;
    } else {
        rt->state = YUDI_IL_LEASE_RETAINED;
        ++rt->retained_count;
        if (tcs < YUDI_IL_TCS_COUNT) rt->tcs_blocked[tcs] = 1;
    }
    rt->owner_id = 0;
    rt->tcs = YUDI_IL_TCS_ANY;
    rt->ops.unlock(rt->ops.context);
    return YUDI_IL_OK;
}

int yudi_il_runtime_quarantine_tcs(YudiIccRuntime *rt, uint32_t tcs)
{
    if (!rt || !rt->initialized || tcs >= YUDI_IL_TCS_COUNT)
        return YUDI_IL_ERR_RUNTIME_DOMAIN;
    rt->tcs_blocked[tcs] = 1;
    return YUDI_IL_OK;
}

int yudi_il_parse_session(const char *text,
                          uint8_t out[YUDI_IL_SESSION_BYTES])
{
    static const unsigned hyphens[4] = {8, 13, 18, 23};
    uint8_t parsed[YUDI_IL_SESSION_BYTES];
    unsigned byte_index = 0;
    unsigned nonzero = 0;

    if (!text || !out) return YUDI_IL_ERR_INPUT;
    {
        unsigned length = 0;
        while (length < YUDI_IL_UUID_TEXT_BYTES && text[length]) ++length;
        if (length != YUDI_IL_UUID_TEXT_BYTES || text[length] != '\0')
            return YUDI_IL_ERR_SESSION;
    }
    for (unsigned i = 0; i < YUDI_IL_UUID_TEXT_BYTES; ++i) {
        unsigned is_hyphen = 0;
        int high, low;
        for (unsigned j = 0; j < 4; ++j)
            is_hyphen = is_hyphen || i == hyphens[j];
        if (is_hyphen) {
            if (text[i] != '-') return YUDI_IL_ERR_SESSION;
            continue;
        }
        high = uuid_hex(text[i++]);
        if (i >= YUDI_IL_UUID_TEXT_BYTES) return YUDI_IL_ERR_SESSION;
        low = uuid_hex(text[i]);
        if (high < 0 || low < 0) return YUDI_IL_ERR_SESSION;
        parsed[byte_index] = (uint8_t)((high << 4) | low);
        nonzero |= parsed[byte_index];
        ++byte_index;
    }
    if (byte_index != YUDI_IL_SESSION_BYTES || !nonzero)
        return YUDI_IL_ERR_SESSION;
    il_copy(out, parsed, sizeof(parsed));
    return YUDI_IL_OK;
}

void yudi_il_model_init(YudiIccLeaseModel *model)
{
    if (!model) return;
    il_zero(model, sizeof(*model));
}

static int valid_plan(const YudiIccLeasePlan *plan)
{
    if (!plan || plan->command_count == 0 ||
        plan->command_count > YUDI_IL_MAX_COMMANDS)
        return 0;
    for (unsigned hash = 0; hash < 3; ++hash) {
        unsigned char hash_bits = 0;
        for (unsigned i = 0; i < YUDI_IL_HASH_BYTES; ++i) {
            if (hash == 0) hash_bits |= plan->plan_hash[i];
            if (hash == 1) hash_bits |= plan->topology_hash[i];
            if (hash == 2) hash_bits |= plan->cmd_db_hash[i];
        }
        if (!hash_bits) return 0;
    }
    for (uint32_t i = 0; i < plan->command_count; ++i) {
        const YudiIccLeaseCommand *cmd = &plan->commands[i];
        if (cmd->tcs != plan->tcs || cmd->slot != 0)
            return 0;
    }
    return 1;
}

int yudi_il_set_plan(YudiIccLeaseModel *model,
                     const YudiIccLeasePlan *plan)
{
    if (!model || !valid_plan(plan)) return YUDI_IL_ERR_INPUT;
    il_copy(&model->plan, plan, sizeof(*plan));
    model->initialized = 1;
    model->last_read_sequence = 0;
    model->current_software_generation = 0;
    il_zero(model->boot_session, sizeof(model->boot_session));
    return YUDI_IL_OK;
}

static int same_hash(const uint8_t a[YUDI_IL_HASH_BYTES],
                     const uint8_t b[YUDI_IL_HASH_BYTES])
{
    uint8_t diff = 0;
    for (unsigned i = 0; i < YUDI_IL_HASH_BYTES; ++i)
        diff |= a[i] ^ b[i];
    return diff == 0;
}

static int same_session(const uint8_t a[YUDI_IL_SESSION_BYTES],
                        const uint8_t b[YUDI_IL_SESSION_BYTES])
{
    uint8_t diff = 0;
    for (unsigned i = 0; i < YUDI_IL_SESSION_BYTES; ++i)
        diff |= a[i] ^ b[i];
    return diff == 0;
}

static void clear_result(YudiIccLeaseResult *out)
{
    if (out) il_zero(out, sizeof(*out));
}

static int fail(YudiIccLeaseResult *out, int rc)
{
    clear_result(out);
    return rc;
}

static int valid_generation(uint64_t generation)
{
    return generation != 0;
}

static int commands_match(const YudiIccLeaseInput *in,
                          const YudiIccLeasePlan *plan)
{
    if (in->command_count != plan->command_count) return 0;
    for (uint32_t i = 0; i < in->command_count; ++i) {
        const YudiIccLeaseCommand *a = &in->commands[i];
        const YudiIccLeaseCommand *b = &plan->commands[i];
        if (a->tcs != b->tcs || a->slot != b->slot ||
            a->msgid != b->msgid || a->address != b->address ||
            a->data != b->data)
            return 0;
    }
    return 1;
}

int yudi_il_evaluate(YudiIccLeaseModel *model,
                     const YudiIccLeaseInput *in,
                     YudiIccLeaseResult *out)
{
    YudiIccLeaseResult result;
    unsigned writers_bound = 0;
    int rc;

    clear_result(out);
    il_zero(&result, sizeof(result));
    if (!model || !model->initialized || !in)
        return fail(out, YUDI_IL_ERR_INPUT);
    if (in->purpose != YUDI_IL_PURPOSE_ICC_TRANSPORT_EVIDENCE ||
        in->lease.purpose != in->purpose)
        return fail(out, YUDI_IL_ERR_PURPOSE);
    if (in->writer_count == 0 || in->writer_count > YUDI_IL_MAX_WRITERS)
        return fail(out, YUDI_IL_ERR_INPUT);
    if (in->command_count > YUDI_IL_MAX_COMMANDS)
        return fail(out, YUDI_IL_ERR_INPUT);
    if (in->rsc_generation_valid || in->hardware_rsc_generation != 0)
        return fail(out, YUDI_IL_ERR_HARDWARE_GENERATION);

    if (!valid_generation(in->software_ledger_generation) ||
        in->observed_software_generation != in->software_ledger_generation ||
        in->current_software_generation != in->software_ledger_generation)
        return fail(out, YUDI_IL_ERR_GENERATION);
    if (model->current_software_generation != 0 &&
        in->software_ledger_generation < model->current_software_generation)
        return fail(out, YUDI_IL_ERR_GENERATION);

    if (in->read_sequence == 0 ||
        ((model->boot_session[0] || model->last_read_sequence) &&
         in->read_sequence <= model->last_read_sequence))
        return fail(out, YUDI_IL_ERR_STALE_SEQUENCE);
    if (in->now_monotonic == UINT64_MAX ||
        in->lease.expires_at == UINT64_MAX ||
        in->now_monotonic >= in->lease.expires_at ||
        (model->last_now_monotonic &&
         in->now_monotonic <= model->last_now_monotonic))
        return fail(out, YUDI_IL_ERR_LEASE);
    {
        uint8_t session_diff = 0;
        for (unsigned i = 0; i < YUDI_IL_SESSION_BYTES; ++i)
            session_diff |= in->boot_session[i];
        if (!session_diff) return fail(out, YUDI_IL_ERR_SESSION);
    }
    if (model->boot_session[0] &&
        !same_session(in->boot_session, model->boot_session))
        return fail(out, YUDI_IL_ERR_SESSION);

    if (in->topology_revision != model->plan.topology_revision ||
        in->cmd_db_revision != model->plan.cmd_db_revision ||
        !same_hash(in->topology_hash, model->plan.topology_hash) ||
        !same_hash(in->cmd_db_hash, model->plan.cmd_db_hash))
        return fail(out, YUDI_IL_ERR_TOPOLOGY);

    if (in->lease.state != YUDI_IL_LEASE_HELD)
        return fail(out, YUDI_IL_ERR_LEASE);
    if (in->conflicting_leases)
        return fail(out, YUDI_IL_ERR_LEASE_CONFLICT);
    if (in->lease.domain != model->plan.domain ||
        in->lease.drv != model->plan.drv ||
        in->lease.tcs != model->plan.tcs ||
        in->lease.scope != YUDI_IL_SCOPE_KNOWN_WRITERS ||
        in->lease.owner_id == 0 || in->lease.lease_id == 0)
        return fail(out, YUDI_IL_ERR_LEASE);
    if (!same_session(in->lease.boot_session, in->boot_session))
        return fail(out, YUDI_IL_ERR_SESSION);
    if (in->lease.software_generation != in->software_ledger_generation ||
        in->software_generation_after != in->software_ledger_generation)
        return fail(out, YUDI_IL_ERR_GENERATION);
    if (!same_hash(in->lease.plan_hash, model->plan.plan_hash))
        return fail(out, YUDI_IL_ERR_LEASE);
    {
        uint8_t hash_bits = 0;
        for (unsigned i = 0; i < YUDI_IL_HASH_BYTES; ++i)
            hash_bits |= in->lease.transaction_hash[i] |
                         in->transaction_hash[i];
        if (!hash_bits) return fail(out, YUDI_IL_ERR_TRANSACTION);
    }

    for (uint32_t i = 0; i < in->writer_count; ++i) {
        const YudiIccRegisteredWriter *writer = &in->writers[i];
        if (writer->writer_id == 0 ||
            writer->domain != model->plan.domain ||
            writer->drv != model->plan.drv ||
            writer->tcs != model->plan.tcs)
            return fail(out, YUDI_IL_ERR_LOCK);
        if (!writer->uses_same_lock_entry)
            return fail(out, YUDI_IL_ERR_LOCK);
        ++writers_bound;
    }
    if (in->shared_lock_state != YUDI_IL_LOCK_OBSERVED ||
        in->shared_lock_evidence != YUDI_IL_LOCK_EVIDENCE_RUNTIME_REGISTRY ||
        writers_bound != in->writer_count)
        return fail(out, YUDI_IL_ERR_LOCK);
    if (in->unknown_writers != YUDI_IL_UNKNOWN_NO_OTHER_WRITERS)
        return fail(out, YUDI_IL_ERR_UNKNOWN_WRITER);
    if (in->same_drv_unregistered_writers != 0)
        return fail(out, YUDI_IL_ERR_SAME_DRV_UNREGISTERED);

    if (!commands_match(in, &model->plan))
        return fail(out, YUDI_IL_ERR_COMMAND_MISMATCH);
    if (!same_hash(in->transaction_hash, in->lease.transaction_hash))
        return fail(out, YUDI_IL_ERR_TRANSACTION);

    result.registered_writers_lock_bound = 1;
    result.shared_lock_observed = in->shared_lock_state;
    result.unknown_writers = in->unknown_writers;
    result.global_owner = 0; /* UNKNOWN, not proven absent */
    result.cross_voter_order = 0;
    result.all_writers_current = 0;
    result.freshness = 0;
    result.purpose = in->purpose;
    result.lease_id = in->lease.lease_id;
    result.lease_state = in->lease.state;
    result.lock_scope = in->lease.scope;
    result.hardware_rsc_generation = 0;
    result.rsc_generation_valid = 0;
    result.software_ledger_generation = in->software_ledger_generation;
    result.current_software_generation = in->current_software_generation;
    result.topology_revision = in->topology_revision;
    result.cmd_db_revision = in->cmd_db_revision;
    result.read_sequence = in->read_sequence;
    il_copy(result.boot_session, in->boot_session,
            sizeof(result.boot_session));

    /* Purpose authenticated the evidence shape, but no real transport adapter
     * is installed in this round.  Even a synthetic REAL_RPMH label cannot set
     * scoped_preconditions_met or authorize a commit. */
    result.block_reasons |= YUDI_IL_BLOCK_TRANSPORT_UNAVAILABLE;
    if (!in->submitted || !in->completed || !in->cleanup_complete)
        result.block_reasons |= YUDI_IL_BLOCK_TRANSPORT_INCOMPLETE;
    if (in->software_generation_after != in->software_ledger_generation)
        result.block_reasons |= YUDI_IL_BLOCK_GENERATION_CHANGED;
    result.scoped_preconditions_met = result.block_reasons == 0;

    /* Even a fake/real transport claim cannot make this additive offline
     * model authorize a real transfer.  Future work must add an authenticated
     * backend and preserve global/stage31 gates independently. */
    result.scoped_transfer_eligible = 0;
    result.global_commit_eligible = 0;
    result.stage31_release_eligible = 0;

    rc = YUDI_IL_OK;
    /* Authentication of this candidate succeeded even if transport/cleanup
     * still blocks eligibility.  Do not allow the same evidence seq to be
     * replayed with altered post-transport claims. */
    il_copy(model->boot_session, in->boot_session,
            sizeof(model->boot_session));
    model->last_read_sequence = in->read_sequence;
    model->last_now_monotonic = in->now_monotonic;
    model->current_software_generation = in->software_ledger_generation;
    if (out) *out = result;
    return rc;
}
