/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <stdio.h>
#include <string.h>

#include "test_yudi_gpu_fake.h"
#include "yudi_gpu_adapter.h"

static int failures;

#define CHECK(condition) do { \
    if (!(condition)) { \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        ++failures; \
    } \
} while (0)

static FakeMem mem;
static FakeRegs regs;

static void ring_config(YudiGpuRingConfig *config, uint32_t rb_rptr)
{
    memset(config, 0, sizeof(*config));
    config->rb_base = 0x800;
    config->rb_cntl = 0x802;
    config->rb_rptr_addr = 0x804;
    config->rb_rptr = rb_rptr;
    config->rb_wptr = 0x807;
    config->rb_scratch = 0;
    config->ring_bytes = 8192;
    config->block_bytes = 32;
    config->fence_word_offset = 4;
    config->indirect_opcode = 0x3f;
    config->fence_opcode = 0x46;
    config->fence_event = 0x31;
    config->fence_enable_bit = 27;
    config->fence_irq_bit = 31;
}

/* A test scenario recycle is a reset-owner teardown: the CP is assumed idle
 * and the object is retired before the address is reused.  Nothing else clears
 * the module live-table slot, so a plain memset() cannot restart a lifecycle. */
static void ring_recycle(YudiGpuRing *ring)
{
    uint32_t generation = yudi_gpu_ring_generation(ring);

    if (generation)
        CHECK(yudi_gpu_ring_retire(ring, generation) == YUDI_GPU_RING_OK);
    memset(ring, 0, sizeof(*ring));
}

static void adapter_recycle(YudiGpuAdapter *adapter)
{
    uint32_t generation = yudi_gpu_adapter_generation(adapter);

    if (generation)
        CHECK(yudi_gpu_adapter_retire(adapter, generation) ==
              YUDI_GPU_ADAPTER_OK);
    memset(adapter, 0, sizeof(*adapter));
}

/* The host fake stands in for the platform backend.  Ring programming needs
 * mapped BOs, which the adapter itself refuses to produce, so this test binds
 * the fake operations directly; that is the documented platform-side path.
 * The explicit backends let one test hold two independent live rings. */
static const YudiGpuMemOps *setup_ring_with(FakeMem *m, FakeRegs *r,
                                            YudiGpuBo *ring_bo,
                                            YudiGpuBo *fence_bo,
                                            YudiGpuRing *ring, uint32_t rb_rptr)
{
    YudiGpuRingConfig config;
    const YudiGpuMemOps *ops = fake_mem_init(m);
    const YudiGpuRegOps *rops = fake_regs_init(r);

    ring_config(&config, rb_rptr);
    ring_recycle(ring);
    CHECK(yudi_gpu_ring_init(ring) == YUDI_GPU_RING_OK);
    memset(ring_bo, 0, sizeof(*ring_bo));
    memset(fence_bo, 0, sizeof(*fence_bo));
    if (yudi_gpu_bo_alloc(ring_bo, ops, 8192, 8192,
                          YUDI_GPU_BO_READ | YUDI_GPU_BO_WRITE) !=
        YUDI_GPU_BO_OK)
        return 0;
    if (yudi_gpu_bo_map(ring_bo, 0x10000000u) != YUDI_GPU_BO_OK)
        return 0;
    if (yudi_gpu_bo_alloc(fence_bo, ops, 4096, 0,
                          YUDI_GPU_BO_READ | YUDI_GPU_BO_WRITE) !=
        YUDI_GPU_BO_OK)
        return 0;
    if (yudi_gpu_bo_map(fence_bo, 0x20000000u) != YUDI_GPU_BO_OK)
        return 0;
    CHECK(yudi_gpu_ring_program(ring, rops, ring_bo, fence_bo, &config) ==
          YUDI_GPU_RING_OK);
    return ops;
}

static const YudiGpuMemOps *setup_ring(YudiGpuBo *ring_bo, YudiGpuBo *fence_bo,
                                       YudiGpuRing *ring, uint32_t rb_rptr)
{
    return setup_ring_with(&mem, &regs, ring_bo, fence_bo, ring, rb_rptr);
}

static void adapter_init(YudiGpuAdapter *adapter, const YudiGpuMemOps *ops,
                         uint32_t caps)
{
    adapter_recycle(adapter);
    CHECK(yudi_gpu_adapter_init(adapter, ops, caps) == YUDI_GPU_ADAPTER_OK);
}

static void test_init_contract(void)
{
    YudiGpuAdapter adapter;
    YudiGpuBo bo = {0};
    const YudiGpuMemOps *ops = fake_mem_init(&mem);
    YudiGpuMemOps bad;

    memset(&adapter, 0, sizeof(adapter));
    memset(&bo, 0, sizeof(bo));
    CHECK(yudi_gpu_adapter_init(0, ops, 0) == YUDI_GPU_ADAPTER_INVALID);
    CHECK(yudi_gpu_adapter_init(&adapter, 0, 0) == YUDI_GPU_ADAPTER_INVALID);
    bad = *ops;
    bad.map = 0;
    CHECK(yudi_gpu_adapter_init(&adapter, &bad, 0) ==
          YUDI_GPU_ADAPTER_INVALID);
    CHECK(yudi_gpu_adapter_init(&adapter, ops, UINT32_C(1) << 5) ==
          YUDI_GPU_ADAPTER_INVALID);

    const uint32_t invalidate_cap =
        YUDI_GPU_ADAPTER_CAP_DEVICE_TO_CPU_INVALIDATE;

    CHECK(yudi_gpu_adapter_init(&adapter, ops, invalidate_cap) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(adapter.initialized && adapter.mem == ops);
    CHECK(adapter.caps == YUDI_GPU_ADAPTER_CAP_DEVICE_TO_CPU_INVALIDATE);

    /* A used adapter keeps its ledger; re-init is refused, not a reset. */
    CHECK(yudi_gpu_adapter_alloc(&adapter, &bo, 4096) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(yudi_gpu_adapter_map(&adapter, &bo, 0x40000000u) ==
          YUDI_GPU_ADAPTER_BLOCKED);
    CHECK(yudi_gpu_adapter_init(&adapter, ops, 0) == YUDI_GPU_ADAPTER_STATE);
    CHECK(adapter.caps == YUDI_GPU_ADAPTER_CAP_DEVICE_TO_CPU_INVALIDATE);
    CHECK(adapter.allocs == 1 && adapter.map_blocked == 1);
    CHECK(yudi_gpu_adapter_free(&adapter, &bo) == YUDI_GPU_ADAPTER_OK);
    adapter_recycle(&adapter);
}

static void test_fixed_contiguous_alloc(void)
{
    YudiGpuAdapter adapter;
    YudiGpuBo bo = {0}, bad = {0}, foreign = {0};
    FakeMem other;
    const YudiGpuMemOps *ops = fake_mem_init(&mem);
    const YudiGpuMemOps *other_ops;

    memset(&bo, 0, sizeof(bo));
    memset(&bad, 0, sizeof(bad));
    memset(&foreign, 0, sizeof(foreign));
    adapter_init(&adapter, ops, 0);
    CHECK(yudi_gpu_adapter_alloc(&adapter, &bo, 8192) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(bo.allocated && !bo.mapped && !bo.poisoned && !bo.dma_active);
    CHECK(bo.flags & YUDI_GPU_BO_CONTIGUOUS);
    CHECK(bo.allocation.physical != 0);
    CHECK(adapter.allocs == 1);
    /* The adapter allocates only; mapping is never implied. */
    CHECK(mem.map_calls == 0);

    /* Numeric refusals are checked on a fresh BO; the live lease is refused
     * as STATE before the size is even considered. */
    CHECK(yudi_gpu_adapter_alloc(&adapter, &bad, 5000) ==
          YUDI_GPU_ADAPTER_INVALID);
    CHECK(yudi_gpu_adapter_alloc(&adapter, &bad, 0) ==
          YUDI_GPU_ADAPTER_INVALID);
    CHECK(yudi_gpu_adapter_alloc(&adapter, &bad,
                                 YUDI_GPU_BO_MAX_BYTES + 4096) ==
          YUDI_GPU_ADAPTER_INVALID);
    CHECK(adapter.alloc_refused == 3);
    CHECK(yudi_gpu_adapter_alloc(&adapter, &bo, 4096) ==
          YUDI_GPU_ADAPTER_STATE);

    CHECK(yudi_gpu_adapter_free(&adapter, &bo) == YUDI_GPU_ADAPTER_OK);
    CHECK(!bo.allocated && adapter.frees == 1);
    CHECK(mem.free_calls == 1);
    CHECK(yudi_gpu_adapter_free(&adapter, &bo) == YUDI_GPU_ADAPTER_STATE);

    /* A BO from another backend is not this adapter's to free. */
    other_ops = fake_mem_init(&other);
    CHECK(yudi_gpu_bo_alloc(&foreign, other_ops, 4096, 0,
                            YUDI_GPU_BO_READ) == YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_adapter_free(&adapter, &foreign) ==
          YUDI_GPU_ADAPTER_STATE);
    CHECK(other.free_calls == 0);
    CHECK(yudi_gpu_bo_release(&foreign) == YUDI_GPU_BO_OK);
    adapter_recycle(&adapter);
}

static int no_physical_alloc(void *cookie, uint64_t bytes, uint64_t align,
                             uint32_t flags, YudiGpuMemAllocation *out)
{
    (void)cookie;
    (void)align;
    out->cpu = (void *)(uintptr_t)0x1000;
    out->bytes = fake_round_pages(bytes);
    out->physical = 0;
    out->device_address = 0;
    out->flags = flags;
    return 0;
}

static void test_backend_without_physical_is_io(void)
{
    YudiGpuAdapter adapter;
    YudiGpuBo bo = {0};
    YudiGpuMemOps narrow;
    const YudiGpuMemOps *ops = fake_mem_init(&mem);

    narrow = *ops;
    narrow.alloc = no_physical_alloc;
    memset(&bo, 0, sizeof(bo));
    memset(&adapter, 0, sizeof(adapter));
    CHECK(yudi_gpu_adapter_init(&adapter, &narrow, 0) ==
          YUDI_GPU_ADAPTER_OK);
    /* Contiguity cannot be proven without a physical base. */
    CHECK(yudi_gpu_adapter_alloc(&adapter, &bo, 4096) ==
          YUDI_GPU_ADAPTER_IO);
    CHECK(!bo.allocated && adapter.allocs == 0);
    CHECK(adapter.alloc_refused == 1);
    adapter_recycle(&adapter);
}

static void test_alloc_refuses_live_bo(void)
{
    YudiGpuAdapter adapter;
    YudiGpuBo bo = {0}, partial = {0};
    const YudiGpuMemOps *ops = fake_mem_init(&mem);
    unsigned alloc_calls;
    void *cpu;
    uint64_t physical;

    memset(&bo, 0, sizeof(bo));
    adapter_init(&adapter, ops, 0);
    CHECK(yudi_gpu_adapter_alloc(&adapter, &bo, 8192) ==
          YUDI_GPU_ADAPTER_OK);
    /* The adapter claims the mapping, so only the owner path may map it. */
    CHECK(yudi_gpu_bo_map(&bo, 0x10000000u) == YUDI_GPU_BO_STATE);
    CHECK(yudi_gpu_bo_map_owned(&bo, 0x10000000u,
                                YUDI_GPU_BO_OWNER_ADAPTER) == YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_bo_set_dma_active(&bo, 1) == YUDI_GPU_BO_OK);
    cpu = bo.allocation.cpu;
    physical = bo.allocation.physical;
    alloc_calls = mem.alloc_calls;

    /* The live lease must survive: no BO zeroing, no second backend alloc. */
    CHECK(yudi_gpu_adapter_alloc(&adapter, &bo, 4096) ==
          YUDI_GPU_ADAPTER_STATE);
    CHECK(mem.alloc_calls == alloc_calls);
    CHECK(adapter.allocs == 1 && adapter.owned_count == 1);
    CHECK(bo.allocated && bo.mapped && bo.dma_active);
    CHECK(bo.iova == 0x10000000u && bo.mapped_bytes == 8192);
    CHECK(bo.allocation.cpu == cpu && bo.allocation.physical == physical);
    CHECK(yudi_gpu_bo_release(&bo) == YUDI_GPU_BO_STATE);

    /* The header contract: the plain setter never clears device-DMA
     * ownership; a reset-owner quiesce proof does. */
    CHECK(yudi_gpu_bo_set_dma_active(&bo, 0) == YUDI_GPU_BO_STATE);
    {
        YudiGpuBoQuiesce proof;
        memset(&proof, 0, sizeof(proof));
        proof.owner_kind = YUDI_GPU_BO_QUIESCE_RESET_OWNER;
        proof.evidence_id = 0x11;
        proof.lease_tag = bo.lease_tag;
        CHECK(yudi_gpu_bo_clear_dma_active(&bo, &proof) == YUDI_GPU_BO_OK);
    }
    CHECK(yudi_gpu_bo_unmap(&bo) == YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_adapter_free(&adapter, &bo) == YUDI_GPU_ADAPTER_OK);

    /* A partially initialised object is refused before the backend too. */
    memset(&partial, 0, sizeof(partial));
    partial.ops = ops;
    alloc_calls = mem.alloc_calls;
    CHECK(yudi_gpu_adapter_alloc(&adapter, &partial, 4096) ==
          YUDI_GPU_ADAPTER_STATE);
    CHECK(mem.alloc_calls == alloc_calls && !partial.allocated);

    /* Registry capacity is a hard STATE, never an eviction. */
    {
        YudiGpuBo many[YUDI_GPU_ADAPTER_MAX_BOS];
        YudiGpuBo extra = {0};

        memset(many, 0, sizeof(many));
        memset(&extra, 0, sizeof(extra));
        for (unsigned i = 0; i < YUDI_GPU_ADAPTER_MAX_BOS; ++i)
            CHECK(yudi_gpu_adapter_alloc(&adapter, &many[i], 4096) ==
                  YUDI_GPU_ADAPTER_OK);
        CHECK(adapter.owned_count == YUDI_GPU_ADAPTER_MAX_BOS);
        CHECK(yudi_gpu_adapter_alloc(&adapter, &extra, 4096) ==
              YUDI_GPU_ADAPTER_STATE);
        CHECK(!extra.allocated &&
              adapter.owned_count == YUDI_GPU_ADAPTER_MAX_BOS);
        for (unsigned i = 0; i < YUDI_GPU_ADAPTER_MAX_BOS; ++i)
            CHECK(yudi_gpu_adapter_free(&adapter, &many[i]) ==
                  YUDI_GPU_ADAPTER_OK);
        CHECK(adapter.owned_count == 0);
    }
    adapter_recycle(&adapter);
}

static void test_free_refuses_mapped(void)
{
    YudiGpuAdapter adapter;
    YudiGpuAdapterAudit audit;
    YudiGpuBo bo = {0};
    const YudiGpuMemOps *ops = fake_mem_init(&mem);

    memset(&bo, 0, sizeof(bo));
    adapter_init(&adapter, ops, 0);
    CHECK(yudi_gpu_adapter_alloc(&adapter, &bo, 4096) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(yudi_gpu_bo_map_owned(&bo, 0x10000000u,
                                YUDI_GPU_BO_OWNER_ADAPTER) == YUDI_GPU_BO_OK);

    /* The owner that mapped the BO must unmap it first. */
    CHECK(yudi_gpu_adapter_free(&adapter, &bo) == YUDI_GPU_ADAPTER_STATE);
    CHECK(mem.unmap_calls == 0 && mem.free_calls == 0);
    CHECK(bo.allocated && bo.mapped && adapter.frees == 0);
    CHECK(yudi_gpu_adapter_audit(&adapter, 0, &bo, 0, &audit) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(audit.owned_bos == 1 && audit.bo_mapped == 1);
    /* CP SMMU is still unproven, so the audit must report the blocked map and
     * the existing mapping together instead of hiding one behind the other. */
    CHECK(audit.map_blocked == 0 && audit.owned_bo_mapped == 1);
    CHECK(audit.map_blocked_with_mapped_lease == 0);
    CHECK(yudi_gpu_adapter_map(&adapter, &bo, 0x40000000u) ==
          YUDI_GPU_ADAPTER_BLOCKED);
    CHECK(yudi_gpu_adapter_audit(&adapter, 0, &bo, 0, &audit) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(audit.map_blocked == 1 && audit.owned_bo_mapped == 1 &&
          audit.bo_mapped == 1);
    CHECK(audit.map_blocked_with_mapped_lease == 1);

    CHECK(yudi_gpu_bo_unmap(&bo) == YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_adapter_free(&adapter, &bo) == YUDI_GPU_ADAPTER_OK);
    CHECK(mem.free_calls == 1 && adapter.frees == 1);
    adapter_recycle(&adapter);
}

static void test_free_rejects_foreign_and_copies(void)
{
    YudiGpuAdapter adapter;
    YudiGpuBo bo = {0}, foreign = {0}, copy = {0};
    const YudiGpuMemOps *ops = fake_mem_init(&mem);

    memset(&bo, 0, sizeof(bo));
    memset(&foreign, 0, sizeof(foreign));
    memset(&copy, 0, sizeof(copy));
    adapter_init(&adapter, ops, 0);
    CHECK(yudi_gpu_adapter_alloc(&adapter, &bo, 4096) ==
          YUDI_GPU_ADAPTER_OK);

    /* Same backend, but not handed out by this adapter. */
    CHECK(yudi_gpu_bo_alloc(&foreign, ops, 4096, 0, YUDI_GPU_BO_READ) ==
          YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_adapter_free(&adapter, &foreign) ==
          YUDI_GPU_ADAPTER_STATE);
    CHECK(mem.free_calls == 0 && foreign.allocated);

    /* A by-value copy is not the registered object either. */
    copy = bo;
    CHECK(yudi_gpu_adapter_free(&adapter, &copy) == YUDI_GPU_ADAPTER_STATE);
    CHECK(mem.free_calls == 0 && bo.allocated);

    CHECK(yudi_gpu_adapter_free(&adapter, &bo) == YUDI_GPU_ADAPTER_OK);
    CHECK(mem.free_calls == 1);
    CHECK(yudi_gpu_bo_release(&foreign) == YUDI_GPU_BO_OK);
    adapter_recycle(&adapter);
}

static void test_audit_declared_capability(void)
{
    YudiGpuAdapter adapter, declared;
    YudiGpuAdapterAudit audit;
    const YudiGpuMemOps *ops = fake_mem_init(&mem);

    adapter_init(&adapter, ops, 0);
    CHECK(yudi_gpu_adapter_audit(&adapter, 0, 0, 0, &audit) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(!audit.device_invalidate_declared);
    CHECK(audit.open_evidence & YUDI_GPU_ADAPTER_OPEN_DEVICE_INVALIDATE);
    CHECK(!audit.cp_smmu_map_proven && !audit.global_idle);

    /* A declaration is not evidence: the open item stays open. */
    adapter_init(&declared, ops,
                 YUDI_GPU_ADAPTER_CAP_DEVICE_TO_CPU_INVALIDATE);
    CHECK(yudi_gpu_adapter_audit(&declared, 0, 0, 0, &audit) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(audit.device_invalidate_declared);
    CHECK(audit.open_evidence & YUDI_GPU_ADAPTER_OPEN_DEVICE_INVALIDATE);
    CHECK(audit.open_evidence & YUDI_GPU_ADAPTER_OPEN_CP_SMMU_MAP);
    CHECK(audit.open_evidence & YUDI_GPU_ADAPTER_OPEN_GLOBAL_QUIESCE);
    CHECK(!audit.cp_smmu_map_proven && !audit.global_idle);
    adapter_recycle(&declared);
    adapter_recycle(&adapter);
}

static void test_state_paths_clear_outputs(void)
{
    YudiGpuAdapter adapter, fresh;
    YudiFence fence;
    YudiGpuRing ring = {0};
    FakeClock clock;
    uint32_t observed = 0xdeadbeefu;
    uint32_t rptr = 0xdeadbeefu;
    const YudiGpuMemOps *ops = fake_mem_init(&mem);

    memset(&fresh, 0, sizeof(fresh));
    memset(&fence, 0, sizeof(fence));
    memset(&ring, 0, sizeof(ring));
    fake_clock_init(&clock, 1);

    /* Uninitialised adapter: STATE must clear both caller outputs. */
    CHECK(yudi_gpu_adapter_fence_wait(&fresh, &fence, &clock.ops, 10,
                                      &observed) == YUDI_GPU_ADAPTER_STATE);
    CHECK(observed == 0);
    CHECK(yudi_gpu_adapter_read_rptr(&fresh, &ring, &rptr) ==
          YUDI_GPU_ADAPTER_STATE);
    CHECK(rptr == 0);

    /* An unprogrammed ring is also a STATE path that clears the output. */
    adapter_init(&adapter, ops, 0);
    rptr = 0xdeadbeefu;
    CHECK(yudi_gpu_adapter_read_rptr(&adapter, &ring, &rptr) ==
          YUDI_GPU_ADAPTER_STATE);
    CHECK(rptr == 0);
    adapter_recycle(&fresh);
    adapter_recycle(&adapter);
    ring_recycle(&ring);
}

static void test_timeout_and_backend_failures(void)
{
    YudiGpuAdapter adapter;
    YudiGpuAdapterAudit audit;
    YudiGpuBo page = {0}, bo = {0};
    YudiFence fence;
    FakeClock clock;
    uint32_t observed = 0xffffffffu;
    uint32_t rptr = 0xffffffffu;
    const YudiGpuMemOps *ops = fake_mem_init(&mem);

    memset(&bo, 0, sizeof(bo));
    memset(&page, 0, sizeof(page));
    /* Declared invalidate plus an unreached target: TIMEOUT is its own
     * result, not a block and not a completion. */
    CHECK(yudi_gpu_bo_alloc(&page, ops, 4096, 0,
                            YUDI_GPU_BO_READ | YUDI_GPU_BO_WRITE) ==
          YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_bo_map(&page, 0x20000000u) == YUDI_GPU_BO_OK);
    CHECK(yudi_fence_init(&fence, &page, 4) == YUDI_GPU_BO_OK);
    CHECK(yudi_fence_arm(&fence, 7) == YUDI_GPU_BO_OK);
    adapter_init(&adapter, ops,
                 YUDI_GPU_ADAPTER_CAP_DEVICE_TO_CPU_INVALIDATE);
    fake_clock_init(&clock, 10);
    CHECK(yudi_gpu_adapter_fence_wait(&adapter, &fence, &clock.ops, 25,
                                      &observed) ==
          YUDI_GPU_ADAPTER_TIMEOUT);
    CHECK(observed == 0);
    CHECK(adapter.fence_timeouts == 1 && adapter.fence_completions == 0);
    CHECK(adapter.fence_blocked == 0 && !fence.poisoned);
    CHECK(yudi_gpu_adapter_audit(&adapter, 0, 0, &page, &audit) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(audit.fence_timeouts == 1 && audit.blocked_total == 0);
    CHECK(yudi_gpu_bo_unmap(&page) == YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_bo_release(&page) == YUDI_GPU_BO_OK);

    /* Backend free failure: IO, BO poisoned, lease kept, frees unchanged. */
    ops = fake_mem_init(&mem);
    adapter_init(&adapter, ops, 0);
    CHECK(yudi_gpu_adapter_alloc(&adapter, &bo, 4096) ==
          YUDI_GPU_ADAPTER_OK);
    mem.fail_free_at = 1;
    CHECK(yudi_gpu_adapter_free(&adapter, &bo) == YUDI_GPU_ADAPTER_IO);
    CHECK(bo.poisoned && adapter.frees == 0);
    CHECK(mem.free_calls == 1);
    CHECK(yudi_gpu_adapter_audit(&adapter, 0, &bo, 0, &audit) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(audit.owned_bos == 1 && audit.bo_poisoned == 1);
    CHECK(yudi_gpu_adapter_free(&adapter, &bo) == YUDI_GPU_ADAPTER_STATE);
    CHECK(mem.free_calls == 1);
    mem.fail_free_at = 0;

    /* Register RPTR read failure poisons the ring and reports IO. */
    {
        YudiGpuBo ring_bo = {0}, fence_bo = {0};
        YudiGpuRing ring = {0};
        const YudiGpuMemOps *ring_ops = setup_ring(&ring_bo, &fence_bo,
                                                   &ring, 0x806);
        CHECK(ring_ops != 0);
        adapter_init(&adapter, ring_ops, 0);
        regs.fail_read_at = regs.reads + 1;
        CHECK(yudi_gpu_adapter_read_rptr(&adapter, &ring, &rptr) ==
              YUDI_GPU_ADAPTER_IO);
        CHECK(rptr == 0 && ring.poisoned && adapter.rptr_reads == 0);
        regs.fail_read_at = 0;
        CHECK(yudi_gpu_adapter_read_rptr(&adapter, &ring, &rptr) ==
              YUDI_GPU_ADAPTER_STATE);
        CHECK(rptr == 0);
        ring_recycle(&ring);
    }
    adapter_recycle(&adapter);
}

static void test_registry_self_heal(void)
{
    YudiGpuAdapter adapter;
    YudiGpuAdapterAudit audit;
    YudiGpuBo bo = {0};
    const YudiGpuMemOps *ops = fake_mem_init(&mem);

    memset(&bo, 0, sizeof(bo));
    adapter_init(&adapter, ops, 0);

    /* A platform bypass: release the adapter lease through the public BO API
     * instead of adapter_free. */
    CHECK(yudi_gpu_adapter_alloc(&adapter, &bo, 4096) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(yudi_gpu_bo_release(&bo) == YUDI_GPU_BO_OK);
    CHECK(!bo.allocated && bo.ops == 0);

    /* The entry is stale: alloc must not register the object twice. */
    CHECK(yudi_gpu_adapter_alloc(&adapter, &bo, 4096) ==
          YUDI_GPU_ADAPTER_STATE);
    CHECK(adapter.owned_count == 1 && adapter.allocs == 1);
    CHECK(yudi_gpu_adapter_audit(&adapter, 0, &bo, 0, &audit) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(audit.owned_bos == 0 && audit.owned_stale == 1);

    /* adapter_free drops the stale entry without touching the backend. */
    CHECK(yudi_gpu_adapter_free(&adapter, &bo) == YUDI_GPU_ADAPTER_STATE);
    CHECK(adapter.owned_count == 0 && adapter.frees == 0);
    CHECK(mem.free_calls == 1); /* only the bypass release */
    CHECK(yudi_gpu_adapter_audit(&adapter, 0, &bo, 0, &audit) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(audit.owned_bos == 0 && audit.owned_stale == 0);

    /* Re-allocation registers exactly one live lease. */
    CHECK(yudi_gpu_adapter_alloc(&adapter, &bo, 4096) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(adapter.owned_count == 1);
    CHECK(yudi_gpu_adapter_audit(&adapter, 0, &bo, 0, &audit) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(audit.owned_bos == 1 && audit.owned_stale == 0);

    /* Repeating the bypass cannot exhaust the registry. */
    for (unsigned i = 0; i < YUDI_GPU_ADAPTER_MAX_BOS; ++i) {
        CHECK(yudi_gpu_bo_release(&bo) == YUDI_GPU_BO_OK);
        CHECK(yudi_gpu_adapter_free(&adapter, &bo) ==
              YUDI_GPU_ADAPTER_STATE);
        CHECK(yudi_gpu_adapter_alloc(&adapter, &bo, 4096) ==
              YUDI_GPU_ADAPTER_OK);
    }
    CHECK(adapter.owned_count == 1);
    CHECK(yudi_gpu_adapter_audit(&adapter, 0, &bo, 0, &audit) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(audit.owned_bos == 1 && audit.owned_stale == 0);
    CHECK(yudi_gpu_adapter_free(&adapter, &bo) == YUDI_GPU_ADAPTER_OK);
    CHECK(adapter.owned_count == 0 && adapter.frees == 1);
    adapter_recycle(&adapter);
}

/* The bypass that object identity alone cannot catch: the platform releases
 * the adapter lease and reallocates the same object on the same backend.  The
 * registry entry still names the old lease, so adapter_free must not release
 * the new one. */
static void test_bypass_release_then_realloc(void)
{
    YudiGpuAdapter adapter;
    YudiGpuAdapterAudit audit;
    YudiGpuBo bo = {0};
    uint32_t lease1, lease2;
    unsigned frees;
    const YudiGpuMemOps *ops = fake_mem_init(&mem);

    memset(&bo, 0, sizeof(bo));
    adapter_init(&adapter, ops, 0);
    CHECK(yudi_gpu_adapter_alloc(&adapter, &bo, 4096) ==
          YUDI_GPU_ADAPTER_OK);
    lease1 = bo.lease_tag;
    CHECK(lease1 != 0);

    /* Public release of an adapter lease is the documented leak escape hatch. */
    CHECK(yudi_gpu_bo_release(&bo) == YUDI_GPU_BO_OK);
    frees = mem.free_calls;

    /* The same object and backend produce a different lease generation. */
    CHECK(yudi_gpu_bo_alloc(&bo, ops, 4096, 0,
                            YUDI_GPU_BO_READ | YUDI_GPU_BO_WRITE) ==
          YUDI_GPU_BO_OK);
    lease2 = bo.lease_tag;
    CHECK(lease2 != 0 && lease2 != lease1);
    /* The reallocated lease was created through the public API, so it is not
     * adapter-claimed and the ordinary map path is legal for it. */
    CHECK(yudi_gpu_bo_map(&bo, 0x10000000u) == YUDI_GPU_BO_OK);
    CHECK(bo.map_owner == YUDI_GPU_BO_OWNER_NONE);

    /* Audit while the stale entry still exists: the object is live but carries
     * another generation, so it is a tag mismatch and not an owned BO. */
    CHECK(yudi_gpu_adapter_audit(&adapter, 0, &bo, 0, &audit) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(audit.owned_tag_mismatch == 1);
    CHECK(audit.owned_bos == 0 && audit.owned_stale == 0);
    CHECK(audit.public_map_refusals == 0);

    /* A refused public map on the reused lease must keep reaching the audit
     * even though the entry is bypassed: the adapter blocked it, so it is
     * counted instead of disappearing with the stale generation. */
    CHECK(yudi_gpu_bo_unmap(&bo) == YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_bo_bind_owner(&bo, YUDI_GPU_BO_OWNER_ADAPTER) ==
          YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_bo_map(&bo, 0x10000000u) == YUDI_GPU_BO_STATE);
    CHECK(bo.map_refused == 1);
    CHECK(yudi_gpu_adapter_audit(&adapter, 0, &bo, 0, &audit) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(audit.owned_tag_mismatch == 1 && audit.public_map_refusals == 1);

    /* adapter_free sees the object but a foreign generation: STATE, no backend
     * free, and the live second lease is untouched. */
    CHECK(yudi_gpu_adapter_free(&adapter, &bo) == YUDI_GPU_ADAPTER_STATE);
    CHECK(mem.free_calls == frees);
    CHECK(bo.allocated && !bo.mapped && bo.lease_tag == lease2);
    CHECK(adapter.frees == 0 && adapter.owned_count == 0);
    CHECK(yudi_gpu_adapter_audit(&adapter, 0, &bo, 0, &audit) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(audit.owned_bos == 0 && audit.owned_stale == 0);
    CHECK(audit.bypass_frees == 1);
    CHECK(audit.owned_tag_mismatch == 0);

    /* The reused object cannot be adopted by the adapter either: the adapter
     * never registered this lease, and alloc refuses a live object. */
    CHECK(yudi_gpu_adapter_alloc(&adapter, &bo, 4096) ==
          YUDI_GPU_ADAPTER_STATE);
    CHECK(adapter.owned_count == 0);

    /* Public map on this adapter-claimed lease is refused and counted. */
    {
        YudiGpuBo claimed = {0};
        memset(&claimed, 0, sizeof(claimed));
        CHECK(yudi_gpu_adapter_alloc(&adapter, &claimed, 4096) ==
              YUDI_GPU_ADAPTER_OK);
        CHECK(yudi_gpu_bo_map(&claimed, 0x20000000u) == YUDI_GPU_BO_STATE);
        CHECK(claimed.map_refused == 1 && claimed.map_owner ==
              YUDI_GPU_BO_OWNER_ADAPTER);
        CHECK(mem.map_calls == 1); /* only the owner-path map above */
        CHECK(yudi_gpu_adapter_audit(&adapter, 0, 0, 0, &audit) ==
              YUDI_GPU_ADAPTER_OK);
        CHECK(audit.public_map_refusals == 1);
        CHECK(audit.owned_bos == 1 && audit.owned_bo_mapped == 0);
        CHECK(yudi_gpu_adapter_free(&adapter, &claimed) ==
              YUDI_GPU_ADAPTER_OK);
    }

    /* Release the leaked second lease directly; the adapter never owned it. */
    CHECK(yudi_gpu_bo_release(&bo) == YUDI_GPU_BO_OK);
    adapter_recycle(&adapter);
}

/* The refusal counter lives on the BO object, so a lease that was bypassed and
 * reallocated on a different backend carries a map_refused this adapter never
 * caused.  The audit may only attribute refusals to objects that are actually
 * allocated on this adapter's backend. */
static void test_public_map_refusal_backend_scope(void)
{
    YudiGpuAdapter adapter;
    YudiGpuAdapterAudit audit;
    YudiGpuBo bo = {0};
    static FakeMem other;
    const YudiGpuMemOps *ops = fake_mem_init(&mem);
    const YudiGpuMemOps *other_ops;

    memset(&bo, 0, sizeof(bo));
    adapter_init(&adapter, ops, 0);
    CHECK(yudi_gpu_adapter_alloc(&adapter, &bo, 4096) ==
          YUDI_GPU_ADAPTER_OK);
    /* Bypass the adapter, then reallocate the same object on another backend. */
    CHECK(yudi_gpu_bo_release(&bo) == YUDI_GPU_BO_OK);
    other_ops = fake_mem_init(&other);
    CHECK(yudi_gpu_bo_alloc(&bo, other_ops, 4096, 0,
                            YUDI_GPU_BO_READ | YUDI_GPU_BO_WRITE) ==
          YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_bo_bind_owner(&bo, YUDI_GPU_BO_OWNER_ADAPTER) ==
          YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_bo_map(&bo, 0x10000000u) == YUDI_GPU_BO_STATE);
    CHECK(bo.map_refused == 1);

    /* The adapter blocked nothing here: the lease is not on its backend. */
    CHECK(yudi_gpu_adapter_audit(&adapter, 0, &bo, 0, &audit) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(audit.public_map_refusals == 0);
    CHECK(audit.owned_stale == 1 && audit.owned_tag_mismatch == 0);
    CHECK(audit.owned_bos == 0);

    /* A same-backend refusal is still attributed, so the new position does not
     * simply drop every count. */
    {
        YudiGpuBo claimed = {0};
        memset(&claimed, 0, sizeof(claimed));
        CHECK(yudi_gpu_adapter_alloc(&adapter, &claimed, 4096) ==
              YUDI_GPU_ADAPTER_OK);
        CHECK(yudi_gpu_bo_map(&claimed, 0x20000000u) == YUDI_GPU_BO_STATE);
        CHECK(claimed.map_refused == 1);
        CHECK(yudi_gpu_adapter_audit(&adapter, 0, &claimed, 0, &audit) ==
              YUDI_GPU_ADAPTER_OK);
        CHECK(audit.public_map_refusals == 1);
        CHECK(audit.owned_bos == 1);
        CHECK(yudi_gpu_adapter_free(&adapter, &claimed) ==
              YUDI_GPU_ADAPTER_OK);
    }

    /* adapter_free drops the cross-backend entry without a backend call. */
    CHECK(yudi_gpu_adapter_free(&adapter, &bo) == YUDI_GPU_ADAPTER_STATE);
    CHECK(bo.allocated && bo.map_refused == 1);
    CHECK(yudi_gpu_bo_release(&bo) == YUDI_GPU_BO_OK);
    adapter_recycle(&adapter);
}

static void test_map_unmap_blocked(void)
{
    YudiGpuAdapter adapter;
    YudiGpuAdapterAudit audit;
    YudiGpuBo bo = {0}, unallocated = {0};
    const YudiGpuMemOps *ops = fake_mem_init(&mem);

    memset(&bo, 0, sizeof(bo));
    adapter_init(&adapter, ops, 0);
    CHECK(yudi_gpu_adapter_alloc(&adapter, &bo, 4096) ==
          YUDI_GPU_ADAPTER_OK);

    CHECK(yudi_gpu_adapter_map(&adapter, &bo, 0x40000000u) ==
          YUDI_GPU_ADAPTER_BLOCKED);
    CHECK(adapter.map_blocked == 1);
    CHECK(adapter.last_block ==
          YUDI_GPU_ADAPTER_BLOCK_CP_SMMU_UNPROVEN);
    CHECK(!bo.mapped && bo.iova == 0 && bo.mapped_bytes == 0);
    CHECK(mem.map_calls == 0);

    CHECK(yudi_gpu_adapter_unmap(&adapter, &bo) ==
          YUDI_GPU_ADAPTER_BLOCKED);
    CHECK(adapter.unmap_blocked == 1);
    CHECK(adapter.last_block ==
          YUDI_GPU_ADAPTER_BLOCK_CP_SMMU_UNPROVEN);
    CHECK(mem.unmap_calls == 0);

    memset(&unallocated, 0, sizeof(unallocated));
    CHECK(yudi_gpu_adapter_map(&adapter, &unallocated, 0x40000000u) ==
          YUDI_GPU_ADAPTER_STATE);
    CHECK(yudi_gpu_adapter_unmap(&adapter, &unallocated) ==
          YUDI_GPU_ADAPTER_STATE);
    CHECK(adapter.map_blocked == 1 && adapter.unmap_blocked == 1);
    CHECK(yudi_gpu_adapter_map(0, &bo, 0) == YUDI_GPU_ADAPTER_INVALID);
    CHECK(yudi_gpu_adapter_unmap(&adapter, 0) == YUDI_GPU_ADAPTER_INVALID);

    CHECK(yudi_gpu_adapter_audit(&adapter, 0, &bo, 0, &audit) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(audit.blocked_total == 2);
    CHECK(audit.owned_bos == 1 && audit.bo_allocated == 1);
    adapter_recycle(&adapter);
}

static void test_fence_cannot_fake_success(void)
{
    YudiGpuAdapter adapter;
    YudiGpuBo page = {0};
    YudiFence fence;
    FakeClock clock;
    uint32_t observed = 0xffffffffu;
    unsigned invalidates;
    const YudiGpuMemOps *ops = fake_mem_init(&mem);

    CHECK(yudi_gpu_bo_alloc(&page, ops, 4096, 0,
                            YUDI_GPU_BO_READ | YUDI_GPU_BO_WRITE) ==
          YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_bo_map(&page, 0x20000000u) == YUDI_GPU_BO_OK);
    CHECK(yudi_fence_init(&fence, &page, 4) == YUDI_GPU_BO_OK);
    CHECK(yudi_fence_arm(&fence, 1) == YUDI_GPU_BO_OK);
    /* The device wrote the value; the CPU has not invalidated the line. */
    *fake_bo_word(&page, 4) = 1;
    invalidates = mem.cache_invalidate;

    adapter_init(&adapter, ops, 0);
    fake_clock_init(&clock, 1);
    CHECK(yudi_gpu_adapter_fence_wait(&adapter, &fence, &clock.ops, 100,
                                      &observed) ==
          YUDI_GPU_ADAPTER_BLOCKED);
    CHECK(observed == 0);
    CHECK(adapter.fence_blocked == 1);
    CHECK(adapter.last_block ==
          YUDI_GPU_ADAPTER_BLOCK_NO_DEVICE_INVALIDATE);
    /* No memory was read and the fence never started waiting. */
    CHECK(mem.cache_invalidate == invalidates);
    CHECK(fence.waits == 0 && fence.timeouts == 0);
    CHECK(!fence.poisoned);

    /* A declared invalidate allows the observation; it is still a fence
     * completion, not a global idle proof. */
    adapter_init(&adapter, ops,
                 YUDI_GPU_ADAPTER_CAP_DEVICE_TO_CPU_INVALIDATE);
    fake_clock_init(&clock, 1);
    CHECK(yudi_gpu_adapter_fence_wait(&adapter, &fence, &clock.ops, 100,
                                      &observed) == YUDI_GPU_ADAPTER_OK);
    CHECK(observed == 1);
    CHECK(adapter.fence_completions == 1 && adapter.fence_blocked == 0);
    CHECK(mem.cache_invalidate == invalidates + 1);

    /* A poisoned fence maps to STATE, not to a blocked or completed result. */
    CHECK(yudi_fence_arm(&fence, 2) == YUDI_GPU_BO_OK);
    mem.fail_cache_at = mem.cache_calls + 1;
    CHECK(yudi_gpu_adapter_fence_wait(&adapter, &fence, &clock.ops, 100,
                                      &observed) == YUDI_GPU_ADAPTER_STATE);
    CHECK(fence.poisoned);
    mem.fail_cache_at = 0;
    CHECK(yudi_gpu_adapter_fence_wait(&adapter, 0, &clock.ops, 1, &observed) ==
          YUDI_GPU_ADAPTER_INVALID);
    adapter_recycle(&adapter);
}

static void test_shadow_rptr_blocked(void)
{
    YudiGpuAdapter adapter;
    YudiGpuBo ring_bo = {0}, fence_bo = {0};
    YudiGpuRing ring = {0};
    uint32_t rptr = 0xffffffffu;
    unsigned invalidates;
    const YudiGpuMemOps *ops;

    /* A ring programmed without a register RPTR keeps it in memory. */
    ops = setup_ring(&ring_bo, &fence_bo, &ring, 0);
    CHECK(ops != 0);
    *fake_bo_word(&fence_bo, 0) = 7;
    invalidates = mem.cache_invalidate;

    adapter_init(&adapter, ops, 0);
    CHECK(yudi_gpu_adapter_read_rptr(&adapter, &ring, &rptr) ==
          YUDI_GPU_ADAPTER_BLOCKED);
    CHECK(rptr == 0 && adapter.rptr_blocked == 1);
    CHECK(adapter.last_block ==
          YUDI_GPU_ADAPTER_BLOCK_NO_DEVICE_INVALIDATE);
    /* The shadow was not read: no cache maintenance happened. */
    CHECK(mem.cache_invalidate == invalidates);
    CHECK(ring.rptr_shadow == 0);
    {
        YudiGpuAdapterAudit audit;
        CHECK(yudi_gpu_adapter_audit(&adapter, &ring, &ring_bo, &fence_bo,
                                     &audit) == YUDI_GPU_ADAPTER_OK);
        CHECK(!audit.ring_uses_register_rptr);
        CHECK(audit.rptr_blocked == 1 && audit.blocked_total == 1);
    }

    /* With a declared invalidate the same shadow read is delegated. */
    adapter_init(&adapter, ops,
                 YUDI_GPU_ADAPTER_CAP_DEVICE_TO_CPU_INVALIDATE);
    CHECK(yudi_gpu_adapter_read_rptr(&adapter, &ring, &rptr) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(rptr == 7 && ring.rptr_shadow == 7);
    CHECK(adapter.rptr_reads == 1 && adapter.rptr_blocked == 0);

    /* A register read pointer needs no cache maintenance and needs no cap. */
    ops = setup_ring(&ring_bo, &fence_bo, &ring, 0x806);
    CHECK(ops != 0);
    regs.words[0x806] = 5;
    adapter_init(&adapter, ops, 0);
    CHECK(yudi_gpu_adapter_read_rptr(&adapter, &ring, &rptr) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(rptr == 5 && adapter.rptr_reads == 1);
    CHECK(adapter.rptr_blocked == 0);
    {
        YudiGpuAdapterAudit audit;
        CHECK(yudi_gpu_adapter_audit(&adapter, &ring, 0, 0, &audit) ==
              YUDI_GPU_ADAPTER_OK);
        CHECK(audit.ring_uses_register_rptr);
        CHECK(audit.blocked_total == 0 && audit.rptr_reads == 1);
    }

    /* An unprogrammed ring is a state error, not a capability block.  The
     * programmed ring is retired first: wiping a live object is exactly the
     * unowned restart the lifecycle guard refuses. */
    ring_recycle(&ring);
    CHECK(yudi_gpu_adapter_read_rptr(&adapter, &ring, &rptr) ==
          YUDI_GPU_ADAPTER_STATE);
    CHECK(yudi_gpu_adapter_read_rptr(&adapter, 0, &rptr) ==
          YUDI_GPU_ADAPTER_INVALID);
    adapter_recycle(&adapter);
    ring_recycle(&ring);
}

static void test_consumption_is_not_global_idle(void)
{
    YudiGpuAdapter adapter;
    YudiGpuAdapterAudit before, after;
    YudiGpuBo ring_bo = {0}, fence_bo = {0};
    YudiGpuRing ring = {0};
    FakeClock clock;
    uint32_t seq = 0;
    const YudiGpuMemOps *ops;

    ops = setup_ring(&ring_bo, &fence_bo, &ring, 0x806);
    CHECK(ops != 0);
    adapter_init(&adapter, ops, 0);

    CHECK(yudi_gpu_adapter_audit(&adapter, &ring, &ring_bo, &fence_bo,
                                 &before) == YUDI_GPU_ADAPTER_OK);
    /* No submission yet: nothing is consumed and nothing is idle.  Ring
     * programming itself already retains both BOs. */
    CHECK(before.ring_present && before.ring_programmed);
    CHECK(!before.consumption_observed && !before.global_idle);
    CHECK(before.bo_count == 2 && before.bo_dma_active == 2 &&
          before.bo_retained == 2);

    CHECK(yudi_gpu_ring_submit_ib(&ring, 0x30000000u, 4, &seq) ==
          YUDI_GPU_RING_OK);
    CHECK(yudi_gpu_adapter_audit(&adapter, &ring, &ring_bo, &fence_bo,
                                 &before) == YUDI_GPU_ADAPTER_OK);
    CHECK(before.ring_inflight && before.ring_submissions == 1);
    CHECK(!before.consumption_observed && !before.global_idle);
    CHECK(before.bo_dma_active == 2 && before.bo_retained == 2);
    CHECK(before.open_evidence & YUDI_GPU_ADAPTER_OPEN_CP_SMMU_MAP);
    CHECK(before.open_evidence & YUDI_GPU_ADAPTER_OPEN_DEVICE_INVALIDATE);
    CHECK(before.open_evidence & YUDI_GPU_ADAPTER_OPEN_GLOBAL_QUIESCE);
    CHECK(!before.cp_smmu_map_proven);
    CHECK(!before.device_invalidate_declared);
    CHECK(before.ring_uses_register_rptr);
    /* The ring BOs are platform-owned, not adapter leases. */
    CHECK(before.owned_bos == 0 && before.blocked_total == 0);

    /* RPTR == next clears inflight at the ring layer only.  Both BOs stay
     * DMA-active and global_idle remains unproven. */
    regs.words[0x806] = ring.next;
    fake_clock_init(&clock, 1);
    CHECK(yudi_gpu_ring_idle(&ring, &clock.ops, 100) == YUDI_GPU_RING_OK);
    CHECK(yudi_gpu_adapter_audit(&adapter, &ring, &ring_bo, &fence_bo,
                                 &after) == YUDI_GPU_ADAPTER_OK);
    CHECK(after.consumption_observed && !after.global_idle);
    CHECK(!after.ring_inflight && !after.ring_timeout_latched);
    CHECK(after.bo_dma_active == 2 && after.bo_retained == 2);
    CHECK(ring_bo.dma_active && fence_bo.dma_active);

    /* The adapter cannot free a retained BO and the audit keeps saying so. */
    CHECK(yudi_gpu_adapter_free(&adapter, &ring_bo) ==
          YUDI_GPU_ADAPTER_STATE);
    CHECK(yudi_gpu_adapter_free(&adapter, &fence_bo) ==
          YUDI_GPU_ADAPTER_STATE);
    CHECK(mem.free_calls == 0);
    CHECK(yudi_gpu_adapter_audit(&adapter, &ring, &ring_bo, &fence_bo,
                                 &before) == YUDI_GPU_ADAPTER_OK);
    CHECK(before.bo_dma_active == 2 && !before.global_idle);
    adapter_recycle(&adapter);
    ring_recycle(&ring);
}

static void test_faulted_ring_is_not_reset_by_adapter(void)
{
    YudiGpuAdapter adapter;
    YudiGpuAdapterAudit audit;
    YudiGpuBo ring_bo = {0}, fence_bo = {0};
    YudiGpuRing ring = {0};
    uint32_t seq = 0;
    uint32_t rptr = 0;
    unsigned writes;
    const YudiGpuMemOps *ops;

    ops = setup_ring(&ring_bo, &fence_bo, &ring, 0x806);
    CHECK(ops != 0);
    adapter_init(&adapter, ops, 0);
    CHECK(yudi_gpu_ring_submit_ib(&ring, 0x30000000u, 4, &seq) ==
          YUDI_GPU_RING_OK);
    CHECK(yudi_gpu_ring_note_fault(&ring, 0xdeadbeefu) ==
          YUDI_GPU_RING_OK);
    writes = regs.writes;

    CHECK(yudi_gpu_adapter_audit(&adapter, &ring, &ring_bo, &fence_bo,
                                 &audit) == YUDI_GPU_ADAPTER_OK);
    CHECK(audit.ring_poisoned && audit.ring_inflight &&
          audit.ring_timeout_latched);
    CHECK(audit.ring_fault_count == 1 &&
          audit.ring_fault_status == 0xdeadbeefu);
    CHECK(!audit.consumption_observed && !audit.global_idle);
    CHECK(audit.bo_retained == 2 && audit.bo_dma_active == 2);

    /* Every adapter entry point is blocked or refused; none clears the fault,
     * timeout, in-flight mark or DMA-active BOs, and none touches MMIO. */
    CHECK(yudi_gpu_adapter_map(&adapter, &ring_bo, 0x40000000u) ==
          YUDI_GPU_ADAPTER_BLOCKED);
    CHECK(yudi_gpu_adapter_unmap(&adapter, &ring_bo) ==
          YUDI_GPU_ADAPTER_BLOCKED);
    CHECK(yudi_gpu_adapter_free(&adapter, &ring_bo) ==
          YUDI_GPU_ADAPTER_STATE);
    CHECK(yudi_gpu_adapter_read_rptr(&adapter, &ring, &rptr) ==
          YUDI_GPU_ADAPTER_STATE);
    CHECK(regs.writes == writes);
    CHECK(ring.poisoned && ring.inflight && ring.timeout_latched);
    CHECK(ring.fault_count == 1 && ring.fault_status == 0xdeadbeefu);
    CHECK(ring.programmed && ring_bo.dma_active && fence_bo.dma_active);
    /* The ring layer itself must also refuse to erase this evidence. */
    CHECK(yudi_gpu_ring_init(&ring) == YUDI_GPU_RING_STATE);
    CHECK(ring.fault_count == 1 && ring.poisoned);
    adapter_recycle(&adapter);
    ring_recycle(&ring);
}

static void test_audit_is_read_only(void)
{
    YudiGpuAdapter adapter;
    YudiGpuAdapterAudit first, second, empty;
    YudiGpuBo ring_bo = {0}, fence_bo = {0};
    YudiGpuRing ring = {0};
    YudiGpuAdapter fresh;
    uint32_t seq = 0;
    unsigned reads, writes, allocs, frees, maps, unmaps, caches;
    const YudiGpuMemOps *ops;

    ops = setup_ring(&ring_bo, &fence_bo, &ring, 0x806);
    CHECK(ops != 0);
    adapter_init(&adapter, ops, 0);
    CHECK(yudi_gpu_ring_submit_ib(&ring, 0x30000000u, 4, &seq) ==
          YUDI_GPU_RING_OK);

    reads = regs.reads;
    writes = regs.writes;
    allocs = mem.alloc_calls;
    frees = mem.free_calls;
    maps = mem.map_calls;
    unmaps = mem.unmap_calls;
    caches = mem.cache_calls;

    CHECK(yudi_gpu_adapter_audit(&adapter, &ring, &ring_bo, &fence_bo,
                                 &first) == YUDI_GPU_ADAPTER_OK);
    CHECK(yudi_gpu_adapter_audit(&adapter, &ring, &ring_bo, &fence_bo,
                                 &second) == YUDI_GPU_ADAPTER_OK);
    CHECK(memcmp(&first, &second, sizeof(first)) == 0);
    CHECK(regs.reads == reads && regs.writes == writes);
    CHECK(mem.alloc_calls == allocs && mem.free_calls == frees);
    CHECK(mem.map_calls == maps && mem.unmap_calls == unmaps);
    CHECK(mem.cache_calls == caches);
    CHECK(ring.submissions == 1 && ring.inflight);
    CHECK(first.owned_bos == 0);

    /* A snapshot without any object is still well formed. */
    CHECK(yudi_gpu_adapter_audit(&adapter, 0, 0, 0, &empty) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(!empty.ring_present && empty.bo_count == 0);
    CHECK(empty.ring_fault_count == 0 && empty.consumption_observed == 0);

    CHECK(yudi_gpu_adapter_audit(0, 0, 0, 0, &empty) ==
          YUDI_GPU_ADAPTER_INVALID);
    CHECK(yudi_gpu_adapter_audit(&adapter, 0, 0, 0, 0) ==
          YUDI_GPU_ADAPTER_INVALID);
    memset(&fresh, 0, sizeof(fresh));
    CHECK(yudi_gpu_adapter_audit(&fresh, 0, 0, 0, &empty) ==
          YUDI_GPU_ADAPTER_STATE);
    adapter_recycle(&fresh);
    adapter_recycle(&adapter);
    ring_recycle(&ring);
}

static void test_block_reasons(void)
{
    const char *none = yudi_gpu_adapter_block_reason(
        YUDI_GPU_ADAPTER_BLOCK_NONE);
    const char *smmu = yudi_gpu_adapter_block_reason(
        YUDI_GPU_ADAPTER_BLOCK_CP_SMMU_UNPROVEN);
    const char *invalidate = yudi_gpu_adapter_block_reason(
        YUDI_GPU_ADAPTER_BLOCK_NO_DEVICE_INVALIDATE);
    const char *unknown = yudi_gpu_adapter_block_reason(99u);

    CHECK(none && none[0]);
    CHECK(smmu && smmu[0]);
    CHECK(invalidate && invalidate[0]);
    CHECK(unknown && unknown[0]);
    CHECK(strcmp(smmu, invalidate) != 0);
    CHECK(strcmp(smmu, yudi_gpu_adapter_block_reason(
                           YUDI_GPU_ADAPTER_BLOCK_CP_SMMU_UNPROVEN)) == 0);
}

static void test_adapter_idle_gate(void)
{
    YudiGpuAdapter adapter;
    YudiGpuAdapterAudit audit;
    YudiGpuBo ring_bo = {0}, fence_bo = {0};
    YudiGpuRing ring = {0};
    FakeClock clock;
    uint32_t seq = 0;
    const YudiGpuMemOps *ops;

    /* Shadow read pointer: a declared invalidate alone is not enough, and an
     * evidence id bound on the ring alone is not enough either. */
    ops = setup_ring(&ring_bo, &fence_bo, &ring, 0);
    CHECK(ops != 0);
    CHECK(yudi_gpu_ring_submit_ib(&ring, 0x30000000u, 4, &seq) ==
          YUDI_GPU_RING_OK);
    *fake_bo_word(&fence_bo, 0) = ring.next;
    adapter_init(&adapter, ops, 0);
    CHECK(yudi_gpu_adapter_bind_ring(&adapter, &ring) ==
          YUDI_GPU_ADAPTER_OK);
    fake_clock_init(&clock, 1);
    CHECK(yudi_gpu_adapter_idle(&adapter, &ring, &clock.ops, 100) ==
          YUDI_GPU_ADAPTER_BLOCKED);
    CHECK(adapter.idle_blocked == 1);
    CHECK(adapter.last_block ==
          YUDI_GPU_ADAPTER_BLOCK_NO_CONSUMPTION_PROOF);
    CHECK(clock.calls == 0);
    CHECK(ring.inflight && !ring.poisoned);
    CHECK(yudi_gpu_adapter_audit(&adapter, &ring, 0, 0, &audit) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(audit.idle_blocked == 1 && audit.ring_idle_blocked == 0);
    CHECK(audit.ring_bound == 1);
    CHECK(!audit.consumption_observed && !audit.global_idle);

    /* Capability without bound evidence: still blocked. */
    adapter_init(&adapter, ops,
                 YUDI_GPU_ADAPTER_CAP_DEVICE_TO_CPU_INVALIDATE);
    CHECK(yudi_gpu_adapter_bind_ring(&adapter, &ring) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(yudi_gpu_adapter_idle(&adapter, &ring, &clock.ops, 100) ==
          YUDI_GPU_ADAPTER_BLOCKED);
    CHECK(ring.inflight && adapter.idle_blocked == 1);
    /* The ring itself must refuse too, so a direct caller cannot bypass the
     * adapter's gate. */
    CHECK(yudi_gpu_ring_idle(&ring, &clock.ops, 100) ==
          YUDI_GPU_RING_BLOCKED);
    CHECK(ring.inflight && ring.idle_blocked == 1);

    /* Capability plus bound evidence: delegated, drain proven, latches clear. */
    CHECK(yudi_gpu_ring_bind_invalidate(&ring, 0x71) == YUDI_GPU_RING_OK);
    fake_clock_init(&clock, 1);
    CHECK(yudi_gpu_adapter_idle(&adapter, &ring, &clock.ops, 100) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(!ring.inflight && !ring.timeout_latched);
    CHECK(yudi_gpu_adapter_audit(&adapter, &ring, &ring_bo, &fence_bo,
                                 &audit) == YUDI_GPU_ADAPTER_OK);
    CHECK(audit.ring_consumption_proof ==
          YUDI_GPU_RING_PROOF_DEVICE_INVALIDATE);
    CHECK(audit.consumption_observed && !audit.global_idle);
    CHECK(audit.bo_dma_active == 2 && audit.bo_retained == 2);

    /* A register read pointer needs no capability and is delegated. */
    ops = setup_ring(&ring_bo, &fence_bo, &ring, 0x806);
    CHECK(ops != 0);
    CHECK(yudi_gpu_ring_submit_ib(&ring, 0x30000000u, 4, &seq) ==
          YUDI_GPU_RING_OK);
    regs.words[0x806] = ring.next;
    adapter_init(&adapter, ops, 0);
    CHECK(yudi_gpu_adapter_bind_ring(&adapter, &ring) ==
          YUDI_GPU_ADAPTER_OK);
    fake_clock_init(&clock, 1);
    CHECK(yudi_gpu_adapter_idle(&adapter, &ring, &clock.ops, 100) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(adapter.idle_blocked == 0);
    CHECK(!ring.inflight && ring.consumption_proof ==
          YUDI_GPU_RING_PROOF_REGISTER_RPTR);

    /* A wiped ring carries no lifecycle this adapter can trust, and the adapter
     * must not report it as idle. */
    {
        uint32_t generation = yudi_gpu_ring_generation(&ring);
        ring_recycle(&ring);
        CHECK(yudi_gpu_adapter_idle(&adapter, &ring, &clock.ops, 1) ==
              YUDI_GPU_ADAPTER_STATE);
        (void)generation;
    }

    /* Ownership, not self-description: another object carrying a live ring's
     * magic and generation is not a ring this module issued at that address. */
    ops = setup_ring(&ring_bo, &fence_bo, &ring, 0x806);
    CHECK(ops != 0);
    adapter_init(&adapter, ops, 0);
    CHECK(yudi_gpu_adapter_bind_ring(&adapter, &ring) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(yudi_gpu_ring_live(&ring));
    {
        YudiGpuRing borrowed = ring;
        CHECK(!yudi_gpu_ring_live(&borrowed));
        CHECK(yudi_gpu_adapter_idle(&adapter, &borrowed, &clock.ops, 1) ==
              YUDI_GPU_ADAPTER_STATE);
        CHECK(adapter.idle_blocked == 0);
    }
    adapter_recycle(&adapter);
    ring_recycle(&ring);
}

/* Two independent live rings: only the one this adapter adopted may be polled.
 * Before binding was recorded, the ring-liveness check accepted either ring, so
 * a second programmed ring could be reported drained under this adapter. */
static void test_adapter_idle_rejects_second_ring(void)
{
    static FakeMem mem2;
    static FakeRegs regs2;
    YudiGpuAdapter adapter;
    YudiGpuAdapterAudit audit;
    YudiGpuBo ring1_bo = {0}, fence1_bo = {0};
    YudiGpuBo ring2_bo = {0}, fence2_bo = {0};
    YudiGpuRing ring1 = {0}, ring2 = {0};
    FakeClock clock;
    const YudiGpuMemOps *ops1, *ops2;

    ops1 = setup_ring_with(&mem, &regs, &ring1_bo, &fence1_bo, &ring1, 0x806);
    ops2 = setup_ring_with(&mem2, &regs2, &ring2_bo, &fence2_bo, &ring2, 0x806);
    CHECK(ops1 != 0 && ops2 != 0);
    CHECK(yudi_gpu_ring_live(&ring1) && yudi_gpu_ring_live(&ring2));
    CHECK(&ring1 != &ring2 && ring1.generation != ring2.generation);

    /* Binding is a lifecycle operation, not a live-ring scan. */
    adapter_init(&adapter, ops1, 0);
    CHECK(yudi_gpu_adapter_bind_ring(&adapter, 0) ==
          YUDI_GPU_ADAPTER_INVALID);
    CHECK(yudi_gpu_adapter_bind_ring(&adapter, &ring1) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(adapter.ring == &ring1 &&
          adapter.ring_generation == ring1.generation);

    fake_clock_init(&clock, 1);
    CHECK(yudi_gpu_adapter_idle(&adapter, &ring1, &clock.ops, 100) ==
          YUDI_GPU_ADAPTER_OK);

    /* The second ring is live, programmed and register-RPTR based, so the old
     * liveness-only guard accepted it.  It must now be STATE and must not be
     * counted as a blocked poll. */
    CHECK(yudi_gpu_adapter_idle(&adapter, &ring2, &clock.ops, 100) ==
          YUDI_GPU_ADAPTER_STATE);
    CHECK(adapter.idle_blocked == 0);
    CHECK(yudi_gpu_adapter_audit(&adapter, &ring2, 0, 0, &audit) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(audit.ring_present == 1 && audit.ring_bound == 0 &&
          audit.ring_live == 1);
    CHECK(audit.ring_submissions == 0);

    /* No silent hand-off to the other ring, and no rebinding while one is set. */
    CHECK(yudi_gpu_adapter_bind_ring(&adapter, &ring2) ==
          YUDI_GPU_ADAPTER_STATE);
    CHECK(adapter.ring == &ring1);
    CHECK(yudi_gpu_adapter_bind_ring(&adapter, &ring1) ==
          YUDI_GPU_ADAPTER_OK);

    adapter_recycle(&adapter);
    ring_recycle(&ring2);
    ring_recycle(&ring1);
}

/* bind_ring adopts only a live, programmed ring.  An initialized-but-never-
 * programmed ring and an already-retired ring are both refused as STATE, and
 * the audit must not report either of them as bound. */
static void test_bind_ring_requires_programmed_live(void)
{
    YudiGpuAdapter adapter;
    YudiGpuAdapterAudit audit;
    YudiGpuBo ring_bo = {0}, fence_bo = {0};
    YudiGpuRing unprogrammed = {0}, retired = {0}, good = {0};
    const YudiGpuMemOps *ops = fake_mem_init(&mem);
    uint32_t generation;

    /* Live but never programmed: init succeeded, programmed is still zero. */
    ring_recycle(&unprogrammed);
    CHECK(yudi_gpu_ring_init(&unprogrammed) == YUDI_GPU_RING_OK);
    CHECK(yudi_gpu_ring_live(&unprogrammed));
    CHECK(!unprogrammed.programmed);
    CHECK(yudi_gpu_ring_generation(&unprogrammed) != 0);

    /* Programmed once, then retired by the reset owner: the object is wiped
     * and the module slot is released. */
    CHECK(setup_ring(&ring_bo, &fence_bo, &retired, 0x806) != 0);
    generation = yudi_gpu_ring_generation(&retired);
    CHECK(generation != 0 && retired.programmed);
    CHECK(yudi_gpu_ring_retire(&retired, generation) == YUDI_GPU_RING_OK);
    CHECK(!yudi_gpu_ring_live(&retired));
    CHECK(yudi_gpu_ring_generation(&retired) == 0);

    adapter_init(&adapter, ops, 0);
    CHECK(yudi_gpu_adapter_bind_ring(&adapter, &unprogrammed) ==
          YUDI_GPU_ADAPTER_STATE);
    CHECK(adapter.ring == 0 && adapter.ring_generation == 0);
    CHECK(yudi_gpu_adapter_audit(&adapter, &unprogrammed, 0, 0, &audit) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(audit.ring_present == 1 && audit.ring_live == 1 &&
          audit.ring_bound == 0);

    CHECK(yudi_gpu_adapter_bind_ring(&adapter, &retired) ==
          YUDI_GPU_ADAPTER_STATE);
    CHECK(adapter.ring == 0 && adapter.ring_generation == 0);
    CHECK(yudi_gpu_adapter_audit(&adapter, &retired, 0, 0, &audit) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(audit.ring_present == 1 && audit.ring_live == 0 &&
          audit.ring_bound == 0);

    /* The refusals did not consume the binding slot: a live programmed ring
     * still binds, and only then does the audit report ring_bound. */
    CHECK(setup_ring(&ring_bo, &fence_bo, &good, 0x806) != 0);
    CHECK(yudi_gpu_adapter_bind_ring(&adapter, &good) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(adapter.ring == &good &&
          adapter.ring_generation == yudi_gpu_ring_generation(&good));
    CHECK(yudi_gpu_adapter_audit(&adapter, &good, 0, 0, &audit) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(audit.ring_present == 1 && audit.ring_live == 1 &&
          audit.ring_bound == 1);

    adapter_recycle(&adapter);
    ring_recycle(&good);
    ring_recycle(&unprogrammed);
    ring_recycle(&retired);
}

static void test_adapter_lifecycle_guard(void)
{
    YudiGpuAdapter adapter;
    YudiGpuAdapterAudit audit;
    YudiGpuBo bo = {0};
    uint32_t generation;
    const YudiGpuMemOps *ops = fake_mem_init(&mem);

    memset(&bo, 0, sizeof(bo));
    adapter_init(&adapter, ops, 0);
    CHECK(yudi_gpu_adapter_alloc(&adapter, &bo, 4096) ==
          YUDI_GPU_ADAPTER_OK);
    generation = yudi_gpu_adapter_generation(&adapter);
    CHECK(generation != 0);

    /* memset() zeroes the struct but not the module live slot, so the adapter
     * cannot be re-initialized over its live registry. */
    memset(&adapter, 0, sizeof(adapter));
    CHECK(yudi_gpu_adapter_generation(&adapter) == 0);
    CHECK(yudi_gpu_adapter_init(&adapter, ops, 0) ==
          YUDI_GPU_ADAPTER_STATE);
    CHECK(yudi_gpu_adapter_alloc(&adapter, &bo, 4096) ==
          YUDI_GPU_ADAPTER_STATE);
    CHECK(yudi_gpu_adapter_audit(&adapter, 0, &bo, 0, &audit) ==
          YUDI_GPU_ADAPTER_STATE);

    /* Only the generation the module issued lets a reset owner retire it. */
    CHECK(yudi_gpu_adapter_retire(&adapter, 0) == YUDI_GPU_ADAPTER_STATE);
    CHECK(yudi_gpu_adapter_retire(&adapter, generation + 1u) ==
          YUDI_GPU_ADAPTER_STATE);
    CHECK(yudi_gpu_adapter_retire(&adapter, generation) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(yudi_gpu_adapter_retire(&adapter, generation) ==
          YUDI_GPU_ADAPTER_STATE);

    /* A retired adapter no longer reports anything about its former leases;
     * the lease itself is retained and stays the reset owner's problem, which
     * is why retire performs no backend call. */
    CHECK(bo.allocated && bo.map_owner == YUDI_GPU_BO_OWNER_ADAPTER);
    adapter_init(&adapter, ops, 0);
    CHECK(yudi_gpu_adapter_generation(&adapter) != 0);
    CHECK(yudi_gpu_adapter_generation(&adapter) != generation);
    CHECK(yudi_gpu_adapter_audit(&adapter, 0, &bo, 0, &audit) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(audit.owned_bos == 0);
    /* The orphaned lease is still releasable by its holder (no adapter call). */
    CHECK(yudi_gpu_bo_release(&bo) == YUDI_GPU_BO_OK);
    adapter_recycle(&adapter);
}

/* The live table is fixed at 32 slots and never evicts: a 33rd lifecycle is
 * refused outright, and an issued slot can only be released by retiring the
 * generation this module handed out. */
static void test_live_table_capacity(void)
{
    YudiGpuAdapter adapters[32];
    YudiGpuAdapter extra;
    uint32_t generation;
    const YudiGpuMemOps *ops = fake_mem_init(&mem);

    memset(adapters, 0, sizeof(adapters));
    memset(&extra, 0, sizeof(extra));
    for (unsigned i = 0; i < 32; ++i)
        CHECK(yudi_gpu_adapter_init(&adapters[i], ops, 0) ==
              YUDI_GPU_ADAPTER_OK);
    CHECK(yudi_gpu_adapter_init(&extra, ops, 0) == YUDI_GPU_ADAPTER_STATE);
    CHECK(extra.initialized == 0);
    /* The refused object was not adopted, and the issued ones still own their
     * slots: nothing was evicted to make room. */
    for (unsigned i = 0; i < 32; ++i)
        CHECK(yudi_gpu_adapter_generation(&adapters[i]) != 0);

    generation = yudi_gpu_adapter_generation(&adapters[0]);
    CHECK(yudi_gpu_adapter_retire(&adapters[0], generation + 1u) ==
          YUDI_GPU_ADAPTER_STATE);
    CHECK(yudi_gpu_adapter_init(&extra, ops, 0) == YUDI_GPU_ADAPTER_STATE);
    CHECK(yudi_gpu_adapter_retire(&adapters[0], generation) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(yudi_gpu_adapter_generation(&adapters[0]) == 0);
    CHECK(yudi_gpu_adapter_init(&extra, ops, 0) == YUDI_GPU_ADAPTER_OK);

    for (unsigned i = 1; i < 32; ++i) adapter_recycle(&adapters[i]);
    adapter_recycle(&extra);
}

int main(void)
{
    test_init_contract();
    test_fixed_contiguous_alloc();
    test_backend_without_physical_is_io();
    test_alloc_refuses_live_bo();
    test_free_refuses_mapped();
    test_free_rejects_foreign_and_copies();
    test_registry_self_heal();
    test_bypass_release_then_realloc();
    test_public_map_refusal_backend_scope();
    test_audit_declared_capability();
    test_map_unmap_blocked();
    test_fence_cannot_fake_success();
    test_timeout_and_backend_failures();
    test_shadow_rptr_blocked();
    test_state_paths_clear_outputs();
    test_consumption_is_not_global_idle();
    test_faulted_ring_is_not_reset_by_adapter();
    test_adapter_idle_gate();
    test_adapter_idle_rejects_second_ring();
    test_bind_ring_requires_programmed_live();
    test_adapter_lifecycle_guard();
    test_audit_is_read_only();
    test_block_reasons();
    test_live_table_capacity();

    if (failures) {
        printf("test-yudi-gpu-adapter: %d failure(s)\n", failures);
        return 1;
    }
    printf("test-yudi-gpu-adapter: PASS\n");
    return 0;
}
