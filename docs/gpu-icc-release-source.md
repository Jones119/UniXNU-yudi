# ICC/transport release evidence 认证来源与绑定格式（S0）

日期：2026-12-17

范围：`scripts/yudi-gpu/yudi_icc_release_source.*`、`yudi_icc_lease.*` 的 TCS quarantine、host 负例、共享 runner 与 mutation harness。
不包含：CM3 release、真实 RPMh send、GMU/HFI、SMMU/CP、Metal、DTS/board、eligibility/stage gate 生产逻辑。

## 1. 目标与信任模型

stage31 的 expected/observed 合同要求来源分离与非零值，但不认证来源。本模块定义 ICC/transport 侧的最小认证来源与绑定，并封住：

- 调用方自填 hash / generation / lease / authorization；
- 全零或未初始化快照；
- expected 与 observed 来自同一结构（“结构相等”冒充独立观测）；
- fake transport 或软件 ledger 冒充真实 RPMh 完成；
- partial / retained / unknown 被当作 COMPLETE。

关键变化（针对 S4 B1 / M2）：

- `YudiIccReleaseSource` 只是 handle（`magic/slot/cookie`）。权威状态、每 source 私钥 secret、release authorization 位全部在模块私有 static slot 中，按 `(slot, cookie)` 查找。
- expected/binding seal 包含私有 secret；公开结构里的 `authority_seal`、`observation_serial`、全部 binding 字段不足以重算 seal。
- binding 校验先与私有保存的 emission 做整结构逐字节比较，再重算 seal。
- `release_ready()` 只认私有 `release_authorized` 位；`authenticated`、`host_only` 等公开字段仅诊断，不能授权。本轮没有任何 API 能置位，因此恒为 0。
- provider attach 只在定义 `YUDI_IRS_TRUSTED_PLATFORM` 的平台镜像中编译。普通调用方只 include 头文件时没有 `yudi_irs_attach_snapshot_source()` 声明/符号；`install_plan()` 返回 `YUDI_IRS_ERR_SOURCE`。这是集成/API 门控，不是硬件 attestation。

## 2. 字段来源

| 字段 | 唯一允许来源 | 拒绝条件 |
| --- | --- | --- |
| `boot_session` | snapshot provider 输出 | 全零、调用方 `begin()` 自报（API 已移除该参数） |
| `topology_hash` / `cmd_db_hash` | 本模块对 provider 快照字节做 SHA-256 | 调用方直接给 hash、空/全零/空指针快照、revision 为 0 |
| `plan_hash` | 本模块对冻结计划做规范小端序列化后 SHA-256 | 空命令、全零命令、命令 TCS/slot 不符 |
| `tcs` | provider 快照 | `ANY`、越界（必须 `< YUDI_IL_TCS_COUNT`） |
| `domain` | provider 快照 | 非 `YUDI_IRS_DOMAIN_APPS`（0） |
| `drv` | provider 快照 | 非 `YUDI_RSC_DRV_APPS` |
| `software_ledger_generation` | provider 快照 + 每次 read | 0、read 的 ledger/observed 不一致 |
| `minimum_read_sequence` | 本 boot 第一次只读观测 | 0、回退、重复、跨 session |
| `lease_id` / `owner_id` / `lease_state` | 共享 `YudiIccRuntime` 活状态 | 非 HELD、0、TCS/DRV/session/generation 不符、无有限过期、TCS 已 block |
| `transaction_hash` | `yudi_irs_transaction_hash()` 计算后写入 lease | 0、与当前 plan/lease 无关的值 |
| `writer_registry_verified` | registry READY、无未登记写者、3 个写者均 `registered && same_lock && drv == plan.drv` | 任一不满足 |
| `transport/cleanup/ddr_state` | 本模块调用 adapter 后的分类 | 调用方构造、矛盾声明、partial/unknown、generation 变化 |
| `authenticated` / readiness | 私有 authorization 位；本轮不可达 | fake/host adapter、任何公开字段 |

`install_plan()` 不接受调用方字节或 “platform” 标志。它调用受 `YUDI_IRS_TRUSTED_PLATFORM` 门控的 provider attach 路径；模块自己取快照、算 hash。session 也来自该 provider。普通构建没有 attach API，因此不能挂载任意字节。

plan 序列化：`domain, drv, tcs, topology_revision, cmd_db_revision, command_count` 各 4 B，随后每条命令 `tcs, slot, msgid, address, data` 各 4 B，全部小端，最多 16 条。

## 3. 绑定与 seal

- `YudiIccReleaseExpected`：authority 输出，含三个模块计算的 hash、session、首个 read sequence、ledger generation 与 `authority_seal`。
- `YudiIccReleaseBinding`：只能由 `yudi_irs_execute()` 生成；`binding_seal` 覆盖私有 secret、authority seal、模块内 `observation_serial` 与全部字段。
- `yudi_irs_expected_validate()` / `yudi_irs_binding_validate()` 先与私有保存的 emission 逐字节比较，再重算 seal。全零、调用方填充、字段复制、跨 source/boot、只改 `authenticated`/`host_only` 均被拒绝。

## 4. boot session / read sequence / lease / TCS 绑定

发送前按顺序检查：

1. provider 已安装计划、至少一次 read；
2. known-writer 快照 READY、无未登记同 DRV 写者、3 个写者均登记且共享入口且 DRV 与计划一致（失败时不调用 adapter）；
3. 该 `(drv, tcs)` 未被模块私有 boot block，runtime 的 `tcs_blocked[tcs]` 未置位；
4. lease 为 ICC purpose、HELD、非零 lease/owner、TCS/DRV/session/generation 一致、`transaction_hash` 等于本 plan 的计算值、过期时间有限且未到期；
5. 记录 `generation_before`，模块自增 `observation_serial`，然后才调用 adapter；
6. 发送后 `generation_after` 必须等于 authority generation，否则 retained。

一旦 execute 开始，同一 source 不允许第二次 execute。retained 后：

- 本 source 永久拒绝；
- `yudi_il_runtime_quarantine_tcs()` 置位该 runtime 的 TCS block；
- 模块私有 `(drv, tcs)` block 置位，因此**新 source、新 runtime、新 lease 也不能对同一 TCS 重试**（同一 boot/进程内）。

确定性 pre-write 拒绝（`NOT_SUBMITTED` + 非零 transport rc + 无 complete/cleanup 失败）不进入 retained，但 `ddr_state=REJECTED`，不可放行。

## 5. partial / retained 分类

| adapter 结果 | binding 状态 | retained | 后续 |
| --- | --- | --- | --- |
| `SUBMITTED` + complete + cleanup ok + generation 不变 + adapter rc=0 | COMPLETE/COMPLETE/COMPLETE | 否 | 仍需私有授权；本轮 readiness=0 |
| `NOT_SUBMITTED` + 非零 transport rc + 无 complete/cleanup 失败 | NOT_RUN / REJECTED / NOT_RUN | 否 | 本 source 不能再次 execute |
| `SUBMITTED` + 未 complete | PARTIAL / UNKNOWN / RETAINED | 是（`partial_seen=1`） | TCS 在 runtime + 私有表中 block |
| cleanup 失败 | RETAINED / UNKNOWN / FAILED | 是 | 禁止重试或补写伪装成功 |
| `UNKNOWN` 或矛盾声明 | UNKNOWN | 是 | 按“可能已写出”处理 |
| generation 发送后变化 | RETAINED/UNKNOWN | 是（`generation_changed=1`） | 旧完成证据失效 |

retained binding 仍带 seal 输出用于诊断，但 `yudi_irs_release_ready()` 必为 0。

## 6. 生产不可达依赖（Major 6）

生产 lease 层当前在 `yudi_il_runtime_acquire()` 对 `YUDI_IL_PURPOSE_ICC_TRANSPORT_EVIDENCE` 返回 `YUDI_IL_ERR_UNSUPPORTED_TRANSPORT`（-147）。host 负例已锁定该行为。因此：

- 真实 collector 在设备上无法通过现有 lease API 获得 ICC lease；
- 本模块不能也不应绕过该检查；
- 需要 lease/runtime 所有者（跨所有权）先增加 ICC purpose 的 acquire 路径，再谈真机认证；
- 之前生成的 synthetic runtime 只用于 host 状态机测试，不是生产路径。

## 7. host 负例覆盖

`test_yudi_icc_release_source.c` 覆盖：

- SHA-256 已知向量；hash 必须由字节重算；
- 未 attach provider 安装、provider 失败、空/全零/零 revision/零命令/全零命令/命令 TCS 不符；
- TCS `ANY`/`7`、非 APPS DRV、非 APPS domain、零 session 被拒；
- 普通（未定义 `YUDI_IRS_TRUSTED_PLATFORM`）构建没有 attach 声明，`install_plan()` 返回 `YUDI_IRS_ERR_SOURCE`；runner 另有“引用 attach 必须编译失败”的负例；
- 二次 begin、cookie 伪造、跨 source generation、跨 session expected/binding；
- read sequence 0/重复/回退、ledger/observed 不一致；
- runtime 未初始化、错误 purpose、RETAINED、零 lease/owner、TCS/DRV/session/generation 不符、零/无关 transaction hash、无限过期、now=0、TCS 已 block；
- writer 快照未 READY、未登记写者非 0、任一写者未登记/未共享入口/DRV 不符，adapter 调用必须为 0；
- fake backend 完整结果仍 `authenticated=0`、`release_ready=0`；
- 旧 B1 复现：改 `authenticated=1; host_only=0` 后 validate 失败且 readiness=0；
- 全零 binding、seal=0、hash 篡改、跨 source binding；
- expected ABI/字段/跨 session 篡改被拒；
- partial、cleanup 失败、UNKNOWN、矛盾声明、generation 变化全部 retained；
- retained 后新 source + 新 runtime + 新 lease 同 TCS 被拒，adapter 只调用一次；
- `REAL_RPMH` adapter 注册返回 `YUDI_IRS_ERR_UNSUPPORTED`；
- 生产 `yudi_il_runtime_acquire(ICC)` 返回 -147。

每个用例在 fork 子进程运行，避免 boot-lifetime slot/TCS block 串扰。

运行（真实 clang 19.1.7）：

```sh
CC=clang scripts/yudi-gpu/run-icc-release-tests.sh
```

runner 先做 sanitizer 自检：ASan 堆溢出与 UBSan 有符号溢出必须真正报错，否则直接失败。自检与主 CFLAGS 均带 `-fno-sanitize-recover=all`，UBSan 探针运行时再加 `UBSAN_OPTIONS=halt_on_error=1`。本次真实 clang 19.1.7：`sanitizer self-check: PASS`、`trusted-attach gate: PASS`、17/17 case PASS，rc=0。

公共安装探针先 `memset` 句柄再 `begin()`，并带两个自检：伪造 `magic` 必须返回 `YUDI_IRS_ERR_STATE`，清零句柄必须成功 begin 且未 trusted attach 时 install 返回 `YUDI_IRS_ERR_SOURCE`。arm64 同时构建普通对象（不带 `YUDI_IRS_TRUSTED_PLATFORM`）和 trusted 对象；runner 优先选择能实际解析 Mach-O 的 `llvm-nm`/`llvm-nm-19`（GNU `nm` 读不了时回退），再断言普通对象不含 `yudi_irs_attach_snapshot_source`、trusted 对象必须含该符号。两者缺一都直接失败，不再 SKIP。

共享 `run-host-tests.sh` 在本沙箱因缺少 `../UniXNU` 主源码和 GMU 固件在入口返回 2，无法完整执行；其 ICC 步骤就是上面的 runner，已单独通过。需在有完整检出与固件的环境重跑整链。

mutation：

```sh
CC=clang scripts/yudi-gpu/mutate-yudi-icc-release-source.py
```

真实 clang 19.1.7 结果：29/29 killed，0 survived，0 not applied。覆盖 plan/domain/TCS/DRV、read sequence、ledger、writer、lease、retained/quarantine、私有 authorization、binding/expected 私有比较与 seal、handle cookie、expected ABI/session。

harness 为每个 mutant 声明编辑及其**预期出现次数**：`lease_current()` 与 `irs_owner_tuple_build()`（以及 `yudi_irs_revalidate()` 对 binding 的复检）对同一 lease 条件做纵深重复校验，只删一处的 mutant 仍被另一处拦下，属等价 mutant，测试无法杀死；因此 M16/M17/M18/M25 在所有重复处一起移除，出现次数不符直接报 NOT_APPLIED，而不是静默只改一处或删除生产检查。

## 8. 未闭合风险与明确记录

1. GMU v2 release check 目前只比较 revision/generation，不比较 plan/topology/cmd-db hash；需要 S1/协调者跨线接线。
2. 真实 RPMh adapter 不存在；任何 `authenticated=1` 都未实现。
3. 同进程同权限代码若在带 `YUDI_IRS_TRUSTED_PLATFORM` 的构建里 attach 假 provider，仍可提供任意字节；该宏是集成门控，不是硬件 attestation。普通构建没有 attach 符号。
4. `other_writers_state` 固定 `PRESENT`：共享 registry 只覆盖已知 XNU 写者。
5. 未做内核最终链接唯一性、archive 打包与真机验证；host PASS 不是 DIRECT 证据。
6. 本模块已链接进 `libYudiGpuClockProbe.a`（生产宏、无 trusted attach/source 符号）；未注册真实平台 provider、未安装到运行时路径。
7. handle 是 bearer capability：逐字节复制会共享同一私有 slot，模块无法区分副本与原件。
8. secret 由私有 cookie/session/slot 确定性派生；权威防线是私有 emission 的逐字节比较，secret 只是纵深防御，不是熵源或硬件根信任。
9. 固定 `YUDI_IRS_MAX_SOURCES=8`，无 release API；超过容量返回 `YUDI_IRS_ERR_STATE`。生产按每 boot 一个 collector source 设计，host 用例逐 case fork。
10. 静态状态无内部锁；平台必须串行调用，并发调用不在契约内。

## 9. 2026-12-18 真实 XNU 平台 snapshot provider（已入核链接，命令计划未配置时 fail-closed）

新增：

- `scripts/yudi-gpu/yudi_icc_release_provider.h/.c`：provider 核心（freestanding），
  把平台真实输入（16B boot session、ADT 推导的 apps RSC/cmd-db 几何、只读 cmd-db
  字节、已配置的 ICC 命令计划、software ledger generation）规范化为
  `YudiIccReleasePlanSource`。topology snapshot 是 88 B 小端规范格式（magic `YTOP`、
  version 1、controller/drv/cmd-db 窗口、drv-id、tcs-offset、wait-mask、total_tcs、
  10 格 tcs-config）；拓扑几何与 tcs-config/窗口边界全部校验，cmd-db 必须通过
  `yudi_cmd_db_init`，命令必须非空且 tcs/slot/字段合法。任何缺失/非法输入返回失败，
  不填占位字节。
- `scripts/yudi-gpu/yudi_icc_release_xnu.cpp`：XNU 真实 provider
  - boot session：解析 `bootsessionuuid_string`（`yudi_session_id_parse`），无效则失败；
  - topology：从 live ADT `/arm-io` 读取 `qcom,rpmh-rsc`（multi-window 选择）与
    `qcom,cmd-db`，按 little-endian cells + reg 对 + arm-io `ranges` 换算物理地址；
  - cmd-db：`IODeviceMemory::withRange(cmd_db_base, cmd_db_size)` +
    `kIOMapReadOnly|kIOMapInhibitCache` 只读映射并拷贝真实字节（不写寄存器）；
  - read sequence：boot 内单调计数器，导出 `yudi_icc_release_xnu_next_read_sequence`
    与 `yudi_icc_release_xnu_observe_read`；
  - software ledger generation：boot 内计数器（初始 1，`..._ledger_advance` 递增），
    导出 getter；
  - 命令计划必须由平台通过 `yudi_icc_release_xnu_configure(tcs, commands, count)`
    显式配置；未配置时 snapshot 失败 → `install_plan` 失败（fail-closed），不伪造命令。
  - provider attach：`yudi_icc_release_xnu_provider_attach(source)` 调用
    `yudi_irs_attach_snapshot_source`。
- `yudi_icc_release_source.c` 在内核 archive 构建中使用
  `-DYUDI_IRS_TRUSTED_PLATFORM`（仅平台镜像可见 attach API；普通 host 构建仍无该
  符号）；`yudi_kernel_archive.build_sources` 支持按源文件附加编译定义。
- `owner_epoch` producer 复用既有 `yudi_irs_owner_epoch_produce/recompute`，host 测试
  在 provider 安装的真实 plan 与 runtime/writers 上验证非零且可复算一致。

验证（host/离线 + 内核链接，非硬件）：

- 新增 `test_yudi_icc_release_provider.c`：规范序列化、provider snapshot 字段、
  非法 boot session/ledger/tcs/cmd-db magic/命令负例、trusted release source
  install_plan + topology/cmd-db SHA-256 对照 + expected/validate + owner_epoch
  produce/recompute；`run-phasec-icc-offline.sh` 通过（ASan+UBSan 与 -O2）。
- `yudi_icc_release_xnu.cpp` 通过 stub 头编译检查；内核以
  `-DYUDI_IRS_TRUSTED_PLATFORM` 编译并链接成功（kernel `03876e08…`，0 error），
  符号表含 `_yudi_icc_release_xnu_provider_attach`、
  `_yudi_irs_attach_snapshot_source`、`_yudi_icc_release_xnu_next_read_sequence`、
  `_yudi_irs_owner_epoch_produce`。
- 仍未闭合：真实 ICC 命令计划（DDR/ICC vote 命令）尚未配置；`yudi_il_runtime_acquire`
  仍拒绝 ICC purpose（-147）；真实 RPMh transport 未安装；无真机/写入证据。

## 10. 2026-12-19 真实 ICC 命令计划与 RPMh XNU 后端（离线实现，未启用调用点）

- 新增 `scripts/yudi-gpu/yudi_icc_cmd_plan.h/.c`：从真实 `YudiVmModel`
  （由平台用真实 yudi topology/cmd-db 与当前 client request 构建）调用
  `yudi_vm_batch()` 生成 `YudiIccLeaseCommand` 计划；强制 apps voter 0
  （lease plan 合同 `slot==0`）、tcs<3、命令非零且 ≤16 条；任何非 0 voter、
  空计划或 tcs 非法均整单失败。无内置命令表/板级地址。
- 新增 `test_yudi_icc_cmd_plan.c`：使用真实 yudi apps path 数值
  （SH0 `0x50004`/4200000/64、MC0 `0x50000`/3200000/16、ACV `0x50058`/1/width 0、
  EBI 781250）通过 voter model 生成 3 条命令，并交给 release provider +
  trusted release source `install_plan` 成功；含 tcs/bucket/空模型负例。
- `yudi_rpmh_adapter` 新增显式平台后端值 `YUDI_RPMH_BACKEND_PLATFORM`：
  生产构建仅当调用方提供真实 `YudiRpmhRegOps` 时允许，否则返回
  `ERR_BACKEND/ERR_INPUT`；`NONE/REAL_MMIO` 仍被拒绝且无默认 backend、无调用点。
  host test 新增 PLATFORM + fake ops 成功与缺 reg_ops 拒绝用例。
- 新增 `scripts/yudi-gpu/yudi_rpmh_xnu.cpp`：`yudi_rpmh_xnu_bind()` 通过
  `yudi_icc_release_xnu_platform_read()` 读取 live ADT apps RSC 几何，映射真实
  RSC DRV 窗口（`IODeviceMemory::withRange` + `kIOMapInhibitCache`），提供
  read32/write32/barrier/now_us(`mach_absolute_time`+`absolutetime_to_nanoseconds`)
  /delay_us(`IODelay`) ops 与 `YudiRpmhTcsPlatform` 几何；
  `yudi_rpmh_xnu_adapter_ops()` 仅返回 `YUDI_RPMH_BACKEND_PLATFORM` ops bundle。
  bind/ops 构造本身不读不写寄存器；无 boot-arg、无 lease/gate 调用点，默认未绑定。
- `yudi_icc_release_xnu.cpp` 额外导出 `yudi_icc_release_xnu_platform_read()` 供
  RPMh 后端复用同一 ADT 几何/只读 cmd-db 映射路径。
- 构建与验证：两个新源文件编入 `libYudiGpuClockProbe.a` 并通过符号门；
  `run-phasec-icc-offline.sh`（含新计划测试与 RPMh XNU stub 编译）PASS；
  `run-rpmh-adapter-tests.sh` PASS；内核构建通过（kernel `af9abeea…`，0 error）
  并含 `_yudi_iccp_build_from_model`、`_yudi_rpmh_xnu_bind`、
  `_yudi_rpmh_xnu_adapter_ops`、`_yudi_icc_release_xnu_platform_read` 符号。
  仍未进行真机 RPMh 写入、CM3/HFI 或 ICC commit 认证；`release_ready=0`、
  ICC lease purpose 仍保持 fail-closed。

## 11. 2026-12-19 阶段 3：真实 XNU provider 的 boot-session/topology/cmd-db 绑定与 poison（仅离线）

本节只闭合“provider 侧真实绑定与 fail-closed 失败语义”。**没有**打开 RPMh 写、
DDR 提交、stage31/32、lease 授权或 eligibility；生产 `yudi_il_runtime_acquire()`
对 ICC purpose 仍返回 -147，仍无 adapter 调用点。

### 11.1 新增契约（`yudi_icc_release_provider.h/.c`，freestanding，可 host 运行）

| 符号 | 语义 |
| --- | --- |
| `YUDI_IRP_ERR_*` | 明确失败码：`MISSING_NODE -2`、`TOPOLOGY -3`、`CMD_DB -4`、`PARTIAL -5`、`HASH -6`、`SESSION -7`、`GENERATION -8`、`REPLAY -9`、`POISONED -10`、`UNBOUND -11`（`INPUT -1` 保留） |
| `YudiIccReleaseAuthority` | boot 生命周期绑定：`armed/poisoned/poison_reason/observations/first-last read_sequence/software_ledger_generation` + `boot_session`、`session_digest[32]`、`topology_hash[32]`、`cmd_db_hash[32]` |
| `yudi_irp_authority_arm()` | 用第一份真实快照冻结绑定；seq 必须非 0，cmd-db 长度必须等于 ADT 窗口，任何失败按原因码 poison |
| `yudi_irp_authority_observe()` | 后续快照必须 seq 严格递增、同 boot session、同 ledger generation、topology/cmd-db 字节哈希一致；否则按原因码 poison |
| `yudi_irp_authority_poison()` / `_poisoned()` | 粘滞 poison：本模块不提供清除路径，只有重启才开始新绑定 |
| `yudi_irp_provider_snapshot()` | 仍不接受调用方字节；非法输入现在返回具体 `YUDI_IRP_ERR_*` 而不是笼统 -1 |

哈希全部用 `yudi_irs_digest()`（同一 SHA-256 实现）对 **provider 交给 release source
的同一批字节** 计算：session=16 B boot session、topology=88 B 规范序列化、cmd-db=真实
只读映射拷贝。core 测试用独立重算的 digest 对照，证明不是常量或复用字段。

```cpp
/* scripts/yudi-gpu/yudi_icc_release_xnu.cpp（节选，实际实现见文件） */
static int xnu_snapshot(void *ctx, YudiIccReleasePlanSource *out)
{
    ...
    if (yudi_irp_authority_poisoned(&gAuthority)) return YUDI_IRP_ERR_POISONED;
    if (yudi_session_id_parse(bootsessionuuid_string, session) != YUDI_SESSION_OK)
        return yudi_irp_authority_poison(&gAuthority, YUDI_IRP_ERR_SESSION);
    rc = release_platform_read(&topology, nullptr, nullptr);   /* ADT only */
    if (rc != YUDI_IRP_OK) return yudi_irp_authority_poison(&gAuthority, rc);
    ...
    ++gSnapshotSequence;   /* 每次平台快照一个单调序号 */
    rc = gAuthority.armed ? yudi_irp_authority_observe(&gAuthority, &input, gSnapshotSequence)
                          : yudi_irp_authority_arm(&gAuthority, &input, gSnapshotSequence);
    ...
}
```

### 11.2 XNU 侧（`yudi_icc_release_xnu.cpp`）

- `read_arm_io`/`read_topology`/`copy_cmd_db` 改为返回原因码：`/arm-io`、`qcom,rpmh-rsc`、
  `qcom,cmd-db` 缺失 → `MISSING_NODE`；多候选/`drv-id` 越界/`reg` 形态不符 → `TOPOLOGY`；
  `IODeviceMemory::withRange`/`map` 失败 → `CMD_DB`。
- cmd-db 拷贝后**第二遍**回读同一只读映射并与拷贝字节逐字比较，不一致 → `PARTIAL`
  （半新半旧字节不得进入 plan 哈希）。该分支需要真机/并发改写才能触发，host 只做编译。
- 每次 snapshot 使用独立的 boot 内单调 `gSnapshotSequence`；collector 的 evidence
  read sequence（`yudi_icc_release_xnu_next_read_sequence`）保持独立，两者都是
  boot 内单调，不互相冒充。粘滞 poison 后不再触碰 ADT/映射，直接 `POISONED`。
- `yudi_icc_release_xnu_ledger_advance()` 在已 arm 时主动 poison（`GENERATION`）：
  ledger 换代即令旧快照身份失效，需要重启才能重新建立绑定。
- 新导出：`yudi_icc_release_xnu_authority()`（诊断拷贝）、
  `yudi_icc_release_xnu_last_error()`（最近一次具体原因码）、
  `yudi_icc_release_xnu_owner_epoch()`（要求已 arm 且未 poison，然后委托
  `yudi_irs_owner_epoch_produce()`，不接受调用方 epoch）。
- 未配置命令计划时 snapshot 仍失败（`UNBOUND`）；未接调用点、无 boot-arg。

### 11.3 证据分级（本轮实际执行）

| 项 | 级别 | 说明 |
| --- | --- | --- |
| provider authority 语义（arm/observe/poison/原因码/digest/hash） | **host 已执行** | `test_yudi_icc_release_provider.c`，UBSan + `-O2` |
| XNU glue 的 ADT 解析、原因码、poison、hash 来源 | **host 已执行（fake ADT）** | 新增 `test_yudi_icc_release_xnu_host.cpp`：进程内假 `/arm-io` 树 + 假只读 cmd-db 映射，8 个 fork 用例；`test-xnu-stubs` 的 `IOMemoryMap` 增加 address 供 host 映射 |
| 真实 XNU/IOKit 链接、内核 archive 符号门 | **由 `build-yudi-gpu-clock-probe.py` 负责；本沙箱 NOT_RUN** | 需要 `xcrun`、UniXNU 主源码与固件；未在本轮执行 |
| cmd-db 双遍回读（torn/partial） | **仅编译，未触发** | 需要真机映射在两次读取间被改写 |
| ASan | **NOT_RUN** | 本沙箱工具链（zig 0.16 / clang 21）无 ASan runtime；UBSan 作为替代并单独自检 |
| 真机 RPMh 写、DDR、stage31/32、lease 授权、eligibility | **未改变、未验证** | 与 §6 相同，仍为 0/fail-closed |

### 11.4 命令与结果（本沙箱，`CC`/`CXX` 为 zig 0.16 包装脚本）

```sh
CC=<zig cc> CROSS_CC=<zig cc> CROSS_TARGET=aarch64-ios.17.0 NM=llvm-nm \
  scripts/yudi-gpu/run-icc-release-tests.sh        # rc=0, 92 PASS, ASan NOT_RUN
CC=<zig cc> CXX=<zig c++> scripts/yudi-gpu/run-phasec-icc-offline.sh
                                                   # rc=0, 含 host ADT 8×2 PASS
CC=<zig cc> scripts/yudi-gpu/run-rpmh-adapter-tests.sh   # rc=0, 2 PASS
CC=<zig cc> scripts/yudi-gpu/mutate-yudi-icc-authority-binding.py
                                                   # 12/12 killed
```

- `run-icc-release-tests.sh` / `run-rpmh-adapter-tests.sh` 的 sanitizer 自检改为与
  `run-phasec-icc-offline.sh` 相同策略：有 ASan 则 ASan+UBSan；无 ASan 时打印
  `ASan self-check: NOT_RUN` 并降级到 UBSan；两者都不能报错才失败。`-O2` 构建补
  `-UNDEBUG`（与 phasec 一致）。
- arm64 符号门在本沙箱用 zig 产出 Mach-O（`-target aarch64-ios.17.0`）并以
  Mach-O 解析器执行 `-g` 符号检查：普通对象无 `yudi_irs_attach_snapshot_source`、
  trusted 对象有，且两者均无 `yudi_irs_test_*`。
- mutation 覆盖：replay 序号、ledger 换代、两处 session 比较、topology hash、
  cmd-db hash、partial 长度、poison 粘滞、arm 零序号、重复 arm、未 arm observe、
  snapshot 忽略原因码、arm 不写 session digest；全部 killed，0 survived，
  0 not applied。

### 11.5 仍未闭合

1. 真实 XNU 编译/链接与内核 archive 符号门未在本沙箱执行（NOT_RUN）。
2. torn/partial cmd-db 回读分支未在 host 触发（需真机并发改写）。
3. `yudi_il_runtime_acquire()` 对 ICC purpose 仍为 -147；本阶段未修改该跨所有权门。
4. 命令计划仍需平台显式 `yudi_icc_release_xnu_configure()`；无调用点、无 boot-arg。
5. host/fake-ADT PASS 不是硬件证据，也不是 release 授权；`release_ready()` 仍恒为 0。

## 12. 2026-12-19 阶段 4：真实 RPMh MMIO 后端与受门控 ICC commit（默认只读，无调用点）

本节闭合“RPMh transport 的 XNU MMIO 后端”和“ICC commit 后端”的代码与 host 负例。
**没有**打开任何真实写路径：没有 boot-arg、没有 XNU 调用点、没有平台授权装配，
`release_ready()` 仍恒为 0，三个 eligibility 仍为 0，DDR 提交仍禁用。
未修改 `porting.toml`、`unixnu.lock`、`board.toml`、DTS、组件 pin。

### 12.1 真实 XNU RPMh/RSC MMIO 后端（`yudi_rpmh_xnu.h/.cpp`）

| 符号 | 语义 |
| --- | --- |
| `yudi_rpmh_xnu_bind()` | 读 live ADT apps RSC 几何，映射真实 DRV 窗口，产出 `YudiRpmhRegOps` + `YudiRpmhTcsPlatform`；**不读写任何寄存器** |
| `yudi_rpmh_xnu_platform()` | 导出已绑定的 `YudiRpmhTcsDesc` 与 ops 指针（供 commit 后端使用），无寄存器访问 |
| `yudi_rpmh_xnu_adapter_ops()` | 仅在已绑定时返回 `YUDI_RPMH_BACKEND_PLATFORM` bundle |
| `yudi_rpmh_xnu_execute()` | 唯一会触碰窗口的入口：用同一 transport 做有界完成等待、ACK 轮询与 cleanup；这是真实 RPMh 写路径 |
| `yudi_rpmh_xnu_bound()` / `yudi_rpmh_xnu_last_error()` | 绑定状态与最近一次结果 |

失败码逐一区分，不再统一 `-1`，也不伪造成功：

| 码 | 含义 |
| --- | --- |
| `YUDI_RPMH_XNU_ERR_INPUT -1` | 空指针 / 版本或 size 不符 |
| `YUDI_RPMH_XNU_ERR_CONFIG -2` | tcs_id≥32、零超时、驱动寄存器未 4 字节对齐 |
| `YUDI_RPMH_XNU_ERR_NODE -3` | `/arm-io`、`qcom,rpmh-rsc` 或 `qcom,cmd-db` 节点缺失 |
| `YUDI_RPMH_XNU_ERR_MAP -4` | RSC DRV 窗口或只读 cmd-db 映射失败 |
| `YUDI_RPMH_XNU_ERR_GEOMETRY -5` | ADT 几何不一致、TCS 越界、窗口容不下 TCS/命令寄存器 |
| `YUDI_RPMH_XNU_ERR_BOUND -6` | 本 boot 已绑定，拒绝二次绑定 |
| `YUDI_RPMH_XNU_ERR_UNBOUND -7` | 未绑定即调用 ops/execute |
| `YUDI_RPMH_XNU_ERR_STATE -8` | provider authority 已 poison（session/generation/replay/上次失败），需重启 |

`yudi_rpmh_xnu_execute()` 直接返回 transport 结果（`YUDI_RPMH_OK` 或
`YUDI_RPMH_ERR_*`）；写后失败使 transport retained，后续调用返回
`YUDI_RPMH_ERR_RETAINED`。provider 的失败原因按
`MISSING_NODE→NODE`、`TOPOLOGY→GEOMETRY`、`CMD_DB→MAP`、其余 `→STATE` 映射。

注意：bind 走的是共享的 release-platform provider 读取路径，该调用同时刷新 provider
模块全局的 topology 快照与 cmd-db 拷贝。因此 bind 失败会表现为明确的
`ERR_NODE/ERR_MAP/ERR_GEOMETRY/ERR_STATE`，backend 保持未绑定（不会出现“映射了半个窗口”
的绑定），provider 的 boot 级 poison 与原因码仍是权威。

### 12.2 受门控的 ICC commit 后端（`yudi_icc_commit_rpmh.h/.c`）

`yudi_iccr_send()` 是 `YudiIccCommitTransport.send_segment` 的生产形态实现：
把 `YudiIccTxnSegment` 转成 RPMh 命令（voter 必须为 apps 0，TCS 命令槽=payload 内序号，
`wait` 选 `WRITE_WAIT`），再驱动 `yudi_rpmh_transport_execute()`。

- **默认完全只读**：零初始化/未授权时每个 segment 在**任何寄存器访问之前**返回
  `NOT_SUBMITTED` + `XFER_REJECTED`，具体原因记在 `last_error`。
- **显式授权开关**：`yudi_iccr_authorize()` 要求 `YudiIccRpmhAuth` 的
  magic/version/struct_size/`write_enable=1`/token 全部匹配，且 platform 的 ops 五个回调齐全；
  每实例一次性授权，已授权或已 poison 的实例拒绝重新 init。该 token 是**集成门控**，
  不是硬件 attestation：同权限代码可伪造，和 `YUDI_IRS_TRUSTED_PLATFORM` 同级。
- **完成判据**：transport 返回 OK、cleanup 成功、`enable/issued/complete` 三个 mask
  覆盖每条命令、TCS 观测到 idle、未 retained。任一不满足都不算成功。
- **失败分类**：超时（`TIMEOUT/AMC_TIMEOUT/CLEAR_TIMEOUT`）→ `XFER_TIMEOUT`；
  部分完成 → `XFER_TIMEOUT` 且 `partial_completions++`；完成位齐但无 IRQ/idle →
  `XFER_PENDING` 且 `ack_failures++`；cleanup 失败 → `cleanup_rc` 非 0（commit core 记 FAILED）；
  写前确定性拒绝（busy TCS、几何、写前 I/O）→ `NOT_SUBMITTED` + `XFER_REJECTED`，不 poison。
- **retained 与 sticky poison**：任何“已尝试写”的失败都 `yudi_iccr_poison()`，之后同实例
  一律 `YUDI_ICCR_ERR_POISONED` 拒绝；poison 无清除接口，只能重启。
- **重复提交**：成功提交按 `(observed_generation, 命令 payload FNV-1a)` 记入 8 格环；
  同键再次提交 → `YUDI_ICCR_ERR_DUPLICATE`，不写寄存器并 poison。
- **多 payload（M1）**：`yudi_rpmh_transport_execute()` 成功后把 transport 留在
  `DONE`，下一段需要显式 rearm。后端在每段提交前做 `DONE→IDLE` 的
  `yudi_rpmh_transport_init()`；`RETAINED`/`BUSY` 属于真实状态错误，拒绝且**不**重置
  （`RETAINED` 同时 poison）。>16 条命令的计划（最多 4 段）因此能在同一 backend 上逐段提交。
- **mask 一致性**：`YudiIccTxnSegment` 的 `commit_mask/wait_mask` 由
  `yudi_icc_txn_plan()` 从同一批命令标志推导。若调用方的命令 `commit/wait` 标志与
  segment mask 不一致，`iccr_build()` 在**任何写之前**返回 `YUDI_ICCR_ERR_SEGMENT`，
  避免用计划未选择的 trigger/wait 集合去编程 TCS。
- **DDR 禁用**：`yudi_iccr_ddr_enabled()` 恒为 0，模块内无 DDR 路径；
  `yudi_icc_commit_ddr()` 行为未改。
- 不写任何平台证据：`proof` 的 RSC generation/freshness/boot session 必须由平台提供，
  后端不填、不猜。
- 直接调用者（非 commit core）必须同时检查 `cleanup_rc`：`XFER_OK` + 非零
  `cleanup_rc` 表示命令已完成但 TCS cleanup 失败，不是干净提交，backend 已 poison、
  负载必须 retained；只有 `XFER_OK` + `complete==1` + `cleanup_rc==0` 才算成功。

### 12.3 故障注入与负例（host）

`test_yudi_icc_commit_rpmh.c` 用模拟 RSC 窗口（真 transport）覆盖 17 组：

| 组 | 内容 |
| --- | --- |
| 默认只读 | 未授权 send → `XFER_REJECTED`，`reads==0 && writes==0`，不 poison |
| 授权门 | magic/token/write_enable/struct_size/空 platform/缺 ops 全部拒绝；二次授权拒绝 |
| 成功 | 校验真实写入 `CMD_MSGID/ADDR/DATA`、wait mask、enable mask、trigger 与 cleanup |
| 重复提交 | 第二次发送 → `DUPLICATE`，写次数不变，poison 粘滞 |
| 超时 | 永不完成 → `XFER_TIMEOUT`，retained，poison，后续 `POISONED` 且不再进 transport |
| 错 ACK | 完成位齐但无 IRQ → `UNCONFIRMED`/`XFER_PENDING`，`ack_failures==1` |
| 部分完成 | 仅 ISSUED / 仅第一条 DONE → `PARTIAL`/`XFER_TIMEOUT`，`partial_completions==1` |
| 部分写 | 第 6 次写失败 → `SUBMITTED` + `XFER_PENDING`，绝不声称 “未提交” |
| cleanup 失败 | 命令完成后首次 cleanup 写失败 → `complete=1` + `cleanup_rc!=0` + poison |
| busy 拒绝 | STATUS=0 → `XFER_REJECTED`、零写、不 poison，随后可成功 |
| 非法 segment | voter!=0、零地址、count 0/17、timeout 0 → 拒绝且零寄存器访问（零超时不进 transport） |
| mask 不一致 | `commit_mask` 与命令 `commit` 标志不符 → `SEGMENT`，零寄存器访问 |
| transport 状态 | 手工置 `RETAINED` → 拒绝并 poison；置 `BUSY` → 拒绝不 poison；均零寄存器访问 |
| 多段（17 命令/2 段） | commit core `COMMITTED`，`segment_count==2`、`transport_calls==2`、两次 trigger，无 REJECTED/partial/retained，ledger 同步 |
| poison 粘滞 | 已有原因不被覆盖；init/authorize 均 `POISONED` |
| commit core（未授权） | `REJECTED + safe_reject`，`transport_calls==1` 但零 MMIO、ledger 不同步 |
| commit core（已授权） | `COMMITTED`，`synced_generation==1`，一次 trigger |
| commit core（超时） | `ERR_RETAINED + TIMEOUT`，`hardware_retained=1`，ledger 不同步 |

`test_yudi_rpmh_xnu_host.cpp` 用假 ADT 树 + 假 DRV 窗口 + 虚拟时间覆盖 12 组：
bind 成功（映射不做寄存器访问、几何来自 ADT）、缺 RSC/缺 cmd-db（`ERR_NODE`）、
映射失败（`ERR_MAP`）、坏 config、TCS 越界（`ERR_GEOMETRY`）、二次绑定（`ERR_BOUND`）、
未绑定 execute（`ERR_UNBOUND`，窗口不变）、busy TCS（零写）、超时（`TIMEOUT`，且校验
`CMD_MSGID/ADDR/DATA/WAIT_COMPLETE/CMD_ENABLE` 已真实写入窗口）、完成位齐无 IRQ
（`UNCONFIRMED`）、仅 ISSUED（`PARTIAL`）。**成功 ACK 路径**在静态内存假窗口里不可触发
（preclear 需要 IRQ 位先清后置），由 `test_yudi_icc_commit_rpmh.c` 的模拟窗口覆盖同一 transport。

mutation：`mutate-yudi-icc-commit-rpmh.py` 17 个 mutant 全部 killed（0 survived、0 not applied），
其中 CR17 专门覆盖 M1（DONE 不复位直接复用 transport）、CR18 覆盖 mask 一致性。
其中“忽略 ACK/idle/cleanup 复核”未列为 mutant：真 transport 只有在这些条件成立时才返回 OK，
host 无法构造反例，该检查是面向其他 transport 实现的纵深防御（等价 mutant），已在脚本内注明。

### 12.4 证据分级

| 项 | 级别 | 说明 |
| --- | --- | --- |
| 授权门、默认只读、poison/duplicate、完成判据分类 | **host 已执行** | `test_yudi_icc_commit_rpmh.c`（UBSan + `-O2`） |
| 多 payload rearm（M1）：DONE→IDLE、2 段/17 命令提交 | **host 已执行** | 去掉 rearm 即多段用例失败，已用副本单独复现 |
| ADT 解析/映射失败/错误码/绑定不碰寄存器/写读窗口/有界完成等待 | **host 已执行（fake ADT + 假窗口）** | `test_yudi_rpmh_xnu_host.cpp`，12 组 |
| CRC/ACK 成功路径与 cleanup 失败 | **host 已执行（模拟 RSC）** | 真实 `yudi_rpmh_transport.c`，非硬件 |
| 真实 XNU/IOKit 链接、内核 archive 符号门 | **NOT_RUN（本沙箱）** | 需要 `xcrun`、UniXNU 主源码与固件；`build-yudi-gpu-clock-probe.py` 已登记新源与符号门 |
| ASan | **NOT_RUN** | 本沙箱 zig 0.16 无 ASan runtime；UBSan 作替代并单独自检 |
| cross-nm / arm64 Mach-O 符号门（icc-release runner） | **NOT_RUN** | 无 `llvm-nm`，runner 打印 SKIP；phasec 的 arm64 对象/符号门已 PASS（反汇编级 grep） |
| 真机 RPMh 写、DDR、DDR/ICC 提交、stage31/32、eligibility | **未改变、未验证** | 无调用点、无授权装配；仍 fail-closed |

### 12.5 命令与结果（本沙箱，`CC` 为 zig 0.16 包装，clang 21.1.0）

```sh
CC=<zigcc>       scripts/yudi-gpu/run-rpmh-transport-tests.sh   # rc=0，13 组 ×2 构建
CC=<zigcc>       scripts/yudi-gpu/run-rpmh-adapter-tests.sh     # rc=0，8 组 ×2 构建
CC=<zigcc>       scripts/yudi-gpu/run-icc-release-tests.sh      # rc=0，46 组 ×2 构建（92 PASS）
                 # arm64 对象检查 SKIP（无 clang/llvm-nm）
CC=<zigcc> CXX=<zigcxx> scripts/yudi-gpu/run-phasec-icc-offline.sh
                 # rc=0，71 组 ×2 构建；mutation 14/14、19/19、12/12、17/17
                 # arm64 对象/符号门 PASS；新 commit-rpmh 17 组、RPMh XNU 12 组
CC=<zigcc> python3 scripts/yudi-gpu/mutate-yudi-icc-commit-rpmh.py   # 17/17 killed
```

`run-rpmh-transport-tests.sh` 的 sanitizer 自检改为与其它 runner 相同策略：有 ASan 时
ASan+UBSan 且两者必须真正报错；无 ASan runtime 时打印 `ASan self-check: NOT_RUN` 并降级到
UBSan；两路都不可用时打印 NOT_RUN 并只用 `-O2 -Werror` 构建作为替代证据（此前该脚本直接 FAIL）。

### 12.6 未闭合

1. 真实 XNU/IOKit 链接、内核 archive 构建与符号门未在本沙箱执行（NOT_RUN）。
2. 没有任何平台代码调用 `yudi_rpmh_xnu_bind()` / `yudi_iccr_authorize()`；
   授权开关仍是 API 门控，不是硬件授权，也没有 boot-arg。
3. `yudi_il_runtime_acquire()` 对 ICC purpose 仍为 -147；本阶段未改该跨所有权门。
4. XNU 假窗口无法表达“preclear 后新到 IRQ”，成功 ACK 路径只在模拟 RSC 上验证。
5. 真机写入、DDR 提交、CM3/HFI、stage31/32 与三个 eligibility 均未触碰；
   `release_ready()` 仍为 0，host PASS 不是硬件证据。
6. §8.2 “真实 RPMh adapter 不存在”已由 12.1/12.2 取代为“存在但默认只读、无调用点”。
7. `porting.toml` 的阶段 4 记录按计划留到阶段 10 统一回填，本轮不改证据字段；
   在此之前以本文档与提交信息为准。
8. M1 已关闭（每段 rearm + 多段用例 + CR17），但“接入调用点”仍需要单独授权，
   且必须先关闭 lease/授权装配和真机映射验证，不能据此宣称生产形态。
