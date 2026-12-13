# XNU Read-Only RSC Sampling Implementation Plan

> **For agentic workers:** Execute task-by-task with `executing-plans` for inline work, or dispatch a fresh general-purpose implementation agent per task with independent review between tasks. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Build a reusable, session-bound, read-only RSC evidence channel for apps and display, exposed by bounded stage30 logs and validated by a host parser.

**Architecture:** Extract UUID parsing into a tiny module, add a pure C streaming sampler with per-register status and two-round change classification, and adapt it to XNU through read-only mappings and structured JSON-line logs. Host Python validates identity, sequence, geometry, completeness and stability before producing JSON.

**Tech Stack:** C11, C++17/XNU IOKit, ASan/UBSan, arm64 freestanding clang, Python 3 unittest, existing `run-host-tests.sh` and normal probe builders.

**Constraint overrides:** Do not create git commits unless the user explicitly requests one. Do not flash, boot, reboot, restore, mount Data or touch a device. Hardware actions are separate authorization gates.

**Approved spec:** `docs/superpowers/specs/2026-12-13-xnu-readonly-rsc-sampling-design.md`.

---

## File map

Create:

- `scripts/yudi-gpu/yudi_session_id.h/.c`: canonical non-zero UUID parsing shared by evidence and stage30.
- `scripts/yudi-gpu/test_yudi_session_id.c`: standalone lightweight parser tests.
- `scripts/yudi-gpu/yudi_icc_sampler.h/.c`: geometry validation, sequence allocation, direct register reads, two-round storage and event records.
- `scripts/yudi-gpu/test_yudi_icc_sampler.c`: fake-MMIO tests for all sampler behavior.
- `scripts/yudi-gpu/yudi_icc_sampler_xnu.h/.cpp`: UUID/time/IOKit/log adapter for stage30.
- `scripts/yudi_icc_sampler_log.py`: JSON-line parser and normalized JSON output.
- `scripts/test-yudi-icc-sampler-log.py`: parser tests with synthetic logs only.
- `docs/superpowers/plans/2026-12-13-xnu-readonly-rsc-sampling.md`: this plan.

Modify:

- `scripts/yudi-gpu/yudi_icc_evidence.h/.c`: delegate UUID parsing without changing its public error behavior.
- `scripts/yudi-gpu/yudi_icc.h/.c`: add checked `tcs_base` register/snapshot helpers; preserve existing apps wrappers and IRQ field semantics.
- `scripts/yudi-gpu/test_yudi_icc_aggregate.c`: cover display base, overflow and compatibility.
- `scripts/yudi-gpu/run-host-tests.sh`: add two C test binaries, session dependency, arm64 objects and symbol gates.
- `scripts/YudiGpuClockProbe.cpp`: dispatch stage30 directly, before the CX-dependent stages.
- `scripts/test-yudi-gpu-clock.py`: update stage bound and add stage30 source-contract checks.
- `scripts/build-yudi-gpu-clock-probe.py`: compile new sources, track headers and report stage30.
- `docs/gpu-acceleration-plan.md`, `porting.toml`, project memory: record actual verification and unresolved gates after execution.

Do not modify `yudi_provider_ledger` layout or its commit policy. Do not link sampler into provider/evidence tests except for the shared UUID extraction.

---

## Task 1: Extract the lightweight session parser

**Files:**
- Create: `scripts/yudi-gpu/yudi_session_id.h`, `yudi_session_id.c`, `test_yudi_session_id.c`
- Modify: `scripts/yudi-gpu/yudi_icc_evidence.h:15-35`, `yudi_icc_evidence.c:1-43`
- Test: `scripts/yudi-gpu/test_yudi_icc_evidence.c`

- [ ] **Step 1: Write the standalone failing test**

Create `test_yudi_session_id.c`:

```c
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "yudi_session_id.h"

int main(void)
{
    static const char text[] = "22743C62-496D-4957-84F7-9F51A1D5B200";
    static const uint8_t expected[16] = {
        0x22,0x74,0x3c,0x62,0x49,0x6d,0x49,0x57,
        0x84,0xf7,0x9f,0x51,0xa1,0xd5,0xb2,0x00
    };
    uint8_t id[16];

    memset(id, 0xa5, sizeof(id));
    assert(yudi_session_id_parse(text, id) == YUDI_SESSION_OK);
    assert(memcmp(id, expected, 16) == 0);

    assert(yudi_session_id_parse(
        "22743c62-496d-4957-84f7-9f51a1d5b200", id) == YUDI_SESSION_OK);
    assert(yudi_session_id_parse(NULL, id) == YUDI_SESSION_ERR_INPUT);
    assert(yudi_session_id_parse(text, NULL) == YUDI_SESSION_ERR_INPUT);

    const char *bad[] = {
        "00000000-0000-0000-0000-000000000000",
        "22743C62496D495784F79F51A1D5B200",
        "22743C62-496D-4957-84F7-9F51A1D5B20",
        "22743C62-496D-4957-84F7-9F51A1D5B2000",
        "22743C62-496D-4957-84F7-9F51A1D5B20G",
        "22743C62_496D_4957_84F7_9F51A1D5B200"
    };
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        memset(id, 0xa5, sizeof(id));
        assert(yudi_session_id_parse(bad[i], id) ==
               YUDI_SESSION_ERR_FORMAT);
        for (unsigned j = 0; j < sizeof(id); ++j) assert(id[j] == 0);
    }
    puts("PASS: standalone boot UUID parser");
    return 0;
}
```

- [ ] **Step 2: Confirm RED**

Run:

```sh
cd /home/gaojie/work/UniXNU-Yudi/UniXNU-yudi
clang -std=c11 -Wall -Wextra -Werror -I scripts/yudi-gpu \
  scripts/yudi-gpu/test_yudi_session_id.c \
  -o /tmp/yudi-session-red
```

Expected: compilation fails with `'yudi_session_id.h' file not found`.

- [ ] **Step 3: Add the shared parser and delegate from evidence**

Create `yudi_session_id.h`:

```c
/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef YUDI_SESSION_ID_H
#define YUDI_SESSION_ID_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum {
    YUDI_SESSION_ID_BYTES = 16,
    YUDI_SESSION_OK = 0,
    YUDI_SESSION_ERR_INPUT = -1,
    YUDI_SESSION_ERR_FORMAT = -2
};

int yudi_session_id_parse(const char *text,
                          uint8_t out[YUDI_SESSION_ID_BYTES]);

#ifdef __cplusplus
}
#endif
#endif
```

Move the existing hex decoder and parsing body into `yudi_session_id.c`, changing only its return values: null `text/out` returns `YUDI_SESSION_ERR_INPUT`; every malformed or all-zero UUID returns `YUDI_SESSION_ERR_FORMAT`. Retain output clearing before parsing and the exact 36-character plus NUL check.

In `yudi_icc_evidence.h`, include `yudi_session_id.h` and replace the private byte constant with:

```c
#define YUDI_IE_SESSION_BYTES YUDI_SESSION_ID_BYTES
```

In `yudi_icc_evidence.c`, delete the moved `hex_nibble` and parser body and add:

```c
#include "yudi_session_id.h"

int yudi_ie_parse_session(const char *text,
                          uint8_t out[YUDI_IE_SESSION_BYTES])
{
    int rc = yudi_session_id_parse(text, out);
    if (rc == YUDI_SESSION_ERR_INPUT) return YUDI_IE_ERR_INPUT;
    if (rc == YUDI_SESSION_ERR_FORMAT) return YUDI_IE_ERR_SESSION;
    return YUDI_IE_OK;
}
```

- [ ] **Step 4: Confirm both new and legacy tests pass**

Run:

```sh
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -fno-omit-frame-pointer -I scripts/yudi-gpu \
  scripts/yudi-gpu/test_yudi_session_id.c \
  scripts/yudi-gpu/yudi_session_id.c -o /tmp/yudi-session-test
/tmp/yudi-session-test

clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -fno-omit-frame-pointer -I scripts/yudi-gpu \
  scripts/yudi-gpu/test_yudi_icc_evidence.c \
  scripts/yudi-gpu/yudi_icc_evidence.c \
  scripts/yudi-gpu/yudi_session_id.c \
  scripts/yudi-gpu/yudi_provider_ledger.c \
  scripts/yudi-gpu/yudi_voter_model.c -o /tmp/yudi-evidence-test
/tmp/yudi-evidence-test
```

Expected: `PASS: standalone boot UUID parser` and `PASS: yudi ICC evidence binds session, sequence and read outcome`, with no sanitizer report.

- [ ] **Step 5: Review the diff**

Run `git diff --check` and inspect that provider generation, floor and commit code did not change. Do not commit.

---

## Task 2: Add checked display-capable TCS geometry

**Files:**
- Modify: `scripts/yudi-gpu/yudi_icc.h:122-136`, `yudi_icc.c:200-227`
- Test: `scripts/yudi-gpu/test_yudi_icc_aggregate.c:162-172`

- [ ] **Step 1: Extend the bounds test first**

Add this function before `main` and call it from `main` immediately after `test_snapshot_bounds()`:

```c
static void test_explicit_tcs_base_and_overflow(void)
{
    SnapshotFake f = {0, 0};
    YudiMmio io = {snapshot_read, NULL, NULL, &f};
    YudiIccTcsSnapshot s;
    uint32_t off = 0;

    assert(yudi_icc_rsc_reg_offset(0x1c00, 1, 15,
                                   YUDI_RSC_CMD_STATUS, &off) == 0);
    assert(off == 0x1c00 + 672 + 15 * 20 + YUDI_RSC_CMD_STATUS);
    assert(yudi_icc_rsc_reg_offset(0xd00, 7, 15,
                                   YUDI_RSC_CMD_STATUS, &off) == 0);
    assert(off == yudi_rsc_cmd_reg(7, 15, YUDI_RSC_CMD_STATUS));
    assert(yudi_icc_rsc_reg_offset(0xfffffff0u, 1, 0,
                                   YUDI_RSC_CONTROL, &off) == -1);
    assert(yudi_icc_rsc_reg_offset(0xd00, 16, 0,
                                   YUDI_RSC_CONTROL, &off) == -1);
    assert(yudi_icc_rsc_reg_offset(0xd00, 0, 16,
                                   YUDI_RSC_CONTROL, &off) == 0);
    assert(yudi_icc_rsc_reg_offset(0xd00, 0, 17,
                                   YUDI_RSC_CMD_DATA, &off) == -1);

    memset(&s, 0, sizeof(s));
    assert(yudi_icc_read_tcs_snapshot_at(&io, 0x1c00, 1, &s) == 0);
    assert(f.last_offset ==
           (0x1c00 + 672 + 15 * 20 + YUDI_RSC_CMD_STATUS));
    assert(yudi_icc_read_tcs_snapshot_at(&io, 0xfffffff0u, 1, &s) == -1);
    assert(yudi_icc_read_tcs_snapshot_at(&io, 0x1c00, 16, &s) == -1);
}
```

- [ ] **Step 2: Confirm RED**

Run:

```sh
clang -std=c11 -Wall -Wextra -Werror -I scripts/yudi-gpu \
  scripts/yudi-gpu/test_yudi_icc_aggregate.c \
  scripts/yudi-gpu/yudi_icc.c scripts/yudi-gpu/yudi_cmd_db.c \
  scripts/yudi-gpu/yudi_cx_power.c -o /tmp/yudi-geometry-red
```

Expected: implicit declaration/undefined `yudi_icc_rsc_reg_offset` and `yudi_icc_read_tcs_snapshot_at`.

- [ ] **Step 3: Implement checked offsets and the at-base reader**

Add to `yudi_icc.h` near the snapshot API:

```c
/* command==YUDI_ICC_MAX_CMDS means a TCS-level register. Otherwise command
 * selects one of the 16 command slots. All arithmetic is range-checked. */
int yudi_icc_rsc_reg_offset(uint32_t tcs_base, unsigned tcs,
                            unsigned command, uint32_t reg, uint32_t *out);
int yudi_icc_read_tcs_snapshot_at(const YudiMmio *io, uint32_t tcs_base,
                                  unsigned tcs, YudiIccTcsSnapshot *s);
```

The `off` assignments before the MMIO calls are deliberate checks of success and error returns. Implement in `yudi_icc.c` immediately before `yudi_icc_read_tcs_snapshot_n()`:

```c
int yudi_icc_rsc_reg_offset(uint32_t tcs_base, unsigned tcs,
                            unsigned command, uint32_t reg, uint32_t *out)
{
    uint64_t value;
    if (!out || tcs >= 16 || command > YUDI_ICC_MAX_CMDS) return -1;
    value = (uint64_t)tcs_base + (uint64_t)tcs * YUDI_RSC_TCS_STRIDE + reg;
    if (command < YUDI_ICC_MAX_CMDS)
        value += (uint64_t)command * YUDI_RSC_CMD_STRIDE;
    if (value > UINT32_MAX) return -1;
    *out = (uint32_t)value;
    return 0;
}
```

Refactor the existing snapshot body to call `yudi_icc_read_tcs_snapshot_at(io, YUDI_RSC_TCS_OFFSET, tcs, s)`. In the at-base implementation, validate `io->read`, `s` and `tcs < 16`. Before the first read, call the checked helper for the TCS-level registers, the separate DRV IRQ_STATUS at `tcs_base+0x04` (checked as a raw 32-bit addition), and command 15/`YUDI_RSC_CMD_STATUS`; that final command status has the largest command offset, so its range check plus the explicit IRQ check proves the whole snapshot is in range. Return `-1` before reading if any preflight check fails. Keep these register selections:

```c
    /* TCS-level calls use command == YUDI_ICC_MAX_CMDS. */
    control    reg=YUDI_RSC_CONTROL;
    status     reg=YUDI_RSC_STATUS;
    enabled    reg=YUDI_RSC_CMD_ENABLE;
    wait_mask  reg=YUDI_RSC_WAIT_COMPLETE;
    /* Compatibility only: this is DRV IRQ_STATUS, not a per-TCS register. */
    irq_status = io->read(io->ctx, tcs_base + 0x04);
    /* For each slot i: MSGID/ADDR/DATA/STATUS with command=i. */
```

Do not change `yudi_rsc_tcs_reg()` or `yudi_rsc_cmd_reg()`, and do not alter `yudi_icc_send_batch()`.

- [ ] **Step 4: Run geometry and legacy ICC tests**

Run:

```sh
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -fno-omit-frame-pointer -I scripts/yudi-gpu \
  scripts/yudi-gpu/test_yudi_icc_aggregate.c \
  scripts/yudi-gpu/yudi_icc.c scripts/yudi-gpu/yudi_cmd_db.c \
  scripts/yudi-gpu/yudi_cx_power.c -o /tmp/yudi-geometry-test
/tmp/yudi-geometry-test
```

Expected: `PASS: ICC multi-client geometry model and apps RSC TCS topology`.

---

## Task 3: Define and implement the pure sampler core

**Files:**
- Create: `scripts/yudi-gpu/yudi_icc_sampler.h`, `yudi_icc_sampler.c`, `test_yudi_icc_sampler.c`

- [ ] **Step 1: Write the public contract**

Create `yudi_icc_sampler.h` with exactly these types. `YudiIccRscConfig` comes from `yudi_icc.h`.

```c
/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef YUDI_ICC_SAMPLER_H
#define YUDI_ICC_SAMPLER_H
#include <stdint.h>
#include "yudi_icc.h"
#include "yudi_session_id.h"
#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_IS_DOMAIN "yudi-icc-sampler-v1"
#define YUDI_IS_MAX_VOTERS 2u
#define YUDI_IS_MAX_TCS 16u
#define YUDI_IS_MAX_CMDS 16u
#define YUDI_IS_ROUNDS 2u
#define YUDI_IS_INTERVAL_US 100000u
#define YUDI_IS_TIME_OK 0
#define YUDI_IS_TIME_UNAVAILABLE 1
#define YUDI_IS_TIME_ERROR 2
#define YUDI_IS_WINDOW_SIZE 0x10000u

enum {
    YUDI_IS_READ_OK = 0,
    YUDI_IS_READ_NOT_READ = 1,
    YUDI_IS_READ_ERROR = 2
};
enum {
    YUDI_IS_FRESH_BASELINE = 0,
    YUDI_IS_FRESH_STABLE = 1,
    YUDI_IS_FRESH_CHANGED = 2,
    YUDI_IS_FRESH_INCOMPLETE = 3
};
enum {
    YUDI_IS_OK = 0,
    YUDI_IS_ERR_INPUT = -60,
    YUDI_IS_ERR_GEOMETRY = -61,
    YUDI_IS_ERR_SEQUENCE = -62,
    YUDI_IS_ERR_STATE = -63,
    YUDI_IS_ERR_READ = -64,
    YUDI_IS_ERR_SINK = -65
};

typedef struct {
    uint32_t controller_base, drv_window_base;
    uint32_t tcs_offset, hw_config, wait_mask;
    uint32_t cells[10];
    uint16_t drv_index, drv_id;
    uint8_t voter_index;
} YudiIccSamplerVoterConfig;

typedef struct {
    int (*read_reg)(void *ctx, unsigned voter, uint32_t offset,
                    uint32_t *value);
    int (*now_ns)(void *ctx, uint64_t *value);
    void *ctx;
} YudiIccSamplerIo;

typedef struct {
    uint64_t start_ns, end_ns;
    uint32_t seq, drv_seq, irq_enable, irq_status;
    uint8_t voter, round, time_status;
    uint8_t irq_enable_status, irq_status_status;
} YudiIccSamplerDrvRecord;

typedef struct {
    uint32_t seq, drv_seq, complete_mask, cmd_status_ok_mask;
    uint32_t control, status, enabled, wait_mask;
    uint64_t start_ns, end_ns;
    uint8_t voter, round, tcs, group, group_offset, freshness, time_status;
    uint8_t control_status, status_status, enabled_status, wait_status;
} YudiIccSamplerTcsRecord;

typedef struct {
    uint32_t seq, drv_seq;
    uint32_t msgid, addr, data, cmd_status;
    uint8_t voter, round, tcs, slot;
    uint8_t msgid_status, addr_status, data_status, cmd_status_read;
} YudiIccSamplerCmdRecord;

typedef struct {
    int (*drv)(void *ctx, const YudiIccSamplerDrvRecord *);
    int (*tcs)(void *ctx, const YudiIccSamplerTcsRecord *);
    int (*cmd)(void *ctx, const YudiIccSamplerCmdRecord *);
} YudiIccSamplerSink;

typedef struct {
    uint32_t control, status, enabled, wait_mask;
    uint32_t msgid[YUDI_IS_MAX_CMDS];
    uint32_t addr[YUDI_IS_MAX_CMDS];
    uint32_t data[YUDI_IS_MAX_CMDS];
    uint32_t cmd_status[YUDI_IS_MAX_CMDS];
} YudiIccSamplerValues;

typedef struct {
    YudiIccSamplerVoterConfig config[YUDI_IS_MAX_VOTERS];
    YudiIccRscConfig parsed[YUDI_IS_MAX_VOTERS];
    YudiIccSamplerValues values[YUDI_IS_MAX_VOTERS][YUDI_IS_ROUNDS][YUDI_IS_MAX_TCS];
    uint8_t valid[YUDI_IS_MAX_VOTERS][YUDI_IS_ROUNDS][YUDI_IS_MAX_TCS];
    uint8_t complete[YUDI_IS_MAX_VOTERS][YUDI_IS_ROUNDS][YUDI_IS_MAX_TCS];
    uint32_t voter_count, rounds, next_round, sequence;
    uint32_t drv_records, tcs_records, cmd_records, read_errors;
    YudiIccSamplerIo io;
    YudiIccSamplerSink sink;
    void *sink_ctx;
} YudiIccSampler;

int yudi_icc_sampler_voter_config(unsigned voter,
                                  YudiIccSamplerVoterConfig *out);
int yudi_icc_sampler_init(YudiIccSampler *s,
                          const uint8_t session[YUDI_SESSION_ID_BYTES],
                          const YudiIccSamplerVoterConfig *voters,
                          unsigned voter_count, unsigned rounds,
                          const YudiIccSamplerIo *io,
                          const YudiIccSamplerSink *sink, void *sink_ctx);
int yudi_icc_sampler_round(YudiIccSampler *s, unsigned round);

#ifdef __cplusplus
}
#endif
#endif
```

The header includes `yudi_session_id.h` for the session byte constant. Store the session text separately in the XNU adapter; the core only validates that the 16 supplied bytes are non-zero.

- [ ] **Step 2: Write the fake MMIO and geometry tests**

Create `test_yudi_icc_sampler.c` with a fake supporting per-offset failures and event counts. Use these helpers:

```c
typedef struct {
    uint32_t regs[YUDI_IS_WINDOW_SIZE / 4];
    uint32_t fail_offset;
    unsigned reads;
    uint64_t now;
} Fake;

static int fake_read(void *ctx, unsigned voter, uint32_t off,
                     uint32_t *value)
{
    Fake *f = ctx;
    (void)voter;
    ++f->reads;
    if (!value || off >= YUDI_IS_WINDOW_SIZE || (off & 3)) return -1;
    if (off == f->fail_offset) return -5;
    *value = f->regs[off / 4];
    return 0;
}

static int fake_now(void *ctx, uint64_t *value)
{
    Fake *f = ctx;
    f->now += 1000;
    *value = f->now;
    return 0;
}
```

The test sink increments `drv_count`, `tcs_count`, `cmd_count`, records `freshness[2][2][YUDI_IS_MAX_TCS]`, `read_status[2][2][YUDI_IS_MAX_TCS][4]` and the last command record, and returns configurable `sink_rc`. Define a `Capture` containing those counters and arrays plus `YudiIccSamplerCmdRecord last_cmd`; copy records by explicit field assignment in the sink so the test does not depend on mutable event storage.

Add tests with these exact assertions:

1. `voter_config(0)` yields `controller_base=0x17a00000`, `drv_window_base=0x17a20000`, `drv_id=2`, `tcs_offset=0xd00`, cells `{2,3,0,2,1,2,3,0,4,1}` and wait mask 3. `voter_config(1)` yields `0xaf20000`, DRV0, `0x1c00`, cells `{2,0,0,1,1,1,3,0,4,0}` and wait mask 1. `voter_config(2)` returns `YUDI_IS_ERR_INPUT`.
2. Set `hw_config=(8u << 12)` for apps because DRV2 uses bits `6*2`; init succeeds with `parsed.total_tcs=8`. Set `hw_config=2` for display DRV0; init succeeds with total 2 and sleep offset 0, wake offset 1.
3. An all-zero session, null callbacks, zero rounds, three rounds, three voters and a bad `tcs_offset` each return an error and leave `sequence==0`.
4. Set apps `hw_config` to zero so `total_tcs=0`; init returns `YUDI_IS_ERR_GEOMETRY`.
5. After one display round, capture counts are `drv=1`, `tcs=2`, `cmd=32`, `sequence=3` (one DRV plus two TCS sequences), and both TCS freshness values are `YUDI_IS_FRESH_BASELINE`.
6. Repeating the same registers in round 1 gives `YUDI_IS_FRESH_STABLE`; in a fresh two-round instance, changing TCS0 `CMD_DATA` slot0 after round 0 gives `YUDI_IS_FRESH_CHANGED` for TCS0 in round 1. Mutating the baseline before round 0 is only the baseline and remains `YUDI_IS_FRESH_BASELINE`. The test must also verify that round-1 `cmd` events are emitted for all 16 slots after a change.
7. `fail_offset` set to TCS0 `CMD_STATUS` slot0 before round 1 makes that TCS `YUDI_IS_FRESH_INCOMPLETE`, increments `read_errors`, and still emits all 16 commands and the second TCS. The failed command has `cmd_status_read=YUDI_IS_READ_ERROR`; its value is not claimed valid. A following round cannot be used to claim stability against that incomplete round because only two rounds are stored; the test ends after round 1.
8. Calling round 0 twice, calling round 1 before round 0, or calling round 2 after rounds 0/1 returns `YUDI_IS_ERR_STATE`.
9. Set `s.sequence=UINT32_MAX`; the next round returns `YUDI_IS_ERR_SEQUENCE` and does not wrap to zero.
10. A sink returning `-17` aborts with `YUDI_IS_ERR_SINK`; no later records are emitted.

- [ ] **Step 3: Confirm RED**

Run:

```sh
clang -std=c11 -Wall -Wextra -Werror -I scripts/yudi-gpu \
  scripts/yudi-gpu/test_yudi_icc_sampler.c \
  -o /tmp/yudi-sampler-red
```

Expected: `'yudi_icc_sampler.h' file not found`.

- [ ] **Step 4: Implement configuration and initialization**

Implement the two fixed configurations with explicit assignments and a `copy_cells()` loop. Do not use designated ranges that leave ambiguity.

`yudi_icc_sampler_init()` validates all pointers, non-zero session, `voter_count` 1–2, `rounds` exactly `YUDI_IS_ROUNDS` for stage30 (the accepted range is 1–2), `io.read` and `io.now_ns`. The arrays have two banks; rounds greater than 2 are rejected. It copies each voter and calls:

```c
rc = yudi_icc_rsc_config_parse(v->cells, 10, v->drv_id,
                               v->hw_config, &s->parsed[i]);
```

Reject nonzero `rc`, `parsed.total_tcs == 0`, `parsed.total_tcs > 16`, `v->voter_index != i`, `v->drv_id > 3`, `v->tcs_offset >= YUDI_IS_WINDOW_SIZE`, and `v->wait_mask > 7`. Verify the final command offset of the last declared TCS is below `YUDI_IS_WINDOW_SIZE` using `yudi_icc_rsc_reg_offset()` and the voter's `tcs_offset`.

Set `sequence=0`, `next_round=0`, counters to zero and all `valid/complete` bytes to zero. Do not clear the large `values` arrays.

- [ ] **Step 5: Implement direct reads and sequence allocation**

In `yudi_icc_sampler.c`, use these internal helpers:

```c
static int next_sequence(YudiIccSampler *s, uint32_t *seq)
{
    if (s->sequence == UINT32_MAX) return YUDI_IS_ERR_SEQUENCE;
    *seq = s->sequence + 1;
    s->sequence = *seq;
    return YUDI_IS_OK;
}

static int read_reg(YudiIccSampler *s, unsigned voter, uint32_t offset,
                    uint32_t *value, uint8_t *status)
{
    int rc = s->io.read_reg(s->io.ctx, voter, offset, value);
    if (rc == 0) {
        *status = YUDI_IS_READ_OK;
        return 0;
    }
    *value = 0;
    *status = YUDI_IS_READ_ERROR;
    ++s->read_errors;
    return -1;
}
```

Before every read, compute the offset with `yudi_icc_rsc_reg_offset()` using the voter's `tcs_offset`, TCS and command. If offset validation fails, return `YUDI_IS_ERR_GEOMETRY` before consuming a sequence. A read callback failure does not stop subsequent fields or TCS slots.

- [ ] **Step 6: Implement one DRV round and all TCS events**

`yudi_icc_sampler_round()` first checks `round == s->next_round` and `round < s->rounds`. For each voter:

1. Allocate the DRV sequence.
2. Call `now_ns(&start_ns)`, read IRQ enable at DRV offset `0x00` and IRQ status at `0x04`, then call `now_ns(&end_ns)`. If either call fails or is unavailable, set `time_status` accordingly and zero only that timestamp; sampling continues because time is not sequence or freshness evidence.
3. Emit `YudiIccSamplerDrvRecord`; a nonzero sink result returns `YUDI_IS_ERR_SINK`.
4. Iterate `tcs=0 .. parsed.total_tcs-1`. Determine its group and group offset by scanning `parsed.group[0..4]` for `tcs >= offset && tcs < offset+count`.
5. Allocate the TCS sequence. Select the current value bank with `round & 1`; clear that TCS's `valid/complete` bytes before reading.
6. Read control/status/enabled/wait and all 16 MSGID/ADDR/DATA/STATUS slots directly into the current `values` entry. Continue after errors.
7. Call `now_ns` immediately before the TCS reads and after all 64 command reads; store both values and `time_status` in the TCS record using the same unavailable/error rule as the DRV timestamps. Build `complete_mask` only from command-status reads with `status==YUDI_IS_READ_OK` and bit16 set. Build `cmd_status_ok_mask` from successful status reads.
8. Set current `complete` only when all four TCS-level reads and all 64 command reads are OK. Set `valid=1`.
9. Compute freshness as follows and emit the TCS record, followed by exactly 16 command records.

```c
if (!current_complete) {
    freshness = YUDI_IS_FRESH_INCOMPLETE;
} else if (round == 0) {
    freshness = YUDI_IS_FRESH_BASELINE;
} else {
    unsigned previous = (round - 1) & 1;
    if (!s->valid[v][previous][tcs] ||
        !s->complete[v][previous][tcs]) {
        freshness = YUDI_IS_FRESH_INCOMPLETE;
    } else {
        changed = !same_values(&current, &s->values[v][previous][tcs]);
        freshness = changed ? YUDI_IS_FRESH_CHANGED
                            : YUDI_IS_FRESH_STABLE;
    }
}
```

`same_values()` compares the four TCS words and all 16 entries in each command array with explicit loops. Do not compare uninitialized bytes or padding.

Increment `drv_records` after emitting each DRV record, `tcs_records` after each TCS record and `cmd_records` after each of its 16 command records. After all voters are processed, increment `next_round`. Return `YUDI_IS_OK`; if any read failed, still finish the round and return `YUDI_IS_OK` so stage30 can emit its summary and separately use `YUDI_IS_ERR_READ` as its run-level `rc` and return failure because `read_errors != 0`. Geometry/sequence/state/sink errors return immediately.

- [ ] **Step 7: Run the sanitizer tests**

Run:

```sh
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -fno-omit-frame-pointer -I scripts/yudi-gpu \
  scripts/yudi-gpu/test_yudi_icc_sampler.c \
  scripts/yudi-gpu/yudi_icc_sampler.c \
  scripts/yudi-gpu/yudi_icc.c scripts/yudi-gpu/yudi_cmd_db.c \
  scripts/yudi-gpu/yudi_cx_power.c -o /tmp/yudi-sampler-test
/tmp/yudi-sampler-test
```

Expected: the test's `PASS: ...` line and no sanitizer findings.

---

## Task 4: Build the thin XNU stage30 adapter

**Files:**
- Create: `scripts/yudi-gpu/yudi_icc_sampler_xnu.h`, `.cpp`
- Modify: `scripts/YudiGpuClockProbe.cpp:1581-1602`

- [ ] **Step 1: Add the source-contract test before the adapter**

In `scripts/test-yudi-gpu-clock.py`, add a test that reads `scripts/yudi-gpu/yudi_icc_sampler_xnu.cpp` and asserts:

```python
self.assertIn('bootsessionuuid_string', adapter)
self.assertIn('yudi_session_id_parse', adapter)
self.assertIn('kIOMapReadOnly', adapter)
self.assertIn('mach_absolute_time', adapter)
self.assertIn('absolutetime_to_nanoseconds', adapter)
self.assertIn('yudi_icc_sampler_round', adapter)
self.assertIn('"kind":"run"', adapter)
self.assertIn('"kind":"summary"', adapter)
self.assertIn('"commit_eligible":0', adapter)
self.assertIn('"send_allowed":0', adapter)
self.assertNotIn('->write', adapter)
self.assertNotIn('writeMmio', adapter)
self.assertNotIn('yudi_icc_send_batch', adapter)
self.assertNotIn('yudi_rsc_send', adapter)
self.assertNotIn('IRQ_CLEAR', adapter)
self.assertNotIn('yudi_pl_', adapter)
self.assertNotIn('yudi_provider_ledger', adapter)
```

Update every existing `self.assertIn('stage > 29', text)` occurrence to `stage > 30`, including the checks inside the stage28/stage29 tests, but preserve their `if (stage == 29)` and `runStage29FullIccEvidence()` assertions. Update the builder `boot_arg` expectation to include 30. Add:

```python
self.assertIn('if (stage == 30)', text)
self.assertIn('return yudi_icc_sampling_run(include_display);', text)
self.assertLess(text.index('if (stage == 30)'),
                text.index('if (stage == 29)'))
```

Run:

```sh
python3 scripts/test-yudi-gpu-clock.py \
  ClockProbeTests.test_stage30_is_readonly_session_sampler
```

Expected: FAIL because `test_stage30_is_readonly_session_sampler` does not exist yet; after adding the test, its assertion about the missing adapter/dispatch fails before implementation.

- [ ] **Step 2: Define the C entry point**

Create `yudi_icc_sampler_xnu.h`:

```c
#ifndef YUDI_ICC_SAMPLER_XNU_H
#define YUDI_ICC_SAMPLER_XNU_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* 0 = apps only; 1 = apps plus explicitly authorized display. */
int yudi_icc_sampling_run(unsigned include_display);
#ifdef __cplusplus
}
#endif
#endif
```

- [ ] **Step 3: Implement mappings, time and JSON-line output**

In `yudi_icc_sampler_xnu.cpp`:

- Include `<IOKit/IODeviceMemory.h>`, `<IOKit/IOLib.h>`, `<mach/mach_time.h>`, `<pexpert/pexpert.h>` only if parsing is done here, `<stdint.h>`, `<stdio.h>`, and the sampler/session headers.
- Declare `extern "C" char bootsessionuuid_string[37];`.
- Define a `Window` with `IOMemoryMap *map` and `volatile uint32_t *words`. `open(base)` uses `IODeviceMemory::withRange(base, 0x10000)`, maps with `kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly`, releases the `IODeviceMemory`, and releases a null-virtual-address map. `close()` releases the map.
- The read callback checks alignment and `offset < 0x10000`, reads `words[offset >> 2]`, and returns 0 or `-1`.
- The time callback calls `mach_absolute_time()` followed by `absolutetime_to_nanoseconds()`, writes nanoseconds through `value` and returns 0. If the conversion cannot produce a value, return `YUDI_IS_TIME_UNAVAILABLE`; do not fabricate a timestamp.
- Allocate `static YudiIccSampler sampler;` once at file scope. Do not place it on the XNU stack.
- Use a small adapter context containing the canonical session text and `YudiIccSamplerVoterConfig configs[2]` for logging.
- Call `IODelay(YUDI_IS_INTERVAL_US)` between round 0 and round 1 only; do not delay after the final round. If a future change exposes the interval as a boot argument, add a separate bounded parser and boot-argument space check; this plan fixes it at 100 ms.
- Emit one line per record with prefix `yudi-is ` followed by a JSON object and newline. Use `IOLog` with fixed format strings. Every object contains `"schema":1`, `"domain":"yudi-icc-sampler-v1"` and `"session":"%s"` at the run level; every drv/tcs/cmd line also includes `session` so mixed logs can be detected before joining the run.
- Use numeric decimal values for all integers and these exact `kind` values: `run`, `geometry`, `drv`, `tcs`, `cmd`, `summary`.

Run record fields:

```text
kind,schema,domain,session,stage=30,rounds=2,interval_us=100000,
include_display,geometry_source="stock_fdt",xnu_runtime_enumerated=0,
owner="unknown",generation="unknown",lock_unified=0,
commit_eligible=0,send_allowed=0
```

Geometry record fields:

```text
kind,session,voter,controller_base,drv_window_base,drv_index,drv_id,
tcs_offset,wait_mask,hw_config,hw_read_status,cfg_rc,max_tcs,total_tcs,
groups=[[type,offset,count],...],cells=[ten integers]
```

Before `yudi_icc_sampler_init()`, read `hw_config` at offset `0x0c` through the same checked window callback. If this read fails, log geometry with `hw_read_status=2`, emit a failure summary and return `KERN_FAILURE`-compatible `-1` without sampling TCS registers.

DRV record fields:

```text
kind,session,seq,round,voter,start_ns,end_ns,
irq_enable,irq_enable_status,irq_status,irq_status_status
```

TCS record fields:

```text
kind,session,seq,drv_seq,round,voter,tcs,group,group_offset,
start_ns,end_ns,control,control_status,status,status_status,
enabled,enabled_status,wait_mask,wait_status,
complete_mask,cmd_status_ok_mask,freshness
```

Command record fields:

```text
kind,session,seq,drv_seq,round,voter,tcs,slot,
msgid,msgid_status,addr,addr_status,data,data_status,
cmd_status,cmd_status_read
```

Summary fields:

```text
kind,session,rc,rounds_completed,drv_records,tcs_records,cmd_records,
read_errors,sequence,owner="unknown",generation="unknown",
lock_unified=0,freshness_scope="read_stable_only",
commit_eligible=0,send_allowed=0
```

Return 0 only when initialization, all requested rounds and sink output succeed and `sampler.read_errors == 0`. Always release mappings. If init fails before the sampler is initialized, print a summary with available counters set to zero and the actual error; do not fabricate a sequence high-water mark.

- [ ] **Step 4: Dispatch stage30 without CX power**

In `YudiGpuClockProbe.cpp`, include `yudi-gpu/yudi_icc_sampler_xnu.h`. Change the stage guard to allow 30 and update the help text to describe stage30 as sessionized read-only apps plus optional display RSC sampling.

Insert before the stage29 branch:

```cpp
    if (stage == 30) {
        unsigned include_display = 0;
        PE_parse_boot_argn("yudi-icc-display", &include_display,
                            sizeof(include_display));
        if (include_display > 1)
            return KERN_INVALID_ARGUMENT;
        const int rc = yudi_icc_sampling_run(include_display);
        return rc == 0 ? KERN_SUCCESS : KERN_FAILURE;
    }
```

Do not call `runStage29FullIccEvidence()` from stage30 and do not perform command-db/AUX enumeration in stage30.

- [ ] **Step 5: Run the source-contract test**

Run:

```sh
python3 -m unittest scripts.test_yudi_gpu_clock.ClockProbeTests.test_stage30_is_readonly_session_sampler
python3 scripts/test-yudi-gpu-clock.py
```

Expected: all clock tests pass and no existing stage26/28/29 forbidden-write assertion is weakened.

---

## Task 5: Validate and normalize stage30 logs on the host

**Files:**
- Create: `scripts/yudi_icc_sampler_log.py`, `scripts/test-yudi-icc-sampler-log.py`

- [ ] **Step 1: Write a synthetic-log helper and failing parser tests**

The test helper must generate records with the same JSON keys as Task 4. Build the real apps voter0 geometry with `drv_window_base=0x17a20000`, `drv_id=2`, `tcs_offset=0xd00`, `hw_config=(8u<<12)`, `max_tcs=8`, `total_tcs=8`, groups ACTIVE `[2,0,3]`, SLEEP `[0,3,2]`, WAKE `[1,5,2]`, CONTROL `[3,7,0]`, FAST `[4,7,1]`, and all 16 command values per TCS. Sequence allocation follows log order: one DRV sequence then eight TCS sequences per round. Command lines reuse their TCS sequence. Use loops in the helper; do not hand-write 256 command lines.

Implement `test-yudi-icc-sampler-log.py` using `unittest` and `importlib.util` in the same style as `test-yudi-icc-client-audit.py`. Cover:

```python
def test_two_identical_rounds_are_stable_only(self):
    report = parser.parse_log(self.log_text)
    self.assertEqual(report["summary"]["tcs_records"], 2)
    self.assertEqual(report["rounds"][0]["voters"][0]["tcs"][0]["freshness"], 0)
    self.assertEqual(report["rounds"][1]["voters"][0]["tcs"][0]["freshness"], 1)
    self.assertFalse(report["capabilities"]["commit_eligible"])

def test_missing_command_is_rejected(self):
    lines = self.log_text.splitlines()
    del lines[next(i for i, x in enumerate(lines)
                   if '"kind":"cmd"' in x and '"slot":15' in x)]
    with self.assertRaises(parser.ParseError):
        parser.parse_log("\n".join(lines))

def test_duplicate_or_cross_session_sequence_is_rejected(self):
    duplicate = self.log_text.replace('"seq":3', '"seq":2', 1)
    with self.assertRaises(parser.ParseError):
        parser.parse_log(duplicate)
    mixed = self.log_text.replace(self.session,
                                  "0f8e6a44-7d21-4f91-a563-2c8b7d9e1001", 1)
    with self.assertRaises(parser.ParseError):
        parser.parse_log(mixed)

def test_changed_value_requires_changed_freshness(self):
    lines = self.log_text.splitlines()
    index = next(i for i, line in enumerate(lines)
                 if '"kind":"cmd"' in line and '"round":1' in line
                 and '"tcs":0' in line and '"slot":0' in line)
    self.assertIn('"data":0', lines[index])
    lines[index] = lines[index].replace('"data":0', '"data":1', 1)
    with self.assertRaises(parser.ParseError):
        parser.parse_log("\n".join(lines))

def test_read_error_is_not_a_zero_observation(self):
    records = [json.loads(line[line.index(parser.MARKER) + len(parser.MARKER):])
               for line in self.log_text.splitlines()
               if parser.MARKER in line]
    cmd = next(r for r in records if r["kind"] == "cmd"
               and r["round"] == 0 and r["tcs"] == 0 and r["slot"] == 0)
    cmd["data_status"] = 2
    tcs = next(r for r in records if r["kind"] == "tcs"
               and r["round"] == 0 and r["tcs"] == 0)
    tcs["freshness"] = 3
    summary = next(r for r in records if r["kind"] == "summary")
    summary["read_errors"] = 1
    summary["rc"] = -64
    text = "\n".join("prefix " + parser.MARKER + json.dumps(r, separators=(",", ":"))
                     for r in records)
    report = parser.parse_log(text, allow_read_errors=True)
    self.assertGreater(report["summary"]["read_errors"], 0)
    self.assertFalse(report["complete"])

def test_commit_capability_cannot_be_overridden(self):
    text = self.log_text.replace('"commit_eligible":0',
                                 '"commit_eligible":1')
    with self.assertRaises(parser.ParseError):
        parser.parse_log(text)
```

Also test truncated input without summary, unknown schema, non-JSON `yudi-is ` line, missing run/geometry, and display geometry with two TCS.

- [ ] **Step 2: Confirm RED**

Run:

```sh
python3 scripts/test-yudi-icc-sampler-log.py
```

Expected: failure because `yudi_icc_sampler_log.py` does not exist.

- [ ] **Step 3: Implement scanning and structural validation**

Create `yudi_icc_sampler_log.py` with:

```python
MARKER = "yudi-is "
SCHEMA = 1
DOMAIN = "yudi-icc-sampler-v1"
READ_OK = 0
READ_ERROR = 2

class ParseError(ValueError):
    pass
```

`records(text)` scans every line, finds `MARKER`, takes the substring after it and calls `json.loads`. A malformed marked line raises `ParseError` with the input line number. Unrelated lines are ignored. Require exactly one `run` and one `summary`, at least one `geometry`, and matching `schema/domain/session`.

`parse_log(text, allow_read_errors=False)`:

1. Validate run `stage==30`, `rounds` 1–2, `interval_us==100000`, geometry source and all fixed capability zeros.
2. Validate each geometry against the fixed expected constants for voter 0/1 and ensure every enabled voter has exactly one geometry record. Reject duplicate voter geometry.
3. Build expected `(round,voter,tcs)` keys from `total_tcs` and groups. Require one DRV and one TCS per key and exactly 16 commands per `(round,voter,tcs,slot)`.
4. Require DRV `seq < TCS seq`, matching `drv_seq`, and globally increasing DRV/TCS observation sequences in log order; duplicate or backwards DRV/TCS sequence values are rejected. Command lines are not independent sequence allocations: they must immediately follow their TCS and reuse its `seq/drv_seq`, so equal `seq` on those 16 command records is required and is not treated as replay.
5. Validate status values are 0 or 2. If any nonzero status and `allow_read_errors` is false, raise `ParseError`; otherwise retain the invalid-value flag and set `complete=False`.
6. Recompute `freshness` from raw values and previous complete snapshots using the same rules as the C core. Reject mismatches.
7. Validate summary counters against actual record counts, `sequence` against the maximum observation sequence and `rc` against the error policy.
8. Return a dictionary containing `schema`, `domain`, canonical `session`, `complete`, `geometry`, `rounds`, `summary`, `capabilities` and `source` with `format="yudi-icc-sampler-v1-jsonl"`.

Provide CLI:

```python
def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("log", type=Path)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--allow-read-errors", action="store_true")
    args = parser.parse_args()
    report = parse_log(args.log.read_text(errors="replace"),
                       allow_read_errors=args.allow_read_errors)
    rendered = json.dumps(report, indent=2, sort_keys=True) + "\n"
    if args.output:
        args.output.write_text(rendered)
    else:
        sys.stdout.write(rendered)
```

Do not infer owner, generation, global quiescence, client requests, floors or DDR state. `capabilities` always contains false values for commit/send/ddr and `freshness_scope="read_stable_only"`.

- [ ] **Step 4: Run parser tests**

Run:

```sh
python3 scripts/test-yudi-icc-sampler-log.py -v
```

Expected: all tests pass, including malformed sequence/session/capability cases.

---

## Task 6: Integrate builds and symbol gates

**Files:**
- Modify: `scripts/yudi-gpu/run-host-tests.sh`, `scripts/build-yudi-gpu-clock-probe.py`

- [ ] **Step 1: Add host test targets**

After the evidence test block in `run-host-tests.sh`, add the two C targets and, next to the existing Python invocations at the end of the script:

```bash
python3 "$ROOT/scripts/test-yudi-icc-sampler-log.py"
```

```bash
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -fno-omit-frame-pointer -I "$HERE" \
  "$HERE/test_yudi_session_id.c" "$HERE/yudi_session_id.c" \
  -o "$OUT/test-yudi-session-id-san"
"$OUT/test-yudi-session-id-san"

clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -fno-omit-frame-pointer -I "$HERE" \
  "$HERE/test_yudi_icc_sampler.c" "$HERE/yudi_icc_sampler.c" \
  "$HERE/yudi_icc.c" "$HERE/yudi_cmd_db.c" \
  -o "$OUT/test-yudi-icc-sampler-san"
"$OUT/test-yudi-icc-sampler-san"
```

Add `yudi_session_id.c` to the existing evidence test command.

- [ ] **Step 2: Add arm64 objects and narrow undefined-symbol allowlists**

Add freestanding O2 compile commands for:

- `yudi_session_id.c`
- `yudi_icc_sampler.c`

Add both object paths to the `file` inspection line. Allow `_yudi_session_id_parse` in `yudi_icc_evidence.o` in addition to its existing `_yudi_pl_*` and stack-check symbols.

For `yudi_icc_sampler.o`, allow only the symbols actually used by the fixed implementation:

```text
U
_yudi_icc_rsc_config_parse
_yudi_icc_rsc_reg_offset
___stack_chk_fail
___stack_chk_guard
```

Session validation is an explicit 16-byte non-zero loop, so `_yudi_session_id_parse` is not expected in sampler undefined symbols. Do not use a broad `_yudi_icc_*` wildcard. If `_memcpy` or `_memset` appears, replace block initialization/copying with explicit field loops or restructure the buffer as done in Task 3, then rerun the gate; do not add libc symbols just to pass.

- [ ] **Step 3: Add real builder sources and headers**

In `build-yudi-gpu-clock-probe.py`, add:

```python
ROOT / 'scripts/yudi-gpu/yudi_session_id.c',
ROOT / 'scripts/yudi-gpu/yudi_icc_sampler.c',
ROOT / 'scripts/yudi-gpu/yudi_icc_sampler_xnu.cpp',
```

Add their headers and `yudi_icc_sampler_xnu.h` to `header_sha256`. Update `boot_arg` and success text to include 30 and the separate `yudi-icc-display=1` opt-in. Do not add provider ledger, voter model, transaction or evidence sources to the stage30 archive.

- [ ] **Step 4: Run focused builds**

Run:

```sh
bash scripts/yudi-gpu/run-host-tests.sh
python3 scripts/test-yudi-gpu-clock.py
python3 scripts/test-yudi-icc-sampler-log.py
python3 scripts/test-yudi-icc-client-audit.py
python3 scripts/test-yudi-vm-diff.py
```

Expected: rc0. Record the actual number of unique `-o "$OUT/test-..."` targets; it must be 32 after adding two tests if no other target changed. The number of `PASS:` lines is not the test-binary count.

---

## Task 7: Run independent review and close findings

**Files:**
- Read-only review of all files in the file map.
- Modify only files implicated by reproduced findings.

- [ ] **Step 1: Request an independent read-only review**

Ask the reviewer to check:

- apps DRV2 and display DRV0 base/offset geometry.
- all 32-bit offset arithmetic and array bounds.
- sequence allocation before/after invalid calls and `UINT32_MAX`.
- two-round bank selection and incomplete-baseline handling.
- every command slot and read-status path.
- no hidden MMIO write, trigger, IRQ clear, send, CX enable or CM3/HFI operation.
- parser acceptance of duplicate/missing records, mixed UUID and forged capabilities.
- preservation of existing apps snapshot and transaction behavior.

Require blocker/major findings with exact file/line evidence. Do not claim review passed before it returns.

- [ ] **Step 2: Reproduce each accepted finding with a failing test**

For every blocker/major, add a test to `test_yudi_icc_sampler.c`, `test_yudi_icc_aggregate.c` or `test-yudi-icc-sampler-log.py` that fails on the pre-fix behavior. Run it and record the failure before changing implementation.

- [ ] **Step 3: Fix and obtain re-review**

Make the smallest fix, rerun the focused sanitizer test and the full suite, and ask the original reviewer to verify each finding. Record any remaining minor issues explicitly rather than silently broadening scope.

---

## Task 8: Full regression, candidate build and records

**Files:**
- Modify: `docs/gpu-acceleration-plan.md`, `porting.toml`, project memory.

- [ ] **Step 1: Run the complete offline regression set**

Run from the repository root:

```sh
set -e
bash scripts/yudi-gpu/run-host-tests.sh
python3 scripts/test-yudi-vm-diff.py
python3 scripts/test-yudi-icc-client-audit.py
python3 -m unittest scripts/test-analyze-yudi-rsc-history.py
python3 scripts/test-yudi-gpu-icc-topology.py
python3 scripts/test-yudi-icc-sampler-log.py
python3 scripts/test-yudi-gpu-clock.py
git diff --check
python3 - <<'PY'
import tomllib
with open('porting.toml', 'rb') as f:
    tomllib.load(f)
print('TOML OK')
PY
```

Expected: rc0, no ASan/UBSan report and no unexpected arm64 undefined symbol. Re-measure `sizeof(YudiProviderLedger)`; it must remain 198328 unless its layout was intentionally changed, which this plan forbids.

- [ ] **Step 2: Build the normal candidate after review**

Run the project's normal full build path:

```sh
bash scripts/build-all.sh all
```

Expected: rc0 and zero kernel compile errors. Verify `board.toml` and `.config` are restored, the actual staged archive contains the new objects, and the kernel has one unique `yudi-gpuclk=30` argument in the new candidate. Also verify stage30-specific `_yudi_icc_sampling_run`/`yudi_icc_sampler_round` symbols and `yudi-is` strings in the linked kernel: a weak `_yudi_gpuclk_probe` alone may be the unenabled stub. If the active `.config` omits the clock archive, the default build does not qualify; temporarily enable linking for the candidate build and restore the exact prior config afterward. Save image/archive hashes and set `hardware_tested=false` until a new session runs stage30. Do not reuse route28d hashes as if they included this code.

If the full build cannot run because an existing unrelated input is missing, record the exact failure and run the available real compile-record/object check. Do not claim a complete image build from a direct archive alone.

- [ ] **Step 3: Update records with exact evidence**

Append a new `§4.7.40` to `docs/gpu-acceleration-plan.md` and a new GPU `findings` entry in `porting.toml` stating:

- implementation and parser scope;
- actual C test-binary count and Python counts;
- arm64 symbol result;
- independent review result and fixed findings;
- candidate hashes if built;
- no device operation and `hardware_tested=false` for the new candidate;
- all floor/census/owner/generation/lock/commit/DDR gates remain closed.

Update project memory only after the same checks. Do not alter historical route28d runtime evidence.

- [ ] **Step 4: Stop before hardware authorization**

Report the offline result and ask separately for each desired device action. The apps gate requires explicit candidate-B flash, one boot, log read/recovery flow and restore authorization. Display requires a later, separate explicit first-read decision even if apps passes. No restore target may be inferred from route24/25/28c/28d/known-good.

---

## Spec coverage check

- Session identity: Task 1 and Task 4.
- Explicit voter geometry and checked offsets: Task 2 and Task 3.
- Per-register status and complete 16-slot output: Task 3 and Task 4.
- Backend-local monotonic sequence and wrap refusal: Task 3.
- Two-round stability-only classification: Task 3 and Task 5.
- Read-only XNU mapping, real UUID/time and bounded stage30: Task 4.
- Host sequence/completeness/UUID validation and JSON: Task 5.
- arm64/builder integration and legacy compatibility: Task 6.
- Independent review: Task 7.
- Full regression, build and honest records: Task 8.
- Separate apps/display hardware gates: Task 8 Step 4.
- Floor, census, unified lock, owner/generation and commit-ready work: intentionally outside this plan and listed as later work in the approved spec.
