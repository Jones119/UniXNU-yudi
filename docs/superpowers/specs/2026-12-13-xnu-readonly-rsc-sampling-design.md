# XNU 只读 RSC 采样后端设计

日期：2026-12-13
状态：用户已于 2026-12-13 批准书面设计，进入实现计划
适用仓库：`UniXNU-yudi`

## 1. 目标与非目标

### 1.1 首轮目标

建立一个可复用、可主机测试的只读证据通道，把真实 XNU 启动会话、显式后端域单调序号、apps/display RSC 几何、有限轮 TCS 原始快照、读取状态和重复读稳定性组织成可解析、可归档的记录。

首轮交付包括：

- 轻量、不依赖 provider 账本的 boot UUID 解析与校验。
- 纯 C 采样核心和带显式 `tcs_base` 的只读寄存器访问。
- 薄 XNU 适配：UUID、只读映射、时间源、有限轮采样和结构化日志。
- 新的唯一阶段参数 `yudi-gpuclk=30`。
- 主机日志解析/校验器及 JSON 输出。
- 完整主机回归、arm64 编译、独立只读审查和正常镜像构建；这些是后续实现阶段的工作，不表示本设计已经实现。

### 1.2 明确非目标

首轮不做以下事情：

- 不提交 RPMh/BCM 投票，不调用 `yudi_icc_send_batch`。
- 不写 RSC、PMIC、MMIO、命令、trigger、wait、enable、IRQ 或 cleanup 寄存器。
- 不释放 CM3/HFI，不访问 GPU 提交路径。
- 不实例化约 198 KB 的 provider 账本，不在 XNU 内更新 floor/client census。
- 不注册 IOKit/Linux ICC provider，不声称已经枚举 XNU 全部 ICC 客户端。
- 不证明 ownership、RSC generation、全局静止、统一锁、跨 voter 顺序、完整提交或 DDR 带宽。
- 不把采样器序号直接当成 `YudiPlPlatformEvidence.read_sequence`，不开放 commit。
- 不执行刷机、`fastboot boot`、重启、切槽、分区写入、Data 挂载、fsck 或恢复。

`commit_eligible=0`、`send_allowed=0`、`absolute_commit_allowed=0` 和 `real_ddr_commit=0` 是固定输出边界。

## 2. 已确认的决策

1. 首轮只覆盖 RSC 证据通道，不同时解决每 node floor 来源或全客户端 census。
2. 采用“纯 C 核心 + 薄 XNU 适配 + stage30”，不做常驻内核证据服务。
3. 首轮先导出原始证据，由主机解析校验后归档；不在内核同步更新 provider 账本。
4. sequence 仅属于 `yudi-icc-sampler-v1` 后端域，跨已启用的 voter/round/TCS 单调递增；不是全系统或键盘写者共享序号。
5. apps 与 display 分两次显式启用：stage30 默认仅 apps，display 需要单独 boot 参数和独立首读授权。
6. 采样轮数有界，默认 2 轮、间隔约 100 ms；不做无限常驻采样。

## 3. 已核实的平台事实与限制

### 3.1 地址和几何

固定 stock runtime FDT 已核对：

| voter | 控制器节点 | 选中 DRV 窗口 | DRV ID | `tcs_offset` | TCS 配置 | 等待掩码 |
|---|---|---|---:|---:|---|---:|
| apps/voter0 | `rsc@17a00000` | `0x17a20000`，DRV2，窗口 `0x10000` | 2 | `0xd00` | ACTIVE3/SLEEP2/WAKE2/CONTROL0/FAST1，共 8 | 3 |
| display/voter1 | `rsc@af20000` | `0xaf20000`，DRV0，窗口 `0x10000` | 0 | `0x1c00` | ACTIVE0/SLEEP1/WAKE1/CONTROL0/FAST0，共 2 | 1 |

`0x17a00000` 是控制器首窗口，不等于现有 stage29 使用的 DRV2 基址 `0x17a20000`。每条采样记录必须分别保存 `controller_base`、`drv_window_base`、`drv_index`、`drv_id` 和 `tcs_offset`，不得仅凭节点名或单个基址推断。

这些值的来源是固定 stock FDT，记录必须携带：

```text
geometry_source=stock_fdt
xnu_runtime_enumerated=0
```

它们不是 XNU 已枚举同一设备树或电源状态的证明。

### 3.2 寄存器口径

固定 stock `rpmh-rsc.c` 已核对：

- TCS 间距为 672 字节，command 间距为 20 字节。
- `tcs_base + 0x00/0x04/0x08` 是 DRV 级 IRQ enable/status/clear，不是每 TCS 寄存器。
- TCS 的 wait/control/status 偏移为 `0x10/0x14/0x18`。
- 每 command 的 MSGID/ADDR/DATA/STATUS 从 TCS 内 `0x30` 开始。

现有 `YudiIccTcsSnapshot.irq_status` 实际保存固定 `tcs_base+0x04` 的 DRV IRQ_STATUS。首轮新帧不再把它放进每 TCS 记录；每个 DRV 每轮单独读取一次 IRQ enable/status。旧字段和旧接口暂时保留其兼容语义，避免改变现有 CX/transaction 测试和发送路径。

### 3.3 MMIO 读取错误的边界

现有 `YudiMmio.read` 返回 `uint32_t`，无法报告每次读取的总线结果。stage29 的 `read_failures` 主要反映参数、配置和快照函数可报告的失败，不等于所有 MMIO 读取均经总线认证成功。

新接口使用可返回状态的读取回调：

```c
int read_reg(void *ctx, uint32_t offset, uint32_t *value);
```

但它仍只能报告回调能够观察到的错误。XNU 同步 data abort、总线挂死或异常恢复不在纯 C 核心的处理范围内；`read_status=OK` 只表示该次 CPU 读取调用已返回，不构成 AXI 事务或硬件所有权的额外证明。

apps RSC 已在 route26/28/29 的只读路径中实际读取；display RSC 尚未由这些 XNU 探针读取。映射成功不代表寄存器读取一定安全，因此 display 首读必须作为独立真机风险门。

## 4. 架构与组件

### 4.1 轻量 UUID 模块

从 `yudi_icc_evidence.c` 提取规范 UUID 解析到独立模块，例如：

- `yudi_session_id.h`
- `yudi_session_id.c`

接口只依赖 `stdint`，提供：

- 解析 exactly 8-4-4-4-12 的十六进制文本。
- 接受大小写。
- 拒绝全零、错误长度、错误连字符和非十六进制字符。
- 失败时清零输出。

`yudi_icc_evidence` 复用该模块，保持现有错误码和幂等绑定语义。stage30 只链接轻量 UUID 模块，不链接 provider/voter 模型。

`bootsessionuuid_string[37]` 是 IOPMrootDomain 发布的 per-boot UUID；读取它只证明会话标识来源，不证明采样时刻、owner、RSC generation 或 freshness。

### 4.2 纯 C 采样核心

新增 `yudi_icc_sampler.h/.c`，只依赖 `stdint` 和有限的字符串/内存操作；不得调用 IOKit、分配内存、访问全局设备地址或执行日志输出。

建议接口边界：

```c
typedef struct {
    uint32_t controller_base;
    uint32_t drv_window_base;
    uint16_t drv_index;
    uint16_t drv_id;
    uint32_t tcs_offset;
    uint32_t tcs_stride;
    uint32_t hw_config_offset;
    uint32_t tcs_cells[10];
    uint32_t wait_mask;
    uint8_t voter_index;
} YudiIccSamplerVoterConfig;

typedef struct {
    int (*read_reg)(void *ctx, uint32_t offset, uint32_t *value);
    uint64_t (*now_ns)(void *ctx);
    void *ctx;
} YudiIccSamplerIo;
```

具体常量、容量和错误码在实现计划中固定，但必须覆盖：

- 空指针和非法 voter。
- 未支持的 geometry 版本和来源。
- `tcs_offset`、TCS 编号和 command 偏移溢出。
- 配置声明的 TCS 总数超过硬件 `max_tcs` 或核心上限。
- 读取回调缺失或返回错误。
- sequence 为 0、旧值、重复值和 `UINT32_MAX`。
- round/TCS 不连续和输出空间不足。

采样器不自行推断 display 已通电、已启用或可安全访问；这些由独立 stage30 授权和实际运行结果界定。

### 4.3 带 TCS base 的寄存器访问

新增显式 `tcs_base` 的只读快照接口，使 apps 和 display 使用同一套计算：

```c
int yudi_icc_read_tcs_snapshot_at(const YudiMmio *io,
                                  uint32_t tcs_base,
                                  unsigned tcs,
                                  YudiIccTcsSnapshot *out);
```

要求：

- 所有偏移先做 32 位范围检查，再调用读取回调。
- 新采样核心使用可返回错误的逐寄存器读取和独立结果结构；不复用无法报告逐字段错误的 `YudiIccTcsSnapshot` 作为主记录。旧 snapshot 仅保留给现有接口。
- 旧 `yudi_icc_read_tcs_snapshot_n()` 继续使用 apps 的 `0xd00` 默认值。
- 旧写路径、CX power 和 transaction 行为不因重构改变。
- 不为了复用而给只读 stage30 提供 `write` 或 `udelay` 写回调。

### 4.4 XNU 薄适配

stage30 负责：

1. 读取并解析 `bootsessionuuid_string`；缺失、全零或格式非法则在 MMIO 读取前停止。
2. 检查本轮启用的 voter；默认仅 apps，display 只有显式参数才加入。
3. 为每个 DRV 建立独立 `kIOMapReadOnly` 映射，并检查虚拟地址非空。
4. 使用 `mach_absolute_time()` 与 `absolutetime_to_nanoseconds()` 产生采样前后时间；若转换不可用，则明确记录 `timestamp_status=unavailable`，不能伪造零时间为真实时间。
5. 调用纯 C 核心执行有限轮采样。
6. 输出统一前缀、固定字段顺序和可重建的记录。
7. 释放映射；失败路径不得遗留仍被使用的映射。

时间戳用于同一启动内的有限窗口比较和日志关联，不用来证明跨启动绝对时间、单调递增的全局 sequence 或硬件完成时间。

## 5. 数据模型与数据流

### 5.1 记录层级

每次 stage30 运行形成：

1. **run 记录**：schema、后端域版本、boot UUID、stage、启用 voter、轮数、间隔、geometry 来源、时间源、禁止能力标志。
2. **geometry 记录**：每个 voter 的完整地址/DRV/TCS 配置、配置解析结果和 `hw_config` 原始值。
3. **DRV 记录**：每轮每 voter 的 sequence、round、`irq_enable`、`irq_status`、读取状态和采样前后时间。
4. **TCS 记录**：每轮每 TCS 的 sequence、round、voter、tcs index、类型/组、control/status/enabled/wait、complete mask、变化分类和读取状态。
5. **command 记录**：每个已扫描 TCS 始终输出完整 16 槽；每槽携带 MSGID/ADDR/DATA/STATUS 的值和读取状态。即使四值全零也输出，避免“无日志行”被误解为未访问或硬件零。
6. **summary 记录**：预期/实际 DRV/TCS/command 数、成功/失败/跳过计数、sequence 高水位、变化数、稳定性和固定未知能力字段。

零值与未读必须不同：

- `value=0, read_status=OK` 是成功读回零。
- 未访问的 slot/TCS 使用 `present=0` 或独立 `read_status=NOT_READ`，不得输出成硬件零。
- 回调失败不得沿用并打印上一轮值作为本轮原始值。

### 5.2 sequence 规则

- 后端域名称固定为 `yudi-icc-sampler-v1`。
- 每个 DRV 轮次记录消耗一个序号；每个 TCS 观测尝试再各消耗一个序号。TCS 通过 `drv_sequence` 关联同轮 DRV 记录。序号按实际采样顺序全局递增，因此同一轮内先分配 DRV 序号，再依次分配该 DRV 的 TCS 序号。
- 成功和可报告的读取失败都消耗新序号；非法 voter/非法 offset 在消耗序号前拒绝。
- sequence 从 1 开始，严格递增；到达 `UINT32_MAX` 后停止新采样，禁止回绕。
- 主机校验 sequence 连续、无重复、无回退，且 UUID 在整份 run 中一致。
- 该序号只证明此后端记录的调用顺序，不证明其他写者看到相同顺序，也不满足 provider commit 的全系统 freshness 要求。

### 5.3 变化与稳定性

对同一 voter、TCS、slot 与上一成功完整快照逐字段比较：

- 完整且无变化：可标 `READ_STABLE_ONLY`。
- 任一原始字段变化：`CHANGED`，freshness 为 `FRESH_UNKNOWN`。
- 任一字段读取失败、存在未读 slot、轮次不连续或中间发生其他采样：`INCOMPLETE`，不得标 stable。
- 第一轮没有基线：`BASELINE`，不是“稳定”。

重复读一致只代表被比较字段在该有限窗口内未观察到变化；不代表没有写入、没有活跃 owner、命令属于同一批次、COMMIT 已完成或 DDR 已生效。

## 6. 错误处理与安全停止

### 6.1 启动前失败

以下情况在首个 TCS 读取前终止该 voter 或整个 run：

- UUID 缺失/非法。
- 未启用任何 voter。
- geometry 不在支持版本或地址/offset 超出窗口。
- FDT cells 非法、TCS 总数超过硬件或核心上限。
- 只读映射失败。
- 必要时间源状态无法记录（可以降级为 unavailable，但不得伪造）。

映射失败时释放已建立映射，不继续读取未映射 voter。

### 6.2 采样中失败

- 单个可报告的寄存器回调失败：记录该字段失败和所属 TCS/DRV 不完整状态；不将失败字段当零。
- 同一 DRV 内后续 offset 仍必须经过范围和配置检查；是否继续其他 TCS 由实现固定为“记录失败并继续已验证范围”，且 summary 返回失败。
- sequence 耗尽：停止后续采样并输出明确 `SEQUENCE_EXHAUSTED`，不回绕。
- 不重试具有副作用的访问；首轮全部为只读，但也不通过无限重试制造“稳定”。
- 对 XNU data abort/挂死不承诺进程内恢复；display 首读单独授权和启动，出现异常时以新会话/日志和设备实际状态为准，不自动重启或刷机。

### 6.3 stage30 返回值

- `KERN_SUCCESS` 仅表示计划内采样完成且没有可报告的配置/映射/读取错误。
- 有任何跳过、回调失败、sequence 耗尽或日志输出参数错误时返回失败。
- 返回值不表示 owner、freshness、commit、floor、census、DDR 或桌面/GPU 状态。

## 7. 主机解析与归档

新增 Python 解析器和 unittest，建议复用现有 RSC history 的文本解析风格，但 stage30 使用独立 schema，避免把旧 `seq=1` 日志误认成会话化证据。

解析器必须：

- 验证 schema、UUID、stage=30、voter/geometry、轮数和记录层级。
- 检查 sequence 单调、无重复、无回绕，且每个序号归属唯一。
- 对照 geometry 检查预期 TCS/slot 数量和 offset。
- 区分 OK、NOT_READ、READ_ERROR、SKIPPED。
- 检查 stability 只能由两个完整、连续且相同的快照得出。
- 保留原始日志行号/原文摘要，生成确定性 JSON。
- 对截断、重复、乱序、跨 UUID 混合、伪造的 `commit_eligible=1` 等输入失败，而不是静默接受。

JSON 的 `provenance` 至少区分：

- `source=stage30_relative_log`
- `geometry=stock_fdt_static`
- `uuid=xnu_bootsessionuuid`
- `mmio=returned_cpu_reads`
- `owner/generation/freshness=unverified`

## 8. 测试与验证矩阵

### 8.1 纯 C 主机测试

先写失败测试，再实现：

1. UUID 合法大小写、长度/连字符错误、全零、失败清零。
2. apps/display 的 DRV 基址、`tcs_offset`、TCS stride 和 command offset。
3. 非法 TCS、slot、`tcs_base+offset` 溢出和超出 DRV 窗口。
4. 缺失 read 回调、单个读取错误、部分快照和未读字段。
5. 成功读零与未读/失败不同。
6. sequence=0、重复、回退、`UINT32_MAX` 和非法调用不消耗序号。
7. 两轮相同、任一字段变化、第一轮基线、读取失败后的 stability 降级。
8. 多 voter 之间 sequence 仍属于同一后端域，但记录不隐含写者全局顺序。
9. 输出容量不足时不写越界、不发布部分“成功”记录。
10. 确认 sampler 对象中没有 write 回调或发送符号引用。

### 8.2 兼容回归

- 现有 `yudi_icc`、aggregate、CX power、transaction、provider/evidence 测试全部通过。
- 旧 apps 默认 `tcs_base=0xd00` 的地址和日志行为保持。
- provider UUID 提取后，现有错误码和审查修复不回归。
- 完整 `scripts/yudi-gpu/run-host-tests.sh` 返回 0，并重新统计实际 C 测试二进制数量。
- arm64 O2 编译和未定义符号白名单通过；不得引入隐式 `memcpy/memset` 或未批准的 libc 依赖。
- 相关 clock、FDT/client audit、RSC history、VM diff、topology Python 测试通过。
- `git diff --check`、TOML 解析和最终结构尺寸检查通过。

### 8.3 独立审查

实现后进行只读独立审查，重点：

- apps/display 地址和 DRV/TCS 几何。
- 偏移溢出、数组边界、sequence 消耗与回绕。
- 旧接口兼容和写路径是否被意外改变。
- 失败读取、零值、稳定性和日志解析是否可能夸大证据。
- 是否存在任何隐藏 MMIO 写、发送、锁或设备副作用。

blocker/major 修复后再进入镜像构建。

### 8.4 构建与真机验收分开

离线实现和测试完成后，可以按项目正常流程构建候选并封存，`hardware_tested=false`，直到新会话证明 stage30 运行。

真机分为两个独立门：

1. **apps stage30**：单独授权候选 B 刷写、一次 boot、日志回读和恢复流程；新 UUID、唯一 `gpuclk=30`、apps 8 TCS、两轮完整记录和主机校验通过，才可称 apps 只读路径已验证。
2. **display 首读**：在 apps 结果明确后，单独授权显式启用 display 的启动；预期 display 2 TCS。不得把 apps 成功或 FDT 正确当成 display 首读安全证明。

任何刷写、boot、重启、stock B 临时恢复、recovery 启动、日志回读和最终恢复目标都需要针对该动作重新授权。未指定恢复目标时，不得自行选择 route24/25/28c/28d/known-good。

## 9. 后续阶段

只有首轮证据通道稳定后，才分别设计：

1. 真实 floor 来源：先证明 XNU 初始化/软件等价路径，不能把 stock Linux `qcom_icc_get_bw_stub` 的零值或 BCM 历史值直接当成 XNU 每 node floor。
2. 客户端 census：需要真实 XNU ICC 请求模型或可验证的替代来源，不能把合成 fixture 当运行时客户端。
3. 跨写者顺序和统一锁：必须覆盖键盘 LDO12/13 的 TCS0–2 选择、trigger、poll、cleanup，以及未来 ICC apps/display 路径。
4. owner/RSC generation/freshness：需要写者协作、代次来源和提交边界，不是更多只读快照就能自动证明。
5. commit-ready 后端：在上述证据齐全后，才讨论如何把采样记录映射到 provider 账本的严格 sequence/generation 门。

## 10. 完成定义

本设计的“实现完成”仅指离线代码、主机测试、arm64、独立审查和候选构建完成。

“apps 硬件只读验证完成”和“display 硬件只读验证完成”必须分别由新会话和实际日志证明。两者都不表示：

- 所有客户端请求完整。
- 当前共享 aggregate 已可发布。
- floor 已观察。
- owner/generation/freshness 已验证。
- 统一锁或跨 voter 顺序成立。
- 允许 commit、RPMh/BCM 发送、DDR commit、CM3/HFI 释放或 GPU 加速可用。
