/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host runtime-registry tests only; pthread is not used by production kext. */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "yudi_icc_lease.h"

typedef struct {
    pthread_mutex_t mutex;
    pthread_t holder;
    unsigned locked;
    unsigned lock_calls;
    unsigned unlock_calls;
    unsigned block_us;
} MockLock;

static void mock_lock(void *ctx)
{
    MockLock *lock = (MockLock *)ctx;
    ++lock->lock_calls;
    if (lock->block_us) {
        struct timespec ts = {0, (long)lock->block_us * 1000};
        nanosleep(&ts, NULL);
    }
    assert(pthread_mutex_lock(&lock->mutex) == 0);
    lock->holder = pthread_self();
    lock->locked = 1;
}

static void mock_unlock(void *ctx)
{
    MockLock *lock = (MockLock *)ctx;
    assert(lock->locked);
    lock->locked = 0;
    ++lock->unlock_calls;
    assert(pthread_mutex_unlock(&lock->mutex) == 0);
}

static unsigned mock_have_lock(void *ctx)
{
    MockLock *lock = (MockLock *)ctx;
    return lock->locked && pthread_equal(lock->holder, pthread_self());
}

static YudiIccRuntimeOps mock_ops(MockLock *lock)
{
    YudiIccRuntimeOps ops;
    memset(&ops, 0, sizeof(ops));
    ops.context = lock;
    ops.lock = mock_lock;
    ops.unlock = mock_unlock;
    ops.have_lock = mock_have_lock;
    return ops;
}

static const uint8_t session[16] = {
    0x4a,0x3b,0x58,0x37,0xeb,0xe0,0x48,0xb7,
    0x95,0x4b,0x80,0x48,0x74,0xe2,0x5a,0x01,
};

static void init_registry(YudiIccRuntime *rt, MockLock *lock, uint32_t drv)
{
    YudiIccRuntimeOps ops = mock_ops(lock);
    memset(rt, 0, sizeof(*rt));
    assert(yudi_il_runtime_init(rt, YUDI_IL_PURPOSE_BOOT_LOCAL_MUTEX,
                                0, drv, &ops) == YUDI_IL_OK);
}

static YudiIccLeaseAcquire request(uint32_t owner, uint32_t tcs)
{
    YudiIccLeaseAcquire a;
    memset(&a, 0, sizeof(a));
    memcpy(a.session, session, sizeof(a.session));
    a.purpose = YUDI_IL_PURPOSE_BOOT_LOCAL_MUTEX;
    a.drv = 2;
    a.owner_id = owner;
    a.software_generation = 1;
    a.tcs = tcs;
    a.now = 100;
    a.expires_at = 1000;
    return a;
}

static void test_init_and_acquire_release(void)
{
    YudiIccRuntime rt;
    MockLock lock;
    YudiIccLeaseAcquire a;
    memset(&lock, 0, sizeof(lock));
    assert(pthread_mutex_init(&lock.mutex, NULL) == 0);
    init_registry(&rt, &lock, 2);
    a = request(1, YUDI_IL_TCS_ANY);

    assert(yudi_il_runtime_acquire(&rt, &a) == YUDI_IL_OK);
    assert(rt.state == YUDI_IL_LEASE_HELD);
    assert(rt.lease_id == 1 && rt.owner_id == 1);
    assert(lock.locked && lock.lock_calls == 1);
    assert(yudi_il_runtime_acquire(&rt, &a) == YUDI_IL_ERR_RUNTIME_NESTED);
    assert(rt.duplicate_acquire == 1);
    assert(yudi_il_runtime_bind_tcs(&rt, 1, 0) == YUDI_IL_OK);
    assert(rt.tcs == 0);
    assert(yudi_il_runtime_release(&rt, 1, 1) == YUDI_IL_OK);
    assert(rt.state == YUDI_IL_LEASE_RELEASED);
    assert(rt.release_count == 1 && lock.unlock_calls == 1);
    assert(yudi_il_runtime_release(&rt, 1, 1) == YUDI_IL_ERR_RUNTIME_RELEASE);
    assert(rt.release_count == 1 && lock.unlock_calls == 1);
    assert(pthread_mutex_destroy(&lock.mutex) == 0);
}

static void test_uninitialized_cross_drv_and_conflicts(void)
{
    YudiIccRuntime rt;
    MockLock lock;
    YudiIccLeaseAcquire a;
    memset(&lock, 0, sizeof(lock));
    assert(pthread_mutex_init(&lock.mutex, NULL) == 0);
    memset(&rt, 0, sizeof(rt));
    a = request(1, 0);
    assert(yudi_il_runtime_acquire(&rt, &a) == YUDI_IL_ERR_RUNTIME_UNINITIALIZED);

    init_registry(&rt, &lock, 2);
    a.drv = 3;
    assert(yudi_il_runtime_acquire(&rt, &a) == YUDI_IL_ERR_RUNTIME_DOMAIN);
    a = request(1, 0);
    a.expires_at = 100;
    assert(yudi_il_runtime_acquire(&rt, &a) == YUDI_IL_ERR_LEASE);
    assert(rt.state == YUDI_IL_LEASE_UNKNOWN);
    a = request(1, 0);
    a.conflicting = 1;
    assert(yudi_il_runtime_acquire(&rt, &a) == YUDI_IL_ERR_LEASE_CONFLICT);
    assert(rt.state == YUDI_IL_LEASE_UNKNOWN);
    assert(pthread_mutex_destroy(&lock.mutex) == 0);
}

static void test_retained_timeout_blocks_tcs_reuse(void)
{
    YudiIccRuntime rt;
    MockLock lock;
    YudiIccLeaseAcquire a;
    memset(&lock, 0, sizeof(lock));
    assert(pthread_mutex_init(&lock.mutex, NULL) == 0);
    init_registry(&rt, &lock, 2);
    a = request(1, 0);
    assert(yudi_il_runtime_acquire(&rt, &a) == YUDI_IL_OK);
    assert(yudi_il_runtime_release(&rt, 1, 0) == YUDI_IL_OK);
    assert(rt.state == YUDI_IL_LEASE_RETAINED);
    assert(rt.retained_count == 1 && rt.release_count == 0);
    assert(rt.tcs_blocked[0] == 1);
    assert(!yudi_il_runtime_tcs_available(&rt, 0));
    assert(yudi_il_runtime_tcs_available(&rt, 1));
    assert(lock.unlock_calls == 1);

    a = request(2, YUDI_IL_TCS_ANY);
    assert(yudi_il_runtime_acquire(&rt, &a) == YUDI_IL_OK);
    assert(yudi_il_runtime_bind_tcs(&rt, 2, 0) == YUDI_IL_ERR_RUNTIME_TCS_RETAINED);
    assert(yudi_il_runtime_release(&rt, 2, 1) == YUDI_IL_OK);
    assert(pthread_mutex_destroy(&lock.mutex) == 0);
}

typedef struct {
    YudiIccRuntime *rt;
    YudiIccLeaseAcquire acquire;
    int rc;
    unsigned held_at_acquire;
} Contestant;

static void *contend(void *ctx)
{
    Contestant *c = (Contestant *)ctx;
    c->rc = yudi_il_runtime_acquire(c->rt, &c->acquire);
    c->held_at_acquire = c->rt->state == YUDI_IL_LEASE_HELD &&
                         c->rt->owner_id == c->acquire.owner_id;
    if (c->rc == 0) {
        struct timespec ts = {0, 2000000};
        nanosleep(&ts, NULL);
        c->rc = yudi_il_runtime_release(c->rt, c->acquire.owner_id, 1);
    }
    return NULL;
}

static void test_two_writers_serialize(void)
{
    YudiIccRuntime rt;
    MockLock lock;
    pthread_t first, second;
    Contestant a, b;
    memset(&lock, 0, sizeof(lock));
    assert(pthread_mutex_init(&lock.mutex, NULL) == 0);
    init_registry(&rt, &lock, 2);
    lock.block_us = 1000;
    memset(&a, 0, sizeof(a));
    memset(&b, 0, sizeof(b));
    a.rt = b.rt = &rt;
    a.acquire = request(1, 0);
    b.acquire = request(2, 0);
    assert(pthread_create(&first, NULL, contend, &a) == 0);
    struct timespec ts = {0, 5000000};
    nanosleep(&ts, NULL);
    assert(pthread_create(&second, NULL, contend, &b) == 0);
    assert(pthread_join(first, NULL) == 0);
    assert(pthread_join(second, NULL) == 0);
    assert(a.rc == 0 && b.rc == 0);
    assert(a.held_at_acquire && b.held_at_acquire);
    assert(lock.lock_calls == 2 && lock.unlock_calls == 2);
    assert(rt.release_count == 2 && rt.conflicts == 0);
    assert(pthread_mutex_destroy(&lock.mutex) == 0);
}

int main(void)
{
    test_init_and_acquire_release();
    test_uninitialized_cross_drv_and_conflicts();
    test_retained_timeout_blocks_tcs_reuse();
    test_two_writers_serialize();
    puts("PASS: test_yudi_icc_runtime");
    return 0;
}
