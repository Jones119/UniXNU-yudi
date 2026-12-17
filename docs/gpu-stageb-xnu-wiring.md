# 阶段 B：stage31/32 XNU 接线（S1，2026-12-18）

基线：`route30-baseline` = `41c95520e83f99ca2bb94fc013cca644bd662b70`，
分支 `agent/s1-stageb-xnu-wiring`。本阶段只做 host 合同/离线补齐与可审阅补丁，
没有真机构建、刷机、启动或硬件证据；`stage31_release_eligible` 保持 **0**。

## 1. 本轮 A 项：HFI contract 的 S4 minor

文件：`scripts/yudi-gpu/yudi_hfi_contract.h/.c`、`scripts/yudi-gpu/yudi_hfi.c`、
`scripts/yudi-gpu/test_yudi_hfi_contract.c`、`scripts/yudi-gpu/test_yudi_hfi.c`。

1. **stage31 state 自身 HFI 字段检查**：`yudi_hfi_contract_stage31_release()` 不再
   向 `stage31_check()` 硬编码 0，而是传入并检查 state 自身的
   `hfi_init_attempted` / `hfi_init_ready` / `hfi_status_valid` 以及
   `pending*`、`sequence*`、`ack_*` 等队列状态。host 测试对 12 个字段逐个注入，
   均返回 `ERR_STAGE`、poison，且不置 `cm3_release_attempted/fw_init_ready`。
2. **`fw_ready` 绑定 session / stage31 digest**：新增
   `yudi_hfi_contract_bind_session()`（非全零 16 B session，一次性）和
   `yudi_hfi_contract_stage31_digest()`。`stage31_release()` 成功后生成
   `stage31_digest = FNV("hfi-stage31-fw-ready", session, readback=0, result&0xfff=0x100)`；
   `stage32_init()` 必须同时收到相同 session 和匹配的 digest，仅布尔 `fw_ready`
   不再足够；错 session/零 digest/错 digest 均 `ERR_SESSION` + poison。
3. **ACK 历史与回绕重放**：状态增加 4095-bit 历史位图；`stage32_ack()` 同时校验
   外层 ACK sequence 与 pending request sequence 一致（`yudi_hfi_gen7_ack_parse()`
   也补外层 sequence 校验）；per-sequence 位图拒绝重复 ACK。新增回绕测试：完成
   1..4094→0 共 4095 次交换后，再次请求 sequence 1 并重放第一次的旧 ACK（请求/ACK
   header 完全相同），返回 `ERR_DUPLICATE`。一个 state 内每个 ACK sequence 只能
   消费一次；跨回绕复用必须新 session/state。
4. **非 CMD 请求错误码**：`stage32_request()` 对非 CMD type 返回新增
   `YUDI_HFI_CONTRACT_ERR_TYPE`（-12），不再误用 `ERR_ACK`；负例覆盖 ACK(1)、
   V1_ACK(2)、0xf 三种非 CMD type，均 poison。

## 2. 本轮 B 项：纯 C gate 接口与 ICC 校验

新增 `scripts/yudi-gpu/yudi_gmu31_gate.h/.c`（host-tested，freestanding）：

- 按 `docs/gpu-phase0-authority-freeze.md`（v7）实现冻结类型/常量/入口：
  `YudiGmu31ReleaseTicket`、`YudiGmu31LocalSources`、`YudiGmu31LocalBinding`、
  `YudiGmuLocalRawEvidence`、`YudiGmuLocalEvidence`、`YudiGmu31LocalCollector`、
  `YudiGmu31GateRequest`，以及 `yudi_gmu31_local_collector_init/bind/verify/collect`、
  `yudi_gmu31_ticket_prepare/check/start_checked`。
- gate 顺序调用 S0 ICC 接口（host 侧用**同签名**桩替换/链接）：
  `yudi_irs_expected_validate()` → `yudi_irs_binding_validate()` →
  `yudi_irs_revalidate()`（v7 冻结签名，生产由 S0 提供，尚为桩声明）→
  `yudi_irs_release_ready()`；随后检查提交/retained/generation/transport/DDR/
  cleanup/writer/lease 结果，映射到既有 `YudiGmuReleaseExpected` /
  `YudiGmuReleaseEvidence`，经 `yudi_gmu_release_evidence_check()` 与纯 C 决策核心
  `yudi_gmu31_decide_release()` 后才调用 `yudi_gmu_start_stage31()`。
- 本地 collector 只允许 DIRECT/FIRMWARE/MEMORY；stable digest 排除 sequence；
  bind/verify/collect 分离 sequence 基线，失败 poison 且不可 re-init 洗白；全零
  token、零 mask、expected⊄mask、firmware 形状错误均拒绝。
- `start_checked()` 在调用低层前把 ticket 置 `CONSUMED` 并清除 slot；低层非 OK
  时按 `cm3_release_attempted` 置 `FAILED_PRE_WRITE`/`FAILED_POST_WRITE`，不重试。
- 生产构建（未定义 `YUDI_IRS_TRUSTED_PLATFORM` + `YUDI_IRS_HOST_TEST_READINESS`）
  只接受 `YUDI_IRS_BACKEND_REAL_RPMH`；host 测试版本才允许 `FAKE_HOST + host_only`。
- 生产 `yudi_irs_release_ready()` 恒 0，所以生产路径在第 4 步即
  `GATE_ERR_ICC_NOT_READY / BLOCK_TRANSPORT`，不会到达低层。本模块不注册 archive、
  不接 MMIO/RPMh、不写 `CM3_SYSRESET`。
- 开放边界：v7 `owner_epoch` 当前 ICC binding 结构没有字段，本模块不伪造；待 S0
  增加字段后在 revalidate/mapping 闭合。

## 3. XNU 接线补丁（可审阅，未启用）

新增目录 `patches/xnu-ipados18/`：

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
  - `yudi_gmu31_xnu_stage31()`：准备平台来源并调用 `yudi_gmu31_gate` 的
    `ticket_prepare/check/start_checked`；
  - `yudi_gmu31_xnu_stage32()`：仅在 stage31 返回 0 后调用 HFI contract 的
    stage32 init/request/ack 路径（host-tested 合同，尚未接真实 HFI MMIO）。

### apply / build 命令（沙箱无 UniXNU 主源码，未执行真实构建）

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

沙箱无 clang/gcc/xcrun/UNIXNU/固件，使用环境内 `zig 0.16.0` 的 `zig cc`：

- ASan+UBSan host 全部 rc=0：`test-yudi-hfi`、`test-yudi-hfi-contract`、
  `test-yudi-gmu-evidence-source`、`test-yudi-gmu-log31`、`test-yudi-gmu31-xnu`、
  `test-yudi-gmu31-gate`。
- `-O2` host rc=0：`test-yudi-hfi-contract-o2`、`test-yudi-gmu31-gate-o2`，以及
  gate 生产宏关闭时的对象编译。
- arm64 freestanding（`-target aarch64-freestanding -ffreestanding -O2`）编译
  `yudi_hfi`、`yudi_hfi_contract`、`yudi_gmu_evidence_source`、`yudi_gmu_log31`、
  `yudi_gmu31_xnu`、`yudi_gmu31_gate`、`yudi_gmu_platform` 全部 rc=0；ELF
  未定义符号仅剩项目内部符号（gate：`yudi_gmu31_decide_release`、
  `yudi_gmu_release_evidence_check`、`yudi_gmu_start_stage31`、`yudi_irs_*`）。
- `scripts/yudi-gpu/run-gmu-tests.sh` 已加入 gate 两套 host 测试和 gate arm64
  对象/符号门；其中依赖 `UNIXNU`/`gmu_gen70000.bin` 的 `test-yudi-gmu`、
  `test-yudi-gmu-prepare` 在本沙箱无法运行（缺主源码与固定固件），未伪造成通过；
  本地/CI 需补跑整套脚本。
