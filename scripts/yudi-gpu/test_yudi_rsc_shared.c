/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Two logical writers through one process-wide runtime singleton. */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "yudi_rsc_runtime.h"

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t g_holder;
static int g_locked;
static unsigned g_alloc_calls;
static unsigned g_lock_calls;
static unsigned g_unlock_calls;

static void lock_lock(void *ctx)
{
    (void)ctx;
    ++g_lock_calls;
    assert(pthread_mutex_lock(&g_lock) == 0);
    g_holder = pthread_self();
    g_locked = 1;
}

static void lock_unlock(void *ctx)
{
    (void)ctx;
    assert(g_locked);
    g_locked = 0;
    ++g_unlock_calls;
    assert(pthread_mutex_unlock(&g_lock) == 0);
}

static unsigned lock_have(void *ctx)
{
    (void)ctx;
    return g_locked && pthread_equal(g_holder, pthread_self());
}

int yudi_rsc_platform_lock_alloc(YudiIccRuntimeOps *ops)
{
    ++g_alloc_calls;
    if (getenv("YUDI_RSC_TEST_ALLOC_FAIL"))
        return YUDI_IL_ERR_RUNTIME_UNINITIALIZED;
    if (getenv("YUDI_RSC_TEST_INIT_RACE")) sched_yield();
    ops->lock = lock_lock;
    ops->unlock = lock_unlock;
    ops->have_lock = lock_have;
    return 0;
}

typedef struct {
    pthread_mutex_t mutex;
    pthread_t holder;
    int locked;
} PrivateLock;

static void private_lock(void *ctx)
{
    PrivateLock *p = ctx;
    assert(pthread_mutex_lock(&p->mutex) == 0);
    p->holder = pthread_self();
    p->locked = 1;
}

static void private_unlock(void *ctx)
{
    PrivateLock *p = ctx;
    assert(p->locked);
    p->locked = 0;
    assert(pthread_mutex_unlock(&p->mutex) == 0);
}

static unsigned private_have(void *ctx)
{
    PrivateLock *p = ctx;
    return p->locked && pthread_equal(p->holder, pthread_self());
}

static void private_init(YudiIccRuntime *rt, PrivateLock *p)
{
    YudiIccRuntimeOps ops;
    memset(p, 0, sizeof(*p));
    assert(pthread_mutex_init(&p->mutex, NULL) == 0);
    memset(&ops, 0, sizeof(ops));
    ops.context = p;
    ops.lock = private_lock;
    ops.unlock = private_unlock;
    ops.have_lock = private_have;
    assert(yudi_il_runtime_init(rt, YUDI_IL_PURPOSE_BOOT_LOCAL_MUTEX,
                                2, 2, &ops) == 0);
}

static YudiIccLeaseAcquire acquire(uint32_t owner)
{
    YudiIccLeaseAcquire a;
    memset(&a, 0, sizeof(a));
    for (unsigned i = 0; i < YUDI_IL_SESSION_BYTES; ++i) a.session[i] = (uint8_t)(i + 1);
    a.purpose = YUDI_IL_PURPOSE_BOOT_LOCAL_MUTEX;
    a.drv = 2;
    a.owner_id = owner;
    a.software_generation = 1;
    a.tcs = YUDI_IL_TCS_ANY;
    a.now = 1;
    a.expires_at = 1000;
    return a;
}

static void test_two_instances_negative(void)
{
    YudiIccRuntime first, second;
    PrivateLock first_lock, second_lock;
    YudiIccLeaseAcquire a = acquire(YUDI_RSC_WRITER_KEYBOARD);
    private_init(&first, &first_lock);
    private_init(&second, &second_lock);
    /* This is the negative control: two process-local instances both hold
     * their own mutex/lease, so they cannot arbitrate across archives.  Device
     * code must use yudi_rsc_runtime_* instead of constructing either one. */
    assert(yudi_il_runtime_acquire(&first, &a) == 0);
    assert(yudi_il_runtime_acquire(&second, &a) == 0);
    assert(first.state == YUDI_IL_LEASE_HELD);
    assert(second.state == YUDI_IL_LEASE_HELD);
    assert(first.owner_id == second.owner_id);
    assert(yudi_il_runtime_release(&first, a.owner_id, 1) == 0);
    assert(yudi_il_runtime_release(&second, a.owner_id, 1) == 0);
    assert(pthread_mutex_destroy(&first_lock.mutex) == 0);
    assert(pthread_mutex_destroy(&second_lock.mutex) == 0);
}

typedef struct {
    uint32_t owner;
    int acquire_rc;
    int release_rc;
    unsigned was_sole_holder;
} Writer;

static void *writer_main(void *ctx)
{
    Writer *w = (Writer *)ctx;
    YudiIccLeaseAcquire a = acquire(w->owner);
    w->acquire_rc = yudi_rsc_runtime_acquire(&a);
    w->was_sole_holder = yudi_rsc_runtime_snapshot()->owner_id == w->owner &&
                         yudi_rsc_runtime_snapshot()->state == YUDI_IL_LEASE_HELD;
    if (!w->acquire_rc) {
        struct timespec ts = {0, 3000000};
        nanosleep(&ts, NULL);
        w->release_rc = yudi_rsc_runtime_release(w->owner, 1);
    }
    return NULL;
}

#define INIT_THREADS 8
static unsigned init_ready[INIT_THREADS];

static void *init_thread_main(void *ctx)
{
    uintptr_t index = (uintptr_t)ctx;
    init_ready[index] = yudi_rsc_runtime_initialize() == 0 &&
                        yudi_rsc_runtime_available();
    return NULL;
}

static int init_race_main(void)
{
    pthread_t threads[INIT_THREADS];
    assert(setenv("YUDI_RSC_TEST_INIT_RACE", "1", 1) == 0);
    for (uintptr_t i = 0; i < INIT_THREADS; ++i)
        assert(pthread_create(&threads[i], NULL, init_thread_main,
                              (void *)i) == 0);
    for (unsigned i = 0; i < INIT_THREADS; ++i) {
        assert(pthread_join(threads[i], NULL) == 0);
        assert(init_ready[i]);
    }
    assert(g_alloc_calls == 1);
    assert(yudi_rsc_runtime_init_state() == YUDI_RSC_RUNTIME_READY);
    puts("PASS: test_yudi_rsc_init_race");
    return 0;
}

#define REG_THREADS 8
#define REG_ROUNDS 200
static unsigned reg_errors;
static uint32_t reg_writer_id = YUDI_RSC_WRITER_GPU_POWER;

static void *register_writer_main(void *ctx)
{
    uintptr_t index = (uintptr_t)ctx;
    const unsigned rounds = getenv("YUDI_RSC_REG_ONCE") ? 1u : REG_ROUNDS;
    for (unsigned round = 0; round < rounds; ++round) {
        const unsigned same = (index + round) & 1u;
        if (yudi_rsc_runtime_register_writer(reg_writer_id, 2, same) != 0)
            __atomic_fetch_add(&reg_errors, 1, __ATOMIC_RELAXED);
        sched_yield();
    }
    return NULL;
}

static void assert_power_observed(unsigned registered, unsigned same)
{
    YudiRscWriterInfo info;
    memset(&info, 0, sizeof(info));
    assert(yudi_rsc_runtime_writer_info(YUDI_RSC_WRITER_GPU_POWER, &info) == 0);
    assert(info.registered == registered);
    assert(info.uses_same_lock_entry == same);
    assert(info.drv == 2);
}

static int registration_race_main(unsigned mode)
{
    pthread_t threads[REG_THREADS];
    const unsigned thread_count = getenv("YUDI_RSC_REG_TWO") ? 2u : REG_THREADS;
    assert(mode < 3);
    assert(yudi_rsc_runtime_initialize() == 0);
    if (mode == 1) {
        /* Observer-first startup (keyboard init) before power upgrade. */
        assert(yudi_rsc_runtime_register_writer(YUDI_RSC_WRITER_GPU_POWER, 2, 0) == 0);
        assert(yudi_rsc_runtime_register_writer(YUDI_RSC_WRITER_GPU_CLOCK, 2, 0) == 0);
        assert(yudi_rsc_runtime_same_drv_unregistered_count() == 3);
    } else if (mode == 2) {
        /* Power-first upgrade followed by a late keyboard observer. */
        assert(yudi_rsc_runtime_register_writer(YUDI_RSC_WRITER_GPU_POWER, 2, 1) == 0);
        assert(yudi_rsc_runtime_register_writer(YUDI_RSC_WRITER_GPU_POWER, 2, 0) == 0);
        assert(yudi_rsc_runtime_same_drv_unregistered_count() == 2);
    }
    for (uintptr_t i = 0; i < thread_count; ++i)
        assert(pthread_create(&threads[i], NULL, register_writer_main,
                              (void *)i) == 0);
    for (unsigned i = 0; i < thread_count; ++i)
        assert(pthread_join(threads[i], NULL) == 0);
    YudiRscWriterInfo raced;
    memset(&raced, 0, sizeof(raced));
    assert(yudi_rsc_runtime_writer_info(YUDI_RSC_WRITER_GPU_POWER, &raced) == 0);
    fprintf(stderr, "registration mode=%u errors=%u registered=%u same=%u\n",
            mode, reg_errors, raced.registered, raced.uses_same_lock_entry);
    assert_power_observed(1, 1);
    assert(reg_errors == 0);
    assert(yudi_rsc_runtime_register_writer(YUDI_RSC_WRITER_GPU_POWER, 2, 0) == 0);
    assert_power_observed(1, 1);
    /* Power=1; keyboard and clock still need their own SAME=1 registration. */
    assert(yudi_rsc_runtime_same_drv_unregistered_count() == 2);
    assert(yudi_rsc_runtime_register_writer(YUDI_RSC_WRITER_GPU_CLOCK, 2, 0) == 0);
    assert(yudi_rsc_runtime_same_drv_unregistered_count() == 2);
    assert(yudi_rsc_runtime_register_writer(YUDI_RSC_WRITER_KEYBOARD, 2, 1) == 0);
    assert(yudi_rsc_runtime_same_drv_unregistered_count() == 1);
    assert(yudi_rsc_runtime_register_writer(YUDI_RSC_WRITER_GPU_CLOCK, 2, 1) == 0);
    assert(yudi_rsc_runtime_same_drv_unregistered_count() == 0);
    assert(yudi_rsc_runtime_register_writer(YUDI_RSC_WRITER_GPU_CLOCK, 2, 0) == 0);
    assert(yudi_rsc_runtime_same_drv_unregistered_count() == 0);
    assert(yudi_rsc_runtime_register_writer(YUDI_RSC_WRITER_GPU_POWER, 3, 1) ==
           YUDI_IL_ERR_RUNTIME_DOMAIN);
    assert(yudi_rsc_runtime_register_writer(0, 2, 1) ==
           YUDI_IL_ERR_RUNTIME_DOMAIN);
    assert_power_observed(1, 1);
    printf("PASS: test_yudi_rsc_registration_race mode=%u\n", mode);
    return 0;
}

static int shared_main(void)
{
    assert(yudi_rsc_runtime_initialize() == 0);
    assert(yudi_rsc_runtime_available());
    assert(yudi_rsc_runtime_init_state() == YUDI_RSC_RUNTIME_READY);
    assert(g_alloc_calls == 1);
    assert(yudi_rsc_runtime_register_writer(YUDI_RSC_WRITER_KEYBOARD, 2, 1) == 0);
    assert(yudi_rsc_runtime_register_writer(YUDI_RSC_WRITER_GPU_POWER, 2, 0) == 0);
    assert(yudi_rsc_runtime_register_writer(YUDI_RSC_WRITER_GPU_CLOCK, 2, 0) == 0);
    /* Keyboard is SAME=1; power and clock remain observer-only. */
    assert(yudi_rsc_runtime_same_drv_unregistered_count() == 2);

    /* Repeated init/registration must not clear counters or reallocate. */
    YudiIccLeaseAcquire a = acquire(YUDI_RSC_WRITER_KEYBOARD);
    assert(yudi_rsc_runtime_acquire(&a) == 0);
    uint64_t lease_id = yudi_rsc_runtime_snapshot()->lease_id;
    assert(yudi_rsc_runtime_initialize() == 0);
    assert(g_alloc_calls == 1);
    assert(yudi_rsc_runtime_snapshot()->lease_id == lease_id);
    assert(yudi_rsc_runtime_snapshot()->state == YUDI_IL_LEASE_HELD);
    assert(yudi_rsc_runtime_bind(YUDI_RSC_WRITER_GPU_POWER, 0) ==
           YUDI_IL_ERR_RUNTIME_OWNER);
    assert(yudi_rsc_runtime_bind(YUDI_RSC_WRITER_KEYBOARD, 0) == 0);
    assert(yudi_rsc_runtime_release(YUDI_RSC_WRITER_GPU_POWER, 1) ==
           YUDI_IL_ERR_RUNTIME_RELEASE);
    assert(yudi_rsc_runtime_release(YUDI_RSC_WRITER_KEYBOARD, 1) == 0);
    assert(yudi_rsc_runtime_snapshot()->release_count == 1);

    /* Two logical writers serialize through the same singleton. */
    pthread_t first, second;
    Writer keyboard = {YUDI_RSC_WRITER_KEYBOARD, 0, 0, 0};
    Writer icc = {YUDI_RSC_WRITER_ICC, 0, 0, 0};
    assert(yudi_rsc_runtime_register_writer(YUDI_RSC_WRITER_ICC, 2, 1) == 0);
    assert(pthread_create(&first, NULL, writer_main, &keyboard) == 0);
    struct timespec delay = {0, 1000000};
    nanosleep(&delay, NULL);
    assert(pthread_create(&second, NULL, writer_main, &icc) == 0);
    assert(pthread_join(first, NULL) == 0);
    assert(pthread_join(second, NULL) == 0);
    assert(keyboard.acquire_rc == 0 && icc.acquire_rc == 0);
    assert(keyboard.release_rc == 0 && icc.release_rc == 0);
    assert(keyboard.was_sole_holder && icc.was_sole_holder);
    assert(g_lock_calls == g_unlock_calls);

    /* Incomplete cleanup retains the selected TCS for later writers. */
    a = acquire(YUDI_RSC_WRITER_KEYBOARD);
    assert(yudi_rsc_runtime_acquire(&a) == 0);
    assert(yudi_rsc_runtime_bind(YUDI_RSC_WRITER_KEYBOARD, 2) == 0);
    assert(yudi_rsc_runtime_release(YUDI_RSC_WRITER_KEYBOARD, 0) == 0);
    assert(!yudi_rsc_runtime_tcs_available(2));
    a = acquire(YUDI_RSC_WRITER_ICC);
    a.tcs = 2;
    assert(yudi_rsc_runtime_acquire(&a) == YUDI_IL_ERR_RUNTIME_TCS_RETAINED);
    assert(yudi_rsc_runtime_same_drv_unregistered_count() == 2);

    /* Separate process-local instances are not a cross-archive singleton. */
    test_two_instances_negative();
    puts("PASS: test_yudi_rsc_shared");
    return 0;
}

/* Separate process for the sticky allocation-failure path.  A failed once
 * initialization must stay unavailable and refuse registration/acquire. */
static int failure_main(void)
{
    assert(setenv("YUDI_RSC_TEST_ALLOC_FAIL", "1", 1) == 0);
    assert(yudi_rsc_runtime_initialize() == YUDI_IL_ERR_RUNTIME_UNINITIALIZED);
    assert(!yudi_rsc_runtime_available());
    assert(yudi_rsc_runtime_init_state() == YUDI_RSC_RUNTIME_FAILED);
    assert(yudi_rsc_runtime_initialize() == YUDI_IL_ERR_RUNTIME_UNINITIALIZED);
    assert(g_alloc_calls == 1);
    assert(yudi_rsc_runtime_register_writer(YUDI_RSC_WRITER_KEYBOARD, 2, 1) ==
           YUDI_IL_ERR_RUNTIME_UNINITIALIZED);
    YudiIccLeaseAcquire a = acquire(YUDI_RSC_WRITER_KEYBOARD);
    assert(yudi_rsc_runtime_acquire(&a) == YUDI_IL_ERR_RUNTIME_UNINITIALIZED);
    assert(!yudi_rsc_runtime_tcs_available(0));
    assert(yudi_rsc_runtime_bind(YUDI_RSC_WRITER_KEYBOARD, 0) ==
           YUDI_IL_ERR_RUNTIME_UNINITIALIZED);
    assert(yudi_rsc_runtime_release(YUDI_RSC_WRITER_KEYBOARD, 1) ==
           YUDI_IL_ERR_RUNTIME_UNINITIALIZED);
    puts("PASS: test_yudi_rsc_shared_failure");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "failure")) return failure_main();
    if (argc == 2 && !strcmp(argv[1], "init-race")) return init_race_main();
    if (argc == 3 && !strcmp(argv[1], "registration-race"))
        return registration_race_main((unsigned)strtoul(argv[2], NULL, 0));
    if (argc != 1) return 2;
    return shared_main();
}
