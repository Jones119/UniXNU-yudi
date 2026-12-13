/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Commit-layer fault injection at the two transaction call sites. The real
 * transaction implementation still runs unless a fault is selected; no
 * production test hooks or linker-specific wrapping are required. */
#define main yudi_icc_commit_original_main
#include "test_yudi_icc_commit.c"
#undef main

static int inject_next_rc;
static int inject_done_rc;

static int fault_exec_next(YudiIccTxnExec *, uint32_t, unsigned, unsigned *);
static int fault_exec_done(YudiIccTxnExec *, unsigned, uint32_t, int,
                           unsigned, int);

#define yudi_icc_txn_exec_next fault_exec_next
#define yudi_icc_txn_exec_done fault_exec_done
#include "yudi_icc_commit.c"
#undef yudi_icc_txn_exec_next
#undef yudi_icc_txn_exec_done

static int fault_exec_next(YudiIccTxnExec *exec, uint32_t generation,
                           unsigned ready, unsigned *segment)
{
    if (inject_next_rc) return inject_next_rc;
    return yudi_icc_txn_exec_next(exec, generation, ready, segment);
}

static int fault_exec_done(YudiIccTxnExec *exec, unsigned segment,
                           uint32_t generation, int transport_rc,
                           unsigned complete, int cleanup_rc)
{
    if (inject_done_rc) return inject_done_rc;
    return yudi_icc_txn_exec_done(exec, segment, generation, transport_rc,
                                  complete, cleanup_rc);
}

static void fault_setup(YudiProviderLedger *l, YudiIccCommitBinding *binding,
                        Fake *fake)
{
    assert(l != NULL);
    fixture_multisegment(l);
    *fake = make_fake(l);
    binding_defaults(binding, l, fake);
}

int main(void)
{
    YudiProviderLedger *l = calloc(1, sizeof(*l));
    YudiIccCommitBinding binding;
    Fake fake;
    int rc;

    fault_setup(l, &binding, &fake);
    inject_next_rc = YUDI_ICC_TXN_STATE;
    rc = yudi_icc_commit_ddr(&binding, 781250);
    assert(rc == YUDI_GMU_DDR_PENDING);
    assert(binding.last_error == YUDI_ICC_COMMIT_ERR_STATE);
    assert(fake.calls == 0);
    assert(binding.last_result.transport_calls == 0);
    assert(binding.last_result.status == YUDI_ICC_COMMIT_STATUS_PROTOCOL);
    assert(binding.last_result.protocol_error == 1);
    assert(binding.last_result.retained == 1);
    assert(binding.last_result.hardware_retained == 0);
    assert(binding.last_result.partial_send == 0);
    assert(binding.last_result.safe_reject == 0);
    assert(binding.last_result.ledger_unsynced == 1);
    inject_next_rc = 0;
    free(l);

    l = calloc(1, sizeof(*l));
    fault_setup(l, &binding, &fake);
    inject_done_rc = YUDI_ICC_TXN_STATE;
    rc = yudi_icc_commit_ddr(&binding, 781250);
    assert(rc == YUDI_GMU_DDR_PENDING);
    assert(binding.last_error == YUDI_ICC_COMMIT_ERR_STATE);
    assert(fake.calls == 1);
    assert(binding.last_result.status == YUDI_ICC_COMMIT_STATUS_PROTOCOL);
    assert(binding.last_result.protocol_error == 1);
    assert(binding.last_result.retained == 1);
    assert(binding.last_result.hardware_retained == 1);
    assert(binding.last_result.safe_reject == 0);
    assert(binding.last_result.ledger_unsynced == 1);
    inject_done_rc = 0;
    free(l);

    puts("PASS: ICC commit exec_next/exec_done exceptions are retained and never safe business rejection");
    return 0;
}
