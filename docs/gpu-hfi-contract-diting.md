# diting GMU/HFI 行为对照与 yudi host 合同（S1，2026-12-18）

上游只读参考：`nagatoquin33/UniXNU-diting`，固定 commit
`8451e9de61c5eb6144bcb888609bff5a5efc34d6`。本轮只吸收行为差异为 yudi 自己的
host-only 校验与负例，没有复制 diting 的源码、注释或测试；没有接 XNU、没有写
CM3/HFI 寄存器、没有改动现有证据语义、eligibility 或 stage31 gate。

## 1. gap 清单（文件:行）

diting 的 HFI/GMU 行为：

| 行为 | diting 证据（commit `8451e9d…`） |
| --- | --- |
| 17 个 header、210 dwords、3 个队列、848 B 队列数据偏移 | `drivers/DitingAdreno/DitingAdrenoHfi.c:2-5`, `:24-28` |
| 队列长度 1024 dwords、读写下标 4-dword 对齐 | `drivers/DitingAdreno/DitingAdrenoHfi.c:11`, `:27-31`, `:57-64` |
| 3 个队列 priority：CMD/MSG=10，DBG=40 | `drivers/DitingAdreno/DitingAdrenoHfi.c:5`, `:40-44` |
| 16 KiB HFI extent、IOVA 4 KiB 对齐与 32 位边界 | `drivers/DitingAdreno/DitingAdrenoHfi.c:23-27`, `:33-47` |
| sequence 模 4095；header 编码与 0xfafafafa padding | `drivers/DitingAdreno/DitingAdrenoHfi.c:59-64` |
| ACK 按 pending sequence 匹配；error=0 成功，非零 poison；其他回复跳过并计数 | `drivers/DitingAdreno/DitingAdrenoHfi.c:69-103` |
| 队列/包 malformed、超时、notify 失败均 poison | `drivers/DitingAdreno/DitingAdrenoHfi.c:15-16`, `:82-95`, `:102`, `:113-118` |
| FW_INIT `0x100` 且无 `0xe00` 错误位；之后才 HFI INIT/STATUS bit0 | `drivers/DitingAdreno/DitingAdrenoGmu.c:37-55`, `:166-172`, `:180-187` |

yudi 现状与缺口：

| 项 | yudi 现状（文件:行） | gap |
| --- | --- | --- |
| 布局常量 | `scripts/yudi-gpu/yudi_hfi.h:13-23` 已有 210/3/848/4096 常量 | 仅表结构，没有对 caller-owned extent 的边界检查 |
| 队列初始化/校验 | `scripts/yudi-gpu/yudi_hfi.c:5-12` priority 10/10/40；`:19-39` init；`:41-72` validate | validate 只接受初始 read/write=0，不验证 runtime 下标与 extent 包含关系 |
| IOVA 边界 | `scripts/yudi-gpu/yudi_gmu_platform.h:33-37`；`yudi_gmu_platform.c:106-113` | 只校验 IOVA 对齐/32 位/13136 B，不校验表内队列长度、偏移或下标 |
| header/sequence | `scripts/yudi-gpu/yudi_hfi.c:74-85` | `sequence` 接受 `0xfff`(4095)，diting 模 4095 只发出 0..4094；无 HFI request sequence 回退状态 |
| gen7 ACK | `scripts/yudi-gpu/yudi_hfi.c:87-116`；`yudi_hfi_ack_matches` `:178-184` | 解析器不校验外层 ACK id、不拒绝非零 result、不跟踪重复 ACK；`ack_matches` 未被 `gen7_ack_parse` 使用 |
| ring 读写 | `scripts/yudi-gpu/yudi_hfi.c:236-313` | 已有运行时长度/越界检查，但不在 stage31/32 合同中统一消费 |
| stage31 证据源 | `scripts/yudi-gpu/yudi_gmu_evidence_source.h:12-22`, `:24-36`；`yudi_gmu_evidence_source.c:147-158` | 只有平台 read_sequence 单调与 stage31 证据；没有 HFI 布局/ACK/stage32 校验 |
| stage31 XNU 决策 | `scripts/yudi-gpu/yudi_gmu31_xnu.h:37-44`；`yudi_gmu31_xnu.c:241-259`（`:255` 要求 `hfi_init==0`） | 只有 stage31 决策；`:350-351` 固定 `hfi_ready=0/hfi_status_valid=0` |
| stage32 | `scripts/yudi-gpu/yudi_gmu_log31.h:45-46`；`yudi_gmu_log31.c:330-340` | 只有日志模式；没有 stage32 的 HFI INIT + 匹配 ACK 合同、重复 ACK 与 sequence 回退校验 |

## 2. 本轮实现

新增 `scripts/yudi-gpu/yudi_hfi_contract.h/.c`（freestanding，host-only）：

- `yudi_hfi_contract_table()`：校验 210 dwords、3 队列、848 B 偏移、DBG priority 40、
  每队列 1024 dwords、read/write 下标对齐/范围，以及所有队列 span 落在
  `[table_iova, table_iova + extent_bytes)` 且不越过 32 位。
- `yudi_hfi_contract_stage31_check()` / `yudi_hfi_contract_stage31_release()`：
  stage31 只允许 CM3 release + FW_INIT；`stage31_release()` 直接检查 state 自身的
  全部 HFI 字段（`hfi_init_attempted/ready/status/status_valid`、`pending*`、
  `sequence*`、`ack_valid/last_ack_header/ack_count`），任一非零返回 `ERR_STAGE` 并
  poison；FW_INIT `0xe00` 错误位返回 `ERR_FIRMWARE`。成功时写入 session-bound
  `stage31_digest`（由 `bind_session` 的 16 B session 和规范化 readback/result 派生）。
- `yudi_hfi_contract_bind_session()`：绑定非全零 16 B boot session，一次性；未绑定
  release/init 返回 `ERR_SESSION`。
- `yudi_hfi_contract_stage32_init()`：要求 `fw_ready`、同一 session 及匹配的 stage31
  digest（仅布尔不再足够）、合法表/边界、STATUS bit0；HFI INIT 只允许一次；stage31
  状态调用直接拒绝且不改 HFI 字段；session/digest 不匹配返回 `ERR_SESSION` 并 poison。
- `yudi_hfi_contract_stage32_request()` / `_ack()`：request 必须 CMD（非 CMD 返回新增
  的 `ERR_TYPE`，不再误报 `ERR_ACK`）、sequence 在 4095 模内前进（4095 拒绝，
  4094→0 允许，回退拒绝）；ACK 必须外层 id/type 与请求匹配、**外层 sequence 与 pending
  request 一致**、request header 完全回显、长度 3 或 4 dwords、result=0；`yudi_hfi_gen7_ack_parse()`
  也校验外层 ACK sequence；状态用 4095-bit 历史位图记录每个已消费 ACK sequence，
  因此完整回绕后重放旧 ACK（即使请求/ACK header 完全相同）返回 `ERR_DUPLICATE`；
  一个 state 内每个 ACK sequence 只能消费一次，跨回绕复用需新 session/state。协议
  违规 poison，失败不写输出。

现有 `yudi_gmu.c/.h`、`yudi_gmu_evidence_source.*`、`yudi_gmu31_xnu.*`、
`yudi_gmu_log31.*`、`yudi_gmu_platform.*` 的语义与 eligibility 均未改变；新模块
没有接入 XNU、archive、boot-arg 或任何硬件路径。

## 3. host 负例与验证

新增 `scripts/yudi-gpu/test_yudi_hfi_contract.c`，并加入
`scripts/yudi-gpu/run-gmu-tests.sh`（ASan+UBSan 与 `-O2` 两套，以及 arm64
freestanding 对象/未定义符号门）。覆盖：

- 队列长度/偏移边界：extent 不足、IOVA 未对齐/越界、210/3/848/priority 40/
  queue_size 错误、reserved queue 非零、read/write 下标越界或未对齐。
- stage31：CM3 release/FW_INIT 正例；HFI INIT/ready/status/request 任一出现均
  拒绝；FW_INIT 未完成/错误位；重复 release poison；stage31 尝试 stage32 API。
- stage32：缺 `fw_ready`、HFI STATUS bit0=0、重复 INIT、非法表；请求前未 INIT；
  pending 时再次请求；sequence 4095、首次 0、回退 7→6；4094→0→1 回绕正例。
- ACK：外层 id/type 错配、**外层 sequence 错配**、request header 错配、ACK sequence
  回退、重复 ACK、**4095 回绕后重放旧 ACK（`ERR_DUPLICATE`）**、2/5 dwords 与
  header/长度不一致、非零 result、4-dword GMU status 正例。
- S4 minor：stage31 state 自身 12 个 HFI 字段逐个注入均拒绝；session 未绑定/全零/
  重复绑定/错 session/错 digest/错 stage31 digest 均拒绝；请求 type=ACK/V1_ACK/0xf
  返回 `ERR_TYPE`（负例覆盖三种非 CMD type 与 poison）。

本沙箱没有 clang/gcc，使用环境内 `zig 0.16.0` 的 `zig cc` 执行；结果：

```text
$ zig cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -fno-omit-frame-pointer -I scripts/yudi-gpu \
    -o build/yudi-gpu-host/gmu/test-yudi-hfi-contract \
    scripts/yudi-gpu/test_yudi_hfi_contract.c \
    scripts/yudi-gpu/yudi_hfi_contract.c scripts/yudi-gpu/yudi_hfi.c
$ ./build/yudi-gpu-host/gmu/test-yudi-hfi-contract
PASS: yudi HFI contract host tests
rc=0

$ zig cc -std=c11 -O2 -Wall -Wextra -Werror -I scripts/yudi-gpu \
    -o build/yudi-gpu-host/gmu/test-yudi-hfi-contract-o2 \
    scripts/yudi-gpu/test_yudi_hfi_contract.c \
    scripts/yudi-gpu/yudi_hfi_contract.c scripts/yudi-gpu/yudi_hfi.c
$ ./build/yudi-gpu-host/gmu/test-yudi-hfi-contract-o2
PASS: yudi HFI contract host tests
rc=0
```

同时重跑现有纯 host 套件均 rc=0：`test-yudi-hfi`、
`test-yudi-gmu-evidence-source`、`test-yudi-gmu-log31`、`test-yudi-gmu31-xnu`。
注：后续复核确认本沙箱 `zig 0.16.0` 无可用 ASan runtime（`-fsanitize=address`
链接 `__asan_*` 失败，含逗号的组合会被静默忽略），上述 host 运行实际有效的是
UBSan；真实 ASan 需本地/CI clang 补跑。
arm64 freestanding 对象用 `zig cc -target aarch64-freestanding -O2 -ffreestanding -c`
编译 `yudi_hfi_contract.c` rc=0；`run-gmu-tests.sh` 中的 `xcrun` 路径需在本地 macOS
环境复核。

## 4. 未闭合边界

- 全部结论是 **HOST**：没有真实 HFI 队列内存、MMIO、CM3 release、HFI INIT、
  ACK 或真机证据；`stage31_release_eligible` 仍为 0。
- 新模块未接入 XNU/IOKit/archive/probe，不改变 stage31/32 真机可达性。
- 回调/调用方仍可伪造表内容或 ACK 字节；本模块只校验合同形状与状态机，不认证
  平台后端或硬件来源。
