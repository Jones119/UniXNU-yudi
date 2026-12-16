# yudi RPMh/RSC 锁、owner、generation 与 freshness 静态审计

日期：2026-12-15  
范围：仅静态审计和证据模型；不修改 GMU/HFI/键盘/ICC 实现，不提出或实施新的硬件写序列。

## 0. 结论摘要

1. 固定 Linux 源码中不存在覆盖“键盘 RSC 直写 + display voter + 未来 GPU/ICC”的单一全局锁。存在的是多个不同层级的软件锁：RSC controller 的 `drv->lock`、RSC cache 的 `cache_lock`、每个 BCM voter 的 `voter->lock`，以及 BCM voter 注册用的 `bcm_voter_lock`。
2. 键盘探针直接写 apps DRV2 MMIO，不调用 Linux `rpmh_write*`，因此不会取得同一 `drv->lock`/`cache_lock`；即使改走 Linux API，也只进入对应 controller 的锁域，不会自动与独立 display DRV/voter 或 XNU 中的其他直写者互斥。
3. 固定驱动使用的 RSC 寄存器接口没有提供 HLOS 可读的“当前 owner、全局 RSC generation、global commit generation、latest-transaction ID”。`tcs_in_use`、`req[]`、ledger generation、read sequence、VCD 都是不同层次的软件或命令组织概念，不能统称硬件全局代次。
4. `CONTROL/STATUS/CMD_ENABLE/MSGID/CMD_STATUS/IRQ_STATUS` 只能证明该 TCS/命令在 RSC/AOSS 协议中的 trigger、issued、complete、IRQ 等状态；不能证明其他软件客户端没有使用该 TCS，也不能单独证明 cleanup、全局排序或 DDR 带宽已生效。
5. 要求一个可读取的“硬件全局 RSC generation”作为 release gate，在固定证据中没有依据。若该字段实际表示软件聚合/快照代次，应改名为 `software_ledger_generation`、`observed_software_generation` 等；`rsc_generation*` 在取得新的厂商/硬件证据前应保持 UNKNOWN，而不是要求一个非零观测值。
6. 对未来 `ddr_commit`/stage31，最小可行模型是“明确 writer 注册表和锁域 + 排他 TCS 软件租约 + 当前 boot session/read sequence + 软件 ledger/topology generation + 自包含命令与逐阶段证据”。它可以支持限定范围内的提交资格判断，但不能宣称全局 owner、跨 voter 顺序或全局 DDR completion。

## 1. 证据来源与等级

### 1.1 固定源码

固定仓库：`MiCode/Xiaomi_Kernel_OpenSource`，分支 `yudi-t-oss`，commit `202c7eaa479bdee197467e5e9c044a0d07234bf6`。  
本地只读仓：`/home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/.cache/yudi-kernel-oss`。

| 文件 | SHA-256（`git show HEAD:<file>`） |
| --- | --- |
| `drivers/soc/qcom/rpmh-rsc.c` | `fd90094dbb4bb4779ad237d5dad6b2052101ed04119a2288d37f818cb508b9f5` |
| `drivers/soc/qcom/rpmh.c` | `95077148de3c957811cf458c399d2919765b4dfdfcf76d72a7aba87bd81a81f3` |
| `drivers/soc/qcom/rpmh-internal.h` | `fb49201a2ef6893a84c665b87bd45360a019fd3c7066b6c9b32d94a3b9bb5d7c` |
| `include/soc/qcom/tcs.h` | `641d7f5585d47810fb05ee0f1d919a601af2a5a4d910ae8c72080cef5138e644` |
| `drivers/interconnect/qcom/bcm-voter.c` | `c5792bace31068abad8a873f958dbab7608776be0d7cfb34d4051e68aa061ab9` |
| `drivers/interconnect/qcom/bcm-voter.h` | `f2f98cda9b2542a3bbb1d18b5774406bd81a4bb755784e287b9e689cf1501a97` |

行号按上述 commit 的文件内容。该快照是同机型硬件参考，不等于当前 XNU 已运行这些 Linux 锁，也不证明未列出的寄存器不存在。

### 1.2 本地实现与已提供现场证据

- `scripts/YudiKeyboardProbe.cpp`：`rpmhRegulatorWrite()` 直接计算 apps RSC TCS/command MMIO 偏移并写 WAIT/MSGID/ADDR/DATA/ENABLE/CONTROL；`writerSummary()` 将 `owner/rsc_generation/freshness/unified_lock/cross_voter_order` 固定记为 0。
- `scripts/yudi-gpu/yudi_icc_census.h`：区分 `ledger_generation`、`observed_generation`、`rsc_generation`、`freshness`、`ownership`、`unified_lock`、`cross_voter_order`。
- `scripts/yudi-gpu/yudi_icc_census.c:172-178,240-251,300-301`：当前资格模型要求 ledger/observed generation 一致、freshness current、`rsc_generation_valid == OBSERVED` 且 `rsc_generation != 0`。
- `scripts/yudi-gpu/yudi_icc_commit.c`：使用 `recompute_generation`、`observed_generation`、`before/after_generation` 和平台 `proof`，这些是软件 ledger/事务证据，不是硬件全局代次。
- 已提供的 session `4A3B5837-EBE0-48B7-954B-804874E25A01` 事实：stage40 完成 apps DRV2 8 TCS × 16 CMD 只读快照；keyboard writer-v1 记录六次 TCS0 LDO 写，`MSGID=0x10108`、`status=00010101`、`polls=1`、`rc=0`、`cleanup=1`；这些写发生在 census 之后，六个 ADDR/DATA 与 census 命令字不匹配；66 条 writer evidence 全部因 `census_command_word_mismatch` 被拒绝，census 的 16 条旧命令仍为 `HISTORY_OR_STALE_UNKNOWN/current=0`。

上述 session 计数作为任务方已提供证据引用；本轮未重新解析设备日志，也未进行任何设备访问。

### 1.3 证据等级

- **源码事实**：固定源码或本仓可定位实现直接显示。
- **推断**：由源码事实和已提供现场证据推导，但没有运行时全局实验证明。
- **UNKNOWN**：固定证据不能确认，或需要额外硬件/厂商/真机证据。

## 2. 问题 1：Linux RPMh 的各把锁分别保护什么

### 2.1 `drv->lock`：单个 RSC controller 的 TCS 分配与回收

**源码事实**：

- `rpmh-internal.h:113-154`：`rsc_drv` 含 `tcs_in_use` 位图、`spinlock_t lock`、`tcs_wait`；注释明确 `tcs_in_use` 是 ACTIVE_ONLY 传输的软件状态，访问必须持 `drv->lock`。
- `rpmh-rsc.c:219-232`：`tcs_is_free()` 就是 `!test_bit(tcs_id, drv->tcs_in_use)`，调用者必须持锁。
- `rpmh-rsc.c:592-620`：`claim_tcs_for_req()` 在持锁状态下检查同地址在途请求并寻找空闲 TCS。
- `rpmh-rsc.c:644-679`：`rpmh_rsc_send_data()` 持 `drv->lock` 等待/申请 TCS、设置 `req[]` 和 `tcs_in_use`，然后解锁再写命令并 trigger。
- `rpmh-rsc.c:460-470`：TX done IRQ 中重新持锁清除 `tcs_in_use` 并唤醒等待者。

结论：它保护的是**该 `rsc_drv` 实例的 TCS 软件租约/在途状态和同地址冲突检查**，不是整个 SoC 的 RPMh 寄存器，也不是 display/GPU 各自 voter 的聚合值。

### 2.2 `ctrlr->cache_lock`：RPMh cache、dirty/batch 与 solver 状态

**源码事实**：

- `rpmh-internal.h:78-95`：`rpmh_ctrlr` 含 cache list、`cache_lock`、`dirty`、`batch_cache`。
- `rpmh.c:126-176`：`cache_rpm_request()` 持 `cache_lock` 更新 sleep/wake cache。
- `rpmh.c:314-321`：batch cache 入队持锁；`rpmh.c:514-542` flush 使用 `spin_trylock(&ctrlr->cache_lock)`。
- `rpmh-internal.h:132-134` 还规定若同时需要 `drv->lock` 与 cache lock，顺序为 `drv->lock` 后 `cache_lock`。

结论：它保护**该 controller 的软件缓存、batch/flush 状态及部分 solver 状态**；不等同于 TCS 硬件完成锁，也不是跨 controller 全局锁。

### 2.3 `voter->lock`：单个 BCM voter 的聚合、排序和 commit list

**源码事实**：

- `bcm-voter.c:23-37`：每个 `bcm_voter` 有 `mutex lock`，保护 commit/wake/sleep lists。
- `bcm-voter.c:276-293`：加入 commit list 持该 mutex。
- `bcm-voter.c:309-410`：`qcom_icc_bcm_voter_commit()` 持 `voter->lock` 完成 aggregate、VCD 排序、命令生成、RPMh batch 发送及 list 迁移。

结论：它保护**该 voter 实例的 BCM 投票聚合和提交顺序**。不同 voter（例如 apps 与 display）没有由这把锁建立的共同顺序。

### 2.4 `bcm_voter_lock`：voter 注册/查找

**源码事实**：`bcm-voter.c:20` 定义静态 `DEFINE_MUTEX(bcm_voter_lock)`；`234-267`、`448-471` 用于 voter 列表/注册路径。

结论：它保护 **voter 的全局注册表**，不是每次 BCM commit 的全局事务锁。

### 2.5 是否存在单一全局锁

**结论：源码事实为“未见”，推断为不存在覆盖所有这些写者的单一全局锁。** 上述锁的作用域分别是 controller、cache、voter 和注册表。固定源码不能证明 XNU 或厂商其他固件没有额外锁，但那些锁不在此证据链内。

## 3. 问题 2：键盘直写能否与 Linux rpmh-rsc 软件锁互斥

**源码事实**：

- `YudiKeyboardProbe.cpp:362-401` 的 `rpmhRegulatorWrite()` 直接 MMIO 写 WAIT/MSGID/ADDR/DATA/ENABLE/CONTROL，并自行 poll/cleanup。
- 该路径没有调用 `rpmh_write*`、`rpmh_rsc_send_data()`，也没有获取 `drv->lock`、`cache_lock` 或任何 BCM voter mutex。
- Linux 的 `tcs_in_use` 只有经过 `rpmh_rsc_send_data()`/TX done IRQ 才会置位/清除。

**结论**：

- 键盘直写与 Linux `rpmh-rsc` 的 `drv->lock` **不可能仅靠当前调用路径互斥**；它甚至不会更新 `tcs_in_use`。
- 如果 XNU 中根本没有运行这套 Linux锁，则“取得同一把 Linux 锁”在当前环境中没有实际意义；必须建立 XNU 自己的 writer registry/lock 域。
- 要形成真正的统一锁，至少需要改造或包装：
  1. keyboard LDO/regulator 直写入口；
  2. apps RSC 上其他 XNU 直写者；
  3. display 路径及其 DRV/voter（若要求跨 DRV 顺序，需要更上层的全局排序锁，而不是复用 apps `drv->lock`）；
  4. 未来 GPU/ICC `ddr_commit`；
  5. 任何 recovery、solver、fast-path 或固件/ACP 写者。
- 验证条件：所有写者都经过同一锁/租约入口；锁覆盖“选择 TCS → 写命令 → trigger → 完成/超时 → cleanup → 释放租约”；异常路径不提前释放；并发和故障注入证明无两个 owner 同时使用同一 TCS。

## 4. 问题 3：硬件 owner / generation / transaction ID 与软件字段的对应

### 4.1 固定寄存器接口中未见 owner/generation

**源码事实**：`rpmh-rsc.c:58-94` 列出的驱动寄存器包括 IRQ enable/status/clear、TCS CONTROL/STATUS/CMD_ENABLE/WAIT/MSGID/ADDR/DATA/STATUS；没有 owner、global generation 或 latest-transaction ID 字段。`print_tcs_info()`（约 `779-817`）也是读取这些寄存器及软件 `tcs_in_use/req`。

**结论边界**：只能说“固定 Linux 驱动使用和读取的接口没有这些字段”。不能据此断言整个 SoC 绝无未使用/未文档化的只读 ID 寄存器；后者为 **UNKNOWN**。

### 4.2 现有模型字段应如何解释

| 名称 | 可证实/合理的含义 | 不能代表什么 |
| --- | --- | --- |
| `tcs_in_use` | **软件** bitmap，表示本 Linux `rsc_drv` 是否已分配 TCS | 不是硬件 owner，也不覆盖绕过 API 的键盘直写 |
| `tcs_group.req[]` | 软件保存的当前 ACTIVE 请求指针，供 TX done 使用 | 不是全局事务 ID 或硬件 generation |
| `ledger_generation` / `recompute_generation` | 本地 provider ledger 聚合/重算版本 | 不是 RSC 硬件代次，也不证明其他 voter 未变化 |
| `observed_generation` | 本次证据观察到的软件/ledger 版本，需与当前 ledger 比较 | 不是硬件全局 commit 序号 |
| `current_generation` | 当前软件 ledger 代次高水位 | 不是 RSC generation |
| `read_sequence` | 同一 boot session 内日志/快照读取顺序 | 不是硬件事务序号；跨 session 不可直接比较 |
| `boot_session` | 一次启动的身份（如 UUID） | 不是单调 generation |
| `freshness` | 证据是否对应当前 session/sequence/快照的分类 | 不是硬件完成信号 |
| `VCD` | BCM 的虚拟通道/提交顺序分组；同 VCD 最后一条命令置 COMMIT | 不是全局 commit generation |
| cmd-db/topology 标识 | 命令数据库/拓扑输入的版本或哈希证据 | 不是每次 RSC 提交的代次 |
| `rsc_generation` | 当前 census 模型中的待证字段；固定源码未给出硬件对应物 | 在重新定义前不能当作已观测的硬件全局代次 |

## 5. 问题 4：CONTROL/STATUS/ENABLE/MSGID/CMD_STATUS 各证明什么

**源码事实**：

- `rpmh-rsc.c:70-72`：`RSC_DRV_CONTROL=0x14`、`RSC_DRV_STATUS=0x18`，注释为“zero if tcs is busy”；`RSC_DRV_CMD_ENABLE=0x1C`。
- `rpmh-rsc.c:90-94`：`CMD_MSGID_RESP_REQ=BIT(8)`、`CMD_MSGID_WRITE=BIT(16)`；`CMD_STATUS_ISSUED=BIT(8)`、`CMD_STATUS_COMPL=BIT(16)`。
- `rpmh-rsc.c:352-389`：trigger 通过 CONTROL 的 AMC mode/trigger 位完成；写 CONTROL 本身不是完成证据。
- `rpmh-rsc.c:423-470`：TX done 读取 IRQ_STATUS，随后清 CMD_ENABLE、IRQ_CLEAR、CONTROL trigger，并清软件 `tcs_in_use`。
- `rpmh-rsc.c:797-817`：debug 路径把 `STATUS` 解释为 IDLE/BUSY，把 IRQ status 的 TCS bit 解释为 COMPLETED/PENDING；若 `ISSUED` 已置位而 `COMPL` 未置位，则认为 accelerator 尚未响应。

因此：

| 证据 | 能证明 | 不能单独证明 |
| --- | --- | --- |
| CONTROL AMC/trigger 写入或回读 | 驱动执行了 trigger 相关操作；某些模式位状态 | 所有命令已被 AOSS 接受/完成，或其他客户端未使用 |
| STATUS nonzero/zero | 该 TCS 当前 idle/busy 的硬件状态 | 空闲 TCS 属于哪个软件 owner；历史 ENABLE/ADDR 是否残留 |
| CMD_ENABLE bit | 该 command slot 被启用/仍启用 | 命令已 issued、已 complete，或 cleanup 已完成 |
| MSGID | 命令长度、write、response-request 等协议属性 | owner、generation、DDR 生效；`0x10108` 也不是事务 ID |
| CMD_STATUS ISSUED | 命令已 issued 的协议状态 | 所有命令完成、cleanup、全局顺序、DDR 生效 |
| CMD_STATUS COMPL | 该命令在 RSC/AOSS 协议层完成 | 其他 TCS/voter 完成、软件 cleanup、DDR 实际带宽测量 |
| IRQ_STATUS TCS bit | 该 TCS 的 TX done/完成事件（按驱动解释） | 全局所有 writer、DDR 生效或软件租约已释放 |
| cleanup rc / disabled 计数 | 执行者完成了自己的 disable/clear 步骤 | 全局 cleanup，或其他 client 的 TCS 也已清理 |

对键盘现场的直接推论：六次 `status=00010101`、`polls=1`、`rc=0` 和本 TCS cleanup=1，支持“该键盘操作在所选 TCS0 上看到 issued/complete 并执行了本地清理”；**不支持**统一锁、硬件 owner、全局 generation、跨 voter 顺序、全局 RSC/DDR completion。

## 6. 问题 5：如何区分空闲、残留、活动和他人使用的 TCS

**只读 `CONTROL/ENABLED/STATUS` 不足以证明独占所有权。** 理由：

- 硬件状态没有 software owner 字段（见问题 3）。
- `CMD_ENABLE`、ADDR/DATA、STATUS 可能保留历史值；idle 不等于从未被使用，也不等于没有软件仍持有租约。
- Linux 的“free”首先是 `!tcs_in_use`，不是仅看 STATUS；该位图对绕过 API 的写者无感知。
- 未知 XNU/display/固件写者不会更新本软件的 registry。

建议的分类模型（软件定义，不冒充硬件事实）：

1. **空闲可分配**：当前 writer registry/lock 持有全局写锁；无未过期租约；session/topology 匹配；预期的 ENABLE/WAIT/trigger 已处于规定的非活动状态，或经授权的初始化/清理已完成；没有未知 writer。
2. **历史残留**：命令字/ENABLE/STATUS 与当前 boot session 的任何租约和事务记录都不匹配，或来自旧 census/旧 sequence；只能标记 `HISTORY_OR_STALE_UNKNOWN`，不能直接当作可安全复用。
3. **本租约活动**：存在当前 session 的有效 lease/transaction ID，且处于 selected/written/triggered/waiting 状态；硬件 STATUS/ISSUED/COMPL 与记录相符。
4. **其他客户端活动或未知**：存在非本租约的 ENABLE/trigger/busy/issued 证据，或 registry 无法排除其他 writer。此时不得抢占、清理或 reuse。

独占租约至少应包含：`boot_session`、`domain/drv/tcs`、`owner_id`、单调 `lease_id`、`software_ledger_generation`、selection 摘要、获取/过期状态、cleanup 状态和释放者。租约超时不能自动等同于硬件已完成；超时后应保持 retained/UNKNOWN，除非有独立的 quiesce 证据和明确恢复授权。

## 7. 问题 6：BCM VCD、COMMIT/VALID、RPMh completion 与 DDR 生效

**源码事实**：

- `bcm-voter.c:44-54` 的 `cmp_vcd()` 按 `aux_data.vcd` 排序。
- `bcm-voter.c:130-157`：`VALID` 在 vote_x/vote_y 均为 0 时清除；`COMMIT` 由调用参数设置；`wait` 只在 commit 且 voter 的 `tcs_wait` 包含该 bucket 时设置。
- `bcm-voter.c:160-203`：同 VCD 分组，只有该 VCD 最后一条 BCM 命令设置 `commit=true`；这样同组命令在 COMMIT 前完成编程。
- `bcm-voter.c:309-360`：commit 在 voter mutex 内排序并调用 `rpmh_write_batch()`；TX done 完成来自 RSC 完成路径。

结论：

- **VCD 是提交顺序/依赖分组编号，不是全局版本号。**
- **COMMIT/VALID 是 BCM 命令数据中的控制位**：COMMIT 触发该 VCD 的提交，VALID 表示投票有效。
- **RPMh completion 是 TCS/AOSS 传输完成证据**，说明命令协议路径完成；它不是 DDR 带宽的直接测量或端到端生效证明。
- BCM 聚合/硬件投票可能最终影响 DDR/NoC，但固定源码没有提供“读取 DDR 实际 bandwidth 并与本次 commit 对比”的完成证据。

软件 ledger generation/freshness 应这样定义，才能防重放而不冒充硬件代次：

- `boot_session`：标识本次启动；不同 session 的 sequence/快照不得拼接。
- `read_sequence`：同一 session 内单调递增的读取/日志顺序；旧 sequence、回退 sequence、重复 sequence 必须拒绝或归入 stale。
- `software_ledger_generation`：每次聚合候选变化、client 请求变化或 floor/topology 更新时递增；提交前后必须比较，变化即不得发布成功。
- `observed_software_generation`：快照产生时观察到的 ledger generation；必须与当前 ledger 相等。
- `topology/cmd_db_generation`：命令库、BCM 映射、voter/domain 拓扑的内容版本（哈希/构建版本/显式快照 ID），与 ledger 分开保存。
- `transaction_id`：单次提交的软件唯一 ID，用于关联 selection、MMIO trace、poll、IRQ 和 cleanup；不是硬件全局 ID。
- `freshness`：`boot_session + read_sequence + software generation + topology ID + 读取完整性` 的联合分类，不是单独一个布尔硬件位。

## 8. 问题 7：未来 yudi ddr_commit 与 stage31 的最小前置模型

### 8.1 已知写者与锁域

至少为每个写者记录：

| 写者 | 已证据的入口/域 | 锁域状态 |
| --- | --- | --- |
| keyboard LDO probe | apps RSC DRV2、当前 TCS0 直写 | 未见统一锁；仅本操作 trace/cleanup |
| stage40 census | apps DRV2 8 TCS × 16 CMD 只读 | 只读，不构成 owner 或租约 |
| display/BCM voter | 独立 voter/可能独立 RSC DRV | 不得假设与 apps voter0 或键盘共锁；UNKNOWN |
| Linux rpmh/rsc（若运行） | per-controller `drv->lock`、`cache_lock` | 不覆盖 XNU 直写；当前 XNU 是否存在等价物为 UNKNOWN |
| 未来 GPU/ICC | `ddr_commit`/RSC command batch | 尚未接入统一 registry；不得声称已互斥 |

### 8.2 独占 TCS 的分配/租约条件

最小条件：

1. 所有**已知**会访问同一 DRV/TCS 集合的写者都进入同一个 XNU 软件锁/租约 registry；若只覆盖键盘和 GPU，就只能声明这两者互斥，不能声明 display/全局互斥。
2. 提交前确认 lease 空闲、session/topology 匹配、无未知 writer 警告、无同 ADDR 在途冲突。
3. 选择并锁定唯一 TCS，记录 `drv/tcs/command_count/lease_id`；写入期间其他注册写者不得复用。
4. 完成或明确 timeout/UNKNOWN 前不得释放 lease；cleanup 失败、generation 在发送后变化或提交状态未知时转入 retained。
5. 只读 census 不能作为租约；旧命令字匹配只能证明历史内容关联，不能授予所有权。

### 8.3 每次提交必须保存的证据

```text
boot_session, read_sequence, transaction_id, lease_id,
software_ledger_generation, observed_software_generation,
topology/cmd_db_generation, domain, drv, voter, tcs, bucket,
selection_rc, expected_command_count,
for each command index: MSGID, ADDR, DATA, ENABLE, WAIT,
trigger_value/trigger_rc, first/final STATUS,
issued/complete bit masks, polls, timeout_us,
irq_status/irq_clear if used,
submission class (NOT_SUBMITTED/SUBMITTED/UNKNOWN),
transport_rc, cleanup performed/rc/disabled mask,
before/after software generation, final lease state/retained flag
```

还必须保存命令字与当前 census/ledger 计划的匹配结果。键盘现场的 `census_command_word_mismatch` 说明：即使单次 MMIO 写成功，缺少“当前计划 → 当前命令字 → 当前 sequence”的绑定也不能被当前 census 接受。

### 8.4 哪些未知项阻止什么

**必须阻止 `ddr_commit` 成功或 CM3 release 的项**：

- 无法证明本操作对应的 TCS/命令确实提交并完成，或 submission 为 UNKNOWN；
- cleanup 失败、完成位不足、transport timeout、trigger 后状态不明；
- 发送前后软件 ledger generation 变化、session 不符、sequence 回退、拓扑不匹配；
- 当前聚合要求的命令计划与实际 MSGID/ADDR/DATA/ENABLE/WAIT 不一致；
- 调用方把 pending/timeout/未知结果当作成功；
- 需要全局/跨 voter 正确性，但统一锁和跨 voter 顺序未建立。

**可以通过“自包含 + 独占租约 + 当前软件代次”限定的项**：

- 不要求证明“硬件全局 generation 存在”；可用当前软件 ledger/topology generation 防止本软件旧状态重放。
- 不要求枚举所有历史客户端，才能执行一个**明确限定于已登记写者和已租约 TCS 的实验性操作**；但报告必须写“known-writer scoped”，不能声称全局独占。
- 不需要把其他 TCS 的历史残留全部清理，只要本 TCS 的选择、命令匹配、租约和活动状态可证，且不与本操作冲突。
- 单次 TCS 完成可支持“本操作在该 TCS 上完成”的结论；不能外推为全局 DDR completion。

对 stage31：若 `ddr_commit` 的目的只是满足 CM3 释放前的显式 DDR IB 门，则还必须有**本次 commit 与当前 GPU 请求的绑定及平台完成证据**。仅键盘六次写完成、旧 census 快照或 TCS0 STATUS/COMPL 不满足该条件。若无法证明全局 voter 聚合，只能把结论限制为“自包含已知写者范围内的传输完成”，并明确这不是绝对/全局 DDR 投票。

## 9. 问题 8：“硬件全局 RSC generation”是否是不存在/不可读的门

**结论：作为当前模型所要求的“HLOS 可读、全局、可观测的 RSC generation”，固定源码不支持其存在；继续要求 `rsc_generation_valid == OBSERVED && rsc_generation != 0` 会形成无证据可满足的门。** 但这不等于已证明硬件绝对没有任何未文档化 ID 寄存器，该项仍为 UNKNOWN。

建议改名（本论仅建议，未改代码）：

| 当前名称 | 建议名称 | 理由 |
| --- | --- | --- |
| `ledger_generation` | `software_ledger_generation` | 明确是本地聚合代次 |
| `observed_generation` | `observed_software_generation` | 避免被读成硬件观测 |
| `current_generation` | `current_software_generation` | 与 ledger 对应 |
| `freshness` | `snapshot_freshness` / `evidence_freshness` | 表示 session/sequence/拓扑新鲜度 |
| `ownership` | `lease_ownership_state` 或 `known_writer_lease_state` | 不冒充硬件 owner |
| `unified_lock` | `known_writers_unified_lock_state` | 明确只覆盖已登记写者 |
| `cross_voter_order` | `known_voter_order_state` | 不假设 display/apps 共锁 |
| `rsc_generation` | 若无证据则删除/保持 UNKNOWN；若实际表示快照序号，改为 `rsc_snapshot_sequence` | 不把 read sequence 叫硬件代次 |
| `rsc_generation_valid` | `rsc_generation_evidence_state` | 允许 UNKNOWN，而非强迫 OBSERVED |
| `observed_topology` 相关字段 | `topology/cmd_db_revision` | 与每次事务 generation 分开 |

在改名前，报告和日志应把 `rsc_generation=0` 解释为“无硬件 generation 证据/未定义”，而不是“硬件代次为 0”或“硬件代次校验失败”。

## 10. 改造范围与验证条件（仅列出，不实施）

若未来要建立真正统一的写者锁，需要：

1. 在 XNU 侧定义所有相关 DRV/voter 的锁域和 owner registry，明确 apps DRV2、display voter、GPU/ICC 是否属于同一全局排序域。
2. 将 keyboard、display、GPU/ICC、recovery/solver 等真实 MMIO 写入口全部改为经过同一 lock/lease API；不能只在 decoder 或日志中声明 `unified_lock=1`。
3. 锁覆盖完整事务生命周期，包括超时后的 retained/quiesce；禁止在 UNKNOWN 状态下强行清 ENABLE、trigger 或复用 TCS。
4. 用并发故障注入证明：两个注册写者不能同时持有同一 TCS；旧 session/旧 sequence/旧 ledger generation 不能被接受；发送后 generation 变化会 retain；cleanup 失败不会释放租约。
5. 用只读审计和完整命令字匹配证明 lease 与当前计划一致；任何未知 writer 都使“全局 ownership/order”保持 UNKNOWN。
6. DDR 生效若需更强结论，必须增加独立的 BCM/ICC 状态或 DDR 带宽证据；TCS completion 不能替代它。

## 11. UNKNOWN 清单

- 是否存在固定 Linux 驱动未使用的硬件 owner/generation/transaction-ID 寄存器。
- 当前 XNU 是否有其他未登记的 apps/display/PMIC/AOSS/固件 RPMh 写者及其锁。
- display 具体使用哪个 DRV/voter，是否与 apps voter0/TCS 集合存在硬件或软件顺序依赖。
- stage40 census 的 16 条旧命令与六次键盘写之间的完整时间线；本轮只采用任务方提供的 mismatch 结论，未重新解析日志。
- 六次键盘写之外是否有其他客户端在同一期间访问 TCS0。
- 每个 BCM commit 完成后 DDR/NoC 的实际生效时间和可读取证明。
- 键盘 `status=00010101` 中所有位的厂商完整语义；本审计只采用固定驱动对 ISSUED/COMPL 位的定义。
- 未来 GPU/ICC 聚合是否应贡献绝对峰值、sum 或 max_peak，以及如何与 display/其他 client 共享 ledger。
- 是否存在厂商要求的跨 voter 全局排序协议；固定 Linux voter 锁不能回答该硬件/固件策略问题。

## 12. R18 写者与锁上下文盘点（2026-12-15，源码离线）

本节只盘点本仓 XNU 代码，不把固定 Linux 驱动中的锁当作 XNU 已持有。apps RSC 指 `0x17a20000`、DRV2、TCS offset `0xd00`、TCS stride `0x2a0`、CMD stride `0x14`；其他 DRV/display 不并入该锁域。

| 文件/入口/线程 | 实际 RSC 范围与行为 | 现有锁 | 与键盘 TCS0–2 / 未来 ICC 的冲突 |
| --- | --- | --- | --- |
| `scripts/YudiKeyboardProbe.cpp::keyboardThread`，由 `yudi_keyboard_probe()` 用 `kernel_thread_start` 创建；`powerKeyboardSupplies()` 扫描 TCS0–2，`rpmhRegulatorWrite()` 写 WAIT/MSGID/ADDR/DATA/ENABLE/CONTROL、轮询 CMD_STATUS，成功后 DISABLE/WAIT_CLEAR/IRQ_CLEAR(`0xd08`)/CONTROL=0 | 六次完整单命令 LDO 事务；失败路径无成功 cleanup | 原实现无共享 RSC 锁 | **直接同域**；会占用扫描到的 TCS0–2，未来 ICC 也可能选择同一 TCS |
| `scripts/YudiGpuPowerProbe.cpp::yudi_gpupwr_probe`，由 display 的 `yudi_gpu_power_thread` 经 `kernel_thread_start` 创建；`yudi_rsc_find_active_tcs()` 扫描 `YUDI_RSC_ACTIVE_TCS_COUNT`，随后 `yudi_rsc_send_single()` | 选择 ACTIVE TCS 后一次完整 CX ARC 写，含 trigger/poll 和成功 cleanup；不是只读 | 未见 apps RSC 共享锁 | **同 DRV、同 TCS0–2 冲突域，但尚未接入同一 lock entry**；不能被 keyboard registry 声称为已覆盖 |
| `scripts/YudiGpuClockProbe.cpp::yudi_gpuclk_probe` 的 CX vote 前置路径；由 `yudi_gpu_clock_thread` 经 `kernel_thread_start` 创建，调用同样的 find/send helper | 与 GPU power 相同的一次 CX 写；后续 stage25/26/28/29/40 的 TCS/CMD snapshot 为只读 | CX vote 未见共享锁；只读 snapshot 无写锁 | **CX vote 是同域未接入写者**；只读扫描不占用 TCS，但可与并发事务读到变化中的状态 |
| `scripts/yudi-gpu/yudi_icc.c::yudi_icc_send_batch` 与 `yudi_icc_commit.c::yudi_icc_commit_run` | 已有受控 batch/commit 核心和 fake transport 测试；本仓当前 XNU stage40 不调用真实 RPMh transport，`YudiIccCommitTransport.send_segment` 未安装 | 旧 provider/ledger 资格检查不等于 MMIO 互斥锁 | 未来真实 ICC commit **必须**在同一 apps DRV 锁内覆盖 selection、整批命令、trigger、poll、generation 检查和 cleanup；当前无真实发送 |
| `scripts/yudi-gpu/yudi_icc_sampler.c`、`yudi_icc_census_probe.c`、stage40 emitter 及 GPU clock 的 RSC snapshot | 只读 geometry/control/status/enabled/wait/IRQ 和 CMD MSGID/ADDR/DATA/STATUS；`yudi_icc_sampler.c` 明确注释写操作不属于该文件 | 无写锁；census 要求只读 | 不选择/占用 TCS，不产生 MMIO 写；但不能把快照一致性等同于与其他写者互斥 |
| `scripts/YudiDisplayProbe.cpp` | 未发现直接映射或写 `0xaf20000`/apps `0x17a20000` 的 display RSC 路径；display 自身 DPU/DSI/线程不属于本 RSC 锁域 | display 相关锁/工作循环需按各自模块另行核对 | **不得把 display voter1 或 `0xaf20000` 混入 apps DRV2 锁**；其真实 RPMh/其他 EE 访问仍 UNKNOWN |
| 其他 OS、firmware、AOSS、PMIC、recovery/solver 或厂商客户端 | 本仓没有完整清单 | UNKNOWN | 仍是 global unknown；本盘点不声称其缺席 |

**锁原语与上下文依据**：XNU Kernel.framework `IOKit/IOLocks.h` 声明 `IORecursiveLockAlloc/Lock/Unlock/HaveLock`。`IORecursiveLockLock` 在线程间阻塞等待，明确不得用于 interrupt level 或持有 spinlock 时；同线程递归获取由 `HaveLock` 检测并拒绝。`IOLockAlloc` 的普通 mutex 也有相同上下文限制，且递归加锁会死锁。键盘/GPU 入口均为 `kernel_thread_start` 线程，不是中断上下文；键盘 RSC 事务内只有 MMIO 读、`IODelay`、既有 poll 和 IOLog，不调用 I2C/GPIO/PMIC/BCM voter，因此选择**可阻塞的 `IORecursiveLock`**，不使用自旋锁。

**锁顺序**：RSC 临界区内不得再获取 BCM voter、PMIC、I2C、GPU workloop/command gate 或其他可能反向获取 RSC 锁的对象。当前盘点未发现键盘/GPU CX 路径在持有这些锁时调用 RSC，但这不是对未知 XNU 客户端的全局证明。若未来某路径必须嵌套，应先单独证明全局顺序，不能在本 registry 内猜测。

**事务边界**：键盘从 `powerKeyboardSupplies()` 的 TCS 扫描前 acquire，覆盖六次 LDO 写及各自 poll/cleanup，在第六次 summary/cleanup 后 release；之后的 `IOSleep(20)`、TLMM/GPIO、GENI I2C 和 HID 流程不持锁。单次超时后保持既有控制流：不新增 cleanup、不重置 TCS、不改变 MMIO；若没有完成 cleanup，lease 只能进入 `RETAINED_UNKNOWN` 语义，不能伪装为已释放成功。未来 ICC 必须以同一 DRV lock entry 覆盖完整 batch，而不是逐命令加锁。

**未知写者对资格的影响**：GPU power/clock CX vote 属于“同一 apps DRV/TCS0–2 冲突域、但尚未使用该 lock entry”的已识别未登记写者，应记为 `SAME_DRV_UNREGISTERED_WRITER`，而不是 `UNKNOWN_NO_OTHER_WRITERS`。因此即使键盘 opt-in 锁工作正常，现有 scoped/global/stage31 eligibility 仍全部为 0；该开关只提供已接入键盘写者之间的软件互斥，不证明其他 EE、未知 XNU 写者、display 或硬件全局所有权。

## 13. GPU writers and shared registry integration review（2026-12-15）

### 13.1 范围、版本和证据等级

本节是对当前工作树源码的独立复核，不实现锁接入。基线同步后 HEAD 为 `1e626426e5525dafc78be8f3069ecc1459033f33`。定位所用 blob：

| 文件 | git blob |
| --- | --- |
| `scripts/YudiGpuPowerProbe.cpp` | `07416a616447eb6645ce31e7e07b318209a1e1b1` |
| `scripts/YudiGpuClockProbe.cpp` | `5bd0c7d8ab84ac4c953bbebda47dd28f8050c66e` |
| `scripts/YudiKeyboardProbe.cpp` | `bdae3cb2fd1804ce6774e544a2d746fea42583cc` |
| `scripts/yudi-gpu/yudi_cx_power.c` | `4574dfe3fd1ff880cfc5349406f1506964bef0ca` |
| `scripts/yudi-gpu/yudi_icc_lease.c` | `2f42ab66781d09efa7bca23189a6cd41239c2646` |
| `scripts/yudi-gpu/yudi_icc_lease.h` | `40570f92c204833968ea549ee12d3dacd65961bc` |

以下“源码事实”均指上述版本；“推断”只描述由调用关系得出的冲突/锁顺序风险。未做内核链接、真机并发或硬件实验，因此运行时是否实际重叠、其他 EE 是否同时访问仍为 UNKNOWN。

### 13.2 GPU power 写者：`yudi_gpupwr_probe`

**入口与线程（源码事实）**：

- `scripts/YudiDisplayProbe.cpp:673-695` 的 `yudi_gpu_power_thread()` 调用 `yudi_gpupwr_probe()`；`yudiGpuPowerStart()` 经 `kernel_thread_start` 创建线程，且以 `gpuPowerThreadStarted` 防止本进程重复启动。
- `YudiGpuPowerProbe.cpp:86-98`：由 `yudi-gpupwr` 启用；stage 1 为只读审计，stage 2/3 才进入 CX vote。stage 3 在 vote 后还执行 CX GDSC enable、`IOSleep(5000)` 和 collapse。
- 该入口先执行可配置的 `IOSleep(delay * 1000)`（默认 120 s），随后 map GPUCC/RSC。睡眠不是锁内等待，也不能用来保证与键盘或 clock 串行。

**实际 TCS/MMIO 写（源码事实）**：

- `YudiGpuPowerProbe.cpp:18-19`：RSC base `0x17a20000`、size `0x10000`；`100-119` 建立 RSC `YudiMmio`。
- `115-116` 只打印 TCS0–2 初态；`129` 调用 `yudi_rsc_find_active_tcs()`，`136` 调用 `yudi_rsc_send_single()`。
- `yudi_cx_power.h:26-46`：TCS offset `0xd00`、stride `672`（`0x2a0`）、CMD stride `20`（`0x14`）、ACTIVE TCS count `3`；命令字地址 `0x30000`、data `6`（日志称 hlvl=6/vlvl=0x180）。
- `yudi_cx_power.c:26-40`：扫描 **TCS0、1、2**，只检查 CONTROL 的 TRIGGER/AMC_ENABLE 位和 CMD_ENABLE；首个看似 idle 的 TCS 被选中。没有 owner、lease、`tcs_in_use` 或软件 registry 查询。
- `42-80`：仅使用 **command 0**，依次写 WAIT_COMPLETE、MSGID `0x10108`、ADDR、DATA、CMD_ENABLE=1、CONTROL=AMC_ENABLE，再写 AMC_ENABLE|TRIGGER；随后最多 `5000 × 100 µs`（约 500 ms）轮询 CMD_STATUS 的 COMPLETE bit。
- 成功时 `71-74` 清 CMD_ENABLE、WAIT_COMPLETE，向 `RSC offset 0xd00 + IRQ_CLEAR(0x08)` 写 `1u << tcs`，并将 CONTROL 写 0；随后返回 0。
- 超时返回 `-5`，**不执行上述 cleanup**；注释明确“Timeout leaves registers untouched for postmortem”。`YudiGpuPowerProbe.cpp:137-139` 只记录 `vote-timeout` 和 rc，然后 goto out、释放 mapping；没有 retained lease、TCS quarantine 或统一失败登记。

**结论**：GPU power stage 2/3 是 **apps RSC `0x17a20000` + DRV2 + TCS0–2 + command 0 的真实单命令写者**。它与键盘 TCS0–2 扫描及未来 ICC 的 TCS 选择属于同一冲突域；`0x30000` 也与键盘 LDO 地址不同，但 Linux `check_for_req_inflight()` 的同 ADDR 检查只是额外保护，**ADDR 不同并不意味着 TCS 可共享**，因为这里整 TCS 被占用且会写 ENABLE/CONTROL/IRQ_CLEAR。

### 13.3 GPU clock CX vote：必须按 stage 分流，不能统称所有 `yudi-gpuclk`

**共同写路径（源码事实）**：

- `YudiDisplayProbe.cpp:697-715`：`yudi_gpu_clock_thread()` 调用 `yudi_gpuclk_probe()`，由 `yudiGpuClockStart()` 独立 `kernel_thread_start`；与 power 线程没有共同互斥。
- `YudiGpuClockProbe.cpp:1583-1617`：stage 30、40、29、28、26、25、18、20 在各自分支直接 return，**不会执行后面的 RSC map/CX vote**。
- `1643-1674`：其余获准进入共同路径的 stage map GPUCC/RSC，并立即调用同一个 `yudi_rsc_find_active_tcs()` + `yudi_rsc_send_single()`；失败即 goto out。每次 `yudi_gpuclk_probe()` 调用至多这一次 CX vote。
- stage 21/22/23 在 `2285-2305` 调用 `runStage21Context` / `runStage22FirmwareLoad` / `runStage23Prepare`；后两者内部复用 `runStage21Context`，**不会递归调用 `yudi_gpuclk_probe()`，因此不会各自再做一次 RSC vote**。但它们所处的外层 stage 已经做过一次 CX vote。

**按阶段分类**：

| stage | RSC TCS 选择/写？ | 依据 |
| --- | --- | --- |
| 1–17、19、21、22、23、24（以及未提前 return 的其他合法值） | **是**，共同前置 CX vote 一次；后续 GPUCC/SMMU/firmware/PDC 行为各不同 | `YudiGpuClockProbe.cpp:1618-1690`、`2285-2312` |
| 18、20 | **否**，分别在 `1614-1617` 进入离线 dry-run/内存审计并 return | 无共同 RSC map/vote |
| 25、26、28、29 | **否**，在 `1606-1613` 进入只读 ICC/RSC/BCM audit 并 return | 不调用 `yudi_rsc_find_active_tcs/send_single` |
| 30（含 `yudi-icc-display=1`） | **否**，`1593-1601` 进入 sessionized sampler 后 return | 只读 sampling |
| 40 | **否**，`1602-1605` 进入 `yudi_icc_census_run()` 后 return | apps DRV2 只读 census |
| 27 或 >30 且 !=40 | **否**，参数检查拒绝 | `1588-1591` |

因此，stage25/26/28/29/30/40 的 TCS/CMD snapshot 是只读路径，**不计为 RSC 写者**；但它们可与正在进行的键盘/GPU 事务并发，读到过渡中的 CONTROL/ENABLE/MSGID/ADDR/DATA/STATUS，快照一致性不等于互斥。stage24 虽含只读 PDC/RSC/AO audit，但其外层仍先执行 CX vote，所以应归为写者。

**现有锁/保留状态**：在 `YudiGpuClockProbe.cpp` 的 vote 路径中未见 `IORecursiveLock`、`YudiIccRuntime`、lease 或 retained 记录；它使用与 GPU power 相同的 helper，因此也没有超时后的 TCS quarantine。

### 13.4 并发可能性与冲突范围（推断，未做运行时证明）

- **推断**：`yudi-gpupwr` 与 `yudi-gpuclk` 同时设置时，两个独立线程可能同时执行 find/send；`yudi-kb` 键盘线程由 `YudiDisplayProbe.cpp:1310-1314` 另行启动，也可能与二者重叠。120 s 默认延时相同或相近并不能排除同时扫描。
- **推断**：两个调用可能同时选中同一个“看似 idle”的 TCS，随后交错写 ADDR/DATA/ENABLE/CONTROL，并互相执行 IRQ_CLEAR/CONTROL=0；仅靠 `find_active_tcs()` 的两次只读检查不能形成原子 selection。
- **冲突域边界**：只覆盖 apps `0x17a20000` DRV2 的 TCS0–2。不得把 display `0xaf20000`、其他 DRV、PDC/AO 或固定 Linux 的 `drv->lock` 并入同一把锁。其他 EE 是否共享同一 TCS/IRQ_CLEAR 仍 UNKNOWN。

### 13.5 共享 runtime registry 的归属与链接现实

**当前实现（源码事实）**：

- 键盘的 `gRscLock`、`gRscRuntime`、`gRscLeaseOwner` 等是 `YudiKeyboardProbe.cpp:113-122` 的 translation-unit 全局；`keyboardRuntimeInit()` 在 `444-475` 分配自己的 `IORecursiveLock` 并调用 `yudi_il_runtime_init()`。
- `yudi_icc_lease.c:29-42` 的 runtime 只是保存调用者提供的 `YudiIccRuntimeOps` 和状态；`51-102` 在 acquire 时调用 `ops->lock`，`123-143` 在 release 时调用 `ops->unlock`。**每个 `YudiIccRuntime` 实例有自己的状态；锁是否共享取决于 `ops.context` 是否指向同一把锁。**
- `scripts/build-yudi-keyboard.py:73-87`：键盘 archive 只编译 `YudiKeyboardProbe.cpp` 与 `yudi_icc_lease.c`，注释明确“lease/runtime object is keyboard-only until other writers opt in”。
- `scripts/build-yudi-gpu-power-probe.py:125-134`：power archive 只有 `YudiGpuPowerProbe.cpp` 和 `yudi_cx_power.c`。
- `scripts/build-yudi-gpu-clock-probe.py:99-142`：clock archive 包含 `YudiGpuClockProbe.cpp`、`yudi_cx_power.c` 和 ICC 模型对象，但**不包含 `yudi_icc_lease.c`**，也没有键盘的 `gRscRuntime`。

**为什么各自 static/global 锁无效（结论）**：不同 `.cpp/.c` 中的 `static` 或匿名命名空间锁是不同对象；即使都叫 `gRscLock`，也不会互斥。若 GPU 各自 `IORecursiveLockAlloc()`，得到的是不同锁。若直接 `extern` 键盘的 `gRscRuntime`，则把 GPU 绑定到键盘 archive 的初始化和链接存在性，键盘未链接/未启用时会失败，也会让 owner/session/retained 状态缺乏统一所有者。

**建议的唯一归属（仅设计，不在本轮实现）**：

1. 把**锁对象、唯一 `YudiIccRuntime` 实例、owner 注册表和 retained/TCS blocked 状态**放在独立的 XNU runtime 适配模块，例如未来的 `scripts/yudi-gpu/yudi_rsc_runtime_xnu.cpp`（或等价的 `yudi_icc_lease_xnu.cpp`）；纯状态机 `yudi_icc_lease.c` 保持无 OS 依赖。
2. 不应继续把唯一实例放在 `YudiKeyboardProbe.cpp`。键盘、GPU power、GPU clock、未来 ICC 都只通过导出的 C 接口访问，例如（仅为接口形状建议）：
   - `int yudi_rsc_runtime_xnu_init(void);`
   - `YudiIccRuntime *yudi_rsc_runtime_xnu(void);`（或不暴露指针，提供 acquire/bind/release 包装）
   - `int yudi_rsc_runtime_acquire(uint32_t owner_id, uint32_t tcs, ...);`
   - `int yudi_rsc_runtime_bind_tcs(uint32_t tcs);`
   - `int yudi_rsc_runtime_release(uint32_t owner_id, unsigned cleanup_complete);`
3. 该适配模块及其 `yudi_icc_lease.o` 必须进入**所有相关候选共用且只链接一次的 archive/object 列表**。若 keyboard、clock 都继续各自打包同一份 `yudi_icc_lease.c`，最终可能出现重复强符号；若只有一方打包，则其他 archive 的 undefined 符号依赖最终链接顺序和 force-load 集合，必须显式验证。
4. 初始化应在任何 writer 线程启动前完成一次，并用原子状态/一次性入口保证幂等；分配失败时所有需要锁的 TCS 写入口必须拒绝 MMIO 写。不能依赖“键盘 probe 恰好先运行”。
5. teardown 不在 writer 线程仍可能运行时销毁锁或清零 registry。当前 display 只启动/释放线程引用，没有证据表明会 join 这些 probe 线程；因此在没有全部线程退出和 retained lease 处理前，合理策略是**启动期分配、生命周期保留到 boot 结束**，而不是引入未经验证的 deinit/销毁单例。

**最终链接与符号门**：集成后应检查最终 kernel symbol table，而不仅是各 archive 编译成功：

- `_yudi_rsc_runtime_xnu_*`（若采用该命名）和 `_yudi_il_runtime_*` 应只有一个强定义；
- `_IORecursiveLockAlloc`、`_IORecursiveLockLock`、`_IORecursiveLockUnlock`、`_IORecursiveLockHaveLock` 的 undefined 引用应由 XNU Kernel.framework 解析；
- `yudi_icc_lease.o` 不应在最终镜像中出现两份；检查 link map、archive staged 列表、`nm`/`llvm-nm` 的 defined/undefined 符号及重复符号错误；
- `___stack_chk_fail/___stack_chk_guard` 等按现有 arm64 门处理，不得把 host 测试的 main/stdio 对象带入 kernel archive。

### 13.6 锁顺序与事务边界

**源码事实**：

- GPU power/clock 的 RSC vote helper 内只有 MMIO 读写和 `IODelay` 轮询；未见在该函数内获取 GPUCC、SMMU、BCM voter、I2C/GPIO 或 HID 锁。
- `yudi_cx_gdsc_enable/collapse` 操作 GPUCC，但不获取上述软件锁；power stage 3 的 5 s sleep 在 vote 返回之后。
- stage21/22/23 在 vote 后进入 SMMU/firmware 流程；这些函数使用 mapping、SMMU kit 和平台回调，未见与 RSC registry 的嵌套。**调用者（display observer/thread）是否隐式持有其他锁，本轮没有完整证明，记为 UNKNOWN。**
- 键盘当前实现已在 `powerKeyboardSupplies()` 的 `529` 获取 lease，覆盖扫描、bind、六次写和 cleanup，在 `567` release；`574-575` 的 `IOSleep(20)` 在 release 之后。`566` 的注释明确 GPIO/I2C 在锁外。

**死锁判断（推断）**：若未来路径在持有 GPU workloop、display command gate、I2C/GPIO 或 BCM voter mutex 时再获取同一 RSC lock，而另一路径在 RSC lock 内获取这些对象，就可能形成反向等待。当前已审计的 RSC helper 不主动获取这些对象，因此**未发现现有 RSC 事务内的直接反向加锁证据**；但这不是对 display 调用上下文和未知客户端的全局证明。

**建议的最小临界区**：

- 从 `find_active_tcs()` 扫描前 acquire，覆盖 selection、重新检查、整次 `send_single()`（含 bounded MMIO poll）以及成功 cleanup；在函数返回后立即 release。
- 不要把 CX GDSC enable/collapse、5 s hold、长 `IOSleep`、GPIO/I2C/HID、用户态等待、日志持久 flush 或后续 SMMU/firmware 阶段纳入 RSC lock。`IODelay(100 µs)` 的 bounded TCS poll 属于事务本身，可以保留；其他长等待必须移到锁外。
- 对未来 ICC，锁必须覆盖整个 batch 的 selection、全部 command 写入、trigger、poll、generation 前后检查和 cleanup，不能逐命令反复加锁。
- 超时或 UNKNOWN 时：释放 **mutex** 以便其他非冲突工作不被永久阻塞，但以 `cleanup_complete=0` release 当前 lease，并将已 bind 的 TCS 标记 `RETAINED`/blocked；不得为了恢复“看起来干净”而补写 ENABLE/CONTROL/IRQ_CLEAR 或抢占该 TCS。`find` 返回 `-2` 且尚未选择/写入时，可按无 TCS 事务的干净拒绝释放；若 selection 后状态不明，则按 UNKNOWN 处理。

### 13.7 推荐接入顺序与 scoped 资格

**建议顺序（仅建议，未实施）**：

1. 先建立共享 runtime 适配层和唯一锁/registry，保持默认关闭；把键盘现有 `gRscLock/gRscRuntime` 改为使用该入口，但不改变其事务/超时语义。
2. 接入 **GPU power** 的 stage2/3 路径：它只有一个 TCS 选择和一条命令，便于用 host fake 验证 acquire→bind→send→cleanup/retain。验证时必须同时禁用 GPU clock 和键盘写者。
3. 接入 **GPU clock 共同 CX vote 调用点**，而不是逐个 stage 修改；这样所有会到达 `1671-1672` 的 stage 都自动受保护。验证 power 时禁用 clock，验证 clock 时禁用 power/键盘。
4. 最后接未来真实 ICC batch；其命令更多且有 generation/cleanup，不能复用 `send_single` 的单命令边界。

**能否只先接 power**：可以把它作为隔离的最小验证步骤，但**不能在 clock 仍使用独立路径时宣称 `same_drv_unregistered_writers=0`**。若目标是消除该计数并满足 known-writer scoped，键盘、GPU power、GPU clock 三个已识别同 DRV 写者都必须 `uses_same_lock_entry=1`；未来真实 ICC 发送入口也必须加入。代码提交可以分步，启用并行实验应等三者全部接入后。

**接入前的运行限制**：`yudi-rsc-lock=1` 只对键盘有效。GPU power stage2/3、GPU clock 的 1–17/19/21–24 等共同 CX vote 阶段不应与键盘写阶段依赖该开关并行；stage25/26/28/29/30/40 虽为只读，也不应被当作“已获得一致快照或 owner 证明”。不要为了验证锁而启用危险 GPU stage 或进行设备操作。

**仍使 global ownership / cross-voter order 保持 UNKNOWN 的写者**：

- display 的其他 RPMh/BCM 路径及 `0xaf20000` DRV/voter；
- 其他 XNU 直接 RSC 写者、recovery/solver/fast-path、PMIC/regulator 客户端；
- AOSS、固件、其他 EE/OS 或厂商 agent；
- 未枚举的 IRQ clear/control 访问者。

因此，`known-writer scoped` 只有在**注册表内所有已识别同 DRV 写者**（当前至少键盘、GPU power、GPU clock，以及启用后的 ICC 真发送）都使用同一 lock entry、lease 状态与实际 TCS 一致时才成立；它仍不等于 global ownership、全局跨 voter 顺序或硬件 generation。

## 13A. Stage31 release evidence and fail-closed contract（2026-12-16）

### 13A.1 范围与证据来源

本节把 stage31 限定为 **CM3 release + FW_INIT**，不包含 HFI CTRL INIT、HFI 命令、ACK 或 GET_VALUE。依据：

- 本文 §8–13 的 RSC 锁、lease、generation、cleanup 和 known-writer 结论；
- `docs/gpu-acceleration-plan.md` 的 M3.1/M3.2/M3.3、GBIF/HALT、ICC/BW、PDC/RSC/AOP、prealloc 和 poison 约束；
- `/home/gaojie/work/UniXNU-Yudi/s4-verify/reports/03-stage31-acceptance.md`：尚无 stage31+ 真机日志，草案不能作为批准合同；
- `/home/gaojie/work/UniXNU-Yudi/s4-verify/contracts/stage31-line-contract.draft.json`：GMU 行仍把 HFI INIT/ACK 混入 stage31，本节建议拆分，未修改 S4 文件。

证据等级定义：**DIRECT**＝本 boot/session 的真实硬件 MMIO/传输/完成证据；**HOST**＝主机 fake/纯模型测试；**STATIC**＝固定源码、FDT、历史只读快照或构建证据；**UNKNOWN**＝没有足够证据。主机测试通过不能升级为 DIRECT。

### 13A.2 CM3 release / FW_INIT 前置清单

| 前置 | stage31 所需证据与拒绝条件 | 当前等级 |
| --- | --- | --- |
| ICC/DDR plan | 当前 GPU 默认 bus-min 对应值（现有模型为 781250 KB/s）、当前 topology/cmd-db revision、当前软件 ledger 聚合和请求匹配；plan 改变必须使旧证据失效 | **STATIC**：档位/公式和离线模型；真实 provider 未接入。**UNKNOWN**：其他 voter、全客户端聚合和实际 DDR 生效 |
| DDR transport | 本次 `transaction_id/lease_id`、实际 MSGID/ADDR/DATA/ENABLE/WAIT、trigger、sent/complete、transport rc；只有 `COMPLETE` 可放行 | **HOST**：返回码/部分发送状态机。**UNKNOWN/DIRECT 缺失**：无真实 RPMh/BCM 提交 |
| cleanup | 本 TCS/segment 的 disable/clear/control 步骤完成且 rc=0；失败、retained、UNKNOWN 不得当作 cleanup complete | **HOST/STATIC**：模型和键盘单 TCS 经验；**DIRECT 缺失**：GPU/ICC 没有本次 stage31 cleanup |
| software generation/freshness | session ID 与 expected 相同；boot generation 匹配；read sequence 不低于 minimum；observed==current ledger；before==after==current；topology revision 匹配 | **HOST**：证据门负例。**STATIC**：字段语义；真实 sampler/ledger 接入 **UNKNOWN** |
| writer/TCS lease | known-writer registry current/verified、非零 lease、`LEASED`；同 DRV 所有已识别写者使用同一 runtime entry；超时后 retained/blocked | **STATIC**：S0 已提供共享 registry；本轮未重新做运行时并发验证。display/其他 EE/未知写者 **UNKNOWN** |
| PDC/AOP | stock first-boot 所需 PDC/RSC/AOP ACD 前置已完成或经明确证据证明本候选不需要；不得把“未访问”当作成功 | **STATIC/UNKNOWN**：只有只读窗口/源码审计，未完成真实 PDC ucode、RSC uSEQ 或 AOP mailbox 闭合 |
| GBIF halt | `GBIF_HALT` 清除/回读及必要的 ACK/总线 quiesce 证据符合已核实序列；不得直接写 0 后假设成功 | **DIRECT 仅历史只读**：`HALT=8/ACK=3`；清除后的硬件行为 **UNKNOWN**，没有 stage31 写入证据 |
| clock/reset | CX/GX/GMU bulk/IOMMU clocks 与必要 reset 已启用且回读/状态符合平台合同；CX collapse 不得在 CM3 可能活动时发生 | **DIRECT 部分**：stage21/22/23 的 CX/GPUCC 可访问性；完整 clock tree/reset provider 和所有必需 clock 的端到端状态仍 **UNKNOWN/STATIC** |
| SMMU/内存保护 | 正确 context/ASID/SID5、TTBR/ACTLR、mapping 和 fault/TLB 状态；写 SMMU 前确认 CM3 reset=1、FW_INIT=0、HFI 未启动 | **DIRECT 部分**：stage21 映射/回读；运行期 DMA、fault 处理和完整所有权 **UNKNOWN** |
| firmware/prealloc | 官方镜像解析、6 个实际 prealloc/5 个忽略项、4 个 payload/57032 B、加载顺序和最终 barrier；全部由当前 session 平台回调完成 | **HOST**：真实固件字节上的解析/加载状态机；**DIRECT 部分**：stage22 曾执行真实 TCM/DRAM 加载路径，但不是本轮 stage31 session，不能直接复用为当前证据 |
| HFI/log 内存（仅准备） | HFI 表/log 可映射、地址和大小合法、cache clean 完成；stage31 只要求 prepare 所需内存，不要求 HFI INIT/ACK | **HOST/STATIC**：表/地址/prepare 回读；当前 session 实际分配与 cache 属性需 DIRECT |
| 初态与 session 身份 | `CM3_SYSRESET=1`、`FW_INIT_RESULT=0`、`HFI_CTRL_INIT=0`；当前 boot UUID/session、新日志、无旧快照重放；固件和证据属于同一启动 | **DIRECT 历史初态**；当前 stage31 session 的原子复核必须在 release 前重新读取。跨文件 session 一致性仍需集成/S4 证据 |
| 唯一 release/FW_INIT | 上述门全部通过后才写一次 `CM3_SYSRESET=0`；`FW_INIT_RESULT & 0x1ff == 0x100`；超时/IO 后不重新 assert reset、不重复 release、不释放资源 | **HOST**：release/poll/poison 模型；**DIRECT 缺失**：真实 CM3/FW_INIT 未验证 |

**直接结论**：当前没有任何真实 stage31 session 同时满足以上 DIRECT 条件，因此不具备真机 release 资格。`yudi_gmu_start_stage31()` 的 `VERIFIED` 是调用方对当前平台证据的声明，不会自行把 STATIC/HOST 升级为 DIRECT。

### 13A.3 失败关闭状态与行为

新增纯证据 API：

```c
/* schema v2: expected values come from separate platform-owned snapshots. */
uint32_t yudi_gmu_release_evidence_check(
    const YudiGmuReleaseExpected *want,
    const YudiGmuReleaseEvidence *ev, YudiGmuStatus *out_status);
YudiGmuStatus yudi_gmu_start_stage31(
    YudiGmuDevice *, const YudiGmuOps *,
    const YudiGmuReleaseExpected *want,
    const YudiGmuReleaseEvidence *ev, unsigned poll_count,
    YudiGmuResult *);
```

v2 要求 expected/session/generation/read-sequence/lease 非零，ledger 与 topology 必须和独立 `want` 相等；memory session 与 writer registry 只接受 `VERIFIED`，不再接受 `CURRENT`。这封住零初始化和同一结构内自比，但**不认证 `want` 的真实来源**。真实 collector 仍须绑定独立 ledger/topology hash、单调序号和当前 boot session。

阻塞位：`ABI`、`SESSION`、`WRITERS`、`DDR`、`TRANSPORT`、`CLEANUP`、`GENERATION`、`HARDWARE_PRECONDITIONS`、`FIRMWARE`。

| 情况 | start 结果 | poison | CM3 写 | 恢复语义 |
| --- | --- | --- | --- | --- |
| evidence NULL/version/size 不匹配 | PREREQUISITE（ABI 位） | 否 | 无 | 修正调用方 ABI 后重试 |
| session/expected 不匹配、sequence 倒退、memory stale | PREREQUISITE | 否 | 无 | 重新建立当前 session 证据；旧记录不可复用 |
| writer registry 非 current/verified、lease_id=0 | PREREQUISITE | 否 | 无 | 先闭合 known-writer registry |
| TCS lease 非 LEASED（含 UNKNOWN/retained） | IO | **是** | 无 | 可能已发送/占用，保留 TCS/资源，等待平台 quiesce |
| DDR REJECTED（确定未提交） | PREREQUISITE | 否 | 无 | 修正前置后可在同 session 重试 |
| DDR NOT_RUN | PREREQUISITE | 否 | 无 | 必须完成 plan/transport |
| DDR PENDING/TIMEOUT/UNKNOWN | TIMEOUT（按证据可归 IO 的 failed 除外） | **是** | 无 | 可能有 outstanding vote；禁止重试 release |
| DDR FAILED | IO | **是** | 无 | 保留现场 |
| transport PARTIAL/FAILED/RETAINED/UNKNOWN | IO | **是** | 无 | 部分发送/状态不明，禁止 cleanup 伪装成功 |
| cleanup FAILED/RETAINED/UNKNOWN | IO | **是** | 无 | 保留 TCS/lease/映射，不补写或抢占 |
| generation before/after/observed 不一致 | IO（GENERATION 位） | **是** | 无 | 提交期间状态变化，旧完成证据失效 |
| PDC/AOP、GBIF、clock/reset、SMMU 非 VERIFIED | PREREQUISITE | 否 | 无 | 仅静态/host/unknown 不得放行 |
| firmware/prealloc 非 VERIFIED | PREREQUISITE（FIRMWARE 位） | 否 | 无 | 完成当前 session 加载/预留后重试 |
| release 写失败、barrier 失败、FW_INIT poll IO/超时 | IO/TIMEOUT | **是** | 已尝试唯一 release | 不重新 assert reset、不再次 release、不 collapse/释放 |
| FW_INIT 成功后再次 start | OK，no-op | 保持 | 无新增 | 只表示 `fw_ready=1`，不表示 HFI ready |

`YudiGmuResult` 新增 `cm3_release_attempted`、`release_blocked`、`release_reason`。`ddr_commit_called` 在 stage31 路径保持 0，因为真实提交由平台在调用前完成；旧 `yudi_gmu_start()` 仍保留回调并用于既有主机/ICC 测试，**不能作为 stage31 证据 API**。

### 13A.4 建议的 gmu31 结构化记录

统一 domain/schema 由集成会话和 S4 评审，不在本文件擅自批准。字段建议：

```text
gmu31 begin session=%s boot_session=%s schema=gmu31-v1
gmu31 evidence session_match=%u sequence=%llu min_sequence=%llu \
  ledger_generation=%llu observed_generation=%llu topology=%llu \
  writer_registry=%u tcs_lease=%u lease_id=%llu
gmu31 ddr_commit state=%u transport=%u cleanup=%u \
  generation_before=%llu generation_after=%llu \
  sent=%u complete=%u retained=%u transport_rc=%d cleanup_rc=%d
gmu31 preflight pdc_aop=%u gbif_halt=%u clock_reset=%u smmu=%u \
  firmware_prealloc=%u memory_session=%u \
  cm3_reset=%08x fw_init=%08x hfi_ctrl_init=%08x
gmu31 release attempted=%u blocked=%u reason=%08x
gmu31 fw_init rc=%d result=%08x polls=%u poisoned=%u
gmu31 hfi_init state=not_attempted
gmu31 done rc=%d stage=FW_INIT poisoned=%u fw_ready=%u hfi_ready=0
```

成功必须联合匹配，而不是只看 `probe rc=0`：

```regex
gmu31 release attempted=1 blocked=0 reason=00000000
gmu31 fw_init rc=0 result=00000100\b polls=[1-9][0-9]* poisoned=0
gmu31 hfi_init state=not_attempted
gmu31 done .*stage=FW_INIT .*poisoned=0 fw_ready=1 hfi_ready=0
```

禁止：

```regex
gmu31 release attempted=0 blocked=1 .*reason=00000000
gmu31 ddr_commit .*(?:state=(?:2|3|5|6)|transport=(?:[2-5])|cleanup=(?:[2-4])).*release attempted=1
gmu31 fw_init rc=(?:4|5|6).*
gmu31 done .*fw_ready=0
gmu31 hfi_init (?:rc=0|status=00000001)
```

字段数值的最终编码需在实现结构化打印时固定；上表状态整数对应 `YudiGmuDdrState`、`YudiGmuTransportState`、`YudiGmuCleanupState` 和 `YudiGmuEvidenceState`，不得混用旧 `ddr_commit` 回调返回码 `1=pending/2=timeout/3=rejected`。

### 13A.5 stage32 边界

- **stage31**：DDR/平台前置、唯一 CM3 release、FW_INIT。禁止 `HFI_CTRL_INIT=1`、HFI 命令、ACK/GET_VALUE；`hfi_ready` 必须为 0。
- **stage32**：只能在当前 session `fw_ready=1` 后执行 HFI 表/队列复核、一次 `HFI_CTRL_INIT=1` 和 STATUS bit0 轮询，再执行一条已批准的只读、request/sequence 匹配查询。
- FW_INIT `0x100` **不等于** HFI INIT 成功，更不等于 ACK 匹配或 GET_VALUE 合法。stage31 的 `fw_ready=1` 不能作为 stage32 的 HFI 证据；stage32 必须重新记录 HFI status、queue、ACK 和可选 GET_VALUE。

### 13A.6 仍阻止真机 stage31 的具体条件

1. 没有真实、当前 session 的 ICC/DDR 提交、完成、cleanup 和跨 voter/聚合正确性证据。
2. 没有闭合的 known-writer 同 DRV 锁/lease 运行时证据；display、其他 XNU/EE/AOSS 写者和跨 voter 顺序未知。
3. PDC/RSC/AOP、GBIF HALT 清除、完整 clock/reset 与 SMMU/DMA 前置仍未在当前 stage31 session 直接验证。
4. 当前 session 的固件 prealloc/payload、HFI/log 内存、cache ordering、SMMU 映射和初态尚未执行。
5. 尚未实现并接入真实平台 evidence collector、结构化 gmu31 输出和最终 kernel 符号/归档门。
6. 真实 CM3 release、FW_INIT 完成、超时后的现场保留均无硬件结果；因此不能建议下一个真机释放候选。

主机侧可验证的是：证据不足时不写 CM3；已提交后的不确定状态会 poison；完整证据+正确初态下只 release 一次；FW_INIT 超时后拒绝重复启动。它们不证明上述硬件条件已经满足。

## 14. R19-m1/R20 实现状态（2026-12-15，仅主机与 arm64 对象验证）

- writer registry 的 `registered` 与 `uses_same_lock_entry` 已合并为单个原子状态字，状态只增不减；并发 0/1 注册中任一请求声明共享锁后，最终保持 1。后到 observer 的 0 请求为幂等 OK，不降级。
- 键盘启动时的 power/clock observer 注册接受对方已经升级的 `uses_same_lock_entry=1`，不再把升级状态误判为失败。
- GPU power stage2/3 仅在 `yudi-rsc-lock=1` 时初始化共享 runtime 并以 `GPU_POWER/uses_same_lock_entry=1` acquire；stage1 与 lock-off 不初始化、不 acquire。成功 cleanup 后 release，随后才进入 stage3 GDSC/5 s hold/collapse。
- vote 非零返回（尤其 `-5`）按 `cleanup_complete=0` release mutex 并 RETAIN/block 已绑定 TCS；不补 cleanup、不重试、不进入 GDSC。no-TCS 选择失败按未开始硬件事务干净 release。release 校验失败时只做一次经 owner/HELD 校验的 mutex 平衡，保留 HELD 状态并阻止后续 acquire/GDSC。
- 以上是源码/host fake/arm64 编译结论，不是内核最终链接唯一性、真机并发、硬件完成、RPMh commit 或 global ownership 证据。

### 14.1 R20-C：clock 共同 CX vote 接入（本轮）

- `18/20/25/26/28/29/30/40` 仍在 GPUCC/RSC mapping 和共同 CX vote 前返回；`27`、`0`、`>30 且 !=40` 拒绝。其余接受的 stage 只经过一个 `runCommonCxVote()` 调用点，`21/22/23` 不重复 vote。
- 新增共享 C ABI `yudi_cx_vote_with_lease()`：lock-off 精确保持 `find_active_tcs()` + `send_single()`，不初始化/不 acquire runtime；lock=1 时以 `GPU_CLOCK/SAME_LOCK=1` 注册，将 keyboard/GPU_POWER 注册为 request=0 observer（不要求持有锁），先 BOOT_LOCAL acquire，再 filtered find、bind、send、release。power 也复用该 helper。
- 成功或未选中 TCS 时 `cleanup_complete=1`；已选中后发送失败/超时以 `cleanup_complete=0` release，保留并 block 该 TCS，不补 cleanup、不重试，clock 在进入 stage6 CLK_DIS_WAIT/GDSC/AHB/SMMU/GPUCC 前退出。长 `IOSleep` 仍在 release 之后。release 失败只做一次经 owner/HELD 校验的 mutex balance，并阻止后续硬件阶段。
- clock/power archive 只引用共享 CX/runtime C ABI，不重复打包 CX helper、`yudi_icc_lease.o`、`yudi_rsc_runtime.o` 或 XNU lock adapter。power 入口保留 `init_state/snapshot` 两个 runtime 引用，另外 7 个 runtime ABI 与 `_yudi_il_parse_session` 由 CX 层强制检查；不允许空/白名单外报告。
- `same_drv_unregistered_writers` 的计数口径为 keyboard/GPU_POWER/GPU_CLOCK 三者中未同时满足 `registered && uses_same_lock_entry` 的数量。lock-off、初始化失败、仅 observer 或 clock 未以 SAME=1 注册时不得提前为 0；三者均以 lock=1 接入后才为 0。该 0 只表示三个已知同 DRV 写者进入同一入口，不表示 unknown other writers 消失，不满足 `NO_OTHER_WRITERS` 或 global scope。
- 因真实 transport/evidence adapter 仍未接入，`scoped_transfer_eligible=0`、`global_commit_eligible=0`、`stage31_release_eligible=0`，`hardware_rsc_generation` 仍 UNKNOWN。host fake 的 lock-off/on 完整 RSC read/write/delay 序列一致；这不是真机或最终内核 link map/nm 唯一性验证。

### 14.2 R21：CX helper 单一归档所有权（2026-12-16）

- `build-yudi-cx-runtime.py` 生成 `build/yudi-cx-runtime/libYudiCxRuntime.a`，成员严格为 `yudi_cx_power.o`、`yudi_cx_lease.o`；不含 probe 入口、ICC/evidence/census、runtime registry、XNU lock adapter 或 host test。
- power archive 只含 `YudiGpuPowerProbe.o`；clock archive 不再编译/打包两个 CX 对象。runtime archive 仍只含 `yudi_icc_lease.o`、`yudi_rsc_runtime.o`、`yudi_rsc_runtime_xnu.o`。
- `board.toml` 与 `CONFIG_XNU_EXTRA_LD_ARCHIVES` 均把 CX 放在 runtime 之后、power/clock/keyboard 之前；CX/runtime 各 force-load 一次。默认键盘链接不依赖 power/clock probe。
- 归档前先删除旧 `.a`，只传入当前 sources 对应的对象；构建目录中遗留的 `yudi_cx_*.o` 或 host 对象不会因 `ar rcs` 追加进入归档。最终内核 link map/nm 唯一性仍由主会话统一验证。

## 15. Lease purpose 隔离（2026-12-15）

- `YudiIccLeaseAcquire`、`YudiIccRuntime`、`YudiIccLease`、`YudiIccLeaseInput/Result` 显式携带 `purpose`。`NONE=0` 缺省拒绝；键盘/GPU power/GPU clock 只能使用 `BOOT_LOCAL_MUTEX=1`。
- boot-local 的 `software_generation=1`、`now=0`、`expires_at=UINT64_MAX`、零 transaction hash 只服务本启动内互斥和 TCS quarantine，不是 ledger freshness、真实 plan/transaction、submitted/completed/cleanup 或 DDR evidence，禁止 memcpy/映射到 ICC input。
- `yudi_il_evaluate()` 要求 input 与 lease 双侧均为 `ICC_TRANSPORT_EVIDENCE=2`，并重新校验 session/read sequence、单调有限时间、ledger/current/after generation、非零匹配 plan/transaction hash、命令/topology/lease/cleanup 证据。purpose 不符返回 `YUDI_IL_ERR_PURPOSE`，不产生 `scoped_preconditions_met`。
- ICC purpose 的 runtime acquire 在真实 transport/evidence adapter 接入前返回 `YUDI_IL_ERR_UNSUPPORTED_TRANSPORT`。即使离线输入声明 synthetic `REAL_RPMH`，本轮也固定标记 transport unavailable，因此 `scoped_preconditions_met=0`；三种 eligible 始终为 0。
