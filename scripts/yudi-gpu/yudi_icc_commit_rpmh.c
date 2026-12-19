/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_icc_commit_rpmh.h"

#include "yudi_rpmh_adapter.h"

static void iccr_zero(void *destination, unsigned bytes)
{
    unsigned char *p = (unsigned char *)destination;
    for (unsigned i = 0; i < bytes; ++i) p[i] = 0;
}

static uint64_t iccr_mix(uint64_t digest, uint32_t value)
{
    for (unsigned i = 0; i < 4u; ++i) {
        digest ^= (uint8_t)((value >> (i * 8u)) & 0xffu);
        digest *= 0x100000001b3ull;
    }
    return digest;
}

static uint32_t iccr_command_mask(unsigned count)
{
    return count >= 32u ? 0xffffffffu : ((1u << count) - 1u);
}

static int iccr_ops_valid(const YudiRpmhRegOps *ops)
{
    return ops && ops->read32 && ops->write32 && ops->barrier &&
           ops->now_us && ops->delay_us;
}

static int iccr_platform_valid(const YudiIccRpmhPlatform *platform)
{
    if (!platform || !platform->tcs || !platform->ops) return 0;
    if (platform->tcs->tcs_id >= 32u) return 0;
    if (platform->tcs->tcs_bit != (1u << platform->tcs->tcs_id)) return 0;
    return iccr_ops_valid(platform->ops);
}

/* Every enabled command must report ISSUED and COMPL, the TCS must have been
 * observed idle and the successful path must have completed its cleanup. */
static int iccr_commands_done(const YudiRpmhResult *result, unsigned count)
{
    uint32_t mask = iccr_command_mask(count);

    return result && result->enable_mask == mask &&
           result->issued_mask == mask && result->complete_mask == mask;
}

static int iccr_ack_complete(const YudiRpmhResult *result, unsigned count)
{
    return iccr_commands_done(result, count) && !result->retained &&
           result->idle_seen && result->cleanup_complete;
}

/* A successful transport transaction ends in YUDI_RPMH_STATE_DONE; the next
 * payload of the same plan needs an explicit rearm. A retained or busy
 * instance is a real state error and is never reset into a fresh attempt. */
static int iccr_rearm(YudiIccRpmhBackend *backend)
{
    if (backend->transport.state == YUDI_RPMH_STATE_IDLE) return YUDI_ICCR_OK;
    if (backend->transport.state != YUDI_RPMH_STATE_DONE)
        return YUDI_ICCR_ERR_STATE;
    if (yudi_rpmh_transport_init(&backend->transport) != YUDI_RPMH_OK)
        return YUDI_ICCR_ERR_STATE;
    return YUDI_ICCR_OK;
}

static int iccr_seen(const YudiIccRpmhBackend *backend, uint32_t generation,
                     uint64_t digest)
{
    unsigned limit = backend->track_count;

    if (limit > YUDI_ICCR_TRACKED_SUBMISSIONS) limit = YUDI_ICCR_TRACKED_SUBMISSIONS;
    for (unsigned i = 0; i < limit; ++i) {
        unsigned index = (backend->track_head + YUDI_ICCR_TRACKED_SUBMISSIONS -
                          1u - i) %
                         YUDI_ICCR_TRACKED_SUBMISSIONS;
        if (backend->track_generation[index] == generation &&
            backend->track_digest[index] == digest)
            return 1;
    }
    return 0;
}

static void iccr_track(YudiIccRpmhBackend *backend, uint32_t generation,
                       uint64_t digest)
{
    backend->track_generation[backend->track_head] = generation;
    backend->track_digest[backend->track_head] = digest;
    backend->track_head =
        (backend->track_head + 1u) % YUDI_ICCR_TRACKED_SUBMISSIONS;
    if (backend->track_count < YUDI_ICCR_TRACKED_SUBMISSIONS)
        ++backend->track_count;
}

/* Convert one planned segment into RPMh commands. The apps voter index must be
 * 0 and the TCS command slot is the position inside the payload. */
static int iccr_build(const YudiVmCmd *commands,
                      const YudiIccTxnSegment *segment,
                      YudiRpmhCommand out[YUDI_ICCR_MAX_COMMANDS],
                      unsigned *out_count, uint64_t *out_digest)
{
    uint64_t digest = 0xcbf29ce484222325ull;
    uint32_t commit_mask = 0, wait_mask = 0;
    unsigned count;

    if (!commands || !segment) return YUDI_ICCR_ERR_SEGMENT;
    count = segment->command_count;
    if (!count || count > YUDI_ICCR_MAX_COMMANDS ||
        segment->first_command > YUDI_ICC_TXN_MAX_COMMANDS ||
        count > YUDI_ICC_TXN_MAX_COMMANDS - segment->first_command)
        return YUDI_ICCR_ERR_SEGMENT;
    for (unsigned i = 0; i < count; ++i) {
        const YudiVmCmd *command = &commands[segment->first_command + i];
        YudiRpmhCommand *rpmh = &out[i];

        if (command->voter_index != 0u) return YUDI_ICCR_ERR_SEGMENT;
        if (!command->address || !command->data) return YUDI_ICCR_ERR_SEGMENT;
        if (command->wait > 1u || command->commit > 1u)
            return YUDI_ICCR_ERR_SEGMENT;
        iccr_zero(rpmh, sizeof(*rpmh));
        rpmh->slot = i;
        rpmh->msgid = command->wait ? YUDI_RSC_MSGID_WRITE_WAIT
                                    : YUDI_RPMH_ADAPTER_MSGID_WRITE;
        rpmh->address = command->address;
        rpmh->data = command->data;
        rpmh->wait_complete = command->wait ? 1u : 0u;
        if (command->commit) commit_mask |= 1u << i;
        if (command->wait) wait_mask |= 1u << i;
        digest = iccr_mix(digest, command->address);
        digest = iccr_mix(digest, command->data);
        digest = iccr_mix(digest, command->wait);
        digest = iccr_mix(digest, command->commit);
    }
    /* The plan's per-payload masks are derived from these same command flags.
     * A disagreement means the caller mixed two plans; fail closed rather than
     * program a TCS whose trigger/wait set differs from the planned one. */
    if (commit_mask != segment->commit_mask || wait_mask != segment->wait_mask)
        return YUDI_ICCR_ERR_SEGMENT;
    *out_count = count;
    *out_digest = digest;
    return YUDI_ICCR_OK;
}

unsigned yudi_iccr_ddr_enabled(void)
{
    return 0u;
}

int yudi_iccr_init(YudiIccRpmhBackend *backend)
{
    if (!backend) return YUDI_ICCR_ERR_INPUT;
    if (backend->magic == YUDI_ICCR_MAGIC &&
        backend->version == YUDI_ICCR_VERSION) {
        if (backend->poisoned) return YUDI_ICCR_ERR_POISONED;
        if (backend->armed) return YUDI_ICCR_ERR_STATE;
    }
    iccr_zero(backend, sizeof(*backend));
    if (yudi_rpmh_transport_init(&backend->transport) != YUDI_RPMH_OK)
        return YUDI_ICCR_ERR_STATE;
    backend->magic = YUDI_ICCR_MAGIC;
    backend->version = YUDI_ICCR_VERSION;
    backend->last_error = YUDI_ICCR_OK;
    return YUDI_ICCR_OK;
}

int yudi_iccr_authorize(YudiIccRpmhBackend *backend, const YudiIccRpmhAuth *auth,
                        const YudiIccRpmhPlatform *platform)
{
    if (!backend || backend->magic != YUDI_ICCR_MAGIC ||
        backend->version != YUDI_ICCR_VERSION)
        return YUDI_ICCR_ERR_STATE;
    if (backend->poisoned) return YUDI_ICCR_ERR_POISONED;
    if (backend->armed) return YUDI_ICCR_ERR_STATE;
    if (!auth || !platform) return YUDI_ICCR_ERR_INPUT;
    if (auth->magic != YUDI_ICCR_AUTH_MAGIC ||
        auth->version != YUDI_ICCR_VERSION ||
        auth->struct_size != (uint32_t)sizeof(*auth))
        return YUDI_ICCR_ERR_INPUT;
    if (!auth->write_enable || auth->token != YUDI_ICCR_AUTH_TOKEN)
        return YUDI_ICCR_ERR_AUTH;
    if (!iccr_platform_valid(platform)) return YUDI_ICCR_ERR_PLATFORM;
    backend->tcs = *platform->tcs;
    backend->ops = *platform->ops;
    backend->tcs_id = platform->tcs->tcs_id;
    backend->armed = 1u;
    backend->last_error = YUDI_ICCR_OK;
    return YUDI_ICCR_OK;
}

int yudi_iccr_poison(YudiIccRpmhBackend *backend, int reason)
{
    if (!backend) return YUDI_ICCR_ERR_INPUT;
    if (!backend->poisoned) {
        backend->poisoned = 1u;
        backend->poison_reason = reason;
    }
    backend->last_error = backend->poison_reason;
    return YUDI_ICCR_ERR_POISONED;
}

unsigned yudi_iccr_poisoned(const YudiIccRpmhBackend *backend)
{
    return backend && backend->poisoned ? 1u : 0u;
}

unsigned yudi_iccr_armed(const YudiIccRpmhBackend *backend)
{
    return backend && backend->armed ? 1u : 0u;
}

int yudi_iccr_transport(YudiIccRpmhBackend *backend,
                        YudiIccCommitTransport *out_transport)
{
    if (!backend || !out_transport) return YUDI_ICCR_ERR_INPUT;
    if (backend->magic != YUDI_ICCR_MAGIC ||
        backend->version != YUDI_ICCR_VERSION)
        return YUDI_ICCR_ERR_STATE;
    iccr_zero(out_transport, sizeof(*out_transport));
    out_transport->send_segment = yudi_iccr_send;
    out_transport->cookie = backend;
    return YUDI_ICCR_OK;
}

int yudi_iccr_send(void *cookie, unsigned tcs, const YudiVmCmd *commands,
                   const YudiIccTxnSegment *segment, uint32_t timeout_us,
                   uint32_t observed_generation,
                   YudiPlPlatformEvidence *proof, unsigned *submission,
                   unsigned *complete, int *cleanup_rc)
{
    YudiIccRpmhBackend *backend = (YudiIccRpmhBackend *)cookie;
    YudiRpmhCommand rpmh[YUDI_ICCR_MAX_COMMANDS];
    unsigned count = 0;
    uint64_t digest = 0;
    int rc;

    /* Platform evidence (RSC generation, freshness, session) must come from the
     * owning platform; this backend never fabricates it. */
    (void)proof;
    /* The return value belongs to the neutral commit-core protocol
     * (YUDI_ICC_XFER_*); the specific refusal reason is kept in last_error. */
    if (!submission || !complete || !cleanup_rc) return YUDI_ICC_XFER_REJECTED;
    *submission = YUDI_ICC_SUBMISSION_NOT_SUBMITTED;
    *complete = 0;
    *cleanup_rc = 0;
    if (!backend) return YUDI_ICC_XFER_REJECTED;
    if (backend->magic != YUDI_ICCR_MAGIC ||
        backend->version != YUDI_ICCR_VERSION)
        return YUDI_ICC_XFER_REJECTED;
    ++backend->attempts;
    if (backend->poisoned) {
        ++backend->refused;
        backend->last_error = YUDI_ICCR_ERR_POISONED;
        return YUDI_ICC_XFER_REJECTED;
    }
    if (!backend->armed) {
        /* Read-only default: refuse before validating or touching a register. */
        ++backend->refused;
        backend->last_error = YUDI_ICCR_ERR_AUTH;
        return YUDI_ICC_XFER_REJECTED;
    }
    if (tcs != backend->tcs_id || !timeout_us) {
        ++backend->refused;
        backend->last_error = YUDI_ICCR_ERR_SEGMENT;
        return YUDI_ICC_XFER_REJECTED;
    }
    rc = iccr_build(commands, segment, rpmh, &count, &digest);
    if (rc != YUDI_ICCR_OK) {
        ++backend->refused;
        backend->last_error = rc;
        return YUDI_ICC_XFER_REJECTED;
    }
    if (iccr_seen(backend, observed_generation, digest)) {
        ++backend->duplicate_refusals;
        yudi_iccr_poison(backend, YUDI_ICCR_ERR_DUPLICATE);
        backend->last_error = YUDI_ICCR_ERR_DUPLICATE;
        return YUDI_ICC_XFER_REJECTED;
    }

    rc = iccr_rearm(backend);
    if (rc != YUDI_ICCR_OK) {
        ++backend->refused;
        backend->last_error = rc;
        if (backend->transport.state == YUDI_RPMH_STATE_RETAINED)
            yudi_iccr_poison(backend, rc);
        return YUDI_ICC_XFER_REJECTED;
    }
    ++backend->transport_calls;
    rc = yudi_rpmh_transport_execute(&backend->transport, &backend->tcs,
                                     &backend->ops, rpmh, count, timeout_us,
                                     &backend->last_result);
    backend->last_transport_rc = rc;
    if (rc == YUDI_RPMH_OK) {
        if (!iccr_ack_complete(&backend->last_result, count)) {
            /* Status bits are the completion criterion; an "OK" transport with
             * incomplete ACK masks is not success. */
            ++backend->ack_failures;
            *submission = YUDI_ICC_SUBMISSION_SUBMITTED;
            backend->last_submission = *submission;
            yudi_iccr_poison(backend, YUDI_RPMH_ERR_UNCONFIRMED);
            return YUDI_ICC_XFER_PENDING;
        }
        iccr_track(backend, observed_generation, digest);
        ++backend->submitted_segments;
        ++backend->completed_segments;
        *submission = YUDI_ICC_SUBMISSION_SUBMITTED;
        *complete = 1u;
        backend->last_submission = *submission;
        backend->last_complete = 1u;
        backend->last_error = YUDI_ICCR_OK;
        return YUDI_ICC_XFER_OK;
    }
    if (!backend->last_result.retained) {
        /* Deterministic pre-write refusal (busy TCS, geometry, pre-write I/O).
         * Nothing was written, so this is neither poison nor partial. */
        ++backend->refused;
        backend->last_error = rc;
        return YUDI_ICC_XFER_REJECTED;
    }

    /* A register write was attempted: the payload may be active or partially
     * written and must never be reported as "not submitted". */
    *submission = YUDI_ICC_SUBMISSION_SUBMITTED;
    backend->last_submission = *submission;
    switch (rc) {
    case YUDI_RPMH_ERR_CLEAR_TIMEOUT:
    case YUDI_RPMH_ERR_AMC_TIMEOUT:
    case YUDI_RPMH_ERR_TIMEOUT:
        yudi_iccr_poison(backend, rc);
        return YUDI_ICC_XFER_TIMEOUT;
    case YUDI_RPMH_ERR_PARTIAL:
        ++backend->partial_completions;
        yudi_iccr_poison(backend, rc);
        return YUDI_ICC_XFER_TIMEOUT;
    case YUDI_RPMH_ERR_UNCONFIRMED:
        ++backend->ack_failures;
        yudi_iccr_poison(backend, rc);
        return YUDI_ICC_XFER_PENDING;
    case YUDI_RPMH_ERR_CLEANUP:
        *cleanup_rc = rc;
        *complete = iccr_commands_done(&backend->last_result, count) ? 1u : 0u;
        backend->last_complete = *complete;
        yudi_iccr_poison(backend, rc);
        return YUDI_ICC_XFER_OK;
    default:
        /* I/O, retained or unexpected transport state: unknown completion. */
        yudi_iccr_poison(backend, rc);
        return YUDI_ICC_XFER_PENDING;
    }
}
