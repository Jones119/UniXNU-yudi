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

/* The host fake stands in for the platform backend.  Ring programming needs
 * mapped BOs, which the adapter itself refuses to produce, so this test binds
 * the fake operations directly; that is the documented platform-side path. */
static const YudiGpuMemOps *setup_ring(YudiGpuBo *ring_bo, YudiGpuBo *fence_bo,
                                       YudiGpuRing *ring, uint32_t rb_rptr)
{
    YudiGpuRingConfig config;
    const YudiGpuMemOps *ops = fake_mem_init(&mem);
    const YudiGpuRegOps *rops = fake_regs_init(&regs);

    ring_config(&config, rb_rptr);
    memset(ring, 0, sizeof(*ring));
    CHECK(yudi_gpu_ring_init(ring) == YUDI_GPU_RING_OK);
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

static void adapter_init(YudiGpuAdapter *adapter, const YudiGpuMemOps *ops,
                         uint32_t caps)
{
    memset(adapter, 0, sizeof(*adapter));
    CHECK(yudi_gpu_adapter_init(adapter, ops, caps) == YUDI_GPU_ADAPTER_OK);
}

static void test_init_contract(void)
{
    YudiGpuAdapter adapter;
    YudiGpuBo bo;
    const YudiGpuMemOps *ops = fake_mem_init(&mem);
    YudiGpuMemOps bad;

    memset(&adapter, 0, sizeof(adapter));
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
}

static void test_fixed_contiguous_alloc(void)
{
    YudiGpuAdapter adapter;
    YudiGpuBo bo, foreign;
    FakeMem other;
    const YudiGpuMemOps *ops = fake_mem_init(&mem);
    const YudiGpuMemOps *other_ops;

    adapter_init(&adapter, ops, 0);
    CHECK(yudi_gpu_adapter_alloc(&adapter, &bo, 8192) ==
          YUDI_GPU_ADAPTER_OK);
    CHECK(bo.allocated && !bo.mapped && !bo.poisoned && !bo.dma_active);
    CHECK(bo.flags & YUDI_GPU_BO_CONTIGUOUS);
    CHECK(bo.allocation.physical != 0);
    CHECK(adapter.allocs == 1);
    /* The adapter allocates only; mapping is never implied. */
    CHECK(mem.map_calls == 0);

    CHECK(yudi_gpu_adapter_alloc(&adapter, &bo, 5000) ==
          YUDI_GPU_ADAPTER_INVALID);
    CHECK(yudi_gpu_adapter_alloc(&adapter, &bo, 0) ==
          YUDI_GPU_ADAPTER_INVALID);
    CHECK(yudi_gpu_adapter_alloc(&adapter, &bo,
                                 YUDI_GPU_BO_MAX_BYTES + 4096) ==
          YUDI_GPU_ADAPTER_INVALID);
    CHECK(adapter.alloc_refused == 3);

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
    YudiGpuBo bo;
    YudiGpuMemOps narrow;
    const YudiGpuMemOps *ops = fake_mem_init(&mem);

    narrow = *ops;
    narrow.alloc = no_physical_alloc;
    memset(&adapter, 0, sizeof(adapter));
    CHECK(yudi_gpu_adapter_init(&adapter, &narrow, 0) ==
          YUDI_GPU_ADAPTER_OK);
    /* Contiguity cannot be proven without a physical base. */
    CHECK(yudi_gpu_adapter_alloc(&adapter, &bo, 4096) ==
          YUDI_GPU_ADAPTER_IO);
    CHECK(!bo.allocated && adapter.allocs == 0);
    CHECK(adapter.alloc_refused == 1);
}

static void test_map_unmap_blocked(void)
{
    YudiGpuAdapter adapter;
    YudiGpuBo bo, unallocated;
    const YudiGpuMemOps *ops = fake_mem_init(&mem);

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
}

static void test_fence_cannot_fake_success(void)
{
    YudiGpuAdapter adapter;
    YudiGpuBo page;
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
}

static void test_shadow_rptr_blocked(void)
{
    YudiGpuAdapter adapter;
    YudiGpuBo ring_bo, fence_bo;
    YudiGpuRing ring;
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

    /* An unprogrammed ring is a state error, not a capability block. */
    memset(&ring, 0, sizeof(ring));
    CHECK(yudi_gpu_adapter_read_rptr(&adapter, &ring, &rptr) ==
          YUDI_GPU_ADAPTER_STATE);
    CHECK(yudi_gpu_adapter_read_rptr(&adapter, 0, &rptr) ==
          YUDI_GPU_ADAPTER_INVALID);
}

static void test_consumption_is_not_global_idle(void)
{
    YudiGpuAdapter adapter;
    YudiGpuAdapterAudit before, after;
    YudiGpuBo ring_bo, fence_bo;
    YudiGpuRing ring;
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
    CHECK(!before.cp_smmu_map_proven && !before.device_invalidate_proven);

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
}

static void test_faulted_ring_is_not_reset_by_adapter(void)
{
    YudiGpuAdapter adapter;
    YudiGpuAdapterAudit audit;
    YudiGpuBo ring_bo, fence_bo;
    YudiGpuRing ring;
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
}

static void test_audit_is_read_only(void)
{
    YudiGpuAdapter adapter;
    YudiGpuAdapterAudit first, second, empty;
    YudiGpuBo ring_bo, fence_bo;
    YudiGpuRing ring;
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

int main(void)
{
    test_init_contract();
    test_fixed_contiguous_alloc();
    test_backend_without_physical_is_io();
    test_map_unmap_blocked();
    test_fence_cannot_fake_success();
    test_shadow_rptr_blocked();
    test_consumption_is_not_global_idle();
    test_faulted_ring_is_not_reset_by_adapter();
    test_audit_is_read_only();    test_block_reasons();

    if (failures) {
        printf("test-yudi-gpu-adapter: %d failure(s)\n", failures);
        return 1;
    }
    printf("test-yudi-gpu-adapter: PASS\n");
    return 0;
}
