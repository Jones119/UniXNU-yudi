/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host tests for the clock common-CX-vote lease adapter. */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "yudi_cx_lease.h"

extern char bootsessionuuid_string[37];
char bootsessionuuid_string[37] = "123e4567-e89b-12d3-a456-426614174000";

static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_t holder;
static int locked;
static unsigned fail_have_call;
static unsigned lock_calls, unlock_calls, have_calls, alloc_calls;

static void lock_fn(void *ctx)
{
    (void)ctx;
    ++lock_calls;
    assert(pthread_mutex_lock(&mutex) == 0);
    holder = pthread_self();
    locked = 1;
}
static void unlock_fn(void *ctx)
{
    (void)ctx;
    assert(locked);
    locked = 0;
    ++unlock_calls;
    assert(pthread_mutex_unlock(&mutex) == 0);
}
static unsigned have_fn(void *ctx)
{
    (void)ctx;
    ++have_calls;
    if (fail_have_call && have_calls == fail_have_call) return 0;
    return locked && pthread_equal(holder, pthread_self());
}
int yudi_rsc_platform_lock_alloc(YudiIccRuntimeOps *ops)
{
    ++alloc_calls;
    ops->lock = lock_fn;
    ops->unlock = unlock_fn;
    ops->have_lock = have_fn;
    return 0;
}

static unsigned legacy_find_calls, filtered_find_calls, send_calls;
static unsigned acquire_calls, bind_calls, release_calls;
static void reset_call_counts(void)
{
    legacy_find_calls = filtered_find_calls = send_calls = 0;
    acquire_calls = bind_calls = release_calls = 0;
}

int __real_yudi_rsc_find_active_tcs(const YudiMmio *, unsigned *);
int __wrap_yudi_rsc_find_active_tcs(const YudiMmio *rsc, unsigned *tcs)
{
    ++legacy_find_calls;
    return __real_yudi_rsc_find_active_tcs(rsc, tcs);
}
int __real_yudi_rsc_find_active_tcs_filtered(
    const YudiMmio *, unsigned *, YudiRscTcsAvailableFn, void *);
int __wrap_yudi_rsc_find_active_tcs_filtered(
    const YudiMmio *rsc, unsigned *tcs, YudiRscTcsAvailableFn available,
    void *ctx)
{
    ++filtered_find_calls;
    return __real_yudi_rsc_find_active_tcs_filtered(rsc, tcs, available, ctx);
}
int __real_yudi_rsc_send_single(const YudiMmio *, unsigned, uint32_t, uint32_t);
int __wrap_yudi_rsc_send_single(const YudiMmio *rsc, unsigned tcs,
                               uint32_t address, uint32_t data)
{
    ++send_calls;
    return __real_yudi_rsc_send_single(rsc, tcs, address, data);
}
int __real_yudi_rsc_runtime_acquire(const YudiIccLeaseAcquire *);
int __wrap_yudi_rsc_runtime_acquire(const YudiIccLeaseAcquire *a)
{
    ++acquire_calls;
    return __real_yudi_rsc_runtime_acquire(a);
}
int __real_yudi_rsc_runtime_bind(uint32_t, uint32_t);
int __wrap_yudi_rsc_runtime_bind(uint32_t owner, uint32_t tcs)
{
    ++bind_calls;
    return __real_yudi_rsc_runtime_bind(owner, tcs);
}
int __real_yudi_rsc_runtime_release(uint32_t, unsigned);
int __wrap_yudi_rsc_runtime_release(uint32_t owner, unsigned cleanup)
{
    ++release_calls;
    return __real_yudi_rsc_runtime_release(owner, cleanup);
}

typedef struct {
    uint32_t kind, offset, value;
} Op;

enum { MAX_OPS = 12000 };
typedef struct {
    uint32_t regs[0x10000 / 4];
    Op ops[MAX_OPS];
    unsigned op_count;
    unsigned writes, reads, delays, finds, sends;
    unsigned timeout, all_busy;
} Fake;

static void record_op(Fake *f, uint32_t kind, uint32_t offset, uint32_t value)
{
    assert(f->op_count < MAX_OPS);
    f->ops[f->op_count].kind = kind;
    f->ops[f->op_count].offset = offset;
    f->ops[f->op_count].value = value;
    ++f->op_count;
}

static uint32_t rd(void *ctx, uint32_t off)
{
    Fake *f = ctx;
    uint32_t value;
    ++f->reads;
    assert(off < sizeof(f->regs));
    value = f->regs[off / 4];
    if (f->timeout && off >= 0xd00 && (off - 0xd00) % 0x2a0 == 0x3c)
        value = 0;
    if (!f->timeout && off >= 0xd00 && (off - 0xd00) % 0x2a0 == 0x3c)
        value = 1u << 16;
    record_op(f, 'R', off, value);
    return value;
}
static void wr(void *ctx, uint32_t off, uint32_t value)
{
    Fake *f = ctx;
    ++f->writes;
    assert(off < sizeof(f->regs));
    f->regs[off / 4] = value;
    record_op(f, 'W', off, value);
}
static void delay_fn(void *ctx, uint32_t us)
{
    Fake *f = ctx;
    assert(us == 100);
    ++f->delays;
    record_op(f, 'D', us, 0);
}

static void assert_same_ops(const Fake *a, const Fake *b)
{
    assert(a->op_count == b->op_count);
    assert(memcmp(a->ops, b->ops, a->op_count * sizeof(a->ops[0])) == 0);
    assert(a->writes == b->writes && a->reads == b->reads &&
           a->delays == b->delays);
}
static YudiMmio mmio(Fake *f)
{
    YudiMmio io;
    memset(&io, 0, sizeof(io));
    io.read = rd; io.write = wr; io.udelay = delay_fn; io.ctx = f;
    return io;
}
static YudiCxLeaseClient clock_client(void)
{
    YudiCxLeaseClient c;
    memset(&c, 0, sizeof(c));
    c.owner_id = YUDI_RSC_WRITER_GPU_CLOCK;
    c.observer_ids[0] = YUDI_RSC_WRITER_KEYBOARD;
    c.observer_ids[1] = YUDI_RSC_WRITER_GPU_POWER;
    c.observer_count = 2;
    return c;
}
static void reset_fake(Fake *f)
{
    memset(f, 0, sizeof(*f));
}

static void test_stage_exit_classification(void)
{
    const int exits[] = {18, 20, 25, 26, 28, 29, 30, 40};
    for (unsigned stage = 1; stage <= 40; ++stage) {
        int expected = YUDI_CLOCK_STAGE_COMMON_VOTE;
        for (unsigned i = 0; i < sizeof(exits) / sizeof(exits[0]); ++i)
            if ((int)stage == exits[i]) expected = exits[i];
        if (stage == 27 || (stage > 30 && stage != 40))
            expected = YUDI_CLOCK_STAGE_INVALID;
        assert(yudi_clock_stage_classify(stage) == expected);
        if (expected > 0) {
            const unsigned before = alloc_calls + lock_calls;
            /* Classification itself has no runtime side effects.  The probe
             * dispatches these values before mapping and common vote. */
            assert(yudi_clock_stage_classify(stage) == expected);
            assert(alloc_calls + lock_calls == before);
        }
    }
}

int main(void)
{
    test_stage_exit_classification();
    Fake f, baseline;
    YudiMmio io;
    YudiCxLeaseClient client = clock_client();
    unsigned tcs;
    int selected, cleanup;

    reset_fake(&f); f.timeout = 0; io = mmio(&f); tcs = 99;
    reset_call_counts();
    assert(yudi_cx_vote_with_lease(&io, &tcs, &client, 0,
                                   &selected, &cleanup) == 0);
    assert(selected && cleanup && tcs == 0);
    assert(lock_calls == 0 && unlock_calls == 0 && alloc_calls == 0);
    assert(legacy_find_calls == 1 && filtered_find_calls == 0);
    assert(send_calls == 1 && acquire_calls == 0 && bind_calls == 0 &&
           release_calls == 0);
    baseline = f;

    reset_fake(&f); io = mmio(&f); tcs = 99;
    reset_call_counts();
    assert(yudi_cx_vote_with_lease(&io, &tcs, &client, 1,
                                   &selected, &cleanup) == 0);
    assert(selected && cleanup);
    assert_same_ops(&baseline, &f);
    assert(lock_calls == 1 && unlock_calls == 1 && alloc_calls == 1);
    assert(legacy_find_calls == 0 && filtered_find_calls == 1);
    assert(send_calls == 1 && acquire_calls == 1 && bind_calls == 1 &&
           release_calls == 1);
    assert(yudi_rsc_runtime_snapshot()->release_count == 1);
    {
        YudiRscRegistrySnapshot registry;
        memset(&registry, 0xa5, sizeof(registry));
        assert(yudi_rsc_runtime_registry_snapshot(&registry) == 0);
        assert(registry.init_state == YUDI_RSC_RUNTIME_READY);
        assert(registry.unregistered_known_writers == 2);
        assert(registry.release_count == 1 && registry.retained_count == 0);
        assert(registry.writers[YUDI_RSC_WRITER_KEYBOARD - 1].registered == 1);
        assert(registry.writers[YUDI_RSC_WRITER_KEYBOARD - 1].same_lock == 0);
        assert(registry.writers[YUDI_RSC_WRITER_GPU_POWER - 1].registered == 1);
        assert(registry.writers[YUDI_RSC_WRITER_GPU_POWER - 1].same_lock == 0);
        assert(registry.writers[YUDI_RSC_WRITER_GPU_CLOCK - 1].registered == 1);
        assert(registry.writers[YUDI_RSC_WRITER_GPU_CLOCK - 1].same_lock == 1);
        assert(registry.writers[YUDI_RSC_WRITER_GPU_CLOCK - 1].drv == 2);
    }
    /* Clock=1, keyboard/power observer=0: both still count as not upgraded. */
    assert(yudi_rsc_runtime_same_drv_unregistered_count() == 2);
    assert(yudi_rsc_runtime_register_writer(YUDI_RSC_WRITER_GPU_POWER, 2, 1) == 0);
    assert(yudi_rsc_runtime_same_drv_unregistered_count() == 1);
    assert(yudi_rsc_runtime_register_writer(YUDI_RSC_WRITER_KEYBOARD, 2, 1) == 0);
    assert(yudi_rsc_runtime_same_drv_unregistered_count() == 0);

    reset_fake(&f); f.timeout = 1; io = mmio(&f); tcs = 99;
    reset_call_counts();
    assert(yudi_cx_vote_with_lease(&io, &tcs, &client, 0,
                                   &selected, &cleanup) == -5);
    assert(selected && !cleanup);
    assert(lock_calls == 1 && unlock_calls == 1); /* prior successful call */
    baseline = f;
    reset_fake(&f); f.timeout = 1; io = mmio(&f); tcs = 99;
    reset_call_counts();
    assert(yudi_cx_vote_with_lease(&io, &tcs, &client, 1,
                                   &selected, &cleanup) == -5);
    assert(selected && !cleanup);
    assert_same_ops(&baseline, &f);
    assert(f.delays == 5000);
    assert(lock_calls == 2 && unlock_calls == 2);
    assert(filtered_find_calls == 1 && send_calls == 1 &&
           acquire_calls == 1 && bind_calls == 1 && release_calls == 1);
    assert(yudi_rsc_runtime_snapshot()->retained_count == 1);
    assert(yudi_rsc_runtime_snapshot()->tcs_blocked[0]);
    {
        YudiRscRegistrySnapshot registry;
        assert(yudi_rsc_runtime_registry_snapshot(&registry) == 0);
        assert(registry.release_count == 1 && registry.retained_count == 1);
        assert(registry.last_release_owner == YUDI_RSC_WRITER_GPU_CLOCK);
        assert(registry.last_release_cleanup_complete == 0);
        assert(registry.last_release_rc == 0);
        assert(registry.lease_state == YUDI_IL_LEASE_RETAINED);
        assert(registry.last_release_tcs == 0 &&
               registry.tcs_blocked[0] == 1);
    }

    reset_fake(&f); io = mmio(&f); tcs = 1;
    reset_call_counts();
    assert(yudi_cx_vote_with_lease(&io, &tcs, &client, 1,
                                   &selected, &cleanup) == 0);
    assert(send_calls == 1 && bind_calls == 1 && release_calls == 1);
    assert(yudi_rsc_runtime_snapshot()->release_count == 2);
    reset_fake(&f);
    f.regs[(0xd00 + 1 * 0x2a0 + 0x1c) / 4] = 1;
    f.regs[(0xd00 + 2 * 0x2a0 + 0x1c) / 4] = 1;
    io = mmio(&f); tcs = 0;
    reset_call_counts();
    assert(yudi_cx_vote_with_lease(&io, &tcs, &client, 1,
                                   &selected, &cleanup) == -2);
    assert(!selected);
    assert(filtered_find_calls == 1 && send_calls == 0 && bind_calls == 0 &&
           acquire_calls == 1 && release_calls == 1);
    assert(yudi_rsc_runtime_snapshot()->release_count == 3);

    /* Purpose cannot be omitted or swapped for transport evidence. */
    YudiIccLeaseAcquire a;
    memset(&a, 0, sizeof(a));
    a.purpose = YUDI_IL_PURPOSE_NONE;
    assert(yudi_rsc_runtime_acquire(&a) == YUDI_IL_ERR_PURPOSE);
    a.purpose = YUDI_IL_PURPOSE_ICC_TRANSPORT_EVIDENCE;
    assert(yudi_rsc_runtime_acquire(&a) == YUDI_IL_ERR_PURPOSE);
    /* The shared runtime is boot-local; an ICC-purpose acquire is mismatched
     * here.  A separately initialized ICC runtime remains unsupported until
     * the real transport/evidence adapter exists. */

    puts("PASS: clock common CX vote lock-off/on, timeout retain, purpose and count");
    return 0;
}
