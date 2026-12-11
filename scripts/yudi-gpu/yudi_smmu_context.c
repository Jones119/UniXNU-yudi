/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_smmu_context.h"

#include <stdbool.h>

#define BIT(n) (UINT32_C(1) << (n))
#define FSR_FAULT UINT32_C(0xc00001fe)
#define TLBIASID_OFFSET 0x610u
#define TLBSYNC_OFFSET 0x7f0u
#define TLBSTATUS_OFFSET 0x7f4u

static void zero(void *p, size_t n)
{
    uint8_t *b = (uint8_t *)p;
    for (size_t i = 0; i < n; ++i) b[i] = 0;
}

static bool route_overlaps(const YudiSmmuRoute *route, unsigned sid,
                           unsigned mask)
{
    return ((route->sid ^ sid) & ~(route->mask | mask)) == 0;
}

static bool route_canonical(const YudiSmmuAudit *audit, unsigned sid,
                            unsigned mask)
{
    const unsigned width = audit->geometry.sid_bits;
    const uint32_t sid_mask = (1u << width) - 1u;
    return !(sid & ~sid_mask) && !(mask & ~sid_mask) && !(sid & mask);
}

ArmSmmu4KStatus yudi_smmu_context_review(const YudiSmmuAudit *audit,
                                         unsigned bank, unsigned sid,
                                         unsigned mask, unsigned slot)
{
    if (!audit || audit->phase != 5 ||
        audit->geometry.cb_count > YUDI_SMMU_MAX_CB ||
        audit->route_count != audit->geometry.smr_count ||
        audit->bank_count != audit->geometry.cb_count)
        return ArmSmmu4KArgument;
    if (!audit->global_policy_ok || audit->global_fault ||
        audit->sgfsr != 0)
        return ArmSmmu4KStateMismatch;
    if (!route_canonical(audit, sid, mask))
        return ArmSmmu4KArgument;
    if (bank >= audit->bank_count || bank >= YUDI_SMMU_FDT_NUM_CB ||
        audit->banks[bank].stage2)
        return ArmSmmu4KUnsupported;
    const YudiSmmuBank *b = &audit->banks[bank];
    if (!b->fdt_eligible)
        return ArmSmmu4KUnsupported;
    if (b->enabled || b->faulted || b->cbar || b->cba2r)
        return ArmSmmu4KBusy;
    if (slot >= audit->route_count)
        return ArmSmmu4KArgument;

    for (size_t i = 0; i < audit->route_count; ++i) {
        const YudiSmmuRoute *r = &audit->routes[i];
        if (r->valid && route_overlaps(r, sid, mask))
            return ArmSmmu4KOverlap;
        /* An active translation route naming this bank is an ownership
         * conflict even if its SID does not overlap the requested GMU route.
         * A valid FAULT route does not own translations. */
        if (r->valid && !r->faulted && r->cb == bank)
            return ArmSmmu4KBusy;
    }
    const YudiSmmuRoute *chosen = &audit->routes[slot];
    if (chosen->valid || !chosen->available)
        return ArmSmmu4KBusy;
    return ArmSmmu4KSuccess;
}

ArmSmmu4KStatus yudi_smmu_context_gmu_quiescent(uint32_t cm3_reset,
                                                 uint32_t fw_init,
                                                 uint32_t hfi_status)
{
    if (!(cm3_reset & 1u) || fw_init != 0 || (hfi_status & 1u))
        return ArmSmmu4KBusy;
    return ArmSmmu4KSuccess;
}

ArmSmmu4KStatus yudi_smmu_context_review_asid(const YudiSmmuAudit *audit,
                                              unsigned asid)
{
    if (!audit || audit->phase != 5 || asid > 0xffff)
        return ArmSmmu4KArgument;
    for (unsigned bank = 0; bank < audit->bank_count; ++bank) {
        const YudiSmmuBank *b = &audit->banks[bank];
        if (!b->enabled) continue;
        const unsigned ttbr0_asid = (b->ttbr0_hi >> 16) & 0xffffu;
        const unsigned ttbr1_asid = (b->ttbr1_hi >> 16) & 0xffffu;
        if (ttbr0_asid == asid || ttbr1_asid == asid)
            return ArmSmmu4KBusy;
    }
    return ArmSmmu4KSuccess;
}

ArmSmmu4KStatus yudi_smmu_context_select(const YudiSmmuAudit *audit,
                                         unsigned bank, unsigned sid,
                                         unsigned mask, unsigned *slot)
{
    if (!slot) return ArmSmmu4KArgument;
    *slot = YUDI_SMMU_MAX_SMR;
    if (!audit || audit->phase != 5) return ArmSmmu4KArgument;
    if (!route_canonical(audit, sid, mask)) return ArmSmmu4KArgument;

    for (unsigned candidate = 0; candidate < audit->route_count; ++candidate) {
        if (!audit->routes[candidate].available) continue;
        ArmSmmu4KStatus status = yudi_smmu_context_review(
            audit, bank, sid, mask, candidate);
        if (status == ArmSmmu4KSuccess) {
            *slot = candidate;
            return ArmSmmu4KSuccess;
        }
        if (status != ArmSmmu4KBusy) return status;
    }
    return ArmSmmu4KCapacity;
}

ArmSmmu4KStatus yudi_smmu_context_io_init(
    YudiSmmuContextIo *io, const ArmSmmu4KIo *raw,
    void (*step)(void *cookie, unsigned phase), void *step_cookie,
    void (*delay_us)(void *cookie, unsigned us))
{
    if (!io || !raw || !raw->read32 || !raw->read64 || !raw->write32 ||
        !raw->write64 || !raw->barrier || !delay_us ||
        raw->register_bytes < YUDI_SMMU_WINDOW_BYTES)
        return ArmSmmu4KArgument;
    zero(io, sizeof(*io));
    io->raw = *raw;
    io->step = step;
    io->step_cookie = step_cookie;
    io->delay_us = delay_us;
    return ArmSmmu4KSuccess;
}

static int read_image(const ArmSmmu4KIo *io, size_t gr1, size_t cb,
                      unsigned bank, ArmSmmu4KContextImage *v)
{
    v->reserved_zero = 0;
    return io->read32(io->cookie, gr1 + bank * 4u, &v->cbar) ||
           io->read32(io->cookie, gr1 + 0x800u + bank * 4u, &v->cba2r) ||
           io->read32(io->cookie, cb + YUDI_SMMU_CB_TCR, &v->tcr) ||
           io->read32(io->cookie, cb + YUDI_SMMU_CB_TCR2, &v->tcr2) ||
           io->read64(io->cookie, cb + YUDI_SMMU_CB_TTBR0_LO, &v->ttbr0) ||
           io->read64(io->cookie, cb + YUDI_SMMU_CB_TTBR1_LO, &v->ttbr1) ||
           io->read32(io->cookie, cb + YUDI_SMMU_CB_MAIR0, &v->mair0) ||
           io->read32(io->cookie, cb + 0x3cu, &v->mair1) ||
           io->read32(io->cookie, cb + YUDI_SMMU_CB_SCTLR, &v->sctlr);
}

static ArmSmmu4KStatus sync_asid(YudiSmmuContextIo *io, size_t cb,
                                 unsigned asid, unsigned budget,
                                 YudiSmmuContextResult *out)
{
    ArmSmmu4KIo *raw = &io->raw;
    out->program.tlb_synchronized = 0;
    if (raw->barrier(raw->cookie) ||
        raw->write32(raw->cookie, cb + TLBIASID_OFFSET, asid) ||
        raw->write32(raw->cookie, cb + TLBSYNC_OFFSET, UINT32_MAX) ||
        raw->barrier(raw->cookie))
        return ArmSmmu4KIoError;
    ++out->program.writes;
    ++out->program.writes;
    for (unsigned i = 0; i < budget; ++i) {
        uint32_t status;
        ++out->program.poll_reads;
        if (raw->read32(raw->cookie, cb + TLBSTATUS_OFFSET, &status))
            return ArmSmmu4KIoError;
        if (!(status & 1u)) {
            if (raw->barrier(raw->cookie)) return ArmSmmu4KIoError;
            out->program.tlb_synchronized = 1;
            return ArmSmmu4KSuccess;
        }
    }
    return ArmSmmu4KTimeout;
}

static void phase(YudiSmmuContextIo *io, unsigned value,
                  YudiSmmuContextResult *out)
{
    out->phase = value;
    out->program.phase = value;
    if (io->step) io->step(io->step_cookie, value);
}

ArmSmmu4KStatus yudi_smmu_context_start(
    YudiSmmuContextIo *io, const YudiSmmuAudit *audit, unsigned bank,
    unsigned slot, unsigned asid, const ArmSmmu4KContextConfig *config,
    unsigned poll_budget, YudiSmmuContextResult *out)
{
    ArmSmmu4KContextConfig actual;
    ArmSmmu4KContextImage image;
    ArmSmmu4KContextImage observed;
    ArmSmmu4KStream stream;
    ArmSmmu4KStatus status;
    size_t cb, gr1;
    uint64_t stride;
    uint32_t sctlr, fsr;
    bool attach_attempted = false;

    if (!out) return ArmSmmu4KArgument;
    zero(out, sizeof(*out));
    out->bank = bank;
    out->slot = slot;
    out->asid = asid;
    if (!io || !config || asid > 65535 || !poll_budget ||
        poll_budget > 1048576 || io->raw.register_bytes < YUDI_SMMU_WINDOW_BYTES)
        return ArmSmmu4KArgument;
    status = yudi_smmu_context_review(audit, bank, YUDI_SMMU_GMU_SID,
                                      YUDI_SMMU_GMU_MASK, slot);
    if (status != ArmSmmu4KSuccess) return status;
    if (audit->geometry.page_shift != 12 && audit->geometry.page_shift != 16)
        return ArmSmmu4KUnsupported;

    /* Re-read the complete ownership state immediately before mutation. The
     * supplied audit remains the reviewed snapshot; IDs may not change. */
    extern int yudi_smmu_context_audit_read(void *, size_t, uint32_t *);
    YudiSmmuAuditIo audit_io = {&io->raw, yudi_smmu_context_audit_read};
    int audit_rc = yudi_smmu_audit_run(&audit_io, io->raw.register_bytes,
                                       &out->fresh);
    if (audit_rc != YUDI_SMMU_AUDIT_OK)
        return audit_rc == YUDI_SMMU_AUDIT_IO ? ArmSmmu4KIoError
                                              : ArmSmmu4KUnsupported;
    if (out->fresh.geometry.id0 != audit->geometry.id0 ||
        out->fresh.geometry.id1 != audit->geometry.id1 ||
        out->fresh.geometry.id2 != audit->geometry.id2)
        return ArmSmmu4KStateMismatch;
    status = yudi_smmu_context_review(&out->fresh, bank, YUDI_SMMU_GMU_SID,
                                      YUDI_SMMU_GMU_MASK, slot);
    if (status != ArmSmmu4KSuccess) return status;
    status = yudi_smmu_context_review_asid(&out->fresh, asid);
    if (status != ArmSmmu4KSuccess) return status;

    actual = *config;
    actual.id0 = out->fresh.geometry.id0;
    actual.id2 = out->fresh.geometry.id2;
    actual.asid = asid;
    status = ArmSmmu4KEncodeContext(&actual, &image);
    if (status != ArmSmmu4KSuccess) return status;

    stride = UINT64_C(1) << out->fresh.geometry.page_shift;
    gr1 = (size_t)stride;
    cb = (size_t)(out->fresh.geometry.cb_base + (uint64_t)bank * stride);
    if (cb > io->raw.register_bytes ||
        io->raw.register_bytes - cb < 0x7f8u ||
        gr1 + 0x804u + bank * 4u > io->raw.register_bytes)
        return ArmSmmu4KBadRange;
    out->program.context_offset = cb;
    out->program.id0 = out->fresh.geometry.id0;
    out->program.id1 = out->fresh.geometry.id1;
    out->program.id2 = out->fresh.geometry.id2;

    phase(io, YUDI_SMMU_CONTEXT_PHASE_IMAGE, out);
    if (io->raw.read32(io->raw.cookie, cb + YUDI_SMMU_CB_SCTLR, &sctlr))
        return ArmSmmu4KIoError;
    if (sctlr & 1u) {
        out->context_enabled = 1;
        return ArmSmmu4KBusy;
    }
    if (io->raw.read32(io->raw.cookie, cb + YUDI_SMMU_CB_ACTLR,
                       &out->actlr_before))
        return ArmSmmu4KIoError;

    /* All arguments and ownership checks are complete. From the first SCTLR
     * write onward the pool/bank/stream lease is retained on every outcome. */
    out->retain_resources = 1;
    out->keep_cx = 1;
    out->program.must_retain_tables = 1;
    phase(io, YUDI_SMMU_CONTEXT_PHASE_ACTLR, out);

#define WR32(at, value) do { \
        ++out->program.writes; \
        if (io->raw.write32(io->raw.cookie, (at), (value))) { \
            status = ArmSmmu4KIoError; goto failed; \
        } \
    } while (0)
#define WR64(at, value) do { \
        ++out->program.writes; \
        if (io->raw.write64(io->raw.cookie, (at), (value))) { \
            status = ArmSmmu4KIoError; goto failed; \
        } \
    } while (0)

    WR32(cb + YUDI_SMMU_CB_SCTLR, 0);
    if (io->raw.barrier(io->raw.cookie)) {
        status = ArmSmmu4KIoError;
        goto failed;
    }
    WR32(gr1 + 0x800u + bank * 4u, image.cba2r);
    WR32(gr1 + bank * 4u, image.cbar);
    WR32(cb + YUDI_SMMU_CB_TCR2, image.tcr2);
    WR32(cb + YUDI_SMMU_CB_TCR, image.tcr);
    WR64(cb + YUDI_SMMU_CB_TTBR0_LO, image.ttbr0);
    WR64(cb + YUDI_SMMU_CB_TTBR1_LO, image.ttbr1);
    WR32(cb + YUDI_SMMU_CB_MAIR0, image.mair0);
    WR32(cb + 0x3cu, image.mair1);
    WR32(cb + YUDI_SMMU_CB_FSR, UINT32_MAX);

    /* qsmmuv500_init_cb() runs after the generic context setup and before
     * arm_smmu_write_context_bank() enables M. Read before/after and after a
     * bounded delay so an ignored or self-clearing write cannot enable a
     * context with the wrong QoS/stall configuration. */
    WR32(cb + YUDI_SMMU_CB_ACTLR, YUDI_SMMU_GMU_ACTLR);
    if (io->raw.barrier(io->raw.cookie) ||
        io->raw.read32(io->raw.cookie, cb + YUDI_SMMU_CB_ACTLR,
                       &out->actlr_after)) {
        status = ArmSmmu4KIoError;
        goto failed;
    }
    if (out->actlr_after != YUDI_SMMU_GMU_ACTLR) {
        status = ArmSmmu4KStateMismatch;
        goto failed;
    }
    io->delay_us(io->raw.cookie, YUDI_SMMU_CONTEXT_ACTLR_DELAY_US);
    if (io->raw.read32(io->raw.cookie, cb + YUDI_SMMU_CB_ACTLR,
                       &out->actlr_delayed)) {
        status = ArmSmmu4KIoError;
        goto failed;
    }
    if (out->actlr_delayed != YUDI_SMMU_GMU_ACTLR) {
        status = ArmSmmu4KStateMismatch;
        goto failed;
    }

    phase(io, YUDI_SMMU_CONTEXT_PHASE_TLB, out);
    status = sync_asid(io, cb, asid, poll_budget, out);
    if (status != ArmSmmu4KSuccess) goto failed;

    phase(io, YUDI_SMMU_CONTEXT_PHASE_DISABLED_READBACK, out);
    if (read_image(&io->raw, gr1, cb, bank, &observed)) {
        status = ArmSmmu4KIoError;
        goto failed;
    }
    out->program.readback = observed;
    out->program.readback_valid = 1;
    sctlr = observed.sctlr;
    observed.sctlr = image.sctlr;
    status = ArmSmmu4KValidateContextReadback(&actual, &observed);
    observed.sctlr = sctlr;
    out->program.readback.sctlr = sctlr;
    if (status != ArmSmmu4KSuccess || sctlr != 0) {
        status = ArmSmmu4KStateMismatch;
        goto failed;
    }
    if (io->raw.read32(io->raw.cookie, cb + YUDI_SMMU_CB_FSR, &fsr)) {
        status = ArmSmmu4KIoError;
        goto failed;
    }
    if (fsr & FSR_FAULT) {
        out->program.fault_status = fsr;
        status = ArmSmmu4KFault;
        goto failed;
    }

    phase(io, YUDI_SMMU_CONTEXT_PHASE_ENABLE, out);
    if (io->raw.barrier(io->raw.cookie)) {
        status = ArmSmmu4KIoError;
        goto failed;
    }
    WR32(cb + YUDI_SMMU_CB_SCTLR, image.sctlr);
    if (io->raw.barrier(io->raw.cookie)) {
        status = ArmSmmu4KIoError;
        goto failed;
    }
    phase(io, YUDI_SMMU_CONTEXT_PHASE_ENABLED_READBACK, out);
    if (read_image(&io->raw, gr1, cb, bank, &out->program.readback) ||
        io->raw.read32(io->raw.cookie, cb + YUDI_SMMU_CB_FSR,
                       &out->program.fault_status)) {
        status = ArmSmmu4KIoError;
        goto failed;
    }
    out->program.readback_valid = 1;
    out->context_enabled = !!(out->program.readback.sctlr & BIT(0));
    status = ArmSmmu4KValidateContextReadback(&actual,
                                               &out->program.readback);
    if (status != ArmSmmu4KSuccess) goto failed;
    if (out->program.fault_status & FSR_FAULT) {
        status = ArmSmmu4KFault;
        goto failed;
    }
    out->program.enabled = 1;

    phase(io, YUDI_SMMU_CONTEXT_PHASE_ATTACH, out);
    attach_attempted = true;
    stream.slot = (uint16_t)slot;
    stream.sid = YUDI_SMMU_GMU_SID;
    stream.mask = YUDI_SMMU_GMU_MASK;
    status = ArmSmmu4KAttachStreams(&io->raw, &out->stream_state, &stream, 1,
                                     bank, &actual, &out->streams);
    if (status != ArmSmmu4KSuccess) goto failed;
    out->attached = 1;
    out->poisoned = 0;
    out->phase = YUDI_SMMU_CONTEXT_PHASE_DONE;
    out->program.phase = YUDI_SMMU_CONTEXT_PHASE_DONE;
    if (io->step) io->step(io->step_cookie, YUDI_SMMU_CONTEXT_PHASE_DONE);
    return ArmSmmu4KSuccess;

failed:
    out->poisoned = 1;
    out->attached = 0;
    out->retain_resources = 1;
    out->keep_cx = 1;
    out->program.must_retain_tables = 1;
    out->phase = 6;
    out->program.phase = 6;
    if (!attach_attempted) {
        /* Best-effort quiesce only. Failure to confirm disable/TLB does not
         * weaken the unconditional retention policy. */
        uint32_t disabled = 0;
        (void)io->raw.write32(io->raw.cookie, cb + YUDI_SMMU_CB_SCTLR, 0);
        (void)io->raw.barrier(io->raw.cookie);
        if (!io->raw.read32(io->raw.cookie, cb + YUDI_SMMU_CB_SCTLR,
                            &disabled) && !disabled) {
            out->program.disabled_verified = 1;
            out->program.enabled = 0;
            (void)sync_asid(io, cb, asid, poll_budget, out);
        }
    }
    return status;
}

/* The audit Io and program Io both use int (*)(void *, size_t, uint32_t *),
 * but C does not permit relying on that across distinct struct types. The
 * bridge is declared here with the exact ArmSmmu4KIo layout contract. */
int yudi_smmu_context_audit_read(void *cookie, size_t offset, uint32_t *value)
{
    ArmSmmu4KIo *raw = (ArmSmmu4KIo *)cookie;
    return raw->read32(raw->cookie, offset, value);
}
