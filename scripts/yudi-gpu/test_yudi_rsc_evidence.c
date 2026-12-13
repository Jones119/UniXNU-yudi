/* Tests for conservative read-only RSC ownership/freshness classification. */
#include <assert.h>
#include <stdio.h>
#include "yudi_rsc_evidence.h"

int main(void)
{
    YudiRscEvidence e;

    assert(yudi_rsc_evidence_classify(0, 1, 0, 0, 0, 0, &e) == 0);
    assert(e.activity == YUDI_RSC_TCS_IDLE);
    assert(e.ownership == YUDI_RSC_OWNER_UNKNOWN);
    assert(e.freshness == YUDI_RSC_FRESH_UNKNOWN);
    assert(e.completion == YUDI_RSC_COMPLETION_UNKNOWN);

    assert(yudi_rsc_evidence_classify(1u << 8, 1, 0xffff, 0xffff,
                                      0, 1, &e) == 0);
    assert(e.activity == YUDI_RSC_TCS_ENABLED_UNKNOWN);
    assert(e.completion == YUDI_RSC_COMPLETION_UNKNOWN);
    assert(e.ownership == YUDI_RSC_OWNER_UNKNOWN);

    /* Complete status bits and idle control still do not identify owner or
     * establish that the retained words are one fresh batch. */
    assert(yudi_rsc_evidence_classify(0, 1, 0, 0, 0, 0, &e) == 0);
    assert(e.completion == YUDI_RSC_COMPLETION_UNKNOWN);
    assert(yudi_rsc_evidence_classify(0, 1, 0, 0, 1u << 16, 0, &e) == 0);
    assert(e.completion == YUDI_RSC_COMPLETION_HAS_COMPLETE_BITS);
    assert(e.freshness == YUDI_RSC_FRESH_UNKNOWN);

    assert(yudi_rsc_evidence_classify(0, 1, 0, 0, 0, 1, &e) == 0);
    assert(e.completion == YUDI_RSC_COMPLETION_UNKNOWN);

    /* A read sequence with monotonic sequence numbers and unchanged words
     * proves only read stability, not that the last commit is current. */
    assert(yudi_rsc_evidence_sequence(8, 7, 0, 0, &e) == 0);
    assert(e.freshness == YUDI_RSC_FRESH_READ_STABLE_ONLY);
    assert(yudi_rsc_evidence_sequence(9, 8, 1, 0, &e) == 0);
    assert(e.freshness == YUDI_RSC_FRESH_UNKNOWN);
    assert(yudi_rsc_evidence_sequence(10, 9, 0, 0, &e) == 0);
    assert(e.freshness == YUDI_RSC_FRESH_READ_STABLE_ONLY);
    assert(yudi_rsc_evidence_sequence(8, 8, 0, 0, &e) ==
           YUDI_RSC_EVIDENCE_STALE_SEQUENCE);
    assert(yudi_rsc_evidence_sequence(9, 8, 0, 1, &e) ==
           YUDI_RSC_EVIDENCE_READ_FAILURE);
    assert(yudi_rsc_evidence_classify(0, 1, 0, 0, 0, 0, NULL) == -1);
    puts("PASS: yudi RSC evidence remains unknown without owner/generation proof");
    return 0;
}
