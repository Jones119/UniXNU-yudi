/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stage 10 RPMh/RSC transport error-injection matrix.
 *
 * Reuses the stage-8 host fixture (test_yudi_rpmh_transport.c) rather than
 * re-modelling the TCS register window: the fake is the same one the transport
 * contract already uses, and the production module under test is unmodified.
 * Only the negative cross-cutting invariants are new here:
 *   - after a retained failure no later execute(), init() or write occurs;
 *   - a busy/re-entry refusal happens before any register access;
 *   - the bounded deterministic loop repeats the transitions with a fixed
 *     seed and reports its iteration count.
 * No device, MMIO mapping, RPMh hardware or CM3 access. */
#include <inttypes.h>

#define main yudi_stage10_rpmh_reference_main
#include "test_yudi_rpmh_transport.c"
#undef main

static int stage10_rpmh_expect(int mode, int expect_rc, int expect_retained,
                               unsigned fail_write, unsigned fail_cleanup,
                               unsigned busy, unsigned completion_delay)
{
    YudiRpmhTransport t = {0};
    YudiRpmhTcsDesc d = make_desc(1u);
    YudiRpmhCommand commands[2];
    YudiRpmhResult r;
    Fake f;
    YudiRpmhRegOps ops;
    unsigned writes_after_failure;

    standard_commands(commands);
    fake_configure(&f, &d, commands, 2u);
    f.mode = (unsigned)mode;
    f.completion_delay = completion_delay;
    f.fail_write_at = fail_write;
    f.fail_cleanup = fail_cleanup;
    if (busy) f.regs[f.status_off / 4u] = 0u;
    ops = fake_ops(&f);

    CHECK(yudi_rpmh_transport_init(&t) == YUDI_RPMH_OK);
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, commands, 2u, 1000u, &r) ==
          expect_rc);
    CHECK(r.error == expect_rc);
    CHECK(r.retained == (unsigned)expect_retained);
    writes_after_failure = f.writes;

    if (expect_retained) {
        /* Sticky: no second transaction, no init laundering, no new write. */
        CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, commands, 2u, 1000u,
                                          &r) == YUDI_RPMH_ERR_RETAINED);
        CHECK(r.error == YUDI_RPMH_ERR_RETAINED);
        CHECK(f.writes == writes_after_failure);
        CHECK(yudi_rpmh_transport_init(&t) == YUDI_RPMH_ERR_RETAINED);
        CHECK(t.state == YUDI_RPMH_STATE_RETAINED);
    } else if (expect_rc == YUDI_RPMH_OK) {
        CHECK(t.state == YUDI_RPMH_STATE_DONE);
    } else {
        CHECK(t.state == YUDI_RPMH_STATE_IDLE);
    }
    return 0;
}

/* Deterministic bounded loop. A fixed xorshift32 seed selects the transition
 * and, for retained cases, proves that a follow-up execute performs no
 * register write. 4096 iterations keep the suite far below one minute. */
#define STAGE10_RPMH_ITERATIONS 4096u

static void stage10_rpmh_stability_loop(void)
{
    uint32_t seed = UINT32_C(0x9e3779b9);
    unsigned retained_cases = 0, clean_cases = 0;

    for (unsigned i = 0; i < STAGE10_RPMH_ITERATIONS; ++i) {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        switch (seed % 7u) {
        case 0:
            CHECK(stage10_rpmh_expect(FAKE_NORMAL, YUDI_RPMH_OK, 0, 0, 0, 0,
                                      1u + (seed % 3u)) == 0);
            ++clean_cases;
            break;
        case 1:
            CHECK(stage10_rpmh_expect(FAKE_TIMEOUT, YUDI_RPMH_ERR_TIMEOUT, 1,
                                      0, 0, 0, 2u) == 0);
            ++retained_cases;
            break;
        case 2:
            CHECK(stage10_rpmh_expect(FAKE_PARTIAL, YUDI_RPMH_ERR_PARTIAL, 1,
                                      0, 0, 0, 1u) == 0);
            ++retained_cases;
            break;
        case 3:
            CHECK(stage10_rpmh_expect(FAKE_NORMAL, YUDI_RPMH_ERR_CLEANUP, 1,
                                      0, 1u, 0, 2u) == 0);
            ++retained_cases;
            break;
        case 4:
            CHECK(stage10_rpmh_expect(FAKE_NORMAL, YUDI_RPMH_ERR_IO, 1, 1u, 0,
                                      0, 2u) == 0);
            ++retained_cases;
            break;
        case 5:
            CHECK(stage10_rpmh_expect(FAKE_NORMAL, YUDI_RPMH_ERR_TCS_BUSY, 0, 0,
                                      0, 1u, 2u) == 0);
            ++clean_cases;
            break;
        default:
            CHECK(stage10_rpmh_expect(FAKE_FRESH_IRQ_INCOMPLETE,
                                      YUDI_RPMH_ERR_TIMEOUT, 1, 0, 0, 0, 2u) ==
                  0);
            ++retained_cases;
            break;
        }
    }
    printf("PASS: stage10 rpmh stability loop seed=0x9e3779b9 iterations=%u "
           "retained=%u clean=%u\n",
           STAGE10_RPMH_ITERATIONS, retained_cases, clean_cases);
}

int main(void)
{
    /* Bounded wait: no completion transition, retained, zero later writes. */
    CHECK(stage10_rpmh_expect(FAKE_TIMEOUT, YUDI_RPMH_ERR_TIMEOUT, 1, 0, 0, 0,
                              2u) == 0);
    /* Wrong ACK: a fresh IRQ with incomplete command status is not success. */
    CHECK(stage10_rpmh_expect(FAKE_FRESH_IRQ_INCOMPLETE, YUDI_RPMH_ERR_TIMEOUT,
                              1, 0, 0, 0, 2u) == 0);
    CHECK(stage10_rpmh_expect(FAKE_FRESH_IRQ_BUSY, YUDI_RPMH_ERR_TIMEOUT, 1, 0,
                              0, 0, 2u) == 0);
    CHECK(stage10_rpmh_expect(FAKE_FRESH_IRQ_COMPLETE_BUSY,
                              YUDI_RPMH_ERR_PARTIAL, 1, 0, 0, 0, 2u) == 0);
    /* Cleanup failure after commands completed: success is not claimed. */
    CHECK(stage10_rpmh_expect(FAKE_NORMAL, YUDI_RPMH_ERR_CLEANUP, 1, 0, 1u, 0,
                              2u) == 0);
    /* Partial completion. */
    CHECK(stage10_rpmh_expect(FAKE_PARTIAL, YUDI_RPMH_ERR_PARTIAL, 1, 0, 0, 0,
                              1u) == 0);
    /* Write callback failure is conservatively retained. */
    CHECK(stage10_rpmh_expect(FAKE_NORMAL, YUDI_RPMH_ERR_IO, 1, 1u, 0, 0,
                              2u) == 0);
    /* Busy TCS is refused before any write and is not retained. */
    CHECK(stage10_rpmh_expect(FAKE_NORMAL, YUDI_RPMH_ERR_TCS_BUSY, 0, 0, 0, 1u,
                              2u) == 0);
    /* Nested re-entry is refused before touching a register. */
    {
        YudiRpmhTransport t = {0};
        YudiRpmhTcsDesc d = make_desc(1u);
        YudiRpmhCommand commands[2];
        YudiRpmhResult r;
        Fake f;
        YudiRpmhRegOps ops;

        standard_commands(commands);
        fake_configure(&f, &d, commands, 2u);
        f.mode = FAKE_NORMAL;
        f.completion_delay = 2u;
        ops = fake_ops(&f);
        f.reenter_transport = &t;
        f.reenter_desc = &d;
        f.reenter_ops = &ops;
        f.reenter_cmd = commands;
        f.reenter_at_read = 2u;
        CHECK(yudi_rpmh_transport_init(&t) == YUDI_RPMH_OK);
        CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, commands, 2u, 1000u,
                                          &r) == YUDI_RPMH_OK);
        CHECK(f.reenter_called == 1u);
        CHECK(f.reenter_rc == YUDI_RPMH_ERR_REENTRY);
        CHECK(f.reenter_writes_after == f.reenter_writes_before);
    }

    stage10_rpmh_stability_loop();
    puts("PASS: stage10 RPMh error-injection matrix (host-only)");
    return 0;
}
