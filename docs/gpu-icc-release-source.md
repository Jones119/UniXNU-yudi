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

## 8. 未闭合风险与明确记录

1. GMU v2 release check 目前只比较 revision/generation，不比较 plan/topology/cmd-db hash；需要 S1/协调者跨线接线。
2. 真实 RPMh adapter 不存在；任何 `authenticated=1` 都未实现。
3. 同进程同权限代码若在带 `YUDI_IRS_TRUSTED_PLATFORM` 的构建里 attach 假 provider，仍可提供任意字节；该宏是集成门控，不是硬件 attestation。普通构建没有 attach 符号。
4. `other_writers_state` 固定 `PRESENT`：共享 registry 只覆盖已知 XNU 写者。
5. 未做内核最终链接唯一性、archive 打包与真机验证；host PASS 不是 DIRECT 证据。
6. 本模块尚未加入任何 package/archive。
7. handle 是 bearer capability：逐字节复制会共享同一私有 slot，模块无法区分副本与原件。
8. secret 由私有 cookie/session/slot 确定性派生；权威防线是私有 emission 的逐字节比较，secret 只是纵深防御，不是熵源或硬件根信任。
9. 固定 `YUDI_IRS_MAX_SOURCES=8`，无 release API；超过容量返回 `YUDI_IRS_ERR_STATE`。生产按每 boot 一个 collector source 设计，host 用例逐 case fork。
10. 静态状态无内部锁；平台必须串行调用，并发调用不在契约内。
