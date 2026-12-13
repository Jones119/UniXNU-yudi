#include "yudi_icc_txn.h"

enum {
    TXN_BCM_VALID = 1u << 29,
    TXN_BCM_COMMIT = 1u << 30,
    TXN_VOTE_MASK = 0x3fffu
};

static void txn_zero(void *destination, unsigned bytes)
{
    unsigned char *p = (unsigned char *)destination;
    for (unsigned i = 0; i < bytes; ++i) p[i] = 0;
}

static int evidence_valid(const YudiIccTxnEvidence *e)
{
    return e->voter_index <= 1 &&
           e->ledger_generation != 0 &&
           e->ledger_generation == e->observed_generation &&
           e->topology_complete == 1 &&
           e->all_clients_current == 1 &&
           e->ledger_recomputed == 1 &&
           e->ownership_current == 1 &&
           e->unified_lock_held == 1 &&
           e->cross_voter_order_valid == 1 &&
           (e->tcs_wait == 0 || e->tcs_wait == 1);
}

static int command_data_valid(const YudiVmCmd *c)
{
    uint32_t expected;
    unsigned valid = (c->x != 0 || c->y != 0);

    if (c->x > TXN_VOTE_MASK || c->y > TXN_VOTE_MASK ||
        c->valid != valid)
        return 0;
    expected = (valid ? TXN_BCM_VALID : 0) |
                (c->x << 14) | c->y;
    /* COMMIT is assigned by this planner, not inherited from a prior batch. */
    return (c->data & ~TXN_BCM_COMMIT) == expected;
}

static int command_payload_valid(const YudiVmCmd *c)
{
    uint32_t expected;
    unsigned valid = (c->x != 0 || c->y != 0);

    if (c->x > TXN_VOTE_MASK || c->y > TXN_VOTE_MASK ||
        c->valid != valid)
        return 0;
    expected = (valid ? TXN_BCM_VALID : 0) | (c->x << 14) | c->y;
    return (c->data & ~TXN_BCM_COMMIT) == expected;
}

static unsigned group_end(const YudiVmCmd *cmds, unsigned count, unsigned start)
{
    unsigned end = start + 1;
    while (end < count && cmds[end].vcd == cmds[start].vcd) ++end;
    return end;
}

int yudi_icc_txn_plan(const YudiVmCmd *cmds, unsigned count,
                      const YudiIccTxnEvidence *evidence,
                      YudiIccTxnPlan *plan)
{
    unsigned pos = 0, segment = 0;
    unsigned payload_start = 0, payload_count = 0;

    if (!cmds || !count || count > YUDI_ICC_TXN_MAX_COMMANDS ||
        !evidence || !plan)
        return YUDI_ICC_TXN_INPUT;
    if (!evidence_valid(evidence)) return YUDI_ICC_TXN_EVIDENCE;

    txn_zero(plan, sizeof(*plan));
    while (pos < count) {
        unsigned end, group_count, i;
        int finish_payload;

        if (!cmds[pos].address) return YUDI_ICC_TXN_INPUT;
        if (cmds[pos].voter_index != evidence->voter_index)
            return YUDI_ICC_TXN_VOTER;
        if (!command_data_valid(&cmds[pos])) return YUDI_ICC_TXN_DATA;
        if (pos && cmds[pos].vcd < cmds[pos - 1].vcd)
            return YUDI_ICC_TXN_ORDER;
        end = group_end(cmds, count, pos);
        group_count = end - pos;
        if (group_count > YUDI_ICC_TXN_PAYLOAD_CMDS)
            return YUDI_ICC_TXN_GROUP_TOO_LARGE;

        /* Validate the entire group before deciding payload boundaries. */
        for (i = pos + 1; i < end; ++i) {
            if (!cmds[i].address) return YUDI_ICC_TXN_INPUT;
            if (cmds[i].voter_index != evidence->voter_index)
                return YUDI_ICC_TXN_VOTER;
            if (!command_data_valid(&cmds[i])) return YUDI_ICC_TXN_DATA;
        }

        finish_payload = payload_count != 0 &&
                         payload_count + group_count > YUDI_ICC_TXN_PAYLOAD_CMDS;
        if (finish_payload) {
            YudiIccTxnSegment *s;
            if (segment >= YUDI_ICC_TXN_MAX_SEGMENTS)
                return YUDI_ICC_TXN_CAPACITY;
            s = &plan->segments[segment++];
            s->first_command = (uint16_t)payload_start;
            s->command_count = (uint16_t)payload_count;
            s->first_vcd = cmds[payload_start].vcd;
            s->last_vcd = cmds[pos - 1].vcd;
            payload_start = pos;
            payload_count = 0;
        }
        payload_count += group_count;
        pos = end;
    }

    {
        YudiIccTxnSegment *s;
        unsigned i;

        if (segment >= YUDI_ICC_TXN_MAX_SEGMENTS)
            return YUDI_ICC_TXN_CAPACITY;
        s = &plan->segments[segment];
        s->first_command = (uint16_t)payload_start;
        s->command_count = (uint16_t)payload_count;
        s->first_vcd = cmds[payload_start].vcd;
        s->last_vcd = cmds[count - 1].vcd;

        /* Mark the last command of every VCD group in its own payload. */
        for (i = payload_start; i < count; ) {
            unsigned end = group_end(cmds, count, i);
            unsigned local = end - 1 - payload_start;
            s->commit_mask |= 1u << local;
            if (evidence->tcs_wait) s->wait_mask |= 1u << local;
            i = end;
        }
        ++segment;
    }

    /* Earlier payloads may contain several VCD groups too; derive their
     * masks from their exact global ranges after all boundaries are known. */
    for (unsigned k = 0; k < segment; ++k) {
        YudiIccTxnSegment *s = &plan->segments[k];
        unsigned begin = s->first_command;
        unsigned end = begin + s->command_count;
        unsigned i = begin;
        s->commit_mask = 0;
        s->wait_mask = 0;
        while (i < end) {
            unsigned group = group_end(cmds, end, i);
            unsigned local = group - 1 - begin;
            s->commit_mask |= 1u << local;
            if (evidence->tcs_wait) s->wait_mask |= 1u << local;
            i = group;
        }
    }

    plan->command_count = count;
    plan->segment_count = segment;
    plan->requires_multiple_payloads = segment > 1;
    plan->ledger_generation = evidence->ledger_generation;
    return YUDI_ICC_TXN_OK;
}

void yudi_icc_txn_exec_init(YudiIccTxnExec *exec, const YudiIccTxnPlan *plan)
{
    if (!exec) return;
    txn_zero(exec, sizeof(*exec));
    exec->plan = plan;
    exec->state = plan && plan->segment_count
                      ? YUDI_ICC_TXN_EXEC_READY
                      : YUDI_ICC_TXN_EXEC_EMPTY;
}

int yudi_icc_txn_exec_next(YudiIccTxnExec *exec, uint32_t observed_generation,
                           unsigned transport_ready, unsigned *segment)
{
    if (!exec || !segment) return YUDI_ICC_TXN_INPUT;
    if (exec->state != YUDI_ICC_TXN_EXEC_READY || !exec->plan ||
        exec->next_segment >= exec->plan->segment_count)
        return YUDI_ICC_TXN_STATE;
    if (observed_generation != exec->plan->ledger_generation) {
        exec->state = YUDI_ICC_TXN_EXEC_RETAINED;
        return YUDI_ICC_TXN_OK;
    }
    if (!transport_ready) return YUDI_ICC_TXN_STATE;
    exec->active_segment = exec->next_segment;
    exec->state = YUDI_ICC_TXN_EXEC_BUSY;
    *segment = exec->active_segment;
    return YUDI_ICC_TXN_OK;
}

int yudi_icc_txn_exec_done(YudiIccTxnExec *exec, unsigned segment,
                           uint32_t observed_generation,
                           int transport_rc, unsigned complete, int cleanup_rc)
{
    if (!exec) return YUDI_ICC_TXN_INPUT;
    if (exec->state != YUDI_ICC_TXN_EXEC_BUSY ||
        segment != exec->active_segment)
        return YUDI_ICC_TXN_STATE;

    exec->last_transport_rc = transport_rc;
    exec->last_cleanup_rc = cleanup_rc;
    exec->completion_seen = complete;
    if (observed_generation != exec->plan->ledger_generation ||
        transport_rc != 0 || complete != 1 || cleanup_rc != 0) {
        exec->state = YUDI_ICC_TXN_EXEC_RETAINED;
        return YUDI_ICC_TXN_OK;
    }

    ++exec->next_segment;
    if (exec->next_segment == exec->plan->segment_count)
        exec->state = YUDI_ICC_TXN_EXEC_COMPLETE;
    else
        exec->state = YUDI_ICC_TXN_EXEC_READY;
    return YUDI_ICC_TXN_OK;
}

int yudi_icc_txn_exec_generation(YudiIccTxnExec *exec,
                                uint32_t observed_generation)
{
    if (!exec || !exec->plan) return YUDI_ICC_TXN_INPUT;
    if (exec->state != YUDI_ICC_TXN_EXEC_BUSY &&
        exec->state != YUDI_ICC_TXN_EXEC_READY)
        return YUDI_ICC_TXN_STATE;
    if (observed_generation != exec->plan->ledger_generation) {
        exec->state = YUDI_ICC_TXN_EXEC_RETAINED;
        return YUDI_ICC_TXN_OK;
    }
    return YUDI_ICC_TXN_OK;
}

int yudi_icc_txn_no_change(const YudiVmCmd *current, unsigned current_count,
                           const YudiVmCmd *baseline, unsigned baseline_count,
                           const YudiIccTxnEvidence *evidence,
                           unsigned *decision)
{
    unsigned unchanged;

    if (!current || !current_count || !baseline ||
        current_count > YUDI_ICC_TXN_MAX_COMMANDS ||
        !baseline_count || baseline_count > YUDI_ICC_TXN_MAX_COMMANDS ||
        !evidence || !decision)
        return YUDI_ICC_TXN_INPUT;
    if (!evidence_valid(evidence) || !evidence->baseline_confirmed ||
        evidence->baseline_generation != evidence->ledger_generation)
        return YUDI_ICC_TXN_EVIDENCE;

    for (unsigned i = 0; i < current_count; ++i) {
        const YudiVmCmd *c = &current[i];
        if (!c->address || c->voter_index != evidence->voter_index)
            return YUDI_ICC_TXN_INPUT;
        if (!command_payload_valid(c)) return YUDI_ICC_TXN_DATA;
        if (i && c->vcd < current[i - 1].vcd) return YUDI_ICC_TXN_ORDER;
    }
    for (unsigned i = 0; i < baseline_count; ++i) {
        const YudiVmCmd *c = &baseline[i];
        if (!c->address || c->voter_index != evidence->voter_index)
            return YUDI_ICC_TXN_INPUT;
        if (!command_payload_valid(c)) return YUDI_ICC_TXN_DATA;
        if (i && c->vcd < baseline[i - 1].vcd) return YUDI_ICC_TXN_ORDER;
    }

    unchanged = current_count == baseline_count;
    if (unchanged) {
        for (unsigned i = 0; i < current_count; ++i) {
            if (current[i].address != baseline[i].address ||
                current[i].vcd != baseline[i].vcd ||
                current[i].voter_index != baseline[i].voter_index ||
                current[i].x != baseline[i].x ||
                current[i].y != baseline[i].y ||
                current[i].valid != baseline[i].valid ||
                current[i].commit != baseline[i].commit ||
                current[i].wait != baseline[i].wait ||
                current[i].data != baseline[i].data) {
                unchanged = 0;
                break;
            }
        }
    }
    *decision = unchanged && evidence->rsc_freshness_confirmed == 1;
    return YUDI_ICC_TXN_OK;
}
