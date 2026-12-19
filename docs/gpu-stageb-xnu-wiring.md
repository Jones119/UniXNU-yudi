# 阶段 B：stage31/32 XNU 接线（S1，2026-12-18）

基线：`route30-baseline` = `41c95520e83f99ca2bb94fc013cca644bd662b70`（历史引用，该分支已退役；当前复核基线：`main @ 45d8d67d32c8f57dd6426069c3620170c299bdef`），
分支 `agent/s1-stageb-xnu-wiring`。本阶段只做 host 合同/离线补齐与可审阅补丁，
没有真机构建、刷机、启动或硬件证据；`stage31_release_eligible` 保持 **0**。

## 1. 本轮 A 项：HFI contract 的 S4 minor（未变）

文件：`scripts/yudi-gpu/yudi_hfi_contract.h/.c`、`scripts/yudi-gpu/yudi_hfi.c`、
`scripts/yudi-gpu/test_yudi_hfi_contract.c`、`scripts/yudi-gpu/test_yudi_hfi.c`。

1. **stage31 state 自身 HFI 字段检查**：`yudi_hfi_contract_stage31_release()` 检查
   state 自身的 `hfi_init_attempted/ready/status/status_valid`、`pending*`、
   `sequence*`、`ack_*` 等 12 个字段；任一非零返回 `ERR_STAGE`、poison。
2. **`fw_ready` 绑定 session / stage31 digest**：新增
   `yudi_hfi_contract_bind_session()`（非全零 16 B session，一次性）和
   `yudi_hfi_contract_stage31_digest()`。`stage31_release()` 成功后生成
   `stage31_digest`；`stage32_init()` 必须同时收到相同 session 和匹配 digest，
   仅布尔 `fw_ready` 不再足够；错 session/零 digest/错 digest 均 `ERR_SESSION` +
   poison。
3. **ACK 历史与回绕重放**：4095-bit 历史位图；外层 ACK sequence 与 pending request
   sequence 一致（`yudi_hfi_gen7_ack_parse()` 同步校验）；新增 4095 次交换回绕后
   重放旧 ACK 返回 `ERR_DUPLICATE` 的用例。
4. **非 CMD 请求错误码**：非 CMD type 返回新增 `YUDI_HFI_CONTRACT_ERR_TYPE`(-12)，
   不再误用 `ERR_ACK`；覆盖 ACK/V1_ACK/0xf 三种非 CMD type 负例。

## 2. Phase B gate：以 S0 实现为准（合并修订）

S4 复核指出 S1 与 S0 各自实现了一份 gate（add/add）。
本轮从共享 bundle `s0-phaseb-gate.bundle` 取 S0 分支
`8584a4ea540a746298e3bfdf65fbdf76f86910bd`，用普通 merge commit 合入
`agent/s1-stageb-xnu-wiring`。三个冲突文件
`scripts/yudi-gpu/yudi_gmu31_gate.h/.c`、`test_yudi_gmu31_gate.c` 一律取 S0 版本：

- v7 超集：stub-free 32 槽 ticket identity（source slot/cookie + expected/binding
  seal）、独立 collector magic/version、`owner_epoch` fail-closed、13 个测试；
- 测试链接真实 `yudi_icc_release_source.c`/`yudi_icc_lease.c`，集中在
  `scripts/yudi-gpu/run-icc-release-tests.sh`；
- `run-gmu-tests.sh` 删除重复的 gate 编译/测试块，只保留 GMU/HFI 与本地 collector
  套件。

仅移植了 v7 必需且 S0 缺少的 S1 独有能力：

| 能力 | 在 S0 文件中的落地 | 测试 |
| --- | --- | --- |
| digest 一致性重算 | `local_digests_consistent()` 由 `direct/firmware/memory_digest` + 有效掩码重算 `stable_digest`，并与 `local_receipt` 一并校验；`local_binding_check()` 调用 | 篡改 `direct_digest` 后 `local_verify`/`local_collect` 返回 `ERR_DIGEST` |
| bind 时序列校验 | `local_validate_batch_sequences()` 在 `local_bind()` 要求四个 DIRECT sequence 相对 collector 基线及彼此严格递增；失败 poison；baseline 取最后一个 sequence | 相同/递减/低于既有 baseline 的 bind 返回 `ERR_SEQUENCE` + poison；高 64 位测试改为 bind 严格递增 |
| IL/lease 字段校验 | S4 Minor 修订：删除不可达的 `map_il_or_irs_error()` 及其 `YUDI_IL_ERR_*` 分支；S0 `yudi_irs_revalidate()` 只返回 `YUDI_IRS_ERR_*`（runtime/lease/writer 失败折叠为 `YUDI_IRS_ERR_RUNTIME/WRITERS`），IL 错误不会从该路径出现；revalidate 失败统一走 `map_irs_error()`。step 5 保留 `lease_state=HELD`、lease/owner 非零、domain/drv=APPS、tcs 范围校验 | 真实 ICC 测试路径覆盖合法 lease；全部拒绝分支保持 fail-closed |
| decision core 调用与测试 seam | S4 Minor 修订：新增 test-only `yudi_gmu31_test_decision_set/reset`（仅同时定义 `YUDI_IRS_TRUSTED_PLATFORM` 与 `YUDI_IRS_HOST_TEST_READINESS` 时编译），注入 `prepared`/`cm3_reset`/`device_poisoned`。host 测试路径在 `owner_epoch` 前执行 `release_evidence_check()` + `yudi_gmu31_decide_release()` 以覆盖 decision 结果；生产路径保持 `owner_epoch` fail-closed 在前，参数仍为默认占位，Phase C 才接真实状态与 `owner_epoch` producer | `gate-decision-core-inputs` 覆盖三个注入参数各自 `DO_NOT_CALL`、全清洁 `CALL` 后仍被 `owner_epoch` 阻断；`gate-clean-owner-epoch-ticket` 断言 `GATE_ERR_MAPPING/WRITERS`、ticket 失败、`start_stage31` 0 次 |

显式删除/改写的 S1 非 v7 或重复项（写入说明，不重新引入）：

- 删除 S1 的 8 槽 source 指针 ticket、S1 自己的 tag-digest 方案和 collector 身份宏；
  统一使用 S0 的 32 槽 tick identity 与 `YUDI_GMU31_LOCAL_COLLECTOR_MAGIC/VERSION`。
- 删除依赖 S1 实现的 stub ICC 测试与 `g_low_calls==1` 成功路径；
  `owner_epoch` 缺失下没有 host 成功释放路径，`start_stage31` 始终 0 次。
- 删除 `run-gmu-tests.sh` 中的重复 gate 编译/测试；gate 仅在
  `run-icc-release-tests.sh` 中链接真实 ICC 编译。
- `test_yudi_gmu31_gate.c` 采用 S0 的 13 个语义用例，另加
  `gate-decision-core-inputs` 与 `local-digest-bind-sequence` 两个用例；不使用
  `YUDI_GES_MAGIC`、`g_evidence_block` 或 S1 专属 `YUDI_IL_*` 断言。
- 删除不可达的 `map_il_or_irs_error()` 与 `YUDI_IL_ERR_*` 分支：S0
  `yudi_irs_revalidate()` 的返回空间只有 `YUDI_IRS_ERR_*`，IL 错误不会从该路径
  出现；step 5 的 IL lease 字段直接校验保留，生产 fail-closed 不变。
- `run-icc-release-tests.sh` 的 gate 链接补上 `yudi_gmu31_xnu.c`、
  `yudi_gmu_evidence_source.c`、`yudi_gmu_log31.c` 以提供 decision core。
- `yudi_gmu31_gate.h/.c` 未修改 S0 版本号/公开结构/错误码，仅新增受双宏保护的
  test-only decision seam；`owner_epoch` 仍无 producer，
  `gate_owner_epoch_available()` 保持恒 0，不伪造字段、不放宽落点。生产对象编译
  不包含 `yudi_gmu31_test_*` 符号。

## 3. XNU 接线补丁（可审阅，未启用）

新增目录 `patches/xnu-ipados18/`（本阶段未改）：

- `yudi-gmu31-stage31-32-wiring.patch`：修改 `bsd/kern/bsd_init.c`，在
  `bsd_do_post - done` 之后加一个 `__arm64__`、boot-arg
  `yudi-gmu31-xnu=1` opt-in 入口。它只调用 weak_import 板级 archive 包装入口
  `yudi_gmu31_xnu_stage31()` / `yudi_gmu31_xnu_stage32()`：
  - stage31 成功（rc=0）后才尝试 stage32；stage31 失败/入口缺失/任意失败置
    `retained=1` 且不再尝试 stage32，单次 `attempted` 防止重试；
  - 不写 MMIO/HFI ring/`CM3_SYSRESET`，不改现有补丁语义；
  - 缺 weak 符号时 fail-closed（打印 `retained=1 stage32=skip`），
    开启时打印 `stage31_release_eligible=0`。
- `series`：仅列出该补丁并注明 Phase B 未加入 `board.toml` 活动 series。
- weak 包装入口由后续 Phase C 板级 archive 实现：
  - `yudi_gmu31_xnu_stage31()`：准备平台来源并调用 S0 gate 的
    `ticket_prepare/check/start_checked`；
  - `yudi_gmu31_xnu_stage32()`：仅在 stage31 返回 0 后调用 HFI contract 的
    stage32 init/request/ack 路径（host-tested 合同，尚未接真实 HFI MMIO）。

### apply / build 命令（沙箱无 UniXNU 主源码，未执行真实构建）

> 仅取证 stage40 只读候选时，本地已修改的 `bsd_init.c`（例如含 `yudi_aks_run`
> 块）请优先使用 `scripts/yudi-gpu/apply-stage40-wiring.py`，它只插入 stage40
> 块且不依赖本文件的 stage31/32 patch 上下文。`patches/xnu-ipados18` 保留给
> 干净树/参考；不要为了套 stage31 patch 去改动用户已有改动。

在本地 UniXNU 主源码/xnu 工作树中：

```sh
cd "$UNIXNU/xnu"   # 或本地 scripts/dev/build-all.sh 使用的 xnu checkout
git apply --check /path/to/UniXNU-yudi/patches/xnu-ipados18/yudi-gmu31-stage31-32-wiring.patch
git apply /path/to/UniXNU-yudi/patches/xnu-ipados18/yudi-gmu31-stage31-32-wiring.patch
# 然后按本地既有流程重建 xnu / kernel payload / boot images；
# 例如在设备仓本地环境使用 scripts/dev/build-all.sh（需要固件/seed 等本地输入）。
```

沙箱内可做的 dry-run：以含目标 hunk 上下文的临时 fixture 文件执行
`git -C /tmp/xnu-dryrun apply --check --verbose <patch>`，**rc=0**；`--stat` 显示
`bsd/kern/bsd_init.c | 52 +++++++++++++++++++++++++++++++++++++++++++++++++++`，
`1 file changed, 52 insertions(+)`。这不是对真实 UniXNU 源码的
apply，也不是构建成功；真实 apply/build 需在本地执行。

## 4. 测试与离线结果

沙箱无 clang/gcc/xcrun/UNIXNU/固件，使用环境内 `zig 0.16.0` 的 `zig cc`。
需要说明：本沙箱的 zig 没有可链接的 ASan runtime（`-fsanitize=address` 链接
`__asan_*` 失败；`-fsanitize=address,undefined` 会静默忽略 ASan），因此无法在本
沙箱执行真实 ASan；下列 host 套件以 UBSan（`-fsanitize=undefined
-fno-sanitize-recover=all`）和 `-O2` 编译运行。S0 的
`run-icc-release-tests.sh` 内置 ASan self-check 会在本沙箱直接失败，真实 ASan 需
本地/CI clang 复核。

- gate + 真实 ICC（15 用例，含 S0 13 项 + `gate-decision-core-inputs` +
  `local-digest-bind-sequence`）：UBSan rc=0，`-O2`+UBSan rc=0；
  `gate-clean-owner-epoch-ticket` 与 `gate-decision-core-inputs` 均断言
  `start_stage31` 0 次。
- ICC release source 套件：UBSan rc=0，`-O2`+UBSan rc=0。
- HFI contract（UBSan 与 `-O2`）与 HFI 套件（UBSan 与 `-O2`）本轮直接重跑均
  rc=0；`run-gmu-tests.sh` 本地段上轮已 PASS，随后因沙箱缺 `UNIXNU` 退出；
  依赖 `UNIXNU`/`gmu_gen70000.bin` 的 `test-yudi-gmu`、`test-yudi-gmu-prepare`
  与 `xcrun` arm64 门未运行，未伪造通过。
- arm64 freestanding（`-target aarch64-freestanding -ffreestanding -O2`）7 个对象
  `yudi_hfi`、`yudi_hfi_contract`、`yudi_gmu_evidence_source`、`yudi_gmu_log31`、
  `yudi_gmu31_xnu`、`yudi_gmu31_gate`、`yudi_gmu_platform` 编译 rc=0；ELF 未定义
  符号仅为项目内部符号（gate 只剩 `yudi_irs_*`，且无 `yudi_gmu31_test_*`
  符号；`yudi_gmu31_xnu` 剩 `yudi_ges_*`/`yudi_gmu_log31_emit`；HFI contract
  剩 `yudi_hfi_*`）。
- XNU 补丁 fixture `git apply --check --verbose` rc=0（1 hunk，52 insertions）。

## 5. 未关闭边界

- 全部结论是 HOST/离线/arm64 对象检查；无真机、MMIO、CM3 release、HFI INIT/ACK
  或硬件证据；`stage31_release_eligible` 保持 0。
- `owner_epoch` producer 仍不存在，生产 gate 保持 fail-closed；生产路径的
  decision core 调用与 `release_evidence_check` 仍位于 fail-closed 之后，不构成
  释放路径。`prepared`/`cm3_reset`/`device_poisoned` 目前只有默认占位值，
  仅 test-only seam 可注入；真实平台状态接线属于 Phase C，Phase C 同时需要
  `owner_epoch` producer，不能通过放宽当前 fail-closed 实现。
- 真实 ASan 执行、`test-yudi-gmu`/`test-yudi-gmu-prepare`、真实 XNU apply/build
  需在本地/CI 补跑。

## 6. 2026-12-18 Phase B/C 合约入核链接（未启用运行时路径）

`scripts/build-yudi-gpu-clock-probe.py` 已将下列 host-tested 合约对象编译并链接进
`libYudiGpuClockProbe.a`（生产宏、无 test seam）：
`yudi_icc_release_source.c`、`yudi_gmu_evidence_source.c`、`yudi_gmu_log31.c`、
`yudi_gmu31_xnu.c`、`yudi_gmu31_gate.c`、`yudi_hfi_contract.c`、
`yudi_gmu31_board_archive.c`、`yudi_rpmh_transport.c`、`yudi_rpmh_adapter.c`。

- 构建脚本增加 archive 符号门：要求 `_yudi_gmu31_xnu_stage31/stage32`、
  `_yudi_gmu31_ticket_prepare`、`_yudi_irs_begin`、`_yudi_rpmh_transport_execute`
  等生产符号存在，禁止 `yudi_irs_test_`/`yudi_gmu31_test_`/
  `yudi_rpmh_adapter_test_`/`yudi_gmu31_archive_test_` 等 test seam 混入。
- 仅完成链接与符号门；`stage31_xnu_wiring_enabled=False`、
  `runtime_transport_installed=False`、`release_ready_production=0`、
  `stage31_release_eligible=0`。没有 boot-arg、XNU 调用点或平台 backend 注册路径；
  `yudi_gmu31_xnu_stage31()/stage32()` 生产仍返回 `ERR_UNSUPPORTED`。
- 验证：内核构建成功（0 error、archive 符号门 PASS），`test_stage40_board_contract.py`
  与 `test-yudi-gpu-clock.py`（40 tests）通过；未构建真机候选、未刷机。
- 2026-12-18 后续：新增 `scripts/yudi-gpu/yudi_gmu31_platform_xnu.cpp` 作为生产
  weak provider `yudi_gmu31_xnu_platform_backend` 的 XNU 骨架（`boot_arg_enabled`
  严格解析 `yudi-gmu31-xnu==1`，`platform_prepared` 恒 0 fail-closed，
  `stage31_request`/`stage32_inputs` 返回失败），并编入 `libYudiGpuClockProbe.a`。
  仅 `yudi-gmu31-xnu=1` 且 provider 存在时才会走到 `ERR_NOT_PREPARED`，不会调用
  gate/MMIO/CM3/HFI；XNU 补丁仍未应用到活动树。
