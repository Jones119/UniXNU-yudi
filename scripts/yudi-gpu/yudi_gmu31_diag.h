/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 stage5 platform-resolution diagnostics (host-testable, freestanding).
 *
 * The stage5 validator reports one fixed error code per missing or malformed
 * ADT node/value, which is enough to fail closed but not enough to see *which*
 * of the five platform nodes and five property classes the tree actually
 * delivered. This module derives that read-only view:
 *
 *   - node bits: `gpu`, `gpu-rscc`, `gmu`, `gmu-pdc`, `gmu-ao` discovered by
 *     the platform glue through "unixnu,adt-name" (the glue reports the five
 *     pointers it selected, so a node is called seen only when the glue really
 *     found it);
 *   - attribute bits: reg, interrupts, firmware-name, clock and power names,
 *     derived from the two observed masks the v1 and stage5 readers already
 *     fill in. An attribute counts as seen only when every node that carries
 *     it produced a usable value, so the mask never over-reports;
 *   - the owner readiness snapshot exactly as the stage5 status recorded it,
 *     `prepared` exactly as the stage5 validator derived it.
 *
 * Nothing here infers a ready bit or a prepared value and nothing here writes
 * MMIO, CM3 or HFI. `stage31_wired` is a caller fact: this stage passes 0
 * because stage31_request()/stage32_inputs() are not implemented.
 *
 * The one-shot emitter is best effort by contract: it never returns an error
 * the caller could gate on, it formats once per state word, and a formatting
 * failure or a missing sink silently produces no line instead of retrying.
 */
#ifndef YUDI_GMU31_DIAG_H
#define YUDI_GMU31_DIAG_H

#include <stddef.h>
#include <stdint.h>

#include "yudi_gmu31_stage5.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_GMU31_DIAG_VERSION 1u
/* Measured: 160 bytes for today's state (error=owner-not-ready, zero masks) and
 * 183 bytes with the longest fixed names plus ready_mask=4294967295, i.e. 184
 * with the newline the sink adds. 192 keeps that headroom. */
#define YUDI_GMU31_DIAG_MIN_BYTES 192u

enum {
    YUDI_GMU31_DIAG_NODE_GPU = 1u << 0,
    YUDI_GMU31_DIAG_NODE_GMU = 1u << 1,
    YUDI_GMU31_DIAG_NODE_RSCC = 1u << 2,
    YUDI_GMU31_DIAG_NODE_PDC = 1u << 3,
    YUDI_GMU31_DIAG_NODE_AO = 1u << 4,
    YUDI_GMU31_DIAG_NODE_ALL = (1u << 5) - 1u
};

enum {
    YUDI_GMU31_DIAG_ATTR_REG = 1u << 0,
    YUDI_GMU31_DIAG_ATTR_INTERRUPTS = 1u << 1,
    YUDI_GMU31_DIAG_ATTR_FIRMWARE = 1u << 2,
    YUDI_GMU31_DIAG_ATTR_CLOCK = 1u << 3,
    YUDI_GMU31_DIAG_ATTR_POWER = 1u << 4,
    YUDI_GMU31_DIAG_ATTR_ALL = (1u << 5) - 1u
};

enum {
    YUDI_GMU31_DIAG_OK = 0,
    /* NULL, or a record/status whose version or size is not this build's. */
    YUDI_GMU31_DIAG_ERR_INPUT = -1,
    /* The destination cannot hold the whole line; it is zeroed. */
    YUDI_GMU31_DIAG_ERR_SPACE = -2
};

/* A snapshot whose struct_version is 0 means "unavailable": the glue could not
 * build it (NULL record or a version/size mismatch), so every mask is zero and
 * none of them may be read as an observed fact. The formatter refuses such a
 * record and the emitter then emits nothing. */
/* Read-only snapshot of one platform resolution. `error`/`core_error` are the
 * codes the stage5 and v1 validators returned; `node_missing`/`attr_missing`
 * are the complement of the seen masks. */
typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    int error;
    int core_error;
    uint32_t node_seen;
    uint32_t node_missing;
    uint32_t attr_seen;
    uint32_t attr_missing;
    uint32_t ready_mask;
    uint32_t ready_required;
    uint8_t prepared;
    uint8_t stage31_wired;
    uint8_t reserved[2];
} YudiGmu31Diag;

/* Receives one formatted line without its trailing newline. */
typedef void (*YudiGmu31DiagSink)(void *context, const char *line);

/* Builds the snapshot. node_seen carries YUDI_GMU31_DIAG_NODE_* bits the glue
 * selected from the live tree. Always writes *out (zeroed on error) so a caller
 * can log the exact state; the return value reports an input problem only. */
int yudi_gmu31_diag_build(uint32_t node_seen,
                          const YudiGmu31Stage5Record *record,
                          const YudiGmu31Stage5Status *status,
                          unsigned stage31_wired, YudiGmu31Diag *out);

/* Formats the fixed line set into buffer, NUL-terminated, no newline:
 *
 *   yudi-gmu31: diag prepared=0 error=<name> core=<name>
 *               node_missing=0x<8 hex> attr_missing=0x<8 hex>
 *               ready_mask=<decimal> ready_required=0x<8 hex>
 *               stage31=<wired|unwired>
 *
 * All or nothing: on any error the destination is zeroed and *out_len is 0. */
int yudi_gmu31_diag_format(const YudiGmu31Diag *diag, char *buffer,
                           size_t capacity, size_t *out_len);

/* Emits the line at most once per *state word, then sets *state to 1.
 * Returns YUDI_GMU31_DIAG_OK in every case; a NULL diag/state/sink or a
 * formatting failure emits nothing and is not retried. *out_emitted (optional)
 * is 1 only when the sink received a line. */
int yudi_gmu31_diag_emit_once(const YudiGmu31Diag *diag, unsigned *state,
                              char *buffer, size_t capacity,
                              YudiGmu31DiagSink sink, void *context,
                              unsigned *out_emitted);

#ifdef __cplusplus
}
#endif
#endif
