# HostImport 吸收方案与验收矩阵（纯文档）

- 任务线：S3 Metal/IOGPU
- 仓库基线：`route30-baseline` @ `e7376616e70d1fe088a3a5747d7bc7743971e352`（历史引用，该分支已退役）；当前复核基线：`main @ 45d8d67d32c8f57dd6426069c3620170c299bdef`
- 分支：`agent/s3-hostimport-absorb`
- 日期：2026-12-18
- 上游对照：`nagatoquin33/UniXNU-diting` @ `8451e9de61c5eb6144bcb888609bff5a5efc34d6`（iPadOS 18.7.10 / 22H374）
- 目标平台：yudi，iPadOS 17.7.11 / 21H461，`Adreno740` ABI2
- 状态：**方案与验收矩阵，未实施；语义 B 仍待唯一跨 owner 批准。**
- 本任务范围：只新增本文档。未修改 `AdrenoMetal` pin/patch、未修改任何生产代码、未修改 `Adreno740`、未合并、未执行设备操作。

## 0. 证据等级与结论先行

| 等级 | 含义 | 本文使用 |
| --- | --- | --- |
| E1 | 仓库内可读的既有报告、静态断言或派生结果 | `metal/reports/21h461-iogpu-abi.md`、`metal/reports/missing-selectors-structures.md`、`metal/reports/run-results.txt`、`metal/tests/check_abi_contract.py` |
| E2 | 以前运行时采集但原始输入当前不在本工作树的记录 | IOGPU provider/user-client/start 的 736/215、304/189 等既往记录 |
| D | 上游 diting 固定提交的源码阅读 | 仅用于说明行为模式与反例，不作为 yudi 硬件证据 |
| E4 | 硬件执行或真机运行 | 无。本文不产生任何硬件执行结论 |

结论先行：

1. diting 的可吸收点只有一个：**由持有调用任务上下文的外部方法 wrapper 调用核心 `importBo`，而不是让无 task 的核心 `dispatch` 假装支持导入**。diting 的具体实现、ABI、Metal 插件与平台数据均不可照搬。
2. diting 同时提供了一个必须避免的反例：核心 `query()` 无条件置 `HostImport`，而核心 `dispatch` 的 `BoImport` 仍返回 unsupported；mailbox 与独立 service 因此会在 Query 中宣称自己无法兑现的能力。
3. yudi 应采用**语义 B**：`NativeAdrenoParamsHostImport` 表示“**当前这条外部方法连接可以为调用它的 task 执行 BoImport**”，并按入口能力声明。核心、mailbox、独立 service 默认清零；只有真正实现了 task-bearing BoImport 路径的 wrapper 在成功的 Query 回复上置位。
4. 语义 B 仍需 `Adreno740`/集成 owner 明确批准；本文不构成批准，也不修改组件 pin 或生产代码。

## 1. diting 行为核对（固定提交与行号）

以下只记录上游行为事实，不复制其源码或注释。引用格式为 `nagatoquin33/UniXNU-diting@8451e9de61c5eb6144bcb888609bff5a5efc34d6:<路径>:<行>`。

### 1.1 wrapper 的 BoImport 路径

- `drivers/DitingAdreno/submit/NativeAdrenoPublish.cpp:695-712`：AGX 外部方法 wrapper 在方法号为 BoImport（16）时，先检查输入/输出记录尺寸（697-698），再在连接存活且未关闭时调用核心 `importBo`，并把 `current_task()` 作为调用任务传入（704）；成功后才写回输出记录（710）。
- `drivers/DitingAdreno/submit/NativeAdrenoPublish.cpp:729-749`：外部方法分派表为 BoImport 声明了记录尺寸（745），因此该 selector 可以到达上面的 wrapper 分支。
- 同文件 `713` 的兜底路径才是 `runCore`；`537-651` 的 `runCore` 内部没有为 16 提供 task 导入实现。

这说明 diting 的“可导入”来自 **wrapper 的调用上下文与显式 `current_task()`**，不是核心 `dispatch` 自动具备的能力。

### 1.2 核心 dispatch 无 task 时拒绝

- `drivers/DitingAdreno/submit/NativeAdrenoUserClient.h:113-115`：核心 `importBo` 的接口说明限定它由 IOKit wrapper 携带调用任务调用；核心 `dispatch` 因没有 task 而拒绝 BoImport，kernel mailbox 不能导入。
- `drivers/DitingAdreno/submit/NativeAdrenoUserClient.cpp:629-631`：核心 `dispatch` 的 BoImport case 直接返回 `kIOReturnUnsupported`。
- 同文件 `244-276`：真正的 `importBo` 会校验 task 非空、地址/大小/页对齐，调用底层 `importTask` 固定调用者页面，发布 handle；它不做 GPU 映射、提交或执行。这与“Query 标志只描述导入入口能力”的边界一致。

### 1.3 Query 无条件置 HostImport 的矛盾

- `drivers/DitingAdreno/submit/NativeAdrenoUserClient.cpp:174-183`：核心 `query()` 在 `open_` 成功后直接构造 flags，并在 `181` 无条件包含 `NativeAdrenoParamsHostImport`；没有入口类别、连接类型、task 或 wrapper 能力判断。
- 该 `query()` 同时被核心 `dispatch` 的 Query case（同文件 `615-620`）和所有经核心的入口调用。

由此形成三个不一致：

| 入口 | Query 宣称 HostImport | 实际 selector 16 | 证据 |
| --- | --- | --- | --- |
| AGX wrapper（direct 或 tunnel） | 是（核心 query 无条件置位） | 是（wrapper 在 `NativeAdrenoPublish.cpp:695-712` 特判并带 `current_task()`） | D；能力与声明恰好一致，但不是因为核心 query 正确 |
| mailbox | 是（核心 query 无条件置位） | 否（`NativeAdrenoPublish.cpp:217-246` 的轮询器在 `236` 直接调用 `runCore`，绕过 wrapper 的 16 特判，落到核心 `dispatch` 的 unsupported） | D |
| 独立 `NativeAdrenoGpuClient` | 是（其 action 在 `NativeAdrenoService.cpp:583-594` 调用 `core_->dispatch`，Query 仍走核心无条件 query） | 否（同文件 `595-618` 的外部方法表只有 1..14，`615` 对超出范围的 selector 直接返回 unsupported，16 不会进入 action） | D |

补充：diting 还有一个独立的 `DitingAdrenoUserClient` 包装（`drivers/DitingAdreno/DitingAdrenoClient.cpp:195-198` 在 dispatch 前特判 16 并用保存的 owner task 调 `importBo`，`206` 再走 `core->dispatch`）。它同样没有在 Query 回复上覆盖能力位，因此只要 Query 走核心 dispatch，就仍然存在“声明来自核心无条件置位、能力来自 wrapper 特判”的错位。可吸收的是 wrapper 持任务导入的模式；**不能把 diting 的 Query 实现当作正确样板**。

### 1.4 diting 结论

- 可吸收：task-bearing wrapper 负责取得调用任务、校验参数、调用核心 `importBo`；核心 `dispatch` 保持无 task 时拒绝；导入与映射/提交解耦。
- 必须修正：能力声明必须由实际持有入口上下文的层回答；核心 `query()` 不能代替入口回答；Query 与同一入口的 selector 16 行为必须一致。

## 2. 与 yudi `Adreno740` ABI2 / 21H461 的对比

yudi 的固定源码不在本设备仓内；下表只引用本仓库既有报告与检查器已经固定的 E1/E2 事实。实现前必须重新对照 `Adreno740` 实际 pin 的头文件与源码行，不能把 diting 的结构或方法号带入。

| 维度 | yudi（21H461 / `Adreno740` ABI2） | diting（22H374 / ABI1） | 对本方案的影响 |
| --- | --- | --- | --- |
| OS 构建 | iPadOS 17.7.11 / 21H461（`porting.toml`、`21h461-iogpu-abi.md`） | iPadOS 18.7.10 / 22H374（`DitingMetalPlugin.mm:73-81` 的 guest 构建检查；`proprietary-files.txt:1` 的 OS 声明） | IOGPU/Metal/QuartzCore 元数据不可互用；21H461 需独立取证 |
| Adreno wire ABI 版本 | ABI2（`run-results.txt` 的 `abi-layout`：`version=2`；`metal/patches/adreno-metal-yudi-a730.patch:720` 的 fake transport 测试断言 `NativeAdrenoAbiVersion == 2`） | ABI1（`NativeAdrenoABI.h:14`） | 不可直接移植 diting 的记录或方法编号 |
| 方法枚举 | 1..18 连续：Query、BoAlloc、BoMap、BoFree、Submit、WaitFence、GetTimestamp、GetStatus、SetMetadata、GetMetadata、CreateQueue、CloseQueue、BoCpuMap、BoCpuUnmap、GetDeviceInfo(15)、BoImport(16)、SetPriority(17)、Note(18)（`check_abi_contract.py` 的 `NAMES`/`EXPECTED`） | 1..20：15 GetDeviceInfo、16 BoImport、17 SubmitBatch、18 SetPriority、19 SyncHostRange、20 SyncHostBatch（`NativeAdrenoABI.h:18-37`，Query=1 在 `18`、SyncHostBatch=20 在 `37`） | diting 的 17/18 不是 yudi 的 17/18；diting 的 SubmitBatch/SyncHost 记录与 yudi ABI2 不一一对应 |
| 记录尺寸 | Params 24 B、DeviceInfo 64 B、Submit 3104 B（128 buffers）、Metadata 80 B（`run-results.txt`、`check_abi_contract.py`） | Params 24 B、DeviceInfo 64 B、Submit 416 B（16 buffers）、SubmitBatch 3104 B（128 buffers）、Metadata 80 B（`NativeAdrenoABI.h:182-200`，Metadata 断言在 `196`） | 即使部分尺寸巧合一致，也不能据此复用 diting 的 Submit/扩展方法 |
| Query 实现 | 核心 `query()` 每次无条件置 `NativeAdrenoParamsHostImport`（`missing-selectors-structures.md` §3.5.2；`NativeAdrenoUserClient.cpp:204-213`） | 同样在 `NativeAdrenoUserClient.cpp:174-183` 无条件置位（`181`） | 两者都有同一类矛盾；diting 不是修复范例 |
| 核心 dispatch 16 | `NativeAdrenoUserClient::dispatch` 显式返回 `kIOReturnUnsupported`（`missing-selectors-structures.md` §3.5.1；`NativeAdrenoUserClient.cpp:570-571,595-597`） | 同 `NativeAdrenoUserClient.cpp:629-631` | 核心层都不能把 size 表存在当成支持 |
| AGX wrapper 16 | `NativeAdrenoPublish.cpp:1089-1106,1144-1158` 在 `runTimed` 特判并调用 `core_->importBo(request,current_task(),reply)`；Publish 表 18 项（`run-results.txt`） | `NativeAdrenoPublish.cpp:695-712`，表 20 项（`745`） | yudi 可以沿用“wrapper 持 task 导入”的语义模式，但必须按 ABI2 的 18 项表与记录尺寸实现和验证 |
| mailbox | 直接调用 `runCore`，绕过 wrapper 特判，落到核心 dispatch unsupported（`missing-selectors-structures.md` §3.5.1） | `NativeAdrenoPublish.cpp:217-246`，`236` 调 `runCore` | mailbox 无 task，应声明不支持并拒绝 16 |
| 独立 service/client | `NativeAdrenoGpuClient` 外部表只有 1..14，15/16 在范围检查处拒绝；Query 仍由同一核心 `query()` 无条件置位（`missing-selectors-structures.md` §3.5.1） | `NativeAdrenoService.cpp:595-618`，表 14 项，`615` 拒绝超范围；`action` 调 `core_->dispatch`（`591-593`） | 独立 client 有 `task_` 字段（yudi 报告记录 `NativeAdrenoService.cpp:557-581`；diting `561-567`）但未用于导入；不能只改 flag |
| hostsim | `tests/hostsim/host_gpu_service.cpp:141-151` 在 `client.dispatch` 前特判 16 并调 `importBo`，与 AGX wrapper 类似；不是直连路径证据 | 不涉及 | hostsim 需显式选择“模拟支持入口/不支持入口”两组 Query profile |
| Turnip 消费 | Query 后以 `NativeAdrenoParamsHostImport` 决定 `has_host_import`，进而控制 `EXT_external_memory_host`/`darwin_bo_init_host`（`missing-selectors-structures.md` §3.5.2） | diting 的消费链不在本方案吸收范围 | 标志必须按入口如实回答；不得把 `has_host_import` 当成 IOSurface/呈现已验证 |
| IOGPU/Metal ABI | IOGPU provider 736 B/215 项、user client 304 B/189 项、start 槽 86、shared descriptor 槽 170、device factory 槽 189、首个必需回调槽 195（`21h461-iogpu-abi.md`，E1/E2 metadata-only） | `_MTLDevice` 528 B（20G81）或 600 B（22H374）；`DitingMetalAbi.h:8-36`；`DitingMetalPlugin.mm:73-81,96-103` 针对 22H374/20G81 | yudi 的 21H461 `_MTLDevice` 尺寸/selector 未固定，必须另取证据；不得用 600/528 或 22H374 插件结构 |

### 2.1 yudi 当前能力缺口（已有报告结论）

- 核心 `query()` 无条件声明 `HostImport`；核心 `dispatch(16)` 显式 unsupported；两者不一致。
- AGX wrapper 已实现 16 的 task-bearing 导入；direct selector 与 tunnel 都经过 wrapper。
- mailbox 与独立 `NativeAdrenoGpuClient` 不能执行 16，但共享核心 `query()` 仍会回答支持。
- `AdrenoMetal` 固定组件没有 Query 实现或入口选择逻辑；真正 Query 在共享 `Adreno740`，Turnip 消费在 `UniXNU/patches/mesa`。
- 这些结论是静态/既往记录，不是 yudi 上已启动 GPU 或导入成功的证据。

## 3. 语义 B 与入口能力规则

### 3.1 语义 B 的精确定义

`NativeAdrenoParamsHostImport == 1` 当且仅当：

1. Query 是通过一条 IOKit 外部方法连接发出的；
2. 该连接具备调用者 task 上下文，并且其外部方法入口已实现 BoImport 分支，能够把该 task 传给核心 `importBo`；
3. 该连接当前处于可导入状态（已 open、存活、未关闭/未进入拒绝状态），且该入口的策略允许当前调用者执行导入；
4. 该方法在进入核心 `dispatch` 前有明确的 task-bearing 处理，不会落入“无 task 的 dispatch 显式拒绝”路径。

它同时明确**不表示**：

- 不表示核心 `dispatch(16)` 已实现或无 task 路径可用；
- 不表示当前进程/所有进程、所有资源或每一次调用都必然成功（参数错误、页对齐/大小、pin 失败、资源耗尽、权限/策略拒绝仍可失败）；
- 不表示 GPU 映射、提交、执行、IOSurface 互操作、Metal 渲染或呈现已完成或已验证；
- 不表示 mailbox、独立 service 或 kernel client 自动具备同样的导入能力。

### 3.2 按入口能力声明 HostImport

| 入口 | Query 回复中的 HostImport | selector 16 行为 | 规则 |
| --- | --- | --- | --- |
| 核心 `NativeAdrenoUserClient::query()` | 默认 0（不再无条件置位） | 核心 `dispatch(16)` 保持显式拒绝 | 核心只回答核心自身可独立保证的 flags；不猜测 task 或入口 |
| AGX wrapper（direct selector 与 `{NTNL,1}` tunnel） | 成功的 Query 回复上置 1（仅限满足 3.1 的连接） | 进入 wrapper 的 16 特判，校验后以 `current_task()` 调 `importBo` | direct 与 tunnel 都到达同一 `runTimed` 路径，能力相同；失败/未 open/关闭中的连接不会得到成功 Query |
| AGX handoff-only / kernel client | 按 owner 决定；默认不得假定支持 | 若策略排除则拒绝；若允许则必须同样满足 3.1 | handoff-only 若无法到达成功 Query 则不会置位；kernel client 是否允许导入需 owner 单独确认并测试 |
| mailbox | 0 | 经 `runCore` 落到核心 `dispatch(16)` 拒绝 | 轮询器没有调用者 task；不得因为共享核心 query 而置位 |
| 独立 `NativeAdrenoGpuClient` / `NativeAdrenoGpuService` | 0（保持清零） | 当前 1..14 表在范围检查处拒绝 16 | 不能只改 Query flag；若要支持，必须另案增加 selector 16 分支并用其保存的 `task_` 调 `importBo`，再同步 Query 与表项 |
| hostsim | 按其模拟的入口显式选择：模拟 AGX-like 支持入口则置 1；模拟 core/mailbox/直连不支持入口则置 0 | 对应支持/拒绝 | fake 只验证能力位与拒绝路径，不伪造完整 IOSurface 导入 |
| 任何未来 wrapper（含 DitingAdrenoClient 风格包装） | 由该 wrapper 的 Query 后处理回答 | 由该 wrapper 的 16 分支回答 | 拦截 16 的 wrapper 必须同时覆盖 Query；不拦截 16 的入口不得置位 |

### 3.3 Query 与 dispatch 一致性的硬要求

1. **同一入口一致性**：对任意连接，`Query` 返回 `HostImport=1` 时，同一连接的 selector 16 必须可达且有实现；不得出现“Query 置位、16 必然 unsupported/被表范围拒绝”。
2. **反向一致性**：`Query` 返回 `HostImport=0` 时，该连接不得通过 selector 16 成功导入；不得“隐藏能力却仍执行导入”。
3. **核心默认清零**：核心 `query()` 不无条件加入该位；核心 `dispatch(16)` 保持拒绝，直到未来另案把 task 策略引入核心并同时改 dispatch/Query。
4. **唯一回答层**：能力位由实际处理外部方法的 wrapper 在成功 Query 后覆盖；核心不猜测入口，mailbox/直连不继承 wrapper 的能力。
5. **成功后才置位**：wrapper 只在核心 Query 成功后设置能力位；参数/版本/打开状态失败时不返回成功 flags。
6. **尺寸表不等于能力**：`inputSize/outputSize` 或 Publish 表包含 16，只证明记录尺寸被声明，不证明该入口可导入。
7. **标志语义不扩张**：`HostImport` 不是“硬件有 IOMMU”“GPU 可执行”“IOSurface 已支持”；若将来需要表达核心 dispatch 能力，应新增独立 flag 或升级 ABI，不复用同一位。
8. **失败语义保持**：导入失败不修改输出记录；无 task、未 open、连接关闭/不存活、地址/大小/页对齐错误、pin 失败或资源不足均返回失败，不改变 Query 已声明的连接能力。

### 3.4 mailbox 与独立 client 的边界

- **mailbox**：轮询器只有 owner 引用，没有调用者 task；它绕过 wrapper 的 16 特判并直接调用 `runCore`。因此 mailbox 的 Query 必须清零，selector 16 必须被拒绝；不能为了“和 AGX 一致”把 mailbox 伪装成可导入。
- **独立 `NativeAdrenoGpuClient`**：虽然保存了 `task_`，但其外部方法表只有 1..14，Query 又复用核心 `query()`。在 owner 决定支持前，应保持 Query 清零；若决定支持，必须同时增加 selector 16、记录尺寸、task 传递与 Query 覆盖，并覆盖正反测试。若该入口被定为旧/诊断入口，应在文档和测试中明确其不支持，避免其 Query 被当作产品能力依据。
- **kernel client**：不能仅因有内核上下文就默认放行；是否允许 kernel 侧导入、权限和生命周期约束需 owner 明确并单独测试。

## 4. 实施步骤（需 owner 批准后另案执行）

以下步骤只定义边界与顺序；本任务不执行代码改动，不修改组件 pin/patch。

### 步骤 0：审批与契约冻结

- 向 `Adreno740`/集成 owner 提交唯一问题：是否批准将 `NativeAdrenoParamsHostImport` 正式定义为语义 B，并按 3.2 的入口表实现。
- 获批前保持现状；获批后把语义 B、入口矩阵与负例写入 ABI/驱动注释和 `porting.toml` 相关记录（由对应 owner 执行）。
- 明确 kernel client、handoff-only、旧独立 service 的保留/弃用策略。

### 步骤 1：核心 Query 与 dispatch 边界

- `Adreno740` `NativeAdrenoUserClient.cpp`：`query()` 不再无条件加入 `HostImport`，仅返回核心可独立保证的 flags；保留其他 flags 与 `open_` 检查。
- 核心 `dispatch(16)` 保持显式拒绝；不要为了配合 Query 而在无 task 的核心层伪造导入。
- 更新 `Adreno740` 现有 host 测试（报告记录的 `tests/test_userclient.cpp` 中“核心 Query 置位”的旧期待），改为核心默认清零，并保留“直接调 `importBo` 成功而 `dispatch(16)` 拒绝”的区分测试。

### 步骤 2：AGX wrapper 覆盖能力位

- `Adreno740` `NativeAdrenoPublish.cpp`：在 `runTimed` 成功处理 Query 后，仅对满足 3.1 的连接置 `HostImport`；direct selector 与 tunnel 共用该路径，无需区分二者。
- 保持现有 16 特判：参数/尺寸检查、`live_ && !closing_`、`current_task()` 传入 `core_->importBo`、成功后写回输出、失败不写输出。
- 明确 handoff-only、kernel client、未 mount/已关闭连接的处理并加测试；不得让这些路径意外继承置位。

### 步骤 3：mailbox 与独立 service 的边界落实

- mailbox：确认 `runCore` 路径下 Query 清零、16 拒绝；测试必须走 mailbox 入口而不是只测核心。
- 独立 `NativeAdrenoGpuClient`：保持 1..14 表与 Query 清零，直到 owner 批准另案补 selector 16 与 `task_` 导入；如果 owner 选择停用/降级该入口，需同步文档与测试，避免其 Query 被误用。
- hostsim：增加显式“AGX-like 支持入口”和“core/direct 不支持入口”两组 Query profile；不得让 fake 默认继承支持位。

### 步骤 4：主机测试与静态检查

- 在 `Adreno740` 自身 host 测试中分别覆盖核心、AGX direct/tunnel、mailbox、独立 `NativeAdrenoGpuClient`、hostsim 五类路径，并覆盖 3.3 的全部硬要求与第 5 节负例。
- 更新/扩展 `metal/tests/check_abi_contract.py` 的能力位一致性检查（仅在 owner 批准并实现后；本任务不改脚本）：检查核心 `query()` 不再无条件包含该位、AGX wrapper 有 Query 后处理、mailbox/独立 service 默认清零；仍区分“size 表声明”和“dispatch 实现”。
- 运行既有离线检查（如 `python3 metal/tests/check_abi_contract.py`、`python3 metal/tests/check_evidence_boundaries.py`、`./run-metal-tests.sh` 在具备 UniXNU/组件 worktree 的环境中）；结果只证明 host/静态契约，不证明硬件或 Metal。

### 步骤 5：集成与 pin 管理

- `Adreno740` 新 commit/pin 由组件/集成 owner 在 S4 复核后更新；本线不修改共享组件、不修改 `components.toml`/`unixnu.lock`、不修改 `AdrenoMetal` pin/patch。
- 若仅需在 `AdrenoMetal` 组件测试中增加支持/不支持 fake profile，须另行获得组件 owner 明确授权；本任务未获授权、未实施。

### 步骤 6：真机最小证据（另行授权）

- 仅在 owner 批准、且用户单独授权设备操作后，按同一会话采集：AGX/tunnel 连接 Query flags 与 16+BoMap（自有页对齐页面）；mailbox/直连连接 Query 清零与 16 拒绝。
- 该证据最多证明“该连接的页面 pin/映射路径可达”，不证明 IOSurface 互操作、GPU 执行、Metal 渲染或呈现；不得把单次 Query 或 fake transport 当硬件成功。

## 5. 测试矩阵与负例

### 5.1 验收矩阵

| # | 入口/场景 | Query HostImport 期望 | selector 16 期望 | 证据类型 | 验收条件 |
| --- | --- | --- | --- | --- | --- |
| T1 | 核心 `NativeAdrenoUserClient::query()` | 0 | 核心 `dispatch(16)` 返回 unsupported | host/静态 | 核心默认清零；其他 flags 与 `open_` 行为不变 |
| T2 | 核心 `importBo` 直接调用（合法 task/页） | 不适用 | 成功发布 handle；不映射/不提交 | host | 与 `dispatch(16)` 拒绝形成明确区分 |
| T3 | AGX wrapper direct selector Query | 1（task-bearing、存活、允许策略） | 经 wrapper 16 可导入合法自有页 | host/fake | Query 置位与 16 可达一致；失败不写输出 |
| T4 | AGX wrapper `{NTNL,1}` tunnel Query | 与 T3 相同 | 与 T3 相同 | host/fake | direct/tunnel 能力一致，无需区分 |
| T5 | AGX 未 open / 已关闭 / handoff-only / 被策略排除 | 不返回成功或 0（按策略） | 拒绝（not ready/unsupported） | host | 不因核心 query 默认值而误置位 |
| T6 | kernel client（按 owner 决策） | 默认不得假定 1；按批准策略 | 按批准策略，且与 Query 一致 | host/静态 | owner 决策有记录；无默认放行 |
| T7 | mailbox Query / 16 | 0 | 16 拒绝（核心 unsupported） | host | 轮询器绕过 wrapper 后仍一致 |
| T8 | 独立 `NativeAdrenoGpuClient` Query / 16 | 0 | selector 16 被表范围拒绝 | host/静态 | 不允许只改 flag；若另案支持需同时改表与 task 传递 |
| T9 | hostsim AGX-like 支持 profile | 1 | 16 可导入 | host/fake | 仅验证能力位与路径，不伪造 IOSurface |
| T10 | hostsim core/direct 不支持 profile | 0 | 16 拒绝 | host/fake | 负 profile 必须存在并被测试 |
| T11 | Turnip/前端消费 Query flags | 按连接实际值 | 与 Query 一致 | 静态/源码核对 | `has_host_import` 只控制扩展暴露；不作为 IOSurface/呈现证据 |
| T12 | AdrenoMetal fake transport 支持/不支持两组 profile | 分别 1/0 | 分别接受/拒绝 | host/fake | 只验证记录与拒绝路径；不声称真实内核路径或硬件执行 |

### 5.2 负例清单

1. **无 task 导入**：`importBo` 的 task 为空时拒绝；核心 `dispatch(16)` 无 task 时保持 unsupported。
2. **记录尺寸/指针错误**：16 的输入/输出为空、尺寸不等于 ABI 记录、或输出缓冲不足时拒绝且不修改输出。
3. **地址/大小非法**：非 4 KiB 对齐、零大小、超过 `max_bo_bytes`、溢出或非页倍数时拒绝。
4. **状态非法**：未 open、连接已关闭、`live_` 为假、wrapper 处于 closing 时拒绝；不得返回成功 Query flags。
5. **pin/资源失败**：页面 pin 失败、handle 耗尽、entry 分配失败时拒绝并清理；不泄漏 handle/entry。
6. **导入后约束**：导入 handle 可 `BoMap`，但不得 `BoCpuMap`；导入本身不产生 GPU 映射、提交或 fence。
7. **能力不一致负例**：对任何 Query 置 1 的入口，强制走该入口 16 不得得到无条件 unsupported；对 Query 为 0 的入口，16 不得成功。
8. **不可达 selector**：独立 service 的 16 在范围检查处被拒；不能把“Publish 表有条目”或“size 表认识 16”当成支持。
9. **mailbox 误导**：mailbox Query 不得因复用核心 query 而返回 1；mailbox 16 不得成功。
10. **fake/单次证据过度解释**：fake transport、单个 Query、arm64 编译探针、单次 Vulkan query 均不得写成 GPU 执行、Metal 提交、IOSurface 导入或呈现成功。

### 5.3 通过标准

- 静态检查：核心 `query()` 不再无条件置 `HostImport`；AGX wrapper 在成功 Query 后按入口置位；mailbox/独立 service 默认清零；16 的 dispatch 行为与 Query 一致。
- 主机测试：T1-T12 中适用于 `Adreno740` 的用例全部通过（rc=0），负例全部返回预期错误且无输出污染/资源泄漏。
- 证据边界：`metal/reports/evidence-boundaries.json` 中 `gpu_execution_verified`、`metal_submission_verified`、`presentation_verified`、`iosurface_import_verified`、`hardware_capability_verified` 在无新真机证据前保持 `false`。
- 审批：语义 B 获唯一跨 owner 批准并有记录；组件 pin 更新由集成 owner 执行；S5 独立复核给出可合并结论（写明 commit/tree、测试命令与 rc）前不合并入 `main`。

## 6. 绝不能照搬的 diting 做法

| 禁止项 | diting 事实/位置 | 原因与 yudi 做法 |
| --- | --- | --- |
| 22H374 ABI 与 guest 构建假设 | `drivers/DitingMetal/DitingMetalAbi.h:8-36`；`DitingMetalPlugin.mm:73-81,96-103` 检查 guest 构建并区分 22H374/20G81 | yudi 是 17.7.11/21H461；OS 版本、Metal/QuartzCore 元数据和 IOGPU 类布局不同，必须用 21H461 证据 |
| `_MTLDevice` 600 B（或 528 B）实例尺寸/私有布局 | `DitingMetalAbi.h:9-17` | 这是 diting 目标 OS 的元数据；yudi 的 21H461 `_MTLDevice` 尺寸与 selector 尚未固定，不得套用，也不得写私有父类 ivar |
| `DitingMetalPlugin` 结构 | `drivers/DitingMetal/DitingMetalPlugin.mm:22-26,37-44,96-103,126-266,296-308` 的 `DitingAdrenoMetalDevice` 子类、自定义诊断 sysctl、`DitingAdrenoCPReady`/`DitingMetal22H374Enabled` 属性与 bundle 发现流程 | 这是 diting 的插件/属性/诊断设计，不是 yudi 的 21H461 发现契约；yudi 的插件名、principal class、`initWithAcceleratorPort:` 与属性需按 21H461 重新取证 |
| QuartzCore18 偏移与 22H374 前端 SPI | `drivers/DitingMetal/DitingQuartzCore18.h:1-50`；`DitingMetal/PrimeShaders.h`；`NativeBridgeMetalFrontend.mm` 中的 22H374 条件分支 | 属于 diting 的 18.x/22H374 用户态兼容层，不能当 yudi 21H461 的 ABI 或硬件证据 |
| diting 的 ABI1 方法号/记录/flags | `NativeAdrenoABI.h:18-37,182-200`：17 SubmitBatch、18 SetPriority、19/20 SyncHost*；Submit 416 B | yudi ABI2 是 1..18（17 SetPriority、18 Note）、Submit 3104 B；照搬会导致方法号/记录尺寸/能力位错位 |
| diting 的平台窗口/客户端槽/固件路径/诊断统计 | `DitingAdrenoClient.cpp:14-33` 等 diting 专属窗口布局、槽位与后端；`NativeAdrenoPublish.cpp` 的 diting 专属诊断与策略 | 属于 diting 板级/产品策略，不是 yudi FDT/固件/板级证据；yudi 需按自己的 FDT、固件哈希与证据实现 |
| 把 diting 的 Query 无条件置位当正确实现 | `NativeAdrenoUserClient.cpp:174-183,629-631`；`NativeAdrenoService.cpp:595-618`；`NativeAdrenoPublish.cpp:217-246` | 这是本方案要修复的矛盾；只能吸收 wrapper 持 task 导入的模式，不能复制其能力声明 |
| 复制 diting 源码或注释 | 上游固定提交 `8451e9de...` | 任务要求禁止复制源码或注释；本文只以行为概括与文件行号引用 |

## 7. yudi 需要自己补的 21H461 证据

| # | 证据项 | 当前状态 | 需要补什么 | 能证明/不能证明 |
| --- | --- | --- | --- | --- |
| E-1 | IOGPU provider/user-client/start/client-contract 审计 | `21h461-iogpu-abi.md`：E1/E2 metadata-only；本工作树缺少 candidate/gdb-stop 输入，未重跑 | 找回输入并重跑五个 audit，核对 736/215、304/189、start 86、slot 170/189/195 与 yudi 21H461 kernelcache 变体 | 证明类布局/槽位契约；不证明实例已启动、设备已发布或 Metal 可用 |
| E-2 | yudi 21H461 `_MTLDevice` 与 Metal 前端元数据 | 未固定；不得用 diting 的 528/600 | 从 yudi 的 21H461 QuartzCore/Metal 框架独立提取实例尺寸、selector 签名、父类布局；确认插件发现路径 | 证明前端 ABI 前提；不证明 Metal 渲染或呈现 |
| E-3 | 21H461 MetalPlugin 发现与设备发布 | 报告仅有通用发现路径描述 | 确认 `MetalPluginName`/`MetalPluginClassName`、principal class、`initWithAcceleratorPort:`、IOGPU/IOAcceleratorES 匹配与授权/sandbox/entitlement | 证明发现契约；不证明硬件执行 |
| E-4 | yudi 各 Adreno 入口的 task 上下文与可达性 | 报告确认 AGX direct/tunnel、mailbox、独立 service、hostsim 的静态路径 | 在 yudi 21H461 上确认各入口实际可达性、`current_task()` 语义、task 生命周期、权限/策略；记录 owner 对 kernel client 的决定 | 证明入口能力声明依据；不证明导入成功或 GPU 可用 |
| E-5 | IOSurface/shared descriptor/外部内存路径 | `21h461-iogpu-abi.md`/`missing-selectors-structures.md`：共享 descriptor、device 对象布局未恢复 | 补 shared descriptor（槽 170）、device（槽 189）、外部内存/IOSurface 导入在 21H461 的字段级证据；确认 Metal drawable/IOSurface 是否经过 BoImport(16) | 证明互操作路径归属；不证明导入/呈现已验证 |
| E-6 | yudi Turnip/mesa 与 AdrenoMetal 前端消费 | 报告：Turnip 以 Query flag 决定 `has_host_import`；AdrenoMetal 无 Query 实现 | 在 yudi 固定 patch/组件版本上核对 flags 消费、`EXT_external_memory_host`/`darwin_bo_init_host` 路径与前端行为 | 证明消费语义；不证明扩展在真机可用 |
| E-7 | board 设备信息与 IOGPU start 前置 | 报告：`NativeAdrenoAbiDeviceInfo` 64 B，yudi `chip_id/gmem_base/uche_trap_base/va_start/va_size/highest_bank_bit/ubwc_*` 未由 board 给真值 | 由 board 提供 yudi 真值并验证 AGX/tunnel 的 GetDeviceInfo(15) 可达 | 证明 Turnip 初始化前置；不证明 GPU 提交/呈现 |
| E-8 | 真机最小 HostImport 证据（另行授权） | 无 | 同一授权会话中，AGX/tunnel 连接记录 Query flags 与 16+BoMap（自有页）；mailbox/直连记录 Query 清零与 16 拒绝 | 仅证明该连接的页面 pin/映射路径可达；不证明 IOSurface、GPU 执行、Metal 渲染或呈现 |

## 8. 与 owner 审批的关系

- **当前状态**：`missing-selectors-structures.md` §3.5.2 与 `delivery.md` 记录语义 B 为推荐方案，状态 OPEN，等待唯一跨 owner 批准；截至本任务基线 `e7376616...` 仍未实施。
- **本文性质**：吸收方案与验收矩阵，不是审批记录，也不是实施授权。本文不修改 `Adreno740`、不修改 `AdrenoMetal` pin/patch、不修改 `components.toml`/`unixnu.lock`、不合并入 `main`。
- **需要 owner 明确的事项**：
  1. 是否批准语义 B 作为 `NativeAdrenoParamsHostImport` 的正式定义；
  2. 是否批准 AGX wrapper 在成功 Query 后按连接置位、核心/mailbox/独立 service 默认清零；
  3. kernel client 与 handoff-only 连接是否允许导入，以及旧独立 `NativeAdrenoGpuClient` 是保留清零、补 selector 16 还是标记停用；
  4. 组件 pin 更新与 `AdrenoMetal` 测试 profile 改动的授权与集成窗口。
- **批准后的责任边界**：`Adreno740` 生产改动由组件 owner/集成执行；S4 独立复核测试与证据；S3 只在获授权的范围内修改或评审 Metal/IOGPU 相关文档与测试；真机操作每次单独授权。
- **禁止事项**：未获批准前不得把语义 B 写进生产代码、不得改 pin/patch、不得用 fake transport 或单次 Query 代替审批与真机证据、不得把 `HostImport=1` 解释为 IOSurface 导入或 Metal 呈现成功。

## 9. 非声明与证据边界

- 本文没有创建或运行任何 IOGPU provider、user client、Metal device、Adreno 内核客户端或 GPU 提交。
- 本文没有执行 GMU/HFI、ZAP、CP、fence、SMMU、IOSurface、Metal 或显示呈现验证；没有执行 fastboot/adb/刷机/启动/日志读取。
- 本文对 diting 的描述来自固定提交源码阅读（D），不是 yudi 证据；对 yudi 的描述来自仓库既有 E1/E2 记录与静态检查器，不是新的硬件观测。
- 即使未来语义 B 实现并通过 host 测试，也只证明能力声明与入口拒绝/接受路径的一致性，不证明 yudi 上 GPU 执行、Metal 提交、IOSurface 导入、呈现或桌面 GPU 加速成功。

## 10. 引用

- diting 上游固定提交：`nagatoquin33/UniXNU-diting@8451e9de61c5eb6144bcb888609bff5a5efc34d6`
  - `drivers/DitingAdreno/submit/NativeAdrenoPublish.cpp:217-246,537-651,713,729-749`
  - `drivers/DitingAdreno/submit/NativeAdrenoUserClient.h:113-115`
  - `drivers/DitingAdreno/submit/NativeAdrenoUserClient.cpp:174-183,244-276,615-631`
  - `drivers/DitingAdreno/submit/NativeAdrenoService.cpp:555-631`
  - `drivers/DitingAdreno/DitingAdrenoClient.cpp:195-207`
  - `drivers/DitingAdreno/submit/NativeAdrenoABI.h:18-37,182-200`
  - `drivers/DitingMetal/DitingMetalAbi.h:8-36`
  - `drivers/DitingMetal/DitingMetalPlugin.mm:22-26,37-44,96-103,126-266,296-308`
  - `drivers/DitingMetal/DitingQuartzCore18.h:1-50`
- yudi 仓库内既有报告与检查：
  - `metal/reports/21h461-iogpu-abi.md`
  - `metal/reports/missing-selectors-structures.md`
  - `metal/reports/delivery.md`
  - `metal/reports/evidence-boundaries.json`
  - `metal/reports/run-results.txt`
  - `metal/tests/check_abi_contract.py`
  - `metal/tests/check_evidence_boundaries.py`
