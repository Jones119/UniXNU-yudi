# stage31 evidence collector 平台来源绑定与 gmu31 记录（S1，2026-12-16，纯离线）

本轮 bounded task 的交付：真实 evidence collector 所需的**平台来源绑定**、**gmu31-v1 结构化记录格式**、**XNU 接线审查**，以及对应 host 负例。**没有**申请 CM3 释放、**没有**接入 XNU 释放路径、**没有**修改 stage31/32 门槛。`yudi_gmu.c`/`yudi_gmu.h` 本轮零改动，`yudi_gmu_start_stage31()`、`yudi_gmu_release_evidence_check()` 的语义与 13A 节完全一致。

## 1. 范围与不做什么

新增：

| 文件 | 作用 |
| --- | --- |
| `scripts/yudi-gpu/yudi_gmu_evidence_source.h/.c` | 从平台来源**派生**并**封印** `YudiGmuReleaseExpected`，再把 `YudiGmuReleaseEvidence` 从原始原语派生出来 |
| `scripts/yudi-gpu/yudi_gmu_log31.h/.c` | `gmu31-v1` 记录格式的最终编码与打印器 |
| `scripts/yudi-gpu/test_yudi_gmu_evidence_source.c` | 绑定/证据负例 |
| `scripts/yudi-gpu/test_yudi_gmu_log31.c` | 记录格式与 stage31/32 分隔负例 |
| `scripts/yudi-gpu/run-gmu-tests.sh` | 在 UniXNU/固件前置检查**之前**运行上述两个纯 host 套件，把两个新模块加入 arm64 freestanding 对象检查，并对其执行未定义符号门（只允许 `U` 与 stack guard，与本仓 `run-host-tests.sh` 同口径） |

不做：任何 MMIO/RPMh/SMMU/DDR 访问；任何 `CM3_SYSRESET=0` 写入；任何 HFI INIT；任何 XNU 内核入口、archive 成员或 patch；任何 ICC/transport、SMMU/CP、Metal、DTS/board 文件改动。本模块只通过调用方提供的回调读数据。

证据等级不变：本文件的全部结论是 **HOST**；DIRECT 仍然缺失。

## 2. `YudiGmuReleaseExpected` 为什么不能再由调用方自填

13A.3 已指出 v2 的问题：字段非零、结构内自比，但**不认证 `want` 的来源**。本轮的做法是提供一个唯一的产出路径：`yudi_ges_bind()` 从平台来源派生全部五个 expected 字段，并生成 `receipt`：

```text
receipt = FNV1a64("gmu31-receipt", session_id | boot_session_generation |
                  minimum_read_sequence | software_ledger_generation |
                  topology_revision | boot_digest | ledger_digest |
                  topology_digest | lease_id)
```

`yudi_ges_verify()` 在释放前重新读平台来源，重算 expected 与 receipt，并逐项比较。因此：

- 调用方自己写的 `YudiGmuReleaseExpected`（哪怕数值看起来合理）在 verify 处必然 `YUDI_GES_ERR_DIGEST`；
- 复制一份合法 binding 后改动任一 expected 字段，receipt 立刻失配；
- 只有「同一 boot session、同一 ledger 代次、同一 topology revision、同一 lease、更高 read sequence」的再采样才能通过。

同时新增 `yudi_ges_collect()`：先 verify，再从原始原语派生 `YudiGmuReleaseEvidence`。**证据里没有任何字段是调用方声明的枚举值**——调用方只能提供字节、计数、掩码读回与 rc。

### 2.1 字段与平台来源绑定

| evidence/expected 字段 | 平台来源（回调） | 派生规则 | 反伪造点 |
| --- | --- | --- | --- |
| `session_id` | `boot_session` 的 16 字节 UUID | `FNV1a64("gmu31-boot", uuid)` | UUID 全零拒绝；boot 代次必须非零 |
| `boot_session_generation` | `boot_session` 的第二个出参 | 直接取平台代次 | 0 拒绝（不是「通配」） |
| `minimum_read_sequence` / `read_sequence` | `read_sequence` 单调计数器 | bind 时的序号 / verify 时的序号 | 必须**严格递增**；相等视为重放、倒退视为陈旧，均 `ERR_SEQUENCE` |
| `software_ledger_generation` / `observed_software_generation` | `ledger_snapshot` 的 generation | 两次独立读取（verify 一次、collect 再一次） | 两次不等 → `ERR_GENERATION` |
| ledger hash | `ledger_snapshot` 的 bytes + declared_digest | `yudi_ges_digest(bytes)` 重算后与 declared 比较 | 硬编码常量只有在**恰好等于该快照哈希**时才通过 |
| `topology_revision` / topology hash | `topology_snapshot` | 同上 | 同上；revision 为 0 拒绝 |
| `lease_id` / `tcs_index` | `lease_snapshot` | 直接取 | 0 拒绝；bind 后 lease 或 TCS 改变 → `ERR_GENERATION` |
| `tcs_lease_state` | `lease_snapshot` 的 `owner_epoch`/`tcs_index` | 本 boot 持有 → `LEASED`，否则 `UNKNOWN` | 绝不由 `cmd_status` 推导 |
| `writer_registry_state` | `writer_registry` 的 registered/unregistered/epoch | `registered>0 && unregistered==0 && epoch>0` → `VERIFIED` | epoch 0（未发布）不算证据 |
| `ddr_state`/`transport_state`/`cleanup_state` | `commit_report` 的 submitted/completed/retained/timed_out/rc/cleanup_* | 见 §2.2 | 调用方不能传状态枚举 |
| `generation_before`/`generation_after` | `commit_report` | 已提交时必须都等于当前 ledger generation | 不等 → `ERR_GENERATION` |
| `pdc_aop_state`/`gbif_halt_state`/`clock_reset_state`/`smmu_state` | `direct_read(kind)` 的 `mask/expected/observed/read_sequence`（序号为 **64 位**） | `mask!=0 && expected⊆mask && (observed&mask)==expected && read_sequence > binding->sequence` → `VERIFIED`，否则 `UNKNOWN` | mask==0 就是「全零通配」；读回序号不晚于 binding 序号即为重放（含 0）；32 位截断会把 `0x100000005` 变成 5，等价于永久重放 |
| `firmware_prealloc_state` | `firmware_report` | 必须精确为 4 payload / 57032 B / 6 prealloc / barrier 完成 | 形状不符 → UNKNOWN，不接受「大约」 |
| `memory_session_state` | `memory_session` 的 16 字节 `boot_session` + `owned` | `owned==1 && boot_session == 当前 boot UUID`，且当前 boot 的 tagged digest 等于 `binding->boot_digest` | 比的是平台 boot token，**不是**内部派生摘要；同代次换 UUID 也必须被 digest 比对拦住 |

### 2.2 DDR/transport/cleanup 的派生

`commit_report` 只提供原语，状态由模块推导：

- `transport`：未提交 → `NOT_RUN`（rc<0 则 `FAILED`）；`retained>0` → `RETAINED`；`completed>submitted` → `FAILED`（计数矛盾，绝不判 COMPLETE）；`completed<submitted` → `PARTIAL`；`completed==submitted && rc==0` → `COMPLETE`；否则 `FAILED`。
- `cleanup`：未尝试 → `NOT_RUN`；`retained>0` → `RETAINED`；`cleanup_complete && rc==0` → `COMPLETE`；`rc!=0` → `FAILED`；否则 `UNKNOWN`。
- `ddr`：transport 非 `COMPLETE` 时按「未提交+rc<0→`REJECTED`」「retained/rc<0/`completed>submitted`→`FAILED`」「timed_out 且未完成→`TIMEOUT`」「已提交但未完成→`PENDING`」，否则 `NOT_RUN`；transport `COMPLETE` 时**只有 cleanup 也 `COMPLETE` 才给 `COMPLETE`**，否则 `PENDING`。

这条规则直接编码了「TCS `CMD_STATUS` COMPLETE 与本地 cleanup 不等于全局 RSC/DDR completion」：`lease.cmd_status` 只进日志，不参与任何状态推导。

### 2.3 poison 语义

- 第一次成功来源读取之后的任何失败（`ERR_SOURCE/DIGEST/SEQUENCE/GENERATION/WILDCARD`）都会把 collector 置为 `poisoned`，并记录 `poison_reason`；
- `yudi_ges_collector_init()` 对已 poison 的实例返回 `ERR_POISONED`，**不允许**通过重新 init 洗掉一次被撕裂的观测；
- 纯接线错误（`ERR_INPUT`：空指针、缺回调、schema 不符、binding 未 BOUND）发生在任何读取之前或完全不读取，不 poison，可修好后重试；
- 已 poison 实例对 `bind`/`verify`/`collect` 一律 `ERR_POISONED`，即使来源已修好。

### 2.4 仍然不成立的（必须写进下一轮）

1. 回调可以撒谎。模块只保证「不接收状态枚举」，不保证回调返回的是真硬件字节；DIRECT 真实性仍取决于平台后端是否真正拥有该 window/传输，以及 S4 的独立取证。
2. 回调失败时 `pdc_aop/gbif_halt/clock_reset/smmu/firmware/memory/writers` 会落到 `UNKNOWN` 并**正常返回**，由既有 gate 给出 block 原因；`commit/lease/ledger/topology` 回调失败则是 `ERR_SOURCE`/`ERR_GENERATION`（fail closed）。两类都仍然只是 HOST 结论。
3. `receipt` 是 FNV-1a 校验和，**不是**认证或 MAC；它挡的是自填/误填，不是恶意平台代码。
4. `unsubmitted` 时 `generation_before/after` 取当前 ledger generation（因为没有提交、没有代次边沿），`ddr_state` 仍是 `NOT_RUN`/`REJECTED`，gate 仍会先在建 generation 之外拦住 DDR。该取值理由记录在此，便于 S4 复核。

## 3. gmu31-v1 记录格式（最终编码）

13A.4 要求实现时固定数值编码。本轮的编码：

- 十进制：状态枚举、序号、代次、topology、poll/block 计数、rc（负值保留符号）；
- 十六进制零填充：`reason=%08x`、`cm3_reset/fw_init/hfi_ctrl_init=%08x`、`hfi status=%08x`、摘要 `=%016llx`；
- `session`/`boot_session`：16 字节平台 UUID 的规范小写 `8-4-4-4-12`。

行集（`YUDI_LOG31_MIN_BYTES=2048` 足够放下完整 stage31 块；全字段取 `UINT64_MAX` 的最宽实测为 1309 字节，旧值 1024 会返回 `ERR_SPACE`）：

```text
gmu31 begin session=<uuid> boot_session=<uuid> schema=gmu31-v1 boot_generation=<dec>
gmu31 bind boot=<hex16> ledger=<hex16> topology=<hex16> lease=<hex16> receipt=<hex16> sequence=<dec>
gmu31 evidence session_match=%u sequence=%llu min_sequence=%llu ledger_generation=%llu observed_generation=%llu topology=%llu writer_registry=%u tcs_lease=%u lease_id=%llu
gmu31 ddr_commit state=%u transport=%u cleanup=%u generation_before=%llu generation_after=%llu sent=%u complete=%u retained=%u transport_rc=%d cleanup_rc=%d
gmu31 preflight pdc_aop=%u gbif_halt=%u clock_reset=%u smmu=%u firmware_prealloc=%u memory_session=%u cm3_reset=%08x fw_init=%08x hfi_ctrl_init=%08x
gmu31 release attempted=%u blocked=%u reason=%08x
gmu31 fw_init rc=%d result=%08x polls=%u poisoned=%u
gmu31 hfi_init state=not_attempted
gmu31 done rc=%d stage=<NAME> poisoned=%u fw_ready=%u hfi_ready=%u
```

与 13A.4 的关系：字段名与顺序保持兼容（S4 的 `gmu31 release/fw_init/hfi_init/done` 正则可直接匹配）；新增 `bind` 行承载 ledger/topology/boot 摘要与 receipt；可选段（binding/evidence/commit/preflight）缺失时**整行省略**，不打印 0 占位。

`begin` 的 `boot_session` 取**独立**的期望值（`expected_session`，bind 时记录的 16 字节），不能与 `session` 同源；缺失时打印 `boot_session=absent`，且 `session_match=0`。这样 `session_match` 才是两次独立观测的比较，而不是把记录与自身比较。

失败关闭规则（打印器内部强制，违反则**不输出任何字节**）：

| 规则 | 条件 | 结果 |
| --- | --- | --- |
| R1 | `release_blocked=1` 但 `reason=0` | `YUDI_LOG31_ERR_STATE` |
| R2 | `release_blocked=1` 但 `status=OK` | `YUDI_LOG31_ERR_STATE` |
| R3 | 同时 `cm3_release_attempted=1` 与 `release_blocked=1` | `YUDI_LOG31_ERR_STATE` |
| R4 | `mode=STAGE31` 而 `hfi_ready`/`hfi_status_valid`/`stage=HFI*` 成立 | `YUDI_LOG31_ERR_STAGE` |
| R5 | evidence 的 `struct_version`/`evidence_size` 与当前 ABI 不符 | `YUDI_LOG31_ERR_INPUT` |
| R6 | 缓冲区不足（含只差 1 字节 NUL） | `YUDI_LOG31_ERR_SPACE`，destination 全零、`out_len=0` |
| R7 | `mode=STAGE31` 而 preflight 读回 `hfi_ctrl_init!=0` | `YUDI_LOG31_ERR_STAGE` |
| R8 | `capacity<2`（连一个字节的记录都放不下） | `YUDI_LOG31_ERR_INPUT`，并按实际容量清零 destination |

stage31/32 分隔在打印器层也成立：`stage31` 永远输出 `hfi_init state=not_attempted`，任何 HFI 迹象都拒绝打印；只有 `mode=STAGE32` 且 `hfi_status_valid=1` 才允许 `gmu31 hfi_init rc=%d status=%08x`。

## 4. XNU 接线审查（本轮未改任何接线）

审查方法：全仓检索 `yudi_gmu_start_stage31`/`yudi_gmu_release_evidence_check` 调用点、`patches/xnu` 与 probe 入口的 GMU 引用、以及构建/符号门。

| 检查项 | 事实 | 结论 |
| --- | --- | --- |
| stage31 入口调用点 | 只有 `scripts/yudi-gpu/test_yudi_gmu.c`（9 处 `yudi_gmu_start_stage31` + 12 处 `yudi_gmu_release_evidence_check`） | 真机没有任何路径能触发释放 |
| `patches/xnu/*` | 无 `gmu`/`GMU`/`stage31` 匹配 | 内核侧没有 stage31 调用点、没有 collector 接线 |
| `scripts/YudiGpuClockProbe.cpp` | 只包含 `yudi_gmu_audit/load/memory/platform/prereq`，不包含 `yudi_gmu.h` 的 prepare/start | probe 入口刻意不进入 stage31 |
| `scripts/test-yudi-gpu-clock.py` | 断言 stage20/21/22 的 probe body 不含 `yudi_gmu_start`/`yudi_gmu_prepare`/`yudi_hfi_*` | 该约束仍然成立（本轮 40/40 通过） |
| `scripts/build-yudi-gpu-clock-probe.py` | `libYudiGpuClockProbe.a` 收录 `yudi_gmu.c` 等，并对头文件做 sha256 pin | 新模块**尚未**进 archive、也未进 header pin 列表 |
| `scripts/yudi-gpu/run-host-tests.sh` | `yudi_gmu.o` 的未定义符号只允许 `_AdrenoFirmwarePlanGmu`/stack guard | 新模块 arm64 对象**未定义符号为 0**，符合同一严格口径 |

因此 `start_stage31` + release evidence 仍只是 host-tested 合同模块：没有内核入口、没有 archive 成员、没有 patch、也没有真机证据。本轮**没有**接入释放路径，也没有改动 13A 的任何门槛。

要真正接线，至少还需要（全部不在本轮范围）：

1. 平台后端：真实 ICU/GMU window 所有权、`direct_read` 背后的 MMIO/SMMU 读取、以及由 S0 提供的 ledger/lease registry 与 ICC commit 报告绑定；
2. S2 提供当前 boot 的 memory session 身份与 prealloc/payload 计数来源；
3. 一个显式 stage31 构建开关 + 唯一 boot-arg + 符号门（类比 `--enable-icc-link-anchors`），并把新头文件加入 builder 的 sha256 pin；
4. S4 的独立验收：gmu31 行集联合匹配、boot session 一致性、以及一次真实 CM3 release 前后的现场保留。

## 5. host 负例矩阵（本轮已执行）

`run-gmu-tests.sh` 在 UniXNU/固件前置之前运行两个纯 host 套件（ASan+UBSan）：

| 负例 | 断言 |
| --- | --- |
| 假 ready | 无 `direct_read`/`writer_registry`/`firmware_report`/`memory_session` 就不能 VERIFIED；read 失败、值不匹配、census 未发布一律 `UNKNOWN`；从上到下没有任何字段可由调用方声明 |
| 硬编码 hash | declared digest 换成常量或别的快照哈希 → `ERR_DIGEST`；只有真实重算值通过 |
| 全零通配 | 全零 UUID / 0 boot generation / 0 ledger generation / 0 revision / 全零快照 / 0 长度 / 0 lease id / mask==0 / expected⊄mask 全部拒绝或 `UNKNOWN`，没有「零即匹配」路径 |
| 绕过 poison | `ERR_DIGEST`/`ERR_SEQUENCE` 之后 `collector_init()` 返回 `ERR_POISONED`，`bind/verify/collect` 全部 `ERR_POISONED`；`ERR_INPUT` 不 poison |
| 调用方自填 expected | 5 个 expected 字段逐个篡改 → `ERR_DIGEST`；完全手写的 binding → `ERR_DIGEST` |
| 单调 read sequence | 冻结序号 → `ERR_SEQUENCE`；序号倒退 → `ERR_SEQUENCE`；0 → `ERR_WILDCARD` |
| TCS ≠ 全局完成 | lease 持有且 `cmd_status=COMPLETE`，但 transport 部分完成/cleanup 未证 → `PENDING`；retained → `FAILED`；超时 → `TIMEOUT`；未提交+rc<0 → `REJECTED` |
| 代次/lease 抖动 | ledger generation、topology revision、lease id、commit 代次边沿任一变化 → `ERR_GENERATION` |
| stage31 记录越界 | `hfi_ready`/`hfi_status_valid`/`stage=HFI*`/`hfi_ctrl_init!=0` → `ERR_STAGE` 且零输出；`blocked=1&reason=0` → `ERR_STATE` |
| 截断日志 | 缓冲不足（含差 1 字节）→ `ERR_SPACE`、destination 全零、`out_len=0`；全字段 `UINT64_MAX` 在 `MIN_BYTES` 内正常输出 |
| boot 代次抖动 | bind 后 boot generation 变化 → `ERR_GENERATION`（verify 与 collect 两条路径） |
| verify→collect 二次读取 | ledger 在 verify 之后（collect 重读时）推进 → `ERR_GENERATION`；在 verify 读时推进同样被捕获 |
| DIRECT 序号为 0 / 等于 binding | `UNKNOWN`；严格大于 binding 序号才 `VERIFIED` |
| 空 writer census | `registered==0` 即使 `epoch!=0` 也是 `UNKNOWN` |
| 计数矛盾 | `completed>submitted` → transport `FAILED`、ddr `FAILED` |
| lease TCS 迁移 | bind 后 TCS 变化（含只在 verify 与 collect 之间变化）→ `ERR_GENERATION` |
| 记录自指 | 无独立 `expected_session` → `boot_session=absent`、`session_match=0`；期望与观测不同 → `session_match=0` 且两个 UUID 都打印 |
| 极小缓冲 | `capacity<2` → `ERR_INPUT` 且按实际容量清零 |
| 64 位序号 | binding 序号 `0x100000005` 时 DIRECT 仍 `VERIFIED`；截断成 `0xffffffff` 的值仍判重放 |
| 同代次换 UUID | collect 末尾重算 tagged digest 与 `binding->boot_digest` 比对 → `ERR_GENERATION`，不接受 `VERIFIED` |

## 6. 未关闭风险

1. 回调可信度问题无法在 host 侧闭合（§2.4-1）；DIRECT 证据仍为 0。
2. 新模块已链接进 `libYudiGpuClockProbe.a`（符号门通过），但仍没有 XNU 调用点、boot-arg 或真实平台 provider，因此**没有**改变真机可执行面。
3. `writer_registry`/`commit_report`/`memory_session` 的来源约定是本模块单方面定义的最小原语；S0/S2 的真实 registry 是否直接提供这些计数需在接线轮对齐，若不一致应以平台为准改本模块的派生，而不是放宽 gate。`memory_session` 现在要求平台回传**自己的 16 字节 boot token**（与 `boot_session` 同一份字节），不再比较内部摘要。
4. 13A.6 第 5 项（真实 collector、结构化 gmu31 输出、kernel 符号/归档门）本轮只完成了前两项的**离线合同**；符号/归档门与真机证据仍未完成。
5. arm64 未定义符号门只在 macOS 的 `run-gmu-tests.sh` 里用 `xcrun llvm-nm` 执行；本沙箱没有 `xcrun`，改用等价的 ELF 符号解析复核（结果见 §7），脚本本身的执行路径仍需在本地/CI 复核一次。

## 7. S4 复核修复（2026-12-17）

S4 上一轮结论：无 blocker，4 个 Major 必须在合并前修复。本轮逐项修复并补负例与 mutation：

| 项 | 问题 | 修复 | 验证 |
| --- | --- | --- | --- |
| M1 | `YUDI_LOG31_MIN_BYTES=1024` 放不下全宽记录（实测 1309 B），`emit()` 返回 `ERR_SPACE` | 提高到 2048，并在头文件写明最宽实测值 | `test_full_width_record_fits_documented_minimum`（全 `UINT64_MAX` 输出成功且 `length<2048`）；mutation 回退到 1024 会被捕获 |
| M2 | `memory_session_state` 用平台 token 与内部 FNV 摘要比较，接真实后端会永远 `UNKNOWN` → `BLOCK_SESSION` | `YudiGesMemory` 改为 16 字节 `boot_session`，与平台 boot UUID 比较（并校验 boot 代次未变） | `test_memory_session_binds_platform_boot_token`：平台 token → `VERIFIED`；把内部摘要塞进 token → `UNKNOWN`；其它 boot/未持有 → `UNKNOWN` |
| M3 | DIRECT 只查 `read_sequence!=0`，bind 序号 100、读回序号 1 仍 `VERIFIED` | 要求 `read_sequence > binding->sequence`（严格递增），0 同样拒绝 | `test_direct_read_sequence_must_exceed_binding`：1 / 等于 binding / 0 → `UNKNOWN`，binding+1 → `VERIFIED` |
| M4 | stage31 允许 `hfi_ctrl_init=1` 却仍打印 `hfi_init state=not_attempted` | stage31 下 preflight 读回 `hfi_ctrl_init!=0` → `ERR_STAGE`，零输出 | `test_stage31_rejects_hfi_ctrl_init_readback`（stage32 下同一记录可正常打印） |

minor 处理：

- `session_match`/`boot_session` 自指 → 引入独立 `expected_session`（§3），缺失时 `absent`/0。
- `capacity<2` 不清零 → 一律按实际容量清零（R8）。
- `completed>submitted` 判 `COMPLETE` → 改判 `FAILED`（transport 与 ddr 同时）。
- lease TCS 迁移不报错 → binding 记录 `tcs_index`，verify 与 collect 都要求不变。
- `ERR_INPUT` 前已消耗序号 → `collect` 先校验输出指针与证据回调，再 `verify()`；负例断言 `last_sequence` 未变。
- arm64「零未定义符号」未由脚本执行 → `run-gmu-tests.sh` 增加 `xcrun llvm-nm -u` 门（只允许 `U`/stack guard）。

mutation 结果（14/14 被捕获，均在 `/tmp` 副本上做，未入库）：capacity 回退、memory 比自身、DIRECT 序号放宽、去掉 `hfi_ctrl_init` 检查、`completed>submitted` 分支删除、lease TCS 两处比较各删除、mask 校验删除、poison 置位删除、digest 校验删除、序号单调校验删除、DDR cleanup 退化为 COMPLETE、`session_match` 改自比、tiny buffer 不清零。

## 8. S4 增量复核修复（2026-12-17，第二轮）

| 项 | 问题 | 修复 | 验证 |
| --- | --- | --- | --- |
| N1 | `YudiGesDirectRead.read_sequence` 是 `uint32_t`，而 binding 序号是 `uint64_t`；平台序号 `0x100000005` 会被截断成 5，四类 DIRECT 全部 `UNKNOWN` 且 rc=0，stage31 永久 `BLOCK_HARDWARE_PRECONDITIONS` | 字段改为 `uint64_t`，取消比较点的强制转换；测试假后端不再把序号截成 32 位 | `test_direct_sequence_beyond_32_bits`：binding 序号 >32 位时四类仍 `VERIFIED`；`0xffffffff` 的截断值仍判重放 |
| N2 | collect 末尾 `read_boot_raw()` 只比代次，不比 `binding->boot_digest`；bind=1/verify=2/memory=3 时同代次换 UUID，memory 会对新 UUID 判 `VERIFIED`，而 `evidence.session_id` 仍是旧摘要 | `read_boot_raw()` 同时返回 tagged digest，末尾与 `binding->boot_digest` 比较，不一致 → `ERR_GENERATION` + poison；memory 只有在 boot 身份经 digest 证明等于 binding 时才会 `VERIFIED` | `test_same_generation_uuid_swap_is_rejected`：第 3 次 boot 读取换 UUID、代次不变、memory token 跟随新 UUID → `ERR_GENERATION` |
| N3 | §2.2 `ddr` 清单漏写 `completed>submitted→FAILED` | 补上（代码在上一轮已按 `FAILED` 处理） | 文档与 `test_commit_count_inconsistency` 一致 |

第二轮 mutation：在原有 14 项上增加「`read_sequence` 退回 `uint32_t`」与「删除 boot digest 比较」两项，共 16/16 被捕获。

## 9. 阶段 B 边界（2026-12-18，S1；S4 复核后合并修订）

- 本轮 A 项仅修 `yudi_hfi_contract.*` 的 4 个 HFI minor 与 `yudi_hfi.c` 外层 ACK
  sequence 校验；未改 `yudi_gmu.c/.h`、`yudi_gmu_evidence_source.*`、
  `yudi_gmu_log31.*`、`yudi_gmu_platform.*` 和既有补丁语义。
- gate 与 `test_yudi_gmu31_gate.c` 以 S0 分支 `8584a4ea…` 为准（普通 merge 合入）：
  32 槽完整 ticket identity、独立 collector magic/version、`owner_epoch`
  fail-closed、13 个链接真实 ICC 的测试；`run-gmu-tests.sh` 已删除重复 gate 编译，
  gate 测试统一在 `run-icc-release-tests.sh` 运行。
- 仅移植 v7 必需且 S0 缺少的 S1 能力：digest 一致性重算、bind 时严格序列校验、
  step 5 IL lease 字段校验、`yudi_gmu31_decide_release` decision core 调用。
  S4 Minor 修订：删除不可达的 `map_il_or_irs_error()` 及 `YUDI_IL_ERR_*` 分支
  （S0 `yudi_irs_revalidate()` 只返回 `YUDI_IRS_ERR_*`，IL 错误不会从该路径出现，
  revalidate 失败统一走 `map_irs_error()`）；新增受 `YUDI_IRS_TRUSTED_PLATFORM`
  + `YUDI_IRS_HOST_TEST_READINESS` 保护的 test-only seam 注入
  `prepared/cm3_reset/device_poisoned`，host 测试覆盖 `DO_NOT_CALL`/`CALL`，
  生产 `owner_epoch` fail-closed 不变，真实状态接线留待 Phase C。
  Phase B 无成功释放路径，`start_stage31` 由测试断言 0 次；S1 的 8 槽 ticket、
  tag-digest、stub ICC 测试与 `g_low_calls==1` 成功路径已删除。
- `yudi_irs_release_ready()` 生产路径仍恒 0；`stage31_release_eligible` 保持 0。
  v7 owner_epoch 字段当前 ICC binding 尚无对应字段，gate 不伪造该字段，留待 S0
  落字段后闭合。
- XNU 侧仅增加 `patches/xnu-ipados18/` 可审阅补丁（weak 入口、平台初始化后
  boot-arg opt-in、stage31→32 顺序、失败 retained），未加入 `board.toml` 活动
  series；详见 `docs/gpu-stageb-xnu-wiring.md`。
- 所有验证仍是 host/离线/arm64 对象检查；没有真机构建、刷机、启动或硬件证据。

## 10. 阶段 5 平台前置（2026-12-19，S0；纯离线）

- 新增 GPU/RSCC/GMU/PDC/AO 五个 `unixnu,adt-name` 描述节点，值逐项来自
  `scripts/data/yudi-gpu-hardware-profile.json`（stock 解码 FDT，非 XNU 运行时测量）；
  节点是候选，尚未被真机 ADT 导出或运行时 FDT 复核。
- `yudi_gmu31_platform_xnu.cpp` 改为按 ADT 名选择节点并输出 v1 + stage5 两份只读状态；
  重复节点即 ambiguous，不归属任何窗口。
- `yudi_gmu31_ready` 登记 owner 就绪位，生产环境无人上报，故 `platform_prepared`
  仍恒 0；stage5 的 `YUDI_GMU31_STAGE5_ERR_OWNER_NOT_READY` 是新的失败原因，
  stage31/32 仍不可达。
- `yudi_gmu31_hfi_prep` 只做 stage32 队列表准备校验（固件名、IOVA/extent、S2 布局、
  空队列），不建表、不写队列、不访问 MMIO。
- 验证：stage5/hfi host 测试、DTS 结构检查、12 个 stage5 mutation 全部 PASS；
  dtc、真实 XNU 编译、ASan、cross-nm 与真机均 NOT_RUN。详见
  `docs/gpu-stage5-platform-prep.md`。
