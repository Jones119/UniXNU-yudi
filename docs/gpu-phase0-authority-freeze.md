# GPU stage31 Phase 0 权威冻结 v7（S0，2026-12-17，纯文档）

基线：`route30-baseline` @ `0eb0d814e2f6ac69c29f837780c244a065262f93`（历史引用，该分支已退役）。当前复核基线：`main @ 45d8d67d32c8f57dd6426069c3620170c299bdef`。
状态：**Phase 0 文档冻结（v7，回应 S4 3 Minor；v1–v6 已关闭项保持）；未实现桥接，未修改生产代码、测试、构建脚本、archive、probe、pin、DTS/board。**

证据等级：本文对现有接口、字段和返回值的描述来自当前仓库源码/头文件（STATIC）；
没有新增 HOST 测试结果，没有真机 DIRECT 证据。

本文**不授权**任何 XNU 接线、CM3 写、RPMh/DDR 发送、设备操作、stage31/32 候选生成或
AdrenoMetal pin 修改。阶段 A/B/C 边界见 §5。

## 1. 决定：ICC 唯一 runtime authority

1. **`YudiIccReleaseSource` 是 stage31 共享 runtime 事实的唯一权威**：
   boot session（16B UUID）与 boot generation、read sequence 高水位、software ledger
   generation、topology/cmd-db revision 与 bytes/hash、plan hash、lease/TCS/owner、
   known-writer 状态、transport/cleanup/DDR outcome、generation 边沿、retained/
   quarantine。权威输出是经过 `yudi_irs_expected_validate()` /
   `yudi_irs_binding_validate()` 校验的 ICC expected/binding receipt。
2. **GMU 只提交本地证据**：`direct_read`（PDC-AOP/GBIF halt/clock reset/SMMU）、
   `firmware_report`、`memory_session` token/owned、CM3/FW_INIT 现场、gmu31 日志。
   GMU 不再为共享字段生成第二份 expected，不再自行盖“放行章”。
3. **GMU 只消费 ICC receipt**：`YudiGmuReleaseExpected` 是从已校验 ICC
   expected/binding 投影出的只读视图；GMU 本地证据使用独立的 local-only 收据
   （§2.2/§2.3），不是第二份 expected authority/seal。
4. **禁止双 seal、自证、跨模块复制 expected**：
   - 同一共享事实只产生一次 expected；GMU 不得重新读取 boot/ledger/topology/
     lease/writer/commit 来“再定义”这些字段。
   - 最终放行必须通过 ICC `yudi_irs_binding_validate()`、`yudi_irs_revalidate()`
     和 `yudi_irs_release_ready()`（后者当前恒 0），再通过 GMU 本地证据/决策检查；
     两个 seal 不是 AND 叠加成硬件认证，任一失败即 fail-closed。
   - 调用方自填 `YudiGmuReleaseExpected`/`YudiGmuReleaseEvidence` 不得作为放行依据；
     不得从 GMU evidence 反填 expected；不得把 ICC expected 字段复制到普通调用方
     结构后当作独立 expected。
   - `session_id` 不得与 `boot_digest` 自比；`memory_session` 必须来自独立来源；
     同源或未捕获时 `session_match=0`、`expected_session_valid=0`。
   - 不得用 0、1、测试常量、boot 计数、`lease_id` 低位或 `cmd_status=COMPLETE`
     补齐缺失字段；不得截断 64 位 sequence/revision，不得二次哈希冒充 ICC SHA-256。
   - ICC `retained/partial/unknown` 与 GMU collector poison 单向传播，不得用另一侧
     “干净”状态洗白或重试同一 TCS。

**FNV1a64 注意**：现有 `scripts/yudi-gpu/yudi_gmu_evidence_source.c` 使用的 offset basis
是 **`1469598103934665603ull`**（`FNV_PRIME=1099511628211ull`），**不是**标准
FNV-1a 64 的 `14695981039346656037ull`。本文所有 GMU FNV 投影/收据均指现有非标准值；
它不是密码学 hash/MAC，任何未来实现必须与现有值保持显式版本一致，不得静默改成标准值。

**真实 RPMh transport 落地前，所有路径的 `commit_report` 不得报告提交/完成（保持
`NOT_RUN`/未提交拒绝；`submission=UNKNOWN(0)` 按可能已写出拒绝），
`yudi_irs_release_ready()` 保持 0，所有 eligibility 保持 0；本文不改变任何 gate。**

## 2. 门口查票：写 `CM3_SYSRESET` 前的强制校验

### 2.1 与 `yudi_gmu_start_stage31()` 现有签名的关系

现有低层签名（本轮不改）：

```c
YudiGmuStatus yudi_gmu_start_stage31(YudiGmuDevice *d, const YudiGmuOps *ops,
                                     const YudiGmuReleaseExpected *want,
                                     const YudiGmuReleaseEvidence *ev,
                                     unsigned poll_count, YudiGmuResult *r);
```

它只做 `yudi_gmu_release_evidence_check(want, ev)` 的形状/一致性检查以及 CM3/FW_INIT
状态机，**不能证明 `want`/`ev` 的来源**。Phase 0 冻结：

- 保留现有签名与低层语义，但**禁止** XNU glue、probe、`yudi_gmu31_run()` 或任何生产
  调用方直接把自填 `want`/`ev` 传入；生产路径只能经 §2.2 gated 入口，`want`/`ev`
  由 gated 入口在 ICC 校验通过后内部构造并立即调用低层函数。
- 现有 `yudi_gmu31_run()` 的 `yudi_ges_bind()/collect()` 与 `binding.expected` 仍是
  Phase 0 之前的 host 合同，**不是** ICC 权威；Phase B 必须改造为消费 ICC receipt，
  在此之前不得把它接入 CM3 写路径。
- 若后续需要把低层函数改为内部/static 或加编译期调用门，另开任务并由 S4 复核；
  Phase 0/阶段 A 不改代码。

### 2.2 冻结的 gate API 形状（阶段 B 实现，当前不存在）

以下名字、字段和返回码在 Phase 0 冻结。所有 `YudiIcc*`/`YudiRsc*` 字段均使用当前
头文件中的现有类型；新增的 `YudiGmu31*Local*` 是 local-only 类型，禁止携带共享 expected。

```c
#define YUDI_GMU31_TICKET_MAGIC        0x59475431u /* "YGT1" */
#define YUDI_GMU31_TICKET_VERSION      1u
#define YUDI_GMU31_LOCAL_BINDING_MAGIC 0x59474c42u /* "YGLB" */
#define YUDI_GMU31_LOCAL_BINDING_VERSION 1u

typedef enum {
    YUDI_GMU31_TICKET_EMPTY = 0,
    YUDI_GMU31_TICKET_CHECKED = 1,
    YUDI_GMU31_TICKET_CONSUMED = 2,
    YUDI_GMU31_TICKET_FAILED_PRE_WRITE = 3,
    YUDI_GMU31_TICKET_FAILED_POST_WRITE = 4
} YudiGmu31TicketState;

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t state;      /* YudiGmu31TicketState */
    uint32_t reserved;
    uint64_t cookie;     /* 模块私有 slot 查找，不是 seal */
} YudiGmu31ReleaseTicket;

/* GMU local-only 回调：仅 direct/firmware/memory；不得含 boot/ledger/topology/lease/writer/commit 回调。
 * commit_report 由 ICC receipt 只读投影，不设 GMU commit 回调/快照。 */
typedef struct {
    void *cookie;
    int (*direct_read)(void *cookie, unsigned kind, YudiGesDirectRead *out);
    int (*firmware_report)(void *cookie, YudiGesFirmware *out);
    int (*memory_session)(void *cookie, YudiGesMemory *out);
} YudiGmu31LocalSources;

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t state;       /* EMPTY=0, BOUND=1, POISONED=2 */
    uint32_t source_mask; /* 仅 DIRECT|FIRMWARE|MEMORY 位 */
    uint64_t direct_digest;    /* 稳定字段（排除 read_sequence） */
    uint64_t firmware_digest;  /* 稳定字段（排除 read_sequence） */
    uint64_t memory_digest;    /* 稳定字段（排除 read_sequence） */
    uint64_t stable_digest;    /* 全部本地稳定字段 + valid mask，排除 sequence */
    uint64_t local_baseline_sequence; /* bind 时本地序列基线，单独检查，不计入 stable_digest */
    uint64_t local_receipt; /* 仅覆盖 stable_digest/source_mask，不含共享 expected */
} YudiGmu31LocalBinding;

typedef struct {
    YudiGesDirectRead direct[YUDI_GES_DIRECT_COUNT];
    uint32_t direct_valid_mask;
    YudiGesFirmware firmware;
    uint32_t firmware_valid;
    YudiGesMemory memory;
    uint32_t memory_valid;
} YudiGmuLocalRawEvidence;

typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t pdc_aop_state;
    uint32_t gbif_halt_state;
    uint32_t clock_reset_state;
    uint32_t smmu_state;
    uint32_t firmware_prealloc_state;
    uint32_t memory_session_state;
    uint32_t memory_owned;
    uint8_t memory_boot_session[YUDI_GES_SESSION_BYTES];
} YudiGmuLocalEvidence;

typedef struct {
    uint32_t magic;
    uint32_t version;
    unsigned poisoned;
    int poison_reason;
    uint64_t last_local_sequence;
    unsigned binds;
    unsigned collects;
} YudiGmu31LocalCollector;

int yudi_gmu31_local_collector_init(YudiGmu31LocalCollector *);
int yudi_gmu31_local_bind(YudiGmu31LocalCollector *,
                          const YudiGmu31LocalSources *,
                          YudiGmu31LocalBinding *,
                          YudiGmuLocalRawEvidence *);
int yudi_gmu31_local_verify(YudiGmu31LocalCollector *,
                            const YudiGmu31LocalSources *,
                            const YudiGmu31LocalBinding *);
int yudi_gmu31_local_collect(YudiGmu31LocalCollector *,
                             const YudiGmu31LocalSources *,
                             const YudiGmu31LocalBinding *,
                             YudiGmuLocalRawEvidence *,
                             YudiGmuLocalEvidence *);

typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;

    /* ICC authority inputs：全部为 gate 步骤 2/3/5 的输入。 */
    const YudiIccReleaseSource *icc_source;
    const YudiIccReleaseExpected *icc_expected;   /* 必需；提供 minimum_read_sequence */
    const YudiIccReleaseBinding *icc_binding;     /* 必需；本身不含 minimum_read_sequence */
    YudiIccRuntime *icc_runtime;                  /* live lease/TCS 状态 */
    const YudiRscRegistrySnapshot *icc_writers;   /* live registry 一致性快照 */
    uint64_t now;                                 /* 单调时间，用于 lease 过期检查 */

    /* GMU local-only inputs。 */
    YudiGmu31LocalCollector *gmu_local_collector;
    const YudiGmu31LocalSources *gmu_local_sources;
    const YudiGmu31LocalBinding *gmu_local_binding;
    const YudiGmuLocalRawEvidence *gmu_local_raw;
    const YudiGmuLocalEvidence *gmu_local_evidence;
    const void *icc_boot_source_id;    /* 独立来源证明：与 memory source id 不同 */
    const void *gmu_memory_source_id;

    /* 低层调用参数；仅 start_checked 使用。 */
    YudiGmuDevice *device;
    const YudiGmuOps *ops;
    unsigned poll_count;
} YudiGmu31GateRequest;

enum {
    YUDI_GMU31_GATE_OK = 0,
    YUDI_GMU31_GATE_ERR_INPUT = -1,
    YUDI_GMU31_GATE_ERR_TICKET = -2,
    YUDI_GMU31_GATE_ERR_ICC_SEAL = -3,
    YUDI_GMU31_GATE_ERR_ICC_NOT_READY = -4,
    YUDI_GMU31_GATE_ERR_MAPPING = -5,
    YUDI_GMU31_GATE_ERR_LOCAL = -6,
    YUDI_GMU31_GATE_ERR_BLOCKED = -7
};

int yudi_gmu31_ticket_prepare(const YudiGmu31GateRequest *request,
                              YudiGmu31ReleaseTicket *out_ticket,
                              YudiGmuResult *out_result);
int yudi_gmu31_ticket_check(YudiGmu31ReleaseTicket *ticket,
                            const YudiGmu31GateRequest *request,
                            YudiGmuResult *out_result);
int yudi_gmu31_start_checked(YudiGmu31ReleaseTicket *ticket,
                             const YudiGmu31GateRequest *request,
                             YudiGmuResult *out_result);
```

**ICC provider 重读 helper（Phase B 由 S0 在 ICC 所有权内新增，当前不存在）**：
gate 请求**不携带**任何 provider 回调或 snapshot ops；provider 只能由
`yudi_irs_attach_snapshot_source()` 在 `YUDI_IRS_TRUSTED_PLATFORM` 构建中安装到 ICC
模块私有 slot，`yudi_irs_revalidate()` 只接受 source handle，从私有 slot 取 provider：

```c
int yudi_irs_revalidate(const YudiIccReleaseSource *source,
                        const YudiIccReleaseExpected *expected,
                        const YudiIccReleaseBinding *binding,
                        YudiIccRuntime *runtime,
                        const YudiRscRegistrySnapshot *writers,
                        uint64_t now);
```

构建差异与内部重读：

- **trusted 构建**（定义 `YUDI_IRS_TRUSTED_PLATFORM`）：`yudi_irs_attach_snapshot_source()`
  把 provider 存到 `slot->provider`，并在 `plan_installed` 后冻结，不允许替换。
  `yudi_irs_revalidate()` 调用 provider 前必须**显式检查**
  `slot->provider_attached == 1` 且 `slot->provider.snapshot != NULL`；任一不满足立即
  返回 `YUDI_IRS_ERR_SOURCE`，不得调用空回调。通过检查后从同一私有 slot 调用
  `slot->provider.snapshot(ctx, &plan_source)`，重算 topology/cmd-db/plan hash 并与
  expected/binding 比较；同时复核 `lease_current()`/`writers_current()`/session/
  generation/expiry。provider 返回失败返回 `YUDI_IRS_ERR_SOURCE`；重算/字段不符按
  §3.2 返回。
- **普通构建**（未定义 `YUDI_IRS_TRUSTED_PLATFORM`）：没有
  `yudi_irs_attach_snapshot_source()` 声明/符号，`slot->provider_attached` 恒为 0；
  该构建编译显式 stub `yudi_irs_revalidate()`，入口直接返回 `YUDI_IRS_ERR_SOURCE`
  （不访问 provider、不链接 trusted provider 符号），不得由调用方传入回调、任意
  bytes 或 “platform” 标志绕过。
- **live boot generation 来源统一为 ICC 私有 slot**：`YudiIccReleasePlanSource`
  **没有** `boot_session_generation` 字段；ICC 在 `yudi_irs_begin()` 时把
  `++g_irs_boot_generation` 存入私有 `slot->boot_session_generation`，plan 安装时把
  UUID 写入 `slot->boot_session`，`expected/binding` 均从该 slot 取值。trusted
  provider **不提供也不得提供 generation**；`yudi_irs_revalidate()` 比较
  `expected/binding->boot_session_generation` 与私有 slot 的
  `boot_session_generation`，并比较 provider 重读的 16B UUID 与
  `expected/binding->boot_session`。boot session UUID/generation 不一致时
  `expected_validate`/`binding_validate` 返回 `YUDI_IRS_ERR_SESSION`，gate 映射为
  `GATE_ERR_ICC_SEAL`（`BLOCK_SESSION`）；仅 ledger/observed generation 不一致才走
  `ERR_GENERATION` → `GATE_ERR_MAPPING`（`BLOCK_GENERATION`）。若未来需要跨模块
  live boot generation，必须版本化扩展 trusted provider ABI；当前缺失即 fail-closed，
  不得用常量/0/重读 UUID 现算 generation。
- gate 不自行复制 ICC 的 hash 算法或序列化逻辑，只消费该 helper 的结果。

### 2.3 gate 请求字段来源与 fail-closed

**NULL 输入统一规则**：`request`、`out_result`、`ticket` 或任一必填指针为 NULL，以及
版本/大小/枚举参数非法（含 `poll_count==0`/`>1000`、`now==0`）→ 一律
`YUDI_GMU31_GATE_ERR_INPUT`（`BLOCK_ABI`），不写 CM3。`YUDI_GMU31_GATE_ERR_ICC_SEAL`
只用于**指针非 NULL** 但 ICC expected/binding 未 emit、被篡改、跨 source、seal 失败或
provider 重读失败；`YUDI_GMU31_GATE_ERR_LOCAL` 只用于非 NULL 的 GMU local 对象
magic/version/state/receipt/回调失败。

| 字段 | 来源 | 缺失/无效时 fail-closed |
| --- | --- | --- |
| `icc_source` | S0 `yudi_irs_begin()` 返回的 handle，保持 live | NULL → `GATE_ERR_INPUT`；非 NULL 但未 begin/伪造 cookie → `GATE_ERR_ICC_SEAL`；不写 CM3 |
| `icc_expected` | 同一 source 的 `yudi_irs_expected()` 输出；提供 `minimum_read_sequence`（`YudiIccReleaseBinding` **没有**此字段） | NULL → `GATE_ERR_INPUT`；非 NULL 但跨 source/未 emit/`minimum_read_sequence==0`/字段被篡改/`yudi_irs_expected_validate()!=YUDI_IRS_OK` → `GATE_ERR_ICC_SEAL`，`BLOCK_ABI`（若 expected 有效但 `binding.read_sequence < expected.minimum_read_sequence` → `GATE_ERR_MAPPING`，`BLOCK_GENERATION`）；不得从 binding 或 GMU 证据补 `minimum_read_sequence` |
| `icc_binding` | 同一 source 的 `yudi_irs_execute()` 输出；绑定 outcome/lease/TCS/writer/hash | NULL → `GATE_ERR_INPUT`；非 NULL 但未 execute/空结构/跨 source/`yudi_irs_binding_validate()!=YUDI_IRS_OK` → `GATE_ERR_ICC_SEAL` |
| `icc_runtime` | 平台 live `YudiIccRuntime`（`yudi_il_runtime_init` + ICC purpose acquire/bind） | NULL → `GATE_ERR_INPUT`；非 NULL 但未初始化/非 ICC purpose/非 HELD/lease_id 或 owner_id 为 0/TCS 已 block/session 或 generation 不符/transaction_hash 不符/过期或无限过期 → `GATE_ERR_ICC_NOT_READY`，`BLOCK_WRITERS` |
| `icc_writers` | `yudi_rsc_runtime_registry_snapshot()` 的一致性快照 | NULL → `GATE_ERR_INPUT`；非 NULL 但 `init_state!=READY`/`unregistered_known_writers!=0`/任一 writer 未 registered、未 same_lock 或 drv 不符 → `GATE_ERR_ICC_NOT_READY`，`BLOCK_WRITERS` |
| `now` | 平台单调时钟（非 0） | `0` → `GATE_ERR_INPUT`；`expires_at==0`/`UINT64_MAX`、`now>=expires_at` → `GATE_ERR_ICC_NOT_READY`，`BLOCK_WRITERS` |
| `gmu_local_collector` | 本 boot GMU local collector（未 poison；poison 后不可 re-init 洗白） | NULL → `GATE_ERR_INPUT`；非 NULL 但已 poison/伪造 → `GATE_ERR_LOCAL`，`BLOCK_ABI`；不写 CM3 |
| `gmu_local_sources` | 平台 GMU 本地回调：仅 `direct_read`/`firmware_report`/`memory_session` | NULL → `GATE_ERR_INPUT`；回调字段缺失/返回错误 → `GATE_ERR_LOCAL`，对应 `BLOCK_HARDWARE_PRECONDITIONS`/`BLOCK_FIRMWARE` |
| `gmu_local_binding` | `yudi_gmu31_local_bind()` 产出的 local-only 收据 | NULL → `GATE_ERR_INPUT`；非 NULL 但 magic/version/`state!=BOUND`/receipt 校验失败/内存伪装旧 `YudiGmuEvidenceBinding` → `GATE_ERR_LOCAL`，`BLOCK_ABI` |
| `gmu_local_raw` | 本地 `direct[4]`/`firmware`/`memory` 原始读取快照（旧/基线快照） | NULL → `GATE_ERR_INPUT`；mask==0/expected⊄mask/缺失 → `GATE_ERR_LOCAL`，`BLOCK_HARDWARE_PRECONDITIONS`；**排除 sequence 的稳定字段**与 fresh `local_collect` 不一致 → `GATE_ERR_LOCAL`，`BLOCK_ABI`；fresh sequence 不大于旧值/ICC `binding.read_sequence`/collector 基线 → `GATE_ERR_MAPPING`，`BLOCK_GENERATION` |
| `gmu_local_evidence` | 由本地 raw 派生的本地状态（`YudiGmuLocalEvidence`） | NULL → `GATE_ERR_INPUT`；稳定字段（不含 sequence）与 fresh `local_collect` 不一致/任一本地状态非 `VERIFIED`/`owned!=1` → `GATE_ERR_LOCAL`，对应 `BLOCK_*` |
| `icc_boot_source_id` / `gmu_memory_source_id` | 平台来源身份指针（只作独立性证明，不是 UUID） | NULL → `GATE_ERR_INPUT`；两者相等/`memory_session` 与 boot 同源 → `GATE_ERR_LOCAL`，`BLOCK_SESSION`；`session_match=0` |
| `device` / `ops` / `poll_count` | 低层 `yudi_gmu_start_stage31()` 参数 | NULL/`poll_count==0` 或 `>1000` → `GATE_ERR_INPUT`；低层仍负责最终 ops 校验；写前失败保证 `cm3_release_attempted=0` |

### 2.4 调用顺序（写 `CM3_SYSRESET=0` 前必须逐步满足）

1. 检查 `request`/`out_result` 非空、版本/大小正确、指针有效；`out_result` 必须非 NULL，
   否则返回 `GATE_ERR_INPUT` 且不得调用低层。`prepare` 要求 ticket 为零初始化/`EMPTY`；
   `check`/`start_checked` 要求 ticket 为 `CHECKED`（否则 `GATE_ERR_TICKET`）。
2. 调用 `yudi_irs_expected_validate(icc_source, icc_expected)` 和
   `yudi_irs_binding_validate(icc_source, icc_binding)`，均须 `YUDI_IRS_OK`。
3. 调用 `yudi_irs_revalidate(icc_source, icc_expected, icc_binding, icc_runtime,
   icc_writers, now)`（**不传任何 provider 回调**；内部从 ICC 私有 slot 取
   `yudi_irs_attach_snapshot_source()` 安装的 provider），必须返回 `YUDI_IRS_OK`；
   否则按 §3.2 映射返回，**不写 CM3**。该步骤同时覆盖
   `minimum_read_sequence`（来自 `icc_expected`）与
   `icc_binding.read_sequence >= minimum_read_sequence`、provider 重读、
   boot generation 与私有 slot 比较、lease/TCS/expiry/writer/session/generation
   一致性。
4. 调用 `yudi_irs_release_ready(icc_source, icc_binding)`，必须为 **1**；生产构建中
   该函数恒 0，因此生产路径在步骤 4 返回 `GATE_ERR_ICC_NOT_READY`，`BLOCK_TRANSPORT`。
   Phase B 的 host 测试仅可在 test-only 构建中使用 §4.1 的 readiness seam 置位，
   生产构建不存在该 seam，gate 本身不得绕过 `release_ready()`。
5. 检查 ICC binding outcome：`submission==YUDI_IRS_SUBMISSION_SUBMITTED`、
   `transport_state==YUDI_IRS_TRANSPORT_COMPLETE`、
   `cleanup_state==YUDI_IRS_CLEANUP_COMPLETE`、`ddr_state==YUDI_IRS_DDR_COMPLETE`、
   `retained==0`、`partial_seen==0`、`generation_changed==0`、
   `generation_before==generation_after==software_ledger_generation`、
   `writer_registry_verified==1`、`same_drv_unregistered_writers==0`、
   `registered_writers_lock_bound==1`、真实 backend（生产构建要求 `REAL_RPMH`；仅
   §4.1 test seam 构建允许 `FAKE_HOST` 且 `host_only==1` 用于 host 状态机测试，生产
   构建无该分支）；任一不满足 → `GATE_ERR_BLOCKED`，按 §3 映射 `BLOCK_*`，不写 CM3。
   `submission` 枚举语义固定为 `UNKNOWN=0`（可能已写出）、`NOT_SUBMITTED=1`
   （确定性写前拒绝）、`SUBMITTED=2`；**`submission==UNKNOWN(0)` 绝不可当作安全
   未提交**，必须按 `BLOCKED/UNKNOWN` 保留现场、quarantine、禁止重试；
   `authenticated`/`host_only` 只作诊断，不能替代 `release_ready` 私有位。
6. 按 §3 翻译表把 ICC expected/binding 投影为 `YudiGmuReleaseExpected want` 的只读
   视图，并构造 `YudiGmuReleaseEvidence ev`：共享字段只来自 ICC binding；`ev` 的
   `transport_state`/`ddr_state`/`cleanup_state`/`generation_before`/`generation_after`
   只按 §3.1 枚举映射 ICC receipt 对应字段（GMU 无 `commit` 成员、无 raw commit 计数、
   无 commit 回调/快照）；GMU 本地字段只来自 §2.2/§2.3 的 local-only 证据。任何字段
   映射/宽度/缺失冲突 → `GATE_ERR_MAPPING`，不写 CM3。
7. GMU local-only 校验（**稳定字段比较与 sequence 检查分离，避免单调来源下自相矛盾**）：
   - 检查 `gmu_local_binding` 的 magic/version/`state==BOUND`/`local_receipt`；C 语言
     无类型安全，旧 `YudiGmuEvidenceBinding` 的内存伪装必须靠这些运行时 magic/
     version/state 字段拒绝（不得声称“类型层阻止强转”）；
   - 调用 `yudi_gmu31_local_verify(gmu_local_collector, gmu_local_sources,
     gmu_local_binding)`；`local_verify()` 是**只读校验**，不调用 provider、不推进
     `collector.last_local_sequence`、不修改 collector 状态；**在其返回 OK 后、调用
     `local_collect` 之前立即采集快照** `pre_collect_baseline =
     gmu_local_collector->last_local_sequence`，并记录 `binding_baseline =
     gmu_local_binding.local_baseline_sequence`；要求两者均非 0 且
     `binding_baseline <= pre_collect_baseline`（否则 collector/binding 基线回退或
     伪造 → `GATE_ERR_MAPPING`/`BLOCK_GENERATION`）；然后调用
     `yudi_gmu31_local_collect(...)` 得到 fresh `raw/evidence`（只有 collect 推进
     `last_local_sequence`）；
   - **稳定字段必须完全一致（排除所有 `read_sequence`）**：`source_mask`/
     `direct_valid_mask`/`firmware_valid`/`memory_valid` 一致；每个有效 direct 的
     `mask`、`expected`、`observed` 一致；`firmware` 的 `payload_blocks`、
     `payload_bytes`、`prealloc_blocks`、`barrier_done` 一致；`memory` 的 16B
     `boot_session` 与 `owned` 一致；`YudiGmuLocalEvidence` 中本地状态/`memory_owned`/
     `memory_boot_session` 一致；其摘要必须等于 `local_binding.stable_digest` /
     `direct_digest`/`firmware_digest`/`memory_digest`。任一稳定字段不一致 →
     `GATE_ERR_LOCAL`，`BLOCK_ABI`；
   - **sequence 只要求严格递增，比较对象固定为收集前快照/binding 基线**：
     `floor = max(binding_baseline, pre_collect_baseline, icc_binding.read_sequence)`；
     每个 fresh direct `read_sequence`（64 位）必须严格大于 `floor`，且严格大于请求
     旧 `gmu_local_raw` 对应值（若旧值有效）；同一批 fresh 收集内有效 direct 序号
     必须严格递增；`local_collect` 完成后
     `gmu_local_collector.last_local_sequence == max(fresh valid direct sequence)` 且
     该最大值 > `pre_collect_baseline`。**不得**把同一批每个读数与 `local_collect`
     推进后的 `last_local_sequence` 比较（只有最后一个能等于最大值，全部“严格大于”
     不可实现）；也不得要求 sequence 与旧值相等。fresh 相等/批内非递增/≤floor/
     ≤旧值/32 位截断/collector 未推进到 max → `GATE_ERR_MAPPING`，
     `BLOCK_GENERATION`；
   - `mask!=0`、`expected⊆mask`；`firmware` 精确匹配 4/57032/6 且
     `barrier_done==1`；`memory_session` 的 16B token 必须等于
     `icc_expected.boot_session`、`owned==1`、来源 id 与 `icc_boot_source_id` 不同
     且非 NULL；
   - 任一失败 → `GATE_ERR_LOCAL`/`GATE_ERR_MAPPING`，不写 CM3。
8. 调用 `yudi_gmu_release_evidence_check(&want, &ev, &status)`，必须返回
   `YUDI_GMU_BLOCK_NONE`；否则 `GATE_ERR_LOCAL` 或 `GATE_ERR_BLOCKED`，不写 CM3。
9. 全部通过后，按 §2.5 状态机把 ticket 从 `CHECKED` 置为 `CONSUMED`（写意图），
   **在调用低层前先清零 `*out_result`**，然后才调用现有
   `yudi_gmu_start_stage31(device, ops, &want, &ev, poll_count, out_result)`。
   只有低层 `release_and_wait_fw_init()` 可写 `YUDI_GMU_CM3_SYSRESET=0`；写后失败/
   超时/unknown 必须 poison/retained，不得重试或重新使用 ticket。
10. 所有非零返回都必须让 `out_result->cm3_release_attempted` 精确表达“本次调用是否
    可能已写”：写前失败必须为 0；低层已进入写路径后为 1 或保留低层值；不得把未写与
    可能已写混为一谈。

### 2.5 失败返回、`out_result` 与 ticket 状态机

**`out_result` 规则（prepare/check/start_checked 三个函数统一）**：

- 三个函数都要求 `out_result != NULL`；NULL 返回 `GATE_ERR_INPUT`，不写 CM3。
- 任何**写前失败**（包括 prepare/check 的全部失败、start_checked 在调用低层前的全部
  失败）：先清零 `*out_result`，写 `stage=YUDI_GMU_STAGE_PREREQUISITE`、
  `cm3_release_attempted=0`、`release_blocked=1`、`release_reason=<对应 BLOCK_*>`。
- prepare/check **永不调用**低层 `yudi_gmu_start_stage31()`，因此其 `out_result`
  始终 `cm3_release_attempted=0`；它们只做校验和 ticket 状态迁移。
- start_checked 只有在全部 precheck 通过、ticket 置 `CONSUMED` 后才调用低层；**调用
  低层前必须先清零 `*out_result`**，再由低层写入其结果；写前低层失败（例如 ops 无效、
  状态读取失败）应为 0，已进入写路径后为 1；gate 不篡改低层已置的 attempted 事实。
- `yudi_gmu31_ticket_check()` 接受可变 `YudiGmu31ReleaseTicket *ticket`，因此失败时
  可以直接把 ticket 状态置为 `FAILED_PRE_WRITE`；对 `CONSUMED`/`FAILED_*` 调用
  `check` 时返回 `GATE_ERR_TICKET`，不改变状态，只按上一条清零本次 `out_result`。

**ticket 状态机（无歧义）**：

| 当前状态 | 操作 | 结果状态 | 是否调用低层 | 说明 |
| --- | --- | --- | --- | --- |
| 零初始化/`EMPTY` | `prepare` 成功 | `CHECKED` | 否 | 写 magic/version/cookie |
| 零初始化/`EMPTY` | `prepare` 失败 | `FAILED_PRE_WRITE` | 否 | 写 magic/version；ticket 不可复用 |
| `CHECKED` | `check` 成功 | `CHECKED` | 否 | 仅复核，不消耗 |
| `CHECKED` | `check` 失败 | `FAILED_PRE_WRITE` | 否 | 不可复用 |
| `CHECKED` | `start_checked` precheck 失败 | `FAILED_PRE_WRITE` | 否 | `cm3_release_attempted=0` |
| `CHECKED` | `start_checked` precheck 全通过 | `CONSUMED`（调用前） | 是 | 先置 `CONSUMED` 再调用低层 |
| `CONSUMED` | 低层返回 `YUDI_GMU_OK` | `CONSUMED` | 已调用 | 成功；不可复用 |
| `CONSUMED` | 低层返回非 OK 且 `out_result.cm3_release_attempted==0` | `FAILED_PRE_WRITE` | 已调用但未写 | 记录低层错误；不可复用 |
| `CONSUMED` | 低层返回非 OK 且 `out_result.cm3_release_attempted!=0` | `FAILED_POST_WRITE` | 已调用且可能已写 | 必须 poison/retained；不可复用 |
| `CONSUMED` / `FAILED_PRE_WRITE` / `FAILED_POST_WRITE` | 任意 `prepare`/`check`/`start_checked` | 状态不变 | 否 | 返回 `GATE_ERR_TICKET`；本次 `out_result` 清零并置 `cm3_release_attempted=0`；上一次可能已写的事实保留在 ticket 状态/持久日志中，不得用本次 0 洗白 |

**gate 返回码与 block reason 映射**：

| gate 返回 | 触发 | `out_result.release_reason` | 是否可能已写 CM3 |
| --- | --- | --- | --- |
| `YUDI_GMU31_GATE_ERR_INPUT` | 空指针/版本大小错误/参数非法 | `YUDI_GMU_BLOCK_ABI` | 否 |
| `YUDI_GMU31_GATE_ERR_TICKET` | ticket 状态非法/重用/伪造/跨 source | `YUDI_GMU_BLOCK_ABI` | 本次否（历史见 ticket 状态） |
| `YUDI_GMU31_GATE_ERR_ICC_SEAL` | expected/binding 校验失败、缺失 receipt、跨 source/session、provider 重读不一致 | `YUDI_GMU_BLOCK_SESSION` 或 `YUDI_GMU_BLOCK_ABI` | 否 |
| `YUDI_GMU31_GATE_ERR_ICC_NOT_READY` | `release_ready()!=1`、lease 过期/非 HELD、writer 未就绪、transport unsupported | `YUDI_GMU_BLOCK_TRANSPORT` 或 `YUDI_GMU_BLOCK_WRITERS` | 否 |
| `YUDI_GMU31_GATE_ERR_MAPPING` | sequence/generation/topology/32→64/字段映射冲突 | `YUDI_GMU_BLOCK_GENERATION` 或 `YUDI_GMU_BLOCK_ABI` | 否 |
| `YUDI_GMU31_GATE_ERR_LOCAL` | GMU 本地证据缺失/UNKNOWN/同源/未 VERIFIED/poison/旧 binding 伪装 | `YUDI_GMU_BLOCK_ABI` / `YUDI_GMU_BLOCK_HARDWARE_PRECONDITIONS` / `YUDI_GMU_BLOCK_FIRMWARE` / `YUDI_GMU_BLOCK_SESSION` | 否 |
| `YUDI_GMU31_GATE_ERR_BLOCKED` | ICC outcome 非 COMPLETE、retained/partial/unknown、generation changed | 对应 `YUDI_GMU_BLOCK_TRANSPORT/DDR/CLEANUP/GENERATION` | 否 |
| 低层非 OK | 低层写前或写后失败 | 按低层 `YudiGmuResult` | 写前否；写后可能已写并 poison |

## 3. 翻译表与错误码映射

### 3.1 字段翻译表

| 项 | ICC 类型/字段 | GMU 类型/字段 | 唯一来源与映射规则 | 缺失/冲突 fail-closed |
| --- | --- | --- | --- | --- |
| boot UUID ↔ `session_id` | `uint8_t boot_session[16]`；`uint64_t boot_session_generation` | `uint64_t session_id`；`uint64_t boot_session_generation` | UUID/generation 唯一来自 ICC 私有 slot（`yudi_irs_begin()` 生成 generation、plan 安装写入 UUID；trusted provider 只重读 UUID/plan 并核对，**不提供 generation**）；GMU `session_id = FNV1a64("gmu31-boot" ‖ boot_session[16])`（现有非标准 FNV offset `1469598103934665603ull`，仅投影，不是独立 token） | `expected_validate`/`binding_validate` 发现 UUID/generation 不一致 → `YUDI_IRS_ERR_SESSION` → `GATE_ERR_ICC_SEAL`/`BLOCK_SESSION`；UUID 全零、generation 0、长度非 16、派生摘要不一致、ICC 与 GMU 各读一次结果不同 → `GATE_ERR_MAPPING`/`BLOCK_SESSION`；不得把 64 位摘要当 16B token、不得截断 UUID、不得用 `bootsessionuuid_string` 或常量补缺 |
| `owner_epoch` | **当前无字段**；`YudiIccRuntime` 只有 `lease_id/owner_id/tcs`，无 `owner_epoch` | `YudiGesLease.owner_epoch`（`uint32_t`） | 必须由 S0 共享 runtime/lease owner 新增真实 `owner_epoch` 并进入 ICC binding/receipt；GMU 只消费 | 缺失、0、与 ICC lease/TCS/owner 不一致、只在 boot-local lease 存在 → `GATE_ERR_MAPPING`/`BLOCK_WRITERS`；不得用 `owner_id`、boot 次数、`lease_id` 低位或常量 1 代替；不得绕过 `-147` |
| commit 状态/计数 | ICC binding 只有 `submission`（`UNKNOWN=0`/`NOT_SUBMITTED=1`/`SUBMITTED=2`）、`transport_state`、`ddr_state`、`cleanup_state`、`retained`、`partial_seen`、`generation_before/after`；**无 raw submitted/completed/timed_out/cleanup_rc** | `YudiGmuReleaseEvidence` 现有字段 `transport_state`/`ddr_state`/`cleanup_state`/`generation_before`/`generation_after`；**无 `commit` 成员、无 raw 计数**；`YudiGmu31LocalSources` 无 commit 回调，GateRequest 无 commit 快照 | GMU 只把 ICC binding/receipt 的现有枚举字段按 §3.1/§3.2 显式枚举映射到 `YudiGmuReleaseEvidence` 对应字段（禁止 memcpy/数值巧合）；真实 transport 前 `release_ready=0`，不进入写路径；若存在已 emit binding，只有 `submission==NOT_SUBMITTED(1)` 且 `transport_state==NOT_RUN`/`cleanup_state==NOT_RUN`/`ddr_state==REJECTED` 的 deterministic pre-write 拒绝可映射为未提交/未运行，不得映射 COMPLETE；**`submission==UNKNOWN(0)` 语义是可能已写出，不是安全未提交，必须按 UNKNOWN/retained 处理**；未来若要新增 raw commit/计数成员，必须版本化 ABI 并经 S0/S1/S4 批准，当前不定义、不得假设存在 | 真实 transport 前任一状态非预期、`submission==UNKNOWN(0)` 或 `SUBMITTED(2)`、`retained`/`partial_seen`/`unknown`/generation 变化 → `GATE_ERR_BLOCKED`/`BLOCK_TRANSPORT/DDR/CLEANUP`，保留现场/quarantine、禁止盲目重试；不得从状态枚举反推 raw 计数，不得把 `CMD_STATUS COMPLETE` 或本地 cleanup 当全局完成 |
| DDR `PENDING`/`TIMEOUT` | `YudiIccReleaseDdrState` 仅 `NOT_RUN=0, COMPLETE=1, REJECTED=4, FAILED=5, UNKNOWN=6`；**无 2/3** | `YudiGmuDdrState` 有 `PENDING=2, TIMEOUT=3`；`YudiGmuReleaseEvidence.ddr_state` 仅为状态枚举，无 raw counts | 只能由真实 transport 的 raw `completed/submitted/timed_out/cleanup` 显式派生；ICC receipt 当前不提供 raw 字段，`YudiGmuReleaseEvidence` 也无 raw 字段，不得按数值把 GMU 2/3 映射成 ICC 值；未来 raw 字段需版本化合同 | 无法从 ICC receipt 证明 `PENDING`/`TIMEOUT` → `GATE_ERR_MAPPING`/`BLOCK_DDR`；禁止把 2/3 当 COMPLETE、禁止数值巧合、禁止常量补 `timed_out=0`；非 COMPLETE 不放行 |
| topology/cmd-db revision（32→64） | `uint32_t topology_revision`、`uint32_t cmd_db_revision`；三份 32B SHA-256 `plan_hash/topology_hash/cmd_db_hash` | `YudiGmuReleaseExpected.topology_revision` 为 `uint64_t`；无 `cmd_db_revision`、无 `cmd_db_hash`、无 `plan_hash` | ICC 唯一权威；只在 ICC 校验后把 32 位值零扩展为 64 位；GMU 缺失字段不得自行生成，必须由 ICC binding 直接校验或后续扩展投影结构并携带 ICC receipt 引用 | revision 0、高 32 位非零、ICC/GMU 不等、缺 cmd-db/plan hash 却放行、FNV64 替代 SHA-256、截断/二次哈希 → `GATE_ERR_MAPPING`/`BLOCK_GENERATION`；不得用 0 表示“未提供但匹配” |
| boot generation / read sequence / ledger generation | `uint64_t boot_session_generation`、`minimum_read_sequence`、`read_sequence`、`software_ledger_generation`、`observed_software_generation`、`generation_before/after` | 同名 `uint64_t` 字段 | 全部来自 ICC 校验后的 expected/binding；`boot_session_generation` 来自 ICC 私有 slot，`minimum_read_sequence` 只来自 `icc_expected`（binding 无此字段）；GMU 只投影，不维护第二套计数器 | `boot_session_generation` 不一致 → `ERR_SESSION` → `GATE_ERR_ICC_SEAL`（`BLOCK_SESSION`）；0、重复/回退 sequence、`binding.read_sequence < expected.minimum_read_sequence`、ledger/observed generation 不一致、观测≠ledger、generation_before≠after、32 位截断 → `ERR_SEQUENCE`/`ERR_GENERATION` → `GATE_ERR_MAPPING`/`BLOCK_GENERATION`；不得用 0 通配 |
| lease/TCS/writer | ICC binding `lease_id/owner_id/tcs/domain/drv/lease_state`、`writer_registry_verified`、`same_drv_unregistered_writers`、`registered_writers_lock_bound`、`other_writers_state`；无 epoch | GMU `YudiGesLease.lease_id/tcs_index/owner_epoch`；`YudiGesWriters.registered/unregistered/epoch` | ICC binding/共享 runtime 唯一权威；GMU 只消费投影结论；`cmd_status` 仅日志 | `lease_id=0`、TCS/DRV/domain 不符、未 HELD、TCS block、writer 未 READY/未登记/未共享锁、`unregistered>0`、writer epoch 0/缺失、boot-local lease 冒充 ICC lease → `GATE_ERR_ICC_NOT_READY`/`BLOCK_WRITERS` 或 `BLOCK_SESSION`；不得把未知写者当不存在 |
| `commit_report` 语义校验 | ICC `submission/transport_state/cleanup_state/ddr_state` 与 `retained/partial_seen/generation_changed/generation_before/after` | `YudiGmuReleaseEvidence` 的 `transport_state/ddr_state/cleanup_state/generation_before/generation_after`（无 `commit_report` 成员、无 commit 回调/raw 计数）；旧 `commit_report` 回调属于 `YudiGmuEvidenceSources`（`yudi_gmu_evidence_source.h:205-216`），**不在** `YudiGmuEvidenceBinding`（`:225-241`） | `commit_report` 仅是本表三状态/代际字段的语义汇总，不是新结构体成员；`YudiGmuEvidenceSources.commit_report` 不得接入 `YudiGmu31LocalSources`/gate；真实 transport 未实现时只有 deterministic pre-write `NOT_SUBMITTED(1)` 可投影为未提交/未运行，`UNKNOWN(0)`/`SUBMITTED(2)` 均按可能已写/未完成拒绝；GMU 不得调用 fake 或旧 callback 生成 `COMPLETE` | 非预期状态/`UNKNOWN(0)`/`SUBMITTED(2)` 且无真实 transport/readiness → `GATE_ERR_BLOCKED`/`BLOCK_TRANSPORT/DDR`；`retained/partial/unknown` 保留现场、quarantine、禁止重试；不得伪造 raw 计数或未来字段 |

补充硬规则：

- `YudiGmuEvidenceBinding.receipt` 是公开 FNV-1a 64 本地收据（非标准 offset 见 §1），
  **不是**认证或 MAC，不能替代 ICC `authority_seal`/`binding_seal`；`YudiGmu31LocalBinding`
  的 `local_receipt` 只覆盖本地 raw 证据，不覆盖共享 expected。
- ICC `topology_hash/cmd_db_hash/plan_hash` 是 32B SHA-256；GMU 的 64 位
  `topology_digest/ledger_digest` 不能替代或截断它们；若保留 GMU 本地摘要，只能作
  对 ICC receipt 引用的本地一致性校验，且算法标签显式记录。
- 所有未决字段（`owner_epoch`、writer epoch、raw commit counts、`PENDING/TIMEOUT`、
  cmd-db/plan hash）在生产落地前保持缺失/UNKNOWN，**不用假值或常量补齐**。

### 3.2 错误码映射（ICC IRS / IL / GMU GES 全部纳入）

**ICC `YUDI_IRS_ERR_*` → gate 返回 / block reason**：

| ICC 返回 | gate 返回 | block reason |
| --- | --- | --- |
| `YUDI_IRS_OK (0)` | 继续 | 无 |
| `ERR_INPUT (-180)` | `GATE_ERR_ICC_SEAL` | `BLOCK_ABI` |
| `ERR_SOURCE (-181)` / `ERR_STATE (-182)` / `ERR_SEAL (-190)` | `GATE_ERR_ICC_SEAL` | `BLOCK_ABI`（session 不符时 `BLOCK_SESSION`） |
| `ERR_SESSION (-183)` | `GATE_ERR_ICC_SEAL` | `BLOCK_SESSION` |
| `ERR_SEQUENCE (-184)` / `ERR_TOPOLOGY (-185)` / `ERR_GENERATION (-186)` | `GATE_ERR_MAPPING` | `BLOCK_GENERATION` |
| `ERR_RUNTIME (-187)` / `ERR_WRITERS (-188)` | `GATE_ERR_ICC_NOT_READY` | `BLOCK_WRITERS` |
| `ERR_UNSUPPORTED (-189)` | `GATE_ERR_ICC_NOT_READY` | `BLOCK_TRANSPORT` |
| `ERR_RETAINED (-191)` | `GATE_ERR_BLOCKED` | `BLOCK_TRANSPORT`（保留 retained/quarantine） |

**`YUDI_IL_ERR_*`（lease/runtime/acquire，含 `-147`）→ gate 返回 / block reason**：

| IL 返回 | gate 返回 | block reason |
| --- | --- | --- |
| `YUDI_IL_ERR_INPUT (-120)` | `GATE_ERR_ICC_SEAL` | `BLOCK_ABI` |
| `YUDI_IL_ERR_SESSION (-121)` | `GATE_ERR_ICC_SEAL` | `BLOCK_SESSION` |
| `YUDI_IL_ERR_STALE_SEQUENCE (-122)` / `ERR_GENERATION (-123)` / `ERR_TOPOLOGY (-124)` / `ERR_HARDWARE_GENERATION (-125)` | `GATE_ERR_MAPPING` | `BLOCK_GENERATION` |
| `YUDI_IL_ERR_COMMAND_MISMATCH (-130)` / `ERR_TRANSACTION (-131)` | `GATE_ERR_ICC_SEAL` | `BLOCK_ABI` |
| `YUDI_IL_ERR_LEASE (-126)` / `ERR_LEASE_CONFLICT (-127)` / `ERR_LOCK (-128)` / `ERR_UNKNOWN_WRITER (-129)` / `ERR_SAME_DRV_UNREGISTERED (-132)` | `GATE_ERR_ICC_NOT_READY` | `BLOCK_WRITERS` |
| `YUDI_IL_ERR_RUNTIME_UNINITIALIZED (-140)` / `ERR_RUNTIME_DOMAIN (-141)` / `ERR_RUNTIME_NESTED (-142)` / `ERR_RUNTIME_OWNER (-143)` / `ERR_RUNTIME_RELEASE (-144)` / `ERR_PURPOSE (-146)` | `GATE_ERR_ICC_NOT_READY` | `BLOCK_WRITERS`（session/purpose 明显不符时可 `BLOCK_SESSION`） |
| `YUDI_IL_ERR_RUNTIME_TCS_RETAINED (-145)` | `GATE_ERR_BLOCKED` | `BLOCK_TRANSPORT`（保留 retained/quarantine） |
| `YUDI_IL_ERR_UNSUPPORTED_TRANSPORT (-147)` | `GATE_ERR_ICC_NOT_READY` | `BLOCK_TRANSPORT`（**不得绕过**；真实 transport 前必然失败） |

**GMU `YUDI_GES_ERR_*` → gate 返回 / block reason**：

| GES 返回 | gate 返回 | block reason |
| --- | --- | --- |
| `YUDI_GES_OK (0)` | 继续 | 无 |
| `ERR_INPUT (-1)` / `ERR_POISONED (-6)` | `GATE_ERR_LOCAL` | `BLOCK_ABI` |
| `ERR_SOURCE (-2)` / `ERR_WILDCARD (-3)` | `GATE_ERR_LOCAL` | `BLOCK_HARDWARE_PRECONDITIONS` 或 `BLOCK_FIRMWARE`（按本地 role） |
| `ERR_DIGEST (-4)` | `GATE_ERR_LOCAL` | `BLOCK_ABI`（本地收据/digest 失败） |
| `ERR_SEQUENCE (-5)` / `ERR_GENERATION (-7)` | `GATE_ERR_MAPPING` | `BLOCK_GENERATION` |

**未列出的错误码/跨枚举数值相同/负数截断**：一律 `GATE_ERR_ICC_SEAL` 或
`GATE_ERR_LOCAL` + `BLOCK_ABI` fail-closed，不得把 GMU/ICC/IL 的不同枚举按数值相同
解释，也不得把 0 当成功。

## 4. host 测试矩阵

**阶段标注**：gate API 只在 **Phase B** 存在；下表 gate 用例全部是 **Phase B（host）**
测试，Phase A 不实现/不运行这些 gate 用例，只做文档/合同和现有回归。所有用例都必须在
`UNIXNU`/固件门之前运行，不接 XNU、不写 MMIO、不调用真实 `yudi_gmu_start_stage31()`
之外的低层写路径；host fake 不得被描述为硬件证据。

### 4.1 host-only readiness seam（仅 Phase B test 构建）

生产构建中 `yudi_irs_release_ready()` 恒为 0，gate 会在步骤 4 返回
`GATE_ERR_ICC_NOT_READY`，步骤 5–9 的用例不可达。Phase B 定义以下 **test-only seam**，
只允许在同时定义 `YUDI_IRS_TRUSTED_PLATFORM` 与 `YUDI_IRS_HOST_TEST_READINESS` 的
host 测试构建中编译；生产 archive/镜像**不得**定义后者，并须用符号门断言生产对象中
不存在该符号：

```c
#if defined(YUDI_IRS_TRUSTED_PLATFORM) && defined(YUDI_IRS_HOST_TEST_READINESS)
int yudi_irs_test_binding_construct(YudiIccReleaseSource *source,
                                    const YudiIccReleaseExpected *expected,
                                    const YudiIccReleaseBinding *fields,
                                    YudiIccReleaseBinding *out_binding);
int yudi_irs_test_release_authorize(YudiIccReleaseSource *source,
                                    const YudiIccReleaseBinding *binding);
int yudi_irs_test_release_reset(YudiIccReleaseSource *source);
#endif
```

- `yudi_irs_test_binding_construct()` 采用**“先 execute 完成并已 emit、再从
  `slot->binding` 复制”**的可实现路径（不改签名，不要求额外 runtime/writers 入参）：
  - **前置条件**：测试必须先用同一 `source`、同一 runtime/writer 快照调用
    `yudi_irs_execute()`，并要求
    `slot->execute_finished==1 && slot->binding_emitted==1 &&
    yudi_irs_binding_validate(source, &slot->binding)==YUDI_IRS_OK`。
    **允许 execute 返回 `YUDI_IRS_ERR_RETAINED`**（`generation_changed=1` 或
    retained 场景下 `classify()` 置 `retained=1`、execute 返回
    `YUDI_IRS_ERR_RETAINED`，但仍已 emit binding）；不要求 execute 返回
    `YUDI_IRS_OK`。未 execute/未 emit 或 binding 校验失败 → `ERR_STATE`/`ERR_SEAL`。
    `IrsSlot` 不保存 `YudiIccRuntime *`、`lease_id/owner_id/lease_state` 或 writer
    观测值，这些只存在于已 emit 的 `slot->binding`（由 execute 时的 runtime/writers
    经 `arrived_binding()` 填入），因此 construct 必须从 `slot->binding` 复制，
    **不得**在未 execute 时凭 `fields` 自造这些字段。
  - **逐字段复制**：`*out_binding = slot->binding`，复制全部字段，特别是
    `lease_id/owner_id/tcs/domain/drv/lease_state`、`read_sequence`、
    `software_ledger_generation/observed_software_generation`、
    `generation_before/generation_after`、三个 hash/revision、writer 状态、
    `source_kind/backend/authenticated/host_only/command_count`；
    `fields` 中这些身份/共享字段必须全零或与 `slot->binding` 完全相等，否则
    `YUDI_IRS_ERR_SESSION`/`ERR_SEAL`；construct 不采信 `fields` 覆盖它们。
  - **允许覆盖的目标 outcome 字段**：仅
    `transport_state`/`ddr_state`/`cleanup_state`/`submission`/`retained`/
    `partial_seen`（以及 `generation_changed`，但必须与复制来的 generation 字段
    自洽，见下）；`fields->binding_seal` 被忽略，按 slot 重算 seal。
  - **`generation_before/after` 合法来源**：`expected` 没有这两个字段，slot 只有单一
    `software_ledger_generation`；合法来源固定为同一次 execute 的
    `generation_before = runtime->software_generation`（execute 在调用 transport 前
    捕获，亦写入 request）和 `generation_after = result->generation_after`（transport
    execute 结果返回）；`generation_changed` 仅当 `generation_after != 0 &&
    generation_after != slot->software_ledger_generation` 时为 1（与 `classify()`/
    `arrived_binding()` 一致）。construct 只复制 `slot->binding` 中的这两个值，
    **不得自造**；`fields->generation_changed` 若与复制值推导不一致 → `ERR_SEAL`/
    `ERR_INPUT`。要测试 `generation_changed=1`，测试必须先让 fake transport 的
    execute 结果返回非零且不等于 `slot->software_ledger_generation` 的
    `generation_after`（此时 execute 返回 `ERR_RETAINED` 但已 emit），再 construct
    复制；`generation_after==0` 视为未知/不完整，不得当作 generation 未变化的安全完成。
  - **retained/quarantine 条件与 `classify()` 完全一致**（`yudi_icc_release_source.c`
    的 classify/execute 路径）：
    - **不置 retained/quarantine 的两种情况**（与 classify 的早返回一致）：
      1. 确定性 pre-write 拒绝：`submission==NOT_SUBMITTED(1)`、
         `transport_state==NOT_RUN`、`ddr_state==REJECTED`、
         `cleanup_state==NOT_RUN`、`retained==0`、`partial_seen==0`、
         `generation_changed==0`，且 `generation_after==0` 或
         `generation_after==slot->software_ledger_generation`；
      2. clean complete：`submission==SUBMITTED(2)`、`transport_state==COMPLETE`、
         `ddr_state==COMPLETE`、`cleanup_state==COMPLETE`、`retained==0`、
         `partial_seen==0`、`generation_changed==0`，且
         `generation_before==generation_after==slot->software_ledger_generation`。
      上述两种情况下 construct **不置** `slot->retained`/`slot->tcs_blocked`、不调用
      `irs_block_tcs`。
    - **其余所有 outcome**（`retained=1`/`partial_seen=1`/`UNKNOWN(0)`/cleanup 失败/
      transport/ddr 非 COMPLETE/`generation_changed=1` 等）与 classify 一致，均属于
      retained：construct 必须要求调用方 `fields->retained=1`（若传 0 或 tuple 与
      classify 不符 → `ERR_INPUT`/`ERR_SEAL`，不得静默改成 retained；`partial_seen=1`
      也必须 `retained=1`），并同步置 `slot->retained=1`、`slot->tcs_blocked=1`，
      调用内部 `irs_block_tcs(slot->drv, slot->tcs)` 写入全局 TCS quarantine
      （**只增不清**）。
    - **runtime 侧 quarantine 副作用归属**：`yudi_il_runtime_quarantine_tcs()` 只在
      `yudi_irs_execute()` 的 retained 路径（`yudi_icc_release_source.c:989-994`）
      调用；construct 无 `YudiIccRuntime *` 入参，**不调用**该函数，也不改写
      runtime 的 `tcs_blocked`。synthetic retained 测试只写 `slot->retained`/
      `slot->tcs_blocked` + 全局 `irs_block_tcs`，由 `test_constructed` 标记和步骤 5
      `GATE_ERR_BLOCKED` 闭合；若测试需要 runtime 侧 `tcs_blocked`，必须使用
      execute 自身产生的 retained 结果（runtime quarantine 已由 execute 完成）或另设
      test-only helper，不得把该副作用算在 construct 上。生产构建无 construct，真实
      retained 的 runtime quarantine 始终归 `yudi_irs_execute()`。
  - **`test_constructed` 私有标记（test-build 宏保护）**：在
    `YUDI_IRS_TRUSTED_PLATFORM && YUDI_IRS_HOST_TEST_READINESS` 测试构建的 `IrsSlot`
    增加私有 `uint32_t test_constructed`（生产构建不定义/恒 0）。construct 成功后置
    `slot->test_constructed=1`；`yudi_irs_execute()` 在入口先清零
    `slot->test_constructed=0`（真实 execute 产生的 retained/unknown/partial binding
    永远不带该标记）；`yudi_irs_test_release_reset()` 也清零
    `slot->test_constructed=0`。`authorize()` 不清除它（仅写授权/seal）。
  - **`yudi_irs_revalidate()` 如何通过**：construct 后 `slot->binding` 与
    `out_binding` 逐字节一致且 seal 正确，因此步骤 2 `binding_validate()` 通过。
    test build 的 `yudi_irs_revalidate()` 在完成 seal/session/plan/topology/cmd-db/
    provider 重读校验后，**仅当 `slot->test_constructed==1` 且 constructed outcome
    属于上述 retained 类**时，才跳过 live `lease_current()`/`writers_current()` 检查
    并返回 `YUDI_IRS_OK`（因为 retained/quarantine 本就会使 live 检查失败，且测试目标
    是把 BLOCKED 路径送到步骤 5）。**不得只按 outcome 字段判定**：真实 `execute()`
    产生的 retained/unknown/partial binding 因 execute 已清零
    `test_constructed=0`，在 test build 也必须走 live lease/writers 检查，不得被
    误跳过；生产构建无 construct/test 分支，revalidate 始终强制 live 检查。
    gate 步骤 5 仍逐项检查 outcome 并返回 `GATE_ERR_BLOCKED`，这不是生产 fail-open。
  - **构造后负例**：未 execute 直接 construct → `YUDI_IRS_ERR_STATE`；execute 未
    emit/`binding_emitted==0` → `ERR_STATE`；execute 返回 `ERR_RETAINED` 但已 emit
    且 `binding_validate()==OK` → 允许继续 construct；execute 返回错误且未 emit →
    `ERR_STATE`；真实 execute 产生 retained 后不 construct 直接 revalidate →
    `test_constructed==0`，不得跳过 live 检查；construct 后再次 execute →
    `test_constructed` 被清零；reset 后 `test_constructed==0`；构造后篡改
    `out_binding` 任一字节（不改 `slot->binding`）→ `binding_validate()` `ERR_SEAL`；
    只改 `slot->binding` 不改 `out_binding` → `ERR_SEAL`；`fields` 提供与
    `slot->binding` 不一致的 lease/TCS/domain/drv/身份字段 → `ERR_SESSION`/`ERR_SEAL`；
    `fields` 试图伪造 `generation_changed` 与复制值不符 → `ERR_SEAL`/`ERR_INPUT`；
    `partial_seen=1` 但 `retained=0` 或非 retained tuple 传 `retained=1` 矛盾 →
    `ERR_INPUT`/`ERR_SEAL`；确定性 pre-write tuple 被误置 retained/quarantine →
    断言未置位；未调用 construct 直接伪造 partial binding → `ERR_SEAL`；生产构建调用
    `yudi_irs_test_binding_construct` 链接失败/符号不存在。
- `authorize()` 只校验 `yudi_irs_binding_validate()`（seal/source/session/与 slot
  逐字节一致）并只写 `slot->release_authorized=1` 与
  `slot->test_authorized_binding_seal = binding->binding_seal`，**不要求** binding 为
  complete/clean，也不修改 `slot->binding`、`slot->retained`、`slot->tcs_blocked`、
  `test_constructed` 或 `g_irs_blocked`；因此 partial/retained/cleanup 失败 binding
  也能通过 gate 步骤 2 的 `binding_validate()`、步骤 3 的 test-build revalidate 和
  步骤 4 的 `release_ready()`（test build 下仅当 `binding_seal` 等于已记录 seal 时
  返回 1），真正到达步骤 5 并由 gate 返回 `GATE_ERR_BLOCKED` +
  `BLOCK_DDR/CLEANUP/TRANSPORT/GENERATION`。`reset()` 清零
  `slot->release_authorized`、`slot->test_authorized_binding_seal` 和
  `slot->test_constructed`，但**不清除** `slot->retained`、`slot->tcs_blocked`、
  `g_irs_blocked`/TCS quarantine；独立 clean 用例须使用新的 source/slot。生产构建
  没有该符号、`release_ready()` 恒 0。
- `authorize()` 不替代 gate 步骤 5：即使 binding 在 test build 通过 readiness，gate
  仍逐项检查 `submission/transport/cleanup/ddr/retained/partial/generation_changed`，
  任一不满足必须 `GATE_ERR_BLOCKED`，不得进入低层写路径。
- 该 seam 只是 host 状态机可达性钩子，不是生产授权：`authenticated` 仍为 0，
  `host_only` 仍为 1（fake backend），不得声称真实 RPMH/硬件证据；生产构建没有
  该符号、`release_ready()` 仍恒 0。
- 矩阵中**未标 `seam`** 的用例（缺失/过期/错误 receipt）在步骤 2–4 即失败，不启用
  seam；标 `B（host，seam）` 的步骤 5–9 用例才在 test build 启用 seam，并在测试
  名称/日志中显式标注 `host-test-readiness`。
- test build 下 gate 步骤 5 允许 `YUDI_IRS_BACKEND_FAKE_HOST` + `host_only==1`；
  生产构建无此分支，fake backend 一律拒绝。

| 阶段 | 类别 | 用例 | 预期 |
| --- | --- | --- | --- |
| B（host） | 缺失 receipt | `icc_expected`/`icc_binding` 为 NULL；或非 NULL 但空 binding/未 `yudi_irs_execute()`；只给 GMU local binding | NULL → `GATE_ERR_INPUT`（`BLOCK_ABI`）；非 NULL 空/未 execute → `GATE_ERR_ICC_SEAL`（`BLOCK_ABI`/`BLOCK_SESSION`）；`cm3_release_attempted=0`；低层调用 0 次 |
| B（host） | 过期 receipt | lease 过期/`now>=expires_at`/`expires_at==0`/`UINT64_MAX`、非 HELD；`minimum_read_sequence` 缺失/为 0/被篡改；read sequence 重复或回退、`binding.read_sequence < expected.minimum_read_sequence`、boot generation 变化 | `minimum_read_sequence` 缺失/0/篡改 → expected 校验失败 → `GATE_ERR_ICC_SEAL`（`BLOCK_ABI`）；过期/非 HELD → `GATE_ERR_ICC_NOT_READY`（`BLOCK_WRITERS`）；sequence 回退/小于 minimum、ledger/observed generation 不一致 → `GATE_ERR_MAPPING`（`BLOCK_GENERATION`）；**boot generation/UUID 变化 → `ERR_SESSION` → `GATE_ERR_ICC_SEAL`（`BLOCK_SESSION`）**；低层 0 次 |
| B（host） | 错误 receipt | 篡改 expected/binding 任一字段、错误 seal、跨 source/slot/cookie、错误 TCS/DRV/session、provider 重读 hash/revision/commands 不一致 | `GATE_ERR_ICC_SEAL` 或 `GATE_ERR_MAPPING`；低层 0 次 |
| B（host，seam） | stale generation | validate 后 ledger/topology/lease/boot generation 变化；发送后 generation 变化；writer snapshot 变化 | boot session/generation 变化 → `ERR_SESSION` → `GATE_ERR_ICC_SEAL`（`BLOCK_SESSION`）；ledger/topology/lease generation → `GATE_ERR_MAPPING`/`GATE_ERR_ICC_NOT_READY`；发送后 retained → `GATE_ERR_BLOCKED`；不得重试 |
| B（host，seam） | 双权威 | 调用方自填 `YudiGmuReleaseExpected`/`YudiGmuReleaseEvidence`；同时伪造 GMU receipt 与 ICC seal；GMU local binding 单独存在；把旧 `YudiGmuEvidenceBinding` 内存强转为 local binding | 全部拒绝；旧 binding 由运行时 magic/version/state/receipt 校验拒绝（C 无类型安全）；证明 GMU seal 不能替代 ICC 校验；低层 0 次；`cm3_release_attempted=0` |
| B（host，seam） | 字段映射冲突 | `session_id` 派生不一致；`owner_epoch=0`/缺失/与 lease 不符；32→64 revision 高位非零；DDR PENDING/TIMEOUT 无 raw 证据；未知错误码；缺 cmd-db/plan hash；`minimum_read_sequence` 为 0/被篡改 | 0/篡改 → `GATE_ERR_ICC_SEAL`（`BLOCK_ABI`）；`binding.read_sequence < minimum` → `GATE_ERR_MAPPING`（`BLOCK_GENERATION`）；其余 `GATE_ERR_MAPPING`/`GATE_ERR_ICC_NOT_READY`/`BLOCK_GENERATION`/`BLOCK_WRITERS`；不得按数值巧合或常量补缺 |
| B（host，seam） | 本地稳定字段/sequence 分离 | 旧 `gmu_local_raw` 与 fresh `local_collect` 的 mask/expected/observed/firmware/memory 稳定字段相同、仅 direct `read_sequence` 严格递增；对比 stable 字段改动；对比 sequence 相等/回退/≤floor（binding baseline/pre-collect 快照/ICC binding）/批内非递增/collector 未推进到 max/32 位截断 | 仅 sequence 递增 → local 校验通过（仍须过 ICC gate）；stable 字段不一致 → `GATE_ERR_LOCAL`（`BLOCK_ABI`）；sequence 违规 → `GATE_ERR_MAPPING`（`BLOCK_GENERATION`） |
| B（host，seam） | partial/retained | 先用同一 source/runtime/writers execute，满足 `execute_finished==1 && binding_emitted==1 && binding_validate()==OK`（允许 execute 返回 `ERR_RETAINED` 但已 emit）；再用 `yudi_irs_test_binding_construct()` 从 `slot->binding` 逐字段复制并覆盖 retained 类 outcome 为 `PARTIAL`/`RETAINED`/`UNKNOWN`/cleanup 失败/`partial_seen=1`/`retained=1`（写回 `slot->binding`、`binding_emitted=1`、`execute_finished=1`、`test_constructed=1`，并置 `slot->retained=1`、`slot->tcs_blocked=1`、`irs_block_tcs`）；`authorize()` 后走步骤 5；另测 GMU collector poison；`reset()` 后确认 quarantine 仍保持、`test_constructed` 清零 | 步骤 2 `binding_validate()`、步骤 3 test-build `revalidate()`（仅 `test_constructed==1` 且 retained 类 outcome 跳过 live lease/writers）与步骤 4 `release_ready()` 均通过，随后步骤 5 gate 返回 `GATE_ERR_BLOCKED`（`BLOCK_DDR/CLEANUP/TRANSPORT/GENERATION`）；poison → `GATE_ERR_LOCAL`；TCS quarantine 在 authorize/reset 后仍保持；同一/新 ticket 不得重试；低层 0 次 |
| B（host，seam） | seam 构造/写回负例 | 未 execute 直接 construct；execute 未 emit；execute 返回 `ERR_RETAINED` 但已 emit/validate OK 后 construct；真实 execute 产生 retained 后不 construct 直接 revalidate；construct 后再次 execute；reset 后检查 `test_constructed`；construct 后篡改 `out_binding`/只改 `slot->binding`；`fields` 注入与 `slot->binding` 不一致的 lease/TCS/domain/drv/身份字段；`fields->generation_changed` 与复制 `generation_before/after` 推导不一致；确定性 pre-write `NOT_SUBMITTED` tuple 被误置 retained/quarantine；`partial_seen=1` 但 `retained=0`；未 construct 直接伪造 partial binding | 未 execute/未 emit → `ERR_STATE`；`ERR_RETAINED`+已 emit+validate OK → 允许；真实 execute retained（`test_constructed==0`）revalidate 不得跳过 live 检查；再次 execute/reset 后 `test_constructed==0`；篡改 → `ERR_SEAL` → `GATE_ERR_ICC_SEAL`；fields 不一致 → `ERR_SESSION`/`ERR_SEAL`；generation 不一致 → `ERR_SEAL`/`ERR_INPUT`；pre-write tuple 不置 retained/quarantine；矛盾 tuple → `ERR_INPUT`/`ERR_SEAL`；未 construct → `ERR_SEAL`；均低层 0 次、`cm3_release_attempted=0`；生产构建无 construct 符号 |
| B（host，seam） | 同源 session | `memory_session` 与 boot 快照同一来源/同一 UUID；`memory_session` 回调失败/全零/不同 UUID；source id 缺失或相等 | `GATE_ERR_LOCAL`（`BLOCK_SESSION`）；`expected_session_valid=0`、`session_match=0`；不得伪造 UUID |
| B（host，seam） | `commit_report` 前置 | GMU local sources 无 commit 回调/快照且 `YudiGmuReleaseEvidence` 无 `commit` 成员；旧 `commit_report` 回调在 `YudiGmuEvidenceSources`（`yudi_gmu_evidence_source.h:205-216`），`YudiGmuEvidenceBinding`（`:225-241`）无此成员；测试尝试把旧 `YudiGmuEvidenceSources.commit_report` 接入或把旧 `YudiGmuEvidenceBinding` 作为 local binding 传入；ICC 现有 `transport_state/ddr_state/cleanup_state` 与 `submission` 分别为 deterministic pre-write `NOT_SUBMITTED(1)`/`UNKNOWN(0)`/`SUBMITTED(2)` | 旧 sources 回调不接入 gate；旧 binding 由 local binding 运行时 magic/version/state/receipt 拒绝（不是靠不存在的 commit 字段）；真实 transport 前 `NOT_SUBMITTED(1)` 只映射未提交/未运行，`UNKNOWN(0)` 按可能已写 → `GATE_ERR_BLOCKED`/`BLOCK_TRANSPORT`、quarantine、禁止重试；`SUBMITTED(2)` 或非预期状态 → `GATE_ERR_BLOCKED`/`BLOCK_DDR/TRANSPORT/CLEANUP`；`CMD_STATUS=COMPLETE` 不产生 DDR 完成 |
| B（host，seam） | ticket 状态机 | 同一 ticket 二次 `start_checked`；`prepare`/`check` 失败后重用；`check` 后直接 start 与乱序；低层返回写前/写后失败 | 非法状态返回 `GATE_ERR_TICKET`，低层 0 次；写前失败 `FAILED_PRE_WRITE` 且 `cm3_release_attempted=0`；写后失败 `FAILED_POST_WRITE` 且保留 attempted=1/poison；不可复用 |
| B（host，seam） | 低层直调 | 绕过 gated 入口直接以自填 `want/ev` 调用 `yudi_gmu_start_stage31()` | 静态/符号/测试门捕获；生产路径禁止；当前不修改代码，Phase B 实现门 |
| B（host，seam） | stage31/32 边界 | stage31 路径出现 `hfi_ready`/`hfi_status_valid`/`HFI*`/`hfi_ctrl_init!=0`；stage32 尝试消费 stage31 ICC receipt | 拒绝/零输出；stage32 单独设计，不复用 stage31 receipt |
| A（现有回归） | 回归 | 现有 `run-icc-release-tests.sh`、`run-gmu-tests.sh`（`UNIXNU` 门之前）、`run-exec-tests.sh`、arm64 对象门 | 保持通过；不新增 stage31/32 候选、不放宽 gate/eligibility |

## 5. 阶段 A/B/C 授权边界

| 阶段 | 允许内容 | 明确禁止 | 授权 |
| --- | --- | --- | --- |
| **阶段 A（当前任务仅文档）** | 只做 host 文档/合同/负例设计；后续可在协调者派发的 test-only host 任务中增加负例/静态门设计 | **不接 XNU**；**不碰硬件**；不写 CM3/RPMh/DDR/SMMU；不改 `YudiGpuClockProbe.cpp`、`yudi_gmu.c/.h`、`yudi_cx_power.*`、probe、archive、构建脚本、boot-arg、pin、DTS/board；不生成 stage31/32 候选；不执行设备操作；**Phase A 不存在/不实现 §2 gate API** | 当前任务仅授权 Phase 0 文档；阶段 A 后续实现需协调者按所有权另行派发 |
| **阶段 B（需用户单独授权）** | S0/S1 在各自所有权内实现 `yudi_irs_revalidate`（仅从私有 slot 取 provider，先查 `provider_attached`）、local-only binding/collector、gated API、字段映射/负例和 host 合同；可新增 §4.1 test-only binding construct/readiness seam（仅 host 测试构建，生产无符号）；仍保持生产 stage31 不可达、`release_ready=0`、`commit_report=NOT_RUN` | 不接 XNU/不碰硬件/不改 AdrenoMetal pin；不得用 fake 生产 `COMPLETE`；不得改变 eligibility/stage gate；不得绕过 `-147`；生产构建不得定义 `YUDI_IRS_HOST_TEST_READINESS` | **必须用户单独授权**；S4 复核 |
| **阶段 C（需用户单独授权 + 设备授权）** | 真实 RPMh transport、lease purpose 路径、真实 provider、XNU/probe 接线、stage31/32 候选和真机验证；由 S0/集成统一改共享探针/构建脚本/clock 测试 | 未经 S4 独立复核不得改变 eligibility/stage gate；无真实 transport 前 `commit_report` 不得离开 `NOT_RUN`；不得改 AdrenoMetal pin；不得执行未授权的 fastboot/adb/刷机/启动/日志读取 | **必须用户单独授权**；真实设备操作每次另行授权；S4 独立取证 |

**本文件不授权阶段 B/C，也不授权任何硬件操作或候选生成。**

## 6. S4 3 Minor 关闭清单（v7）与未闭合 open 项

### 6.1 S4 Minor 关闭清单（Phase 0 v7 文档层）

| 项 | 问题摘要 | Phase 0 v7 动作 | 文档状态 | 代码状态 |
| --- | --- | --- | --- | --- |
| Minor-1：`test_constructed` 私有标记 | revalidate 跳过 live lease/writers 不能只按 blocked outcome 判定，否则 test build 真实 execute 的 retained/unknown/partial 也会命中 | §4.1 增加仅 `YUDI_IRS_TRUSTED_PLATFORM && YUDI_IRS_HOST_TEST_READINESS` 构建存在的私有 `slot->test_constructed`：construct 置 1，`yudi_irs_execute()` 入口清零、`reset()` 清零；revalidate 仅当 `test_constructed==1` 且 retained 类 outcome 才跳过 live 检查；真实 execute retained（标记 0）不得跳过；gate 步骤 5 仍返回 `GATE_ERR_BLOCKED`，非生产 fail-open | 已关闭 | 未关闭：Phase B 实现 test-only 标记与负例 |
| Minor-2：construct quarantine 条件与 classify 对齐 | 用 `transport/ddr/cleanup != COMPLETE` 触发 retained/quarantine 会误伤确定性 pre-write `NOT_SUBMITTED`；且 construct 未调用 `yudi_il_runtime_quarantine_tcs` | §4.1 按 `classify()` 精确列出两种不置 retained/quarantine 的情况（确定性 pre-write `NOT_SUBMITTED(1)` + `NOT_RUN/REJECTED/NOT_RUN`；clean `SUBMITTED` complete），其余 outcome 必须 `retained=1` 才置 `slot->retained/tcs_blocked` 与 `irs_block_tcs`；明确 construct 无 runtime 入参、不调用 `yudi_il_runtime_quarantine_tcs`，runtime 侧 quarantine 归 `yudi_irs_execute()` retained 路径；补 pre-write/矛盾 tuple 负例 | 已关闭 | 未关闭：Phase B 实现 construct 条件与测试 |
| Minor-3：execute 前置表述 | `generation_changed=1` 时 classify 置 `retained=1`、execute 返回 `YUDI_IRS_ERR_RETAINED`（非 OK）；旧文“execute 失败→ERR_STATE”有歧义 | §4.1 前置改为 `execute_finished==1 && binding_emitted==1 && binding_validate()==OK`，明确允许 execute 返回 `ERR_RETAINED` 但已 emit；仅未 execute/未 emit/校验失败才 `ERR_STATE`/`ERR_SEAL`；矩阵负例同步 | 已关闭 | 无需代码改动 |

> 上述“已关闭”仅指 Phase 0 设计冻结，不代表实现完成或已获硬件证据；不得把本文
> 当作 stage31 放行依据。

### 6.2 仍未闭合的 open 项

1. **S0 真实生产者缺失**：`owner_epoch`、writer census epoch、ICC writer 状态、
   topology/cmd-db 真实 revision/bytes、ledger 实例与真实 provider、lease purpose
   `YUDI_IL_PURPOSE_ICC_TRANSPORT_EVIDENCE`（当前 `-147`）均未实现；真实 RPMh
   transport 不存在，`yudi_irs_release_ready()` 恒 0。
2. **ICC receipt 原始 outcome 缺口**：是否给 `YudiIccReleaseExpected/Binding` 增加
   raw `submitted/completed/timed_out/cleanup_rc` 及 `PENDING/TIMEOUT` 显式字段，
   还是只做单向状态映射；需 S0/S1/S4 决定，真实 transport 前 `commit_report` 保持
   `NOT_RUN`。
3. **GMU ABI 缺口**：`YudiGmuReleaseExpected` 只有 5 个字段，缺 `cmd_db_revision`、
   `cmd_db_hash`、`plan_hash`；是否扩展结构或仅携带 ICC receipt 引用，以及
   `gmu31-v1` 日志兼容性，需 S1/S0/S4 决定。
4. **`session_id` 派生与独立 session**：FNV1a64 `"gmu31-boot"`（非标准 offset）是
   非加密投影；是否在 GMU 记录保留 16B token、`memory_session` 独立 token 的
   S2/集成来源与同源判定，仍需确认。
5. **writer/lease 语义**：`other_writers_state=PRESENT` 与 GMU
   `registered/unregistered/epoch` 的对应、per-writer lock/DRV 是否进入共享
   snapshot、`owner_epoch` 的精确语义，需 S0/S4 裁决。
6. **DIRECT/PDC-AOP**：GBIF halt/clock reset/SMMU 的 mask/expected 需真实硬件
   证据；PDC 读回不能推导 AOP mailbox；是否拆分 `PDC_AOP` kind 及由谁提供真实
   AOP 证据，需 S0/S2/协调者/S4 决定。
7. **firmware/memory_session 共享探针**：`Stage22Session`、`YudiSmmuMemoryIo` 的
   `barrier_done`、独立 boot token、`owned` 快照涉及 `YudiGpuClockProbe.cpp`
   跨线文件；需 S1/S2/集成协调者与用户批准，且不得改变 S2 retain/release 语义。
8. **boot generation 的 XNU 符号**：需在本地 UniXNU 树确认真实 boot 级代次符号，
   不得猜测符号或用常量 1。
9. **stage32/HFI 关系**：ICC receipt 目前只定义 stage31；stage32 是否/如何消费
   ICC receipt 未定义，需 S1/S4/协调者单独设计，不能复用 stage31 放行。
10. **`yudi_irs_revalidate` 的 trusted-build ABI 与 test seam**：该 helper 与
    `YUDI_IRS_HOST_TEST_READINESS` seam 当前不存在，Phase B 由 S0 实现；普通构建无
    provider attach 符号，重读失败必须 fail-closed；生产 archive 不得定义 test seam，
    且需符号门确认 `yudi_irs_test_binding_construct`/`yudi_irs_test_release_*` 不在
    生产对象中；两者都不是硬件 attestation。
11. **当前 `yudi_gmu31_run()` 迁移**：其 `yudi_ges_bind/collect` 仍自行派生
    expected 并传给 `release_check`/`start_stage31`；Phase 0 未改代码，Phase B
    必须改为消费 ICC receipt，并保证其不能被当作生产放行入口。
12. **真实设备与独立取证**：真实 RPMh/ARC transport、XNU 接线、stage31/32 候选、
    真机日志与 S4 独立复核均未开始；所有设备操作需用户逐次授权。
13. **信任边界接受**：ICC 私有 secret 是确定性纵深防御、trusted provider 宏是
    集成/API 门控而非硬件 attestation；GMU receipt 是公开 FNV（非标准 offset）；
    handle 是 bearer capability；静态状态无内部锁。S4 需接受这些边界，且不得将其
    表述为硬件根信任。

## 7. 明确禁止项

- 不实现桥接；不改 `yudi_icc_release_source.*`、`yudi_gmu_evidence_source.*`、
  `yudi_gmu.*`、`YudiGpuClockProbe.cpp`、probe、archive、构建脚本、pin、DTS/board。
- 不改变 stage31 gate/eligibility，不生成 stage31/32 候选，不执行设备操作。
- 不用 fake/常量/全零通配/自比补齐缺失生产者，不把软件 receipt 当硬件认证，
  不把 TCS `CMD_STATUS COMPLETE` 或本地 cleanup 当全局 RSC/DDR 完成。
