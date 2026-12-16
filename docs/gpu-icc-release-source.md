# ICC/transport release evidence 认证来源与绑定格式（S0，第一轮）

日期：2026-12-16  
范围：`scripts/yudi-gpu/yudi_icc_release_source.*`、host 负例与共享 runner。  
不包含：CM3 release、真实 RPMh send、GMU/HFI、SMMU/CP、Metal、DTS/board、eligibility/stage gate 生产逻辑。

## 1. 目标

stage31 的 `YudiGmuReleaseExpected` / `YudiGmuReleaseEvidence` v2 已经要求 expected 与 observed 分离、数值非零，但合同本身不认证 `want`/`ev` 的真实来源，也不比较 plan/topology 哈希。本模块定义 ICC/transport 侧的最小认证来源与绑定格式，并先用 host 负例封住：

- 调用方自填 hash / generation / lease；
- 全零或未初始化快照；
- expected 与 observed 来自同一份结构（“结构相等”伪装成独立观测）；
- fake transport 或软件 ledger 冒充真实 RPMh 完成；
- partial / retained / unknown 被当作 COMPLETE。

本轮不产生任何可放行的真机证据：`authenticated` 恒为 0，`yudi_irs_release_ready()` 恒为 0。

## 2. 字段来源

| 字段 | 唯一允许来源 | 拒绝条件 |
| --- | --- | --- |
| `topology_hash` | 本模块对平台只读 topology 快照字节做 SHA-256 | 调用方提供 hash、空/全零快照、revision 为 0 |
| `cmd_db_hash` | 本模块对 cmd-db 快照字节做 SHA-256 | 同上 |
| `plan_hash` | 本模块对冻结命令计划做规范小端序列化后 SHA-256 | 命令为空、全零命令、TCS/slot 不符 |
| `boot_session` | `yudi_irs_begin()` 传入的当前 boot UUID | 全零、二次 begin、跨 session 复用 |
| `boot_session_generation` | 模块内单调分配 | 调用方写入/复制（seal 不匹配） |
| `minimum_read_sequence` | 本 boot 第一次只读观测序号 | 0、回退、重复、跨 session |
| `software_ledger_generation` | 安装计划时冻结，并须与每次 read 的 ledger/observed 一致 | 0、不一致、发送后变化 |
| `lease_id` / `owner_id` / `tcs` / `lease_state` | 共享 `YudiIccRuntime` 活状态（生产只用 `yudi_rsc_runtime_snapshot()`） | UNKNOWN/非 HELD、0、TCS/DRV/session/generation 不符、无 transaction hash、无有限过期 |
| `writer_registry_verified` | `YudiRscRegistrySnapshot` 且 3 个已知写者均 `registered && same_lock` | 未 READY、未登记写者非 0、任一写者未共享入口 |
| `transport_state` / `cleanup_state` / `ddr_state` | 仅由本模块调用 adapter 后的结果分类 | 调用方构造、矛盾声明、partial/unknown、generation 变化 |
| `authenticated` / release readiness | 未来真实 adapter；本轮不可达 | fake/host adapter、任何软件 ledger |

plan 序列化：`domain, drv, tcs, topology_revision, cmd_db_revision, command_count` 各 4 B，随后每条命令 `tcs, slot, msgid, address, data` 各 4 B，全部小端。命令上限 16。

## 3. 绑定与 seal

- `YudiIccReleaseExpected`：authority 侧输出，含三个模块计算的 hash、boot session、首个 read sequence、ledger generation 与 `authority_seal`。seal 覆盖 authority seal、session、generation、revision、三个 hash。
- `YudiIccReleaseBinding`：observed 侧输出，只能由 `yudi_irs_execute()` 生成。`binding_seal` 覆盖 authority seal、模块内 `observation_serial` 与全部字段。
- `yudi_irs_binding_validate()` 从模块内部状态重算 seal，因此全零、调用方填充、字段复制、跨 source/boot 的 binding 均被拒绝；即使字段与 expected 完全相等，也没有对应的 live observation。

## 4. boot session / read sequence / lease / TCS 绑定

发送前按顺序检查：

1. plan 已安装、至少一次 read；
2. known-writer 快照 READY 且无未登记同 DRV 写者（否则不调用 adapter）；
3. lease 为 ICC purpose、HELD、非零 lease/owner、TCS/DRV/session/generation 与 authority 一致、过期时间有限且未到期；
4. 记录 `generation_before`，模块自增 `observation_serial`，然后才调用 adapter；
5. 发送后 `generation_after` 必须等于 authority generation，否则 retained。

一旦 execute 开始，同一 source 不允许第二次 execute；retained 后永久拒绝。`find`/plan 层面的确定性拒绝（`NOT_SUBMITTED` + 非零 transport rc + 无 complete/cleanup 失败）不进入 retained，但 `ddr_state=REJECTED`，仍不可放行。

## 5. partial / retained 分类

| adapter 结果 | binding 状态 | 是否 retained | 后续 |
| --- | --- | --- | --- |
| `SUBMITTED` + complete + cleanup ok + generation 不变 + adapter rc=0 | COMPLETE/COMPLETE/COMPLETE | 否 | 仍需真实认证；本轮 readiness=0 |
| `NOT_SUBMITTED` + 非零 transport rc + 无 complete/cleanup 失败 | NOT_RUN / REJECTED / NOT_RUN | 否 | 可重新规划，但本 source 不能再次 execute |
| `SUBMITTED` + 未 complete | PARTIAL / UNKNOWN / RETAINED | 是（`partial_seen=1`） | TCS blocked，禁止重试 |
| cleanup 失败 | RETAINED / UNKNOWN / FAILED | 是 | 禁止重试或补写伪装成功 |
| `UNKNOWN` 或矛盾声明 | UNKNOWN | 是 | 按“可能已写出”处理 |
| generation 发送后变化 | RETAINED/UNKNOWN | 是（`generation_changed=1`） | 旧完成证据失效 |

retained binding 仍会带 seal 输出用于诊断，但 `yudi_irs_release_ready()` 必为 0。

## 6. host 负例覆盖

`test_yudi_icc_release_source.c` 覆盖：

- SHA-256 已知向量；hash 必须由字节重算；
- caller-copy source kind、全零/空快照、零 revision、零命令、全零命令、TCS 不符；
- 二次 begin、跨 source generation、跨 session expected/binding；
- read sequence 0/重复/回退、ledger 不一致；
- runtime 未初始化、错误 purpose、RELEASE/RETAINED、零 lease/owner、TCS/DRV/session/generation 不符、零 transaction、无限过期、now=0；
- writer 快照未 READY、未登记写者非 0、任一写者未共享入口，且 adapter 调用次数必须为 0；
- fake backend 完整结果仍 `authenticated=0`、`release_ready=0`；
- 全零 binding、seal=0、`authenticated=1` 篡改、hash 篡改、跨 source binding；
- partial、cleanup 失败、UNKNOWN、矛盾声明、generation 变化全部 retained；
- retained 后第二次 execute 被拒绝且 adapter 只调用一次；
- `REAL_RPMH` adapter 注册返回 `YUDI_IRS_ERR_UNSUPPORTED`。

运行：

```sh
scripts/yudi-gpu/run-icc-release-tests.sh
```

或由 `scripts/yudi-gpu/run-host-tests.sh` 统一调用（共享 runner 只有一处新增）。

## 7. 未闭合风险

1. GMU v2 的 release check 目前只比较 revision/generation，不比较 plan/topology/cmd-db hash；本模块已提供 expected/observed hash，但真正接线需要 S1/协调者在 GMU 侧做跨线改动，本轮未改。
2. 真实 RPMh adapter 不存在；任何 `authenticated=1` 都是未实现状态。fake 完整结果只是 HOST 证据。
3. 同进程且可写内存的调用方仍可伪造 `YudiIccRuntime`/registry 快照；认证边界是平台快照与 adapter，模块只能拒绝不一致和未绑定状态，不能证明内存所有权。
4. `other_writers_state` 固定为 PRESENT：共享 registry 只覆盖已知 XNU 写者，不证明 display/其他 EE/AOSS/固件写者缺席。
5. 未做内核最终链接唯一性、arm64 归档门或真机试验；host 通过不等于 DIRECT 证据。
6. 本模块尚未加入任何 package/archive；接入时必须作为 runtime 侧唯一对象打包，并避免与 `yudi_icc_lease.o` 重复定义。
