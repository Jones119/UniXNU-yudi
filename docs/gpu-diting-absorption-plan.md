# yudi GPU 对 diting 的 RPMH/RSC 行为吸收方案（阶段 A，S0）

日期：2026-12-18

- 本地主线：`route30-baseline` @ `e7376616e70d1fe088a3a5747d7bc7743971e352`（tree `e26371af172b13abdfa58af61f507d644f2f5b88`；历史引用，该分支已退役）。当前复核基线：`main @ 45d8d67d32c8f57dd6426069c3620170c299bdef`。
- 本任务分支：`agent/s0-rpmh-transport-host`，只做阶段 A host 合同、负例与文档；不合并、不改 pin、不碰硬件。
- 上游只读参考：`nagatoquin33/UniXNU-diting` @ `8451e9de61c5eb6144bcb888609bff5a5efc34d6`（下称“上游参考”）。
- 证据等级：本文对 diting 的描述来自该 commit 的源码静态阅读；对本仓新合同的描述来自本仓源码与 host 测试（HOST）。没有新增 DIRECT 硬件证据，也没有设备操作。

## 0. 吸收原则与硬边界

1. **只吸收行为，不复制文本**：禁止直接复制、粘贴 diting 的任何源码、注释、表格或测试；所有实现使用 yudi 命名、yudi 结构、yudi 常量与 yudi 错误码独立编写。
2. **GPL-2.0-only 文件绝对隔离**：`DitingAdrenoCpProfile.h` 为 `GPL-2.0-only`，不得复制、改写、生成衍生表或把其中宏/数值搬入本仓。其他文件即使标注 MIT/BSD，也仍按“行为参考、独立实现”处理。
3. **diting 不是 yudi 硬件证据**：TCS 槽位、RSC/GMU/RSCC/PDC/SMMU 物理窗口、DDR/BCM 地址与表、固件路径/字节/哈希、PMIC/面板/DPU/board 配置、时钟/PLL 参数、中断号、SID/bank 容量、boot-arg 名称都必须由 yudi 自己的 stock FDT、固件、cmd-db、真机日志和 S4 复核建立。
4. **证据语义不放宽**：`UNKNOWN`、`NOT_ATTEMPTED`、`0`、`idle`、stable read、register readback、TCS `ISSUED|COMPL`、本地 cleanup、软件 ledger generation、boot UUID、read sequence、topology hash 都不能冒充硬件全局 RSC generation、global owner、transaction ID、跨 voter 顺序或 DDR 带宽生效。
5. **失败即 retained**：一旦 transport 可能已经写出，后续 timeout、UNKNOWN、partial、cleanup 失败都必须按 retained/unknown 处理，禁止整批盲目重试；pre-write 校验失败和 TCS busy 拒绝不等于已写出，但也绝不能放行。
6. **eligibility/stage gate 不变**：阶段 A 不修改任何 eligibility、stage gate、`yudi_irs_release_ready()`（仍恒 0）、lease purpose `-147` 或生产 `commit_report` 语义。
7. **本轮不实现真实 MMIO、不写 `CM3_SYSRESET`**：新模块只调用调用方传入的寄存器 ops 与 TCS 描述。

## 1. 本轮交付（S0，阶段 A host-only）

新增/修改：

| 文件 | 作用 |
| --- | --- |
| `docs/gpu-diting-absorption-plan.md` | 本文：按 S0/S1/S2/S3 的吸收/不吸收项、阶段边界、验收与来源 |
| `scripts/yudi-gpu/yudi_rpmh_transport.h/.c` | host-only RPMh/RSC TCS transport 合同：ops、调用方 TCS 描述、AMC enable/trigger、完成判据、retained 与明确错误码 |
| `scripts/yudi-gpu/test_yudi_rpmh_transport.c` | fake backend 正常、fresh-IRQ、超时、部分完成、stale completion、重复进入、错误 TCS/busy、非法参数、IO/cleanup retained 负例 |
| `scripts/yudi-gpu/run-rpmh-transport-tests.sh` | 独立 host runner：sanitizer 自检 + ASan/UBSan + `-O2` |
| `scripts/yudi-gpu/run-host-tests.sh` | 在 ICC release-source 步骤后接入上述 runner，避免集成时静默跳过 |

### 1.1 合同行为（独立实现，不复制上游代码）

`yudi_rpmh_transport_execute()` 对调用方选择的单个 active TCS 执行：

1. **只读前置**：校验 transport 状态、ops 回调、descriptor 几何、命令列表与超时参数；读取 TCS `STATUS`，为 0 表示 busy，直接返回 `YUDI_RPMH_ERR_TCS_BUSY`，不写寄存器、不置 retained。
2. **有界预清理**：清 driver wait 位的本 TCS bit；清 `CONTROL.TRIGGER` 并 poll 回读；清 `CONTROL.AMC_ENABLE` 并 poll 回读；写 `CMD_ENABLE=0`；写 `IRQ_CLEAR` 本 TCS bit 并 poll `IRQ_STATUS` 本 bit 为 0。每次 poll 都有迭代上限、超时与单调时钟检查。
3. **命令编程**：按调用方命令列表写 `MSGID`、`ADDR`、`DATA`（slot 由命令提供，支持非连续 slot）；写 `WAIT_COMPLETE` mask、`CMD_ENABLE` mask；写 `CONTROL=AMC_ENABLE` 并 poll 回读；再写 `CONTROL=AMC_ENABLE|TRIGGER`。
4. **完成判据**：轮询每个已启用命令的 `CMD_STATUS`，要求全部同时具备 `ISSUED`（bit 8）与 `COMPL`（bit 16）；要求 TCS `STATUS` 非 0（idle）；并且满足“本轮观察到过非 idle/未完成转换（progressed）”或“预清理后 `IRQ_STATUS` 本 TCS bit 新鲜置位”。仅凭历史完成位或寄存器旧值不算完成。
5. **成功清理**：写 `CMD_ENABLE=0`、写 `IRQ_CLEAR` 本 TCS bit、读回 `CONTROL` 后只清 `TRIGGER`（保留其他位）；清理失败按 retained 返回。
6. **失败 retained**：第一次尝试写寄存器之前先把事务标记为可能已写出；此后任何写/barrier/时钟/轮询/超时/部分完成/清理失败都置 `result->retained=1`、transport 状态 `RETAINED`，不自动 cleanup、不重试；后续 execute 返回 `YUDI_RPMH_ERR_RETAINED`，`init` 也拒绝重置 retained 实例。
7. **错误码**：`INPUT/STATE/TCS/TCS_BUSY/IO/CLEAR_TIMEOUT/AMC_TIMEOUT/TIMEOUT/PARTIAL/UNCONFIRMED/CLEANUP/RETAINED/REENTRY`（`-200..-212`）。

没有硬编码 diting 的 TCS1/TCS2 或 TCS 槽位表；`YudiRpmhTcsDesc` 由调用方提供 `tcs_id/tcs_bit/tcs_base/drv_*` 偏移和清理超时。模块不含真实映射、不调用 `CM3_SYSRESET`、不改 eligibility。

## 2. 按 owner 的可吸收项与不可吸收项

> 引用格式：`<上游 commit>:<文件>:<行>`。所有行号均按上游参考 `8451e9de61c5eb6144bcb888609bff5a5efc34d6` 的实际文件内容。

### 2.1 S0（集成 / ICC / RPMH-RSC transport / lease / 证据）

#### 可吸收项

| 项 | 行为 / 布局 / 时序 / 判据 | 上游参考 |
| --- | --- | --- |
| S0-A1 TCS 预检与清理顺序 | 使用前先确认 TCS 状态；清 driver wait 位、清 trigger 并回读、清 AMC 并回读、清 CMD_ENABLE、清 IRQ 并 poll 到 0；每步有界超时，失败不继续写命令 | `8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoPlatform.cpp:113-142`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingPower/DitingPlatformResources.cpp:54-74` |
| S0-A2 命令编程与 AMC/trigger 顺序 | 先写每条命令的 MSGID/ADDR/DATA，再写 wait/enable mask；先写 AMC enable 并 poll，再写 AMC enable+trigger；trigger 写入保留 AMC 位 | `8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoPlatform.cpp:143-151`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingPower/DitingPlatformResources.cpp:75-81` |
| S0-A3 完成判据（ISSUED|COMPL + idle + progressed/fresh IRQ） | 所有命令状态需同时含 bit8 与 bit16；TCS 状态需非 0；必须观察到一次非 idle/未完成转换，或预清理后 IRQ status 本 TCS bit 置位；禁止把旧完成位当本次完成；轮询有迭代与微秒双上限 | `8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoPlatform.cpp:152-167`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingPower/DitingPlatformResources.cpp:82-99` |
| S0-A4 成功清理与失败保留 | 成功后只清 CMD_ENABLE、IRQ、trigger；失败时不盲目重试、不把旧状态当成功；timeout 保留寄存器现场用于诊断；错误文本区分 timeout/partial/unknown | `8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoPlatform.cpp:167-173`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingPower/DitingPlatformResources.cpp:94-104` |
| S0-A5 共享 TCS/地址冲突检查行为 | 在写入前检查另一 active TCS 的 enabled mask 与在途命令地址，发现同地址冲突则拒绝；不抢占其他客户端的 TCS；锁只串行化本 transport 调用 | `8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoPlatform.cpp:123-133`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingPower/DitingPlatformResources.cpp:63-68,108-118` |
| S0-A6 容量/配置检查行为 | 使用前读取 hardware config 的 TCS 数量与 NCPT 容量并拒绝不足配置；容量来源必须是运行时/DT，不靠猜测 | `8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoPlatform.cpp:113-117`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingPower/DitingPlatformResources.cpp:60-62` |
| S0-A7 一次失败即 poison/retained 的会话语义 | GMU/HFI/transport 一旦进入不确定状态，后续调用拒绝并保留资源；不允许重新 init 洗掉失败 | `8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoGmu.c:102,173-177`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoHfi.c:15-16,66,95,102,118` |
| S0-A8 诊断记录字段 | 记录 phase、结果、最后寄存器/值、poll 次数、timeout 现场；yudi 使用自己的 stage30/31/40 schema，不混用 | `8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoPlatform.cpp:44-49,167`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingPower/DitingPlatformResources.cpp:95-98` |

#### 不可吸收项（S0）

| 项 | 原因 / 上游位置 |
| --- | --- |
| TCS 槽位映射（touch=0、Wi-Fi/ADSP shared=1、GPU=2、sleep=3/4） | diting 专属 FDT/客户端划分，不得作为 yudi 事实：`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingPower/DitingPlatformResources.h:6-16`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoPlatform.cpp:109-118` |
| diting RSC/DB/GCC 物理窗口（`0x17a20000/0x10000`、`0x80860000/0x20000`、`0x100000` 等） | 必须按 yudi stock FDT/资源表重新确认：`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoPlatform.cpp:347`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoGmu.c:10-14` |
| DDR/BCM 地址、电压/带宽表、频率等级表 | diting live DT 的板级数据，不是 yudi 数据；不得复制：`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoPowerProfile.h:1-17`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoPower.c:106-156` |
| 共享 RPMh 写者/触控/Wi-Fi/ADSP 槽位所有权 | 依赖 diting 外设与 XNU 写者布局；yudi 需自己的 writer registry/lease：`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingPower/DitingPlatformResources.h:8-16`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingPower/DitingPlatformResources.cpp:108-118` |
| diting 固件路径/名字/哈希（`gmu_gen70000.bin`、`a730_sqe.fw`、`a730_zap.*`、`adsp.mbn` 等） | 必须使用 yudi 自己的固件来源、版本与哈希：`8451e9de61c5eb6144bcb888609bff5a5efc34d6:scripts/stage-diting-firmware.py:27-29` |
| diting 专属名称、boot-arg、服务名、日志前缀 | 不得带入 yudi：`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoPlatform.cpp:342-343,406-410`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoClient.cpp:244-254` |

### 2.2 S1（GMU / HFI / RSCC-PDC / 电源握手）

#### 可吸收项

| 项 | 行为 / 布局 / 时序 / 判据 | 上游参考 |
| --- | --- | --- |
| S1-A1 一次性启动前置与失败 poison | 检查 platform_ready、CM3 是否处于 reset、RSCC seq busy 为 0、HFI 状态 bit0 未置位；attempted/poisoned 后拒绝重入；写后失败置 poisoned 并保留资源 | `8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoGmu.c:68-102,155-177`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoGmu.h:63-70` |
| S1-A2 RSCC/PDC 顺序与写后屏障 | 按固定顺序配置 RSCC status/PDC slave/hidden TCS/override/seq start/match/seq mem，再配置 PDC GPU seq/enable、CX FAL/TCM；每步写后屏障，失败 poison；具体寄存器数值需用 yudi FDT/stock 证据重验 | `8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoGmu.c:103-121`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/README.md:136-141` |
| S1-A3 固件上传布局与版本观察 | 先规划固件区块再清零/上传 cache 与 TCM；从 DTCM 读 core/HFI 版本仅作观察；发布 DMA 前完成 cache 维护；固件字节/路径/哈希由 yudi 自己提供 | `8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoGmu.c:92-143`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/AdrenoFirmware.c:1-70` |
| S1-A4 GBIF halt 在 CM3 启动前释放 | 在 CM3 释放前写 GBIF halt=0 并回读 0；地址换算与窗口边界必须复用 yudi 自己已验证的映射，不直接套 diting 偏移 | `8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoGmu.c:155-164`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/README.md:36-38` |
| S1-A5 HFI 现代队列布局与边界校验 | 17 个 header slot/210 dwords、3 个队列、队列数据位于 848 B（16B 对齐）而非下一页；reserved 字段保持 0；debug priority 40；1024-word ring；header 编码、sequence mod 4095、padding `0xfafafafa`；所有索引/对齐/容量检查失败即 poison | `8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoHfi.c:1-68`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoHfi.h:23-56`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/README.md:104-110` |
| S1-A6 HFI 真实 ACK 判据 | 必须匹配真实 ACK 类型与 pending sequence；F2H 错误/其他 sequence 包只计数跳过；firmware error 置错并 poison；无 ACK 不得伪造成功；notify 失败 poison | `8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoHfi.c:69-118`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoHfi.h:35-56` |
| S1-A7 电源握手顺序与有界判据 | 实际 ACK 后才推进：PERF(58 words) → BW(159) → CORE_FW_START(1) → blocking GX/BW vote(3)，命令 ID 4/3/14/30；每步 1 s/总 4 s 上限、100 us 轮询；不确定即 poison/retain；具体 payload 表属于 yudi 数据 | `8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoGmu.c:188-238`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoGmu.h:77-86` |
| S1-A8 Hold GPU OOB/START 顺序 | 清 stale ACK31、确认 info bit31 未置位、置 SET30、等 info31、清 ACK31、发 HFI START10、等 ACK；失败只释放自己的 OOB 并 poison/retain | `8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoGmu.c:240-280`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoGmu.h:87-89` |

#### 不可吸收项（S1）

| 项 | 原因 / 上游位置 |
| --- | --- |
| Diting GMU/RSCC/PDC/CX 物理窗口、chip-id/中断号/SID/计时器偏移等板级事实 | 必须由 yudi stock FDT/固件/日志建立：`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoGmu.h:12-31`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoGmu.c:10-14` |
| Diting 时钟 PLL 具体 L/alpha、校准值、`0x9534`/分支序列等 board profile 数值 | 必须按 yudi GPUCC/stock 证据重验，不照搬：`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoClocks.c:84-101,135-141`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoPlatform.cpp:354-366` |
| Diting 固件路径/字节/哈希、GMU/HFI 版本假设 | 使用 yudi 自己固件输入：`8451e9de61c5eb6144bcb888609bff5a5efc34d6:scripts/stage-diting-firmware.py:27-29`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoPlatform.cpp:377-381` |
| Diting 电源等级/DDR 带宽表/PMIC 电压表 | 板级数据，不得复制：`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoPowerProfile.h:1-17` |
| Diting `diting_adreno_start` 等 boot-arg 与启动线程策略 | 属于 diting 集成层：`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoPlatform.cpp:406-414` |

### 2.3 S2（内存 / SMMU / CP / ZAP / fence）

#### 可吸收项

| 项 | 行为 / 布局 / 时序 / 判据 | 上游参考 |
| --- | --- | --- |
| S2-A1 SMMU 上下文独占与容量判据 | 读取实际 ID/stream 容量，拒绝 live/foreign stream 与冲突 bank；只租用自己确认停止的 master/stream；按角色区分 lower/upper TTBR；失败保留资源、不回收： | `8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoSmmu.c:19-63`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoSmmu.h:26-51` |
| S2-A2 CP 准备顺序与检查 | 校验硬件 stream 容量/编码，拒绝 busy 或格式不符的 stream；配置 context/ACTLR/stream；分配页表并建立映射；分配/映射 SQE/ring/memptrs/scratch 并发布；失败 poison/retain；具体 ACTLR/SID 必须来自 yudi DT | `8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoCp.cpp:326-412`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/README.md:41-48` |
| S2-A3 CP 冷启动顺序与真实完成判据 | 先要求 prepared/未 started；Hold GPU；等待 GX power/clock 状态；hardware_init；ring attach；CP_ME_INIT bootstrap 并等待 drain；ZAP 认证；nonsecure switch 并等待 drain；提交真实 CP 写内存命令并等待 fence；校验 CP 写值；IRQ attach/program；timer 读数非 0；最后发布 client | `8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoCp.cpp:414-469`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/README.md:21-30` |
| S2-A4 ZAP 规划/执行判据 | ELF32 little-endian 元数据校验；一个可加载代码段与一个独立签名文件；边界/重叠/对齐检查；PAS 调用顺序（init-image → relocation setup → copy → auth/reset）；失败 retain，不自动发布；PAS 号/保留物理区/固件文件必须来自 yudi | `8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoZap.c:9-132`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoZap.h:53-70` |
| S2-A5 fault-first 与 fence/IRQ 策略 | 等待/提交时检查 SMMU/CP/RBBM fault；fault 即 poison 并保留 BO/DMA；IRQ 唤醒用有界 fallback；必须真实 CP fence 与内存写回读，不用 idle/旧 fence 代替 | `8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoCp.cpp:64-140,414-468`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/README.md:39-39,61-77` |
| S2-A6 DMA 退休失败不回收 | release 失败即 poison，保留 slot/core 与页面，不重用失败 DMA；scanout 交付后不确定也保留页面与旧帧 | `8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoClient.cpp:87-105`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoScanout.cpp:786-790` |

#### 不可吸收项（S2）

| 项 | 原因 / 上游位置 |
| --- | --- |
| `DitingAdrenoCpProfile.h` 及由 NothingOSS 生成的寄存器/表 | `GPL-2.0-only`，禁止复制/改写/衍生：`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoCpProfile.h:1-25`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoCp.cpp:4` |
| Diting SID/stream/bank/ACTLR/中断号/上下文窗口等板级值 | 需 yudi 自己 DT/stock 证据：`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoCp.cpp:30-41,357-364,449-450`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoPlatform.cpp:260-265` |
| Diting ZAP PAS13/保留物理地址/固件文件名（`0x8b91a000/0x2000`、`a730_zap.*`） | 板级/固件输入，必须由 yudi 自己的 DT/固件确定：`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoZap.h:10-11,53-65` |
| Diting 专属 SQE/ZAP/GMU 固件字节与加载路径 | 使用 yudi 自己的固件来源与哈希：`8451e9de61c5eb6144bcb888609bff5a5efc34d6:scripts/stage-diting-firmware.py:27-29`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoCp.cpp:20-21` |
| Diting IOVA/BO 池/window 布局与 boot-arg | 板级/ABI 选择，不能照搬：`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoCp.cpp:30-31,397-408,464-466`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoClient.cpp:17-28` |

### 2.4 S3（Metal / IOUGPU / 用户态 ABI / scanout 呈现边界）

#### 可吸收项

| 项 | 行为 / 布局 / 时序 / 判据 | 上游参考 |
| --- | --- | --- |
| S3-A1 用户客户端生命周期与失败保留 | 客户端 slot 有上限；mount 失败不泄漏；close 时 release 失败则保留 core/slot 且不回收；操作锁串行化；等待 fence 有界且不长期占用全局锁 | `8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoClient.cpp:57-105,180-210` |
| S3-A2 真实后端就绪后才发布 | 只有 CP ready 且真实 fence 成功后才发布 client；发布前检查 parent class/ABI 尺寸；不伪造 Metal 服务/AGX provider；plugin 名称/属性必须使用 yudi 自己 21H461 的值 | `8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoAccelerator.cpp:19-51`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoClient.cpp:227-256` |
| S3-A3 呈现边界与未提交区分 | 只有真实命令完成才 retire；交付后 timeout/error 保留 DMA 与旧帧；`NotSubmitted` 与失败/unknown fence 区分，CPU fallback 不与 DMA 竞争；恢复连接不踢掉现有 owner | `8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoScanout.cpp:695-747,750-805`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/README.md:69-77` |

#### 不可吸收项（S3）

| 项 | 原因 / 上游位置 |
| --- | --- |
| `DitingIOAcceleratorABI.h` 的 20G81/22H374 IOAcceleratorES 结构布局与 metaclass 构造 | 面向 diting 的 iPadOS 18/22H374，不适用于 yudi 17.7.11/21H461：`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingIOAcceleratorABI.h:1-11`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoAccelerator.cpp:24-34` |
| Diting Metal plugin/service 名称与属性 | 必须用 yudi 自己的 ABI/plugin 名：`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoAccelerator.cpp:43-46`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoClient.cpp:244-254` |
| `DitingScanoutWire.h` 的 wire 常量/结构布局与 DPU/DSI/面板/低内存 panel-pool 布局 | diting 面板/DPU/ABI 专属，不得复制；yudi 呈现需自己板级/ABI 设计：`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingScanoutWire.h:1-16`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoScanout.cpp:1-5,58-68,111-117` |
| 用户客户端窗口/selector/固定记录 ABI | diting 22H374 用户态兼容层，不得套到 yudi：`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoClient.cpp:2-28,227-236` |

## 3. 跨 owner 不可吸收汇总

| 类别 | 明确禁止 | 上游参考 |
| --- | --- | --- |
| TCS 槽位 | 不得硬编码或照搬 diting 的 touch/shared/GPU/sleep 槽位映射；必须由 yudi 自己的 FDT/lease 决定 | `8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingPower/DitingPlatformResources.h:6-16`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoPlatform.cpp:109-118` |
| DDR/BCM 地址与表 | 不得复制 diting 的 power level/DDR bandwidth 表或 BCM 地址；yudi 使用自己 stock cmd-db 与板级数据 | `8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoPowerProfile.h:1-17`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoPower.c:106-156` |
| 固件路径/字节/哈希 | 不得复制 diting 固件名、路径、哈希或假设版本；yudi 固件输入独立 | `8451e9de61c5eb6144bcb888609bff5a5efc34d6:scripts/stage-diting-firmware.py:27-29`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoCp.cpp:20-21` |
| PMIC/面板/DPU/board | 不得复制 diting 的 panel/DPU/DSI/PMIC/board 配置、寄存器表、低内存 panel-pool 与面板 ID | `8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoScanout.cpp:1-5,58-68,111-117`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingPower/DitingPlatformResources.h:6-16` |
| Metal ABI | 不得复用 diting 的 20G81/22H374 `IOAcceleratorES` 布局、plugin 名、客户端 selector/记录格式 | `8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingIOAcceleratorABI.h:1-11`；`8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoClient.cpp:2-28` |
| GPL 文件 | `DitingAdrenoCpProfile.h`（GPL-2.0-only）不得复制、改写、摘录或生成衍生表；yudi 的寄存器定义必须来自 yudi 自己的合法来源 | `8451e9de61c5eb6144bcb888609bff5a5efc34d6:drivers/DitingAdreno/DitingAdrenoCpProfile.h:1-25` |

## 4. 阶段 A/B/C 边界

| 阶段 | 允许内容 | 明确禁止 | 授权 |
| --- | --- | --- | --- |
| **阶段 A（本轮）** | host-only 文档、合同、fake backend 负例与 runner 接入；可新增/修改 `yudi_rpmh_transport.*`、`test_yudi_rpmh_transport.c`、`run-rpmh-transport-tests.sh`、`run-host-tests.sh` 调用和本文 | 不接 XNU；不碰硬件；不写真实 MMIO/RPMh/DDR/SMMU/CM3（尤其 `CM3_SYSRESET`）；不改 `yudi_gmu.c/.h`、`yudi_cx_power.*`、probe、archive、构建脚本、boot-arg、pin、DTS/board；不生成 stage31/32 候选；不放宽 eligibility/stage gate；不执行设备操作 | 本任务用户指令 |
| **阶段 B（需用户单独授权）** | 在 S0/S1/S2/S3 各自所有权内把 host 合同接入 release source/gated API/revalidate、local-only binding/collector、字段映射和负例；仍保持生产 stage31 不可达、`release_ready=0`、`commit_report=NOT_RUN`、lease purpose `-147` 不变 | 不接 XNU/不碰硬件/不改 AdrenoMetal pin；不得用 fake 生产 `COMPLETE`；不得改变 eligibility/stage gate；不得绕过 `-147`；生产构建不得定义 test-only seam 符号 | 必须用户单独授权；S4 复核 |
| **阶段 C（需用户单独授权 + 设备授权）** | 真实 RPMh transport、lease purpose 路径、真实 provider、XNU/probe 接线、stage31/32 候选和真机验证；由 S0/集成统一改共享探针/构建脚本/clock 测试 | 未经 S4 独立复核不得改变 eligibility/stage gate；无真实 transport 前 `commit_report` 不得离开 `NOT_RUN`；不得改 AdrenoMetal pin；不得执行未授权的 fastboot/adb/刷机/启动/日志读取 | 必须用户单独授权；真实设备操作每次另行授权；S4 独立取证 |

阶段 A 的 host PASS 只证明合同状态机与负例行为，不证明真实 RPMh/RSC 硬件提交、DDR 生效、GMU/HFI 启动、CP/Metal 或 scanout。

## 5. 验收方式

### 5.1 本轮 S0 验收（已执行）

```sh
CC=clang YUDI_GPU_BUILD="$PWD/build/yudi-gpu-host" \
  bash scripts/yudi-gpu/run-rpmh-transport-tests.sh
```

覆盖：

- fake backend 正常路径（progressed + ISSUED|COMPL + idle + cleanup，检查写入布局/顺序）；
- fresh-IRQ 路径与调用方自选 TCS slot/命令 slot 几何；
- timeout、partial completion、stale completion unconfirmed；
- 重复进入（完成后 `ERR_REENTRY`，retained 后 `ERR_RETAINED`，retained 后 `init` 拒绝）；
- 错误 TCS（descriptor `tcs_bit`/`tcs_id` 不一致、越界、busy TCS）与非法参数（空指针、count/slot/msgid/address/wait/timeout/offset/overflow/缺回调）；
- pre-write IO 不 retained；post-write write/barrier/clear-timeout/cleanup 失败 retained 且不重试；
- ASan+UBSan（带 sanitizer 自检）与 `-O2` 双构建通过。

接入位置：`scripts/yudi-gpu/run-host-tests.sh` 在 `run-icc-release-tests.sh` 之后调用 `run-rpmh-transport-tests.sh`。完整 `run-host-tests.sh` 仍依赖本地 `../UniXNU` 主源码与 GMU 固件；本沙箱按既有方式只运行独立 host runner 与相关回归。

### 5.2 后续各 owner 验收要求

| owner | 验收内容 |
| --- | --- |
| S0 | host 合同与负例全通过；真实 transport 仍须等阶段 C；`release_ready`/eligibility 不变；plan/topology hash 必须来自真实 provider 字节重算，不能用常量 |
| S1 | GMU/HFI 行为在 yudi 自己的窗口/固件/DT 上重验；host 负例覆盖 timeout/partial/poison/retain；未获授权不得写 `CM3_SYSRESET`；真实 ACK 不得伪造 |
| S2 | SMMU/CP/ZAP/fence 合同与 yudi DT 绑定；fault-first、真实 fence/内存回读、失败保留 DMA；不得使用 GPL profile 表 |
| S3 | yudi 17.7.11/21H461 ABI 报告与 host 合同通过；不得复用 diting 22H374 ABI；只有真实后端/真实 fence 后才发布 |
| S4 | 独立复核实现与上游文本无复制、GPL 未混入、board/固件/TCS 事实来自 yudi 证据、证据语义未放宽；未通过前不合并、不放行 stage31 |

## 6. 来源清单（上游 commit `8451e9de61c5eb6144bcb888609bff5a5efc34d6`）

| 文件 | 行 | 许可证/备注 |
| --- | --- | --- |
| `drivers/DitingAdreno/DitingAdrenoPlatform.cpp` | 44-49, 107-174, 199-305, 320-414 | BSD-2-Clause-Patent；transport/平台启动行为参考 |
| `drivers/DitingAdreno/DitingAdrenoPower.c` | 24-156 | BSD-2-Clause-Patent；payload/表构建行为参考，数值不可复制 |
| `drivers/DitingAdreno/DitingAdrenoPower.h` | 24-46 | BSD-2-Clause-Patent；payload 形状参考，数值不可复制 |
| `drivers/DitingAdreno/DitingAdrenoPowerProfile.h` | 1-17 | 板级 profile 表，不可复制 |
| `drivers/DitingAdreno/DitingAdrenoGmu.c` | 10-14, 68-280 | BSD-2-Clause-Patent；GMU/RSCC/PDC/HFI 启动行为参考 |
| `drivers/DitingAdreno/DitingAdrenoGmu.h` | 12-31, 63-89 | BSD-2-Clause-Patent；接口/板级事实参考 |
| `drivers/DitingAdreno/DitingAdrenoHfi.c` | 1-120 | BSD-2-Clause-Patent；HFI 队列/ACK 行为参考 |
| `drivers/DitingAdreno/DitingAdrenoHfi.h` | 23-56 | BSD-2-Clause-Patent；HFI 合同参考 |
| `drivers/DitingAdreno/DitingAdrenoClocks.c` | 84-155 | BSD-2-Clause-Patent；时钟序列行为参考，PLL/board 数值不可复制 |
| `drivers/DitingAdreno/DitingAdrenoSmmu.c` | 19-85 | BSD-2-Clause-Patent；SMMU 生命周期行为参考 |
| `drivers/DitingAdreno/DitingAdrenoSmmu.h` | 26-51 | BSD-2-Clause-Patent；SMMU 合同参考 |
| `drivers/DitingAdreno/DitingAdrenoCp.cpp` | 1-140, 326-469 | MIT；CP 启动行为参考；第 4 行包含 GPL profile，禁止复制 |
| `drivers/DitingAdreno/DitingAdrenoCpProfile.h` | 1-25 | **GPL-2.0-only；禁止复制、改写或衍生** |
| `drivers/DitingAdreno/DitingAdrenoZap.c` | 9-132 | BSD-2-Clause-Patent；ZAP 规划/执行行为参考 |
| `drivers/DitingAdreno/DitingAdrenoZap.h` | 10-11, 53-70 | BSD-2-Clause-Patent；PAS/保留区为板级事实，不可复制 |
| `drivers/DitingAdreno/DitingAdrenoAccelerator.cpp` | 19-51 | MIT；发布门控行为参考，ABI/名称不可复制 |
| `drivers/DitingAdreno/DitingAdrenoClient.cpp` | 2-28, 57-105, 180-256 | MIT；客户端生命周期行为参考，ABI/名称不可复制 |
| `drivers/DitingAdreno/DitingIOAcceleratorABI.h` | 1-11 | MIT；diting 22H374 ABI，不可复制 |
| `drivers/DitingAdreno/DitingAdrenoScanout.cpp` | 1-5, 58-68, 111-117, 695-805 | BSD-2-Clause-Patent；呈现保留行为参考，DPU/面板/布局不可复制 |
| `drivers/DitingAdreno/DitingScanoutWire.h` | 1-16 | BSD-2-Clause-Patent；diting wire ABI，不可复制 |
| `drivers/DitingAdreno/README.md` | 21-77, 104-110, 121-155 | 文档参考；不复制文本 |
| `drivers/DitingPower/DitingPlatformResources.cpp` | 54-137 | BSD-2-Clause-Patent；共享 RPMh 写者/锁行为参考，槽位不可复制 |
| `drivers/DitingPower/DitingPlatformResources.h` | 6-16 | BSD-2-Clause-Patent；TCS 槽位映射为 diting 专属，不可复制 |
| `scripts/stage-diting-firmware.py` | 27-29 | diting 固件文件名/分组，不可复制 |

以上仅作为行为来源记录；本仓实现不包含上述文件的源码、注释、表格或测试文本。
