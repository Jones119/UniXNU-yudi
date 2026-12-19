# 阶段 C：stage31/stage32 板级 archive 入口契约（S1，2026-12-18，host-only）

基线（历史引用，该分支已退役）：`route30-baseline` = `29c88ee231531193dc21fbb91b4fbe672df39311`
（tree `bfde04a42f569c0a4f66bf45e4f509bc6f55a93c`）。
当前复核基线：`main @ 45d8d67d32c8f57dd6426069c3620170c299bdef`。
本任务只定义/实现板级 archive 的 host 参考入口契约，不注册 archive、不改
`board.toml`/`dts`/`unixnu.lock`/组件 pin，不构建内核，不刷机、不设 boot-arg、
不接真机、不写 CM3/HFI/DDR/SMMU；所有验证均为 host/离线对象检查。

新增文件：

| 文件 | 作用 |
| --- | --- |
| `scripts/yudi-gpu/yudi_gmu31_board_archive.h` | ABI 符号、固定返回码、平台 backend 输入结构与 host-test seam 声明 |
| `scripts/yudi-gpu/yudi_gmu31_board_archive.c` | 仅入口适配的参考实现；调用 S0 gate 与 HFI contract 公开 API |
| `scripts/yudi-gpu/test_yudi_gmu31_board_archive.c` | host 负例/重入计数/成功路径（host fake）测试 |
| `scripts/yudi-gpu/test_yudi_gmu31_board_archive_production.c` | 无 host-test 宏、无 backend 的生产失败关闭探针 |
| `scripts/yudi-gpu/run-board-archive-tests.sh` | UBSan/可选 ASan 探测 + production 探针 + ELF/Mach-O 符号门 + weak 解析门 |
| `scripts/yudi-gpu/mutate-yudi-gmu31-board-archive.py` | 入口守卫 mutation（21 项，含 N01–N04） |

## 1. weak 符号 ABI（XNU ↔ 板级 archive）

`patches/xnu-ipados18/yudi-gmu31-stage31-32-wiring.patch` 在
`bsd_do_post - done` 后以 boot-arg `yudi-gmu31-xnu=1` opt-in，并以
`weak_import` 引用以下两个符号：

```c
int yudi_gmu31_xnu_stage31(void);
int yudi_gmu31_xnu_stage32(void);
```

| 项 | 契约 |
| --- | --- |
| 参数 | 无（`void`）。平台输入只能通过已注册的板级 backend 提供，不由 XNU 传参 |
| 返回值 | 仅 `0` 表示完整成功；其余一律为固定负错误码（见 §2）。当前唯一成功路径是 host fake；生产无 backend 固定返回 `-2`（UNSUPPORTED）。XNU 侧任何非 0 都置 `retained=1` 且跳过 stage32 |
| 调用约定 | C linkage；全局默认可见性；板级 archive 提供**强定义**（非 `static`/非 `inline`/非 `weak`/非 `visibility("hidden")`）；每个最终链接恰好一个定义；XNU 侧保持 `weak_import` 声明 |
| 显式一次性状态机 | 首次进入任一入口先把 phase 置 `ENTRY_BUSY`，只调用一次 `boot_arg_enabled()`；关闭时把 phase 缓存为 `DISABLED` 并返回 `ERR_DISABLED`，之后任何调用都直接返回 `ERR_DISABLED`，不再调用 boot-arg/backend/gate/HFI。启用后 stage31 先把 phase 置 `STAGE31_RETAINED` 再调用 `platform_prepared()`；stage31 成功后 phase=`STAGE31_DONE`。stage32 入口同样先把 phase 置 `STAGE32_RETAINED`，再重新检查 `platform_prepared()`（掉线返回 `ERR_NOT_PREPARED` 且 retained），通过后才读取 stage32 inputs/HFI；成功后 phase=`STAGE32_DONE`。重入/retained/repeat 不再调用 boot-arg 或 prepared |
| 重入保护 | `boot_arg_enabled`、`platform_prepared`、`stage31_request`、`stage32_inputs` 回调中重入 stage31/stage32 时，phase 已为 `ENTRY_BUSY`/`*_RETAINED`/`DONE`，直接返回 `ERR_RETAINED`（或 `ERR_REPEAT`），不递归调用任何回调/gate/HFI；每个入口的 `platform_prepared` 各至多 1 次（成功路径 stage31+stage32 共 2 次），`prepare_calls`/`check_calls`/`start_calls`/`boot_arg_calls` 全局至多 1 次 |
| 重复调用 | 已完成入口的再次调用返回 `ERR_REPEAT`，且不调用 boot-arg/prepared/request/gate/HFI；stage31 完成后再次 stage31 返回 `ERR_REPEAT`；stage32 完成后再次 stage32 返回 `ERR_REPEAT` |
| 失败 retained | boot-arg 启用后，任何失败（stage31 未 prepare、stage31 后 stage32 的 platform prepared 掉线、backend 回调失败或返回 NULL、gate 拒绝/未知状态、stage31 token 失败、顺序违规、session/digest 不符、stage32 HFI 失败）都把 phase 置为 retained；之后 stage31/stage32 只返回 `ERR_RETAINED`，不再调用 boot-arg/prepared/gate/HFI。`ERR_DISABLED` 为独立终态；无 backend/未注册返回 `ERR_UNSUPPORTED`，不进入状态机 |
| 禁止重试 | retained 会话不可通过重复调用恢复；XNU 侧静态 `attempted/retained` 与本模块状态机双重阻止重试 |
| boot-arg 关闭 | `boot_arg_enabled()` 必须严格返回 `1`；`0` 或其他值都会在进入 `platform_prepared`/gate/HFI 之前返回 `ERR_DISABLED`，不调用 backend 准备/请求/inputs、gate 或 HFI，且关闭结果被缓存，后续调用不再重读 boot-arg |
| stage31→stage32 顺序 | stage32 在 stage31 成功前调用返回 `ERR_ORDER` 并把 phase 置 `STAGE32_RETAINED`；此后 stage31/stage32 均返回 `ERR_RETAINED`，不调用 gate/HFI |
| session/digest 约束 | stage31 成功时把 gate request 的 `icc_expected->boot_session` 绑定为当前 boot session，并通过 HFI contract（`stage31_release(0, result.fw_init_result)`）派生 `stage31_digest`；stage32 必须提交相同 16 B session 且相同非零 digest，否则分别返回 `ERR_SESSION`/`ERR_DIGEST` 并 retained；全零 session 在 stage31 即 `ERR_SESSION`，全零 digest 在 stage32 即 `ERR_DIGEST`，不做通配 |

阶段转换摘要：

```text
IDLE --boot_arg!=1--> DISABLED (terminal, 返回 ERR_DISABLED, 不再探测)
IDLE --boot_arg==1, stage31--> STAGE31_RETAINED --prepared失败/gate拒绝/token失败--> retained
STAGE31_RETAINED --成功--> STAGE31_DONE
STAGE31_DONE --stage31--> ERR_REPEAT
STAGE31_DONE --stage32--> STAGE32_RETAINED --prepared!=1--> ERR_NOT_PREPARED (retained)
STAGE32_RETAINED --输入/HFI失败--> retained
STAGE32_RETAINED --成功--> STAGE32_DONE --重复调用--> ERR_REPEAT
IDLE --boot_arg==1, stage32--> STAGE32_RETAINED (返回 ERR_ORDER)
ENTRY_BUSY/STAGE31_RETAINED/STAGE32_RETAINED 上的其它重入 --> ERR_RETAINED
```

## 2. 固定返回码

| 值 | 符号 | 含义 |
| ---: | --- | --- |
| 0 | `YUDI_GMU31_ARCHIVE_OK` | 完整成功（生产不可达） |
| -1 | `YUDI_GMU31_ARCHIVE_ERR_DISABLED` | boot-arg `yudi-gmu31-xnu` 未观测为 `1`（缓存终态） |
| -2 | `YUDI_GMU31_ARCHIVE_ERR_UNSUPPORTED` | 无 board backend / 未注册（生产默认） |
| -3 | `YUDI_GMU31_ARCHIVE_ERR_NOT_PREPARED` | backend `platform_prepared()` 非 1（stage31 首入与 stage32 入口各检查一次） |
| -4 | `YUDI_GMU31_ARCHIVE_ERR_RETAINED` | 已进入入口但失败/顺序违规/重入已 retained，禁止重试 |
| -5 | `YUDI_GMU31_ARCHIVE_ERR_REPEAT` | 已完成入口的重复调用 |
| -6 | `YUDI_GMU31_ARCHIVE_ERR_ORDER` | stage32 早于成功 stage31 |
| -7 | `YUDI_GMU31_ARCHIVE_ERR_SESSION` | stage32 session 与 stage31 绑定值不符，或 stage31 session 全零 |
| -8 | `YUDI_GMU31_ARCHIVE_ERR_DIGEST` | stage32 digest 为零或与 stage31 digest 不符 |
| -9 | `YUDI_GMU31_ARCHIVE_ERR_BACKEND` | backend 结构/回调缺失，或 backend 回调返回失败/NULL/无效输入 |
| -10 | `YUDI_GMU31_ARCHIVE_ERR_RESULT` | S0 gate 返回 OK 但缺少 expected session 或无法形成 stage31 token |
| -20 | `YUDI_GMU31_ARCHIVE_ERR_GATE_INPUT` | 映射 `YUDI_GMU31_GATE_ERR_INPUT` |
| -21 | `YUDI_GMU31_ARCHIVE_ERR_GATE_TICKET` | 映射 `YUDI_GMU31_GATE_ERR_TICKET` |
| -22 | `YUDI_GMU31_ARCHIVE_ERR_GATE_ICC_SEAL` | 映射 `YUDI_GMU31_GATE_ERR_ICC_SEAL` |
| -23 | `YUDI_GMU31_ARCHIVE_ERR_GATE_ICC_NOT_READY` | 映射 `YUDI_GMU31_GATE_ERR_ICC_NOT_READY` |
| -24 | `YUDI_GMU31_ARCHIVE_ERR_GATE_MAPPING` | 映射 `YUDI_GMU31_GATE_ERR_MAPPING` |
| -25 | `YUDI_GMU31_ARCHIVE_ERR_GATE_LOCAL` | 映射 `YUDI_GMU31_GATE_ERR_LOCAL` |
| -26 | `YUDI_GMU31_ARCHIVE_ERR_GATE_BLOCKED` | 映射 `YUDI_GMU31_GATE_ERR_BLOCKED` |
| -27 | `YUDI_GMU31_ARCHIVE_ERR_GATE_UNKNOWN` | S0 gate 返回未列出的非 0 值 |
| -28 | `YUDI_GMU31_ARCHIVE_ERR_STAGE32_HFI` | HFI contract stage32 init/request/ACK 失败（非 session 类） |

## 3. 参考实现的边界（只做入口适配）

`yudi_gmu31_board_archive.c` 不做任何策略复制或硬件访问：

1. stage31 严格按 S0 gate 公开 API 顺序调用
   `yudi_gmu31_ticket_prepare()` → `yudi_gmu31_ticket_check()` →
   `yudi_gmu31_start_checked()`，只把 gate 返回码按 §2 固定映射；不检查、不重算
   gate 的 ticket/ICC/local 证据字段，不创建第二套 ticket/证据判断。
2. gate 返回 OK 后，仅调用 HFI contract 公开 API 生成 stage31 token：
   `yudi_hfi_contract_init(STAGE31)` → `bind_session` →
   `stage31_release(0, result.fw_init_result)` → `stage31_digest`；digest 来自既有
   contract，不另造 hash。
3. stage32 先校验 stage31 已完成、把 phase 置 `STAGE32_RETAINED`，重新调用
   `platform_prepared()`（返回非 1 即 `ERR_NOT_PREPARED` 且 retained，不读 inputs/HFI），
   再做 session/digest 绑定校验，然后调用 HFI contract 公开 API：
   `init(STAGE32)` → `bind_session` → `stage32_init(fw_ready=1, session,
   stage31_digest, table, iova, extent, hfi_status)` → `stage32_request` →
   `stage32_ack`。所有 table/status/request/ACK 值由 backend 作为“已读出数据”提供，
   参考实现不访问队列、不轮询、不写任何寄存器。
4. 不直接写 MMIO/`CM3_SYSRESET`/`HFI_CTRL_INIT`/DDR/SMMU，不调用
   `yudi_gmu_start_stage31()`（它只由 S0 gate 的 `start_checked` 内部调用），
   不修改 `yudi_irs_release_ready()`、任何 eligibility、stage gate 或 lease 状态。
   三个 eligibility（`scoped_transfer_eligible`、`global_commit_eligible`、
   `stage31_release_eligible`）保持 0；`release_ready()` 生产路径保持 0。
5. `YudiGmu31ArchiveBackend` 全部回调必填：`boot_arg_enabled`、
   `platform_prepared`、`stage31_request`、`stage32_inputs`。`platform_prepared`
   在 stage31 首入和 stage32 入口各检查一次；结构需
   `struct_version == 1` 且 `struct_size == sizeof(struct)`。
   - 未注册/无 backend：两个入口返回 `ERR_UNSUPPORTED`，不调用任何回调、不改变状态。
   - host `yudi_gmu31_archive_test_register()` 对 malformed backend 或缺失 gate 回调
     直接返回 `ERR_BACKEND`，拒绝安装、不消耗入口状态；若已安装 backend 结构意外
     不合法，入口在状态机之前返回 `ERR_BACKEND`，同样不调用回调、不置 retained
     （docs 与测试措辞以此为准）。
   - 已合法安装并进入入口后，回调返回非 0 / NULL / 输入 version/size 不符等返回
     `ERR_BACKEND` 并 retained，不再重试。
6. 生产构建不定义 `YUDI_GMU31_ARCHIVE_HOST_TEST`，不存在注册入口；首次进入时
   通过 weak provider `yudi_gmu31_xnu_platform_backend(const YudiGmu31ArchiveBackend **)`
   懒解析平台 backend（不存在或非法时保持 `ERR_UNSUPPORTED` / `ERR_BACKEND`，
   不消耗入口状态）。host-test 宏仅用于测试注入 fake gate 与 fake backend，不得
   进入任何生产/内核编译。`-O2` 下生产对象仍只导出两个 ABI 函数；weak provider
   引用不是定义。

## 4. host 测试、sanitizer 与 mutation

`scripts/yudi-gpu/run-board-archive-tests.sh` 覆盖：

- boot-arg 关闭（含非 `1` 真值）→ `ERR_DISABLED`，backend/gate/HFI 0 次，
  `boot_arg_calls` 至多 1（重复调用命中缓存终态）；
- 未 prepare → `ERR_NOT_PREPARED`，gate 0 次，随后 `ERR_RETAINED` 不重试；
  `prepared_calls`/`boot_arg_calls` 保持 1；
- stage31 后平台 prepared 掉线 → stage32 返回 `ERR_NOT_PREPARED` 并 retained，
  `inputs_calls`/HFI 0 次，重入不再调用 prepared/inputs；prepared=1 时成功路径
  stage31+stage32 共调用 prepared 2 次（每入口各 1 次）；
- 重入/一次性计数：`platform_prepared` 回调中重入 stage31/stage32、
  `boot_arg_enabled` 回调中重入、gate 失败后重入、成功后再入均只返回
  `ERR_RETAINED`/`ERR_REPEAT`；每个入口 `prepared_calls` ≤ 1（成功总 2），
  `prepare_calls`/`check_calls`/`start_calls`/`boot_arg_calls` 全局 ≤ 1；
- gate 拒绝（`prepare/check/start_checked` 各失败点与未知返回码）→ 固定映射，
  失败后 retained、不重试、不进入 stage32；另以真实 S0 gate 对象验证未准备 request
  返回 `ERR_GATE_INPUT`；
- token 失败：gate OK 但 FW_INIT 结果无法形成 token、缺 expected session、全零
  session 全部拒绝并 retained；
- stage32 在 stage31 前 → `ERR_ORDER` 且 retained，后续 stage31 不进入 gate；
  `boot_arg_calls` 至多 1；
- session 不符、digest 不符、全零 digest → 对应固定码并 retained、不重试；
- 重复调用（成功后再调 stage31/stage32）→ `ERR_REPEAT`，回调/gate/HFI 计数不变；
- 成功路径仅 host fake：fake gate + fake backend 返回 0，且 fake backend 提供合法
  的 HFI table/status/request/ACK；生产探针无 host 宏/无 backend 恒
  `ERR_UNSUPPORTED`，且确认 `yudi_irs_release_ready()` 仍为 0；
- stage32 HFI 失败（status=0、坏 request header、非零 ACK 结果、table 越界）→
  `ERR_STAGE32_HFI` 并 retained；
- backend 缺失/未注册 → `ERR_UNSUPPORTED`；register 拒绝 malformed backend/缺失
  gate 回调 → `ERR_BACKEND` 不安装；已安装回调失败/NULL request/NULL inputs/
  输入 version 或 size 不符 → `ERR_BACKEND` 并 retained、不重试。

runner 额外做：

1. **sanitizer 能力探测**：先编译/运行 UBSan 溢出探针与 ASan 越界探针，只有工具链
   真正链接并强制 sanitizer 时才启用对应标志。zig 环境下 ASan 探针编译失败，脚本
   明确打印 `NOT_RUN: ASan (compiler does not link/enforce -fsanitize=address)`，
   仅以 UBSan 运行；真实 clang 下才启用 ASan+UBSan。
2. **生产符号门**：ELF 用内建 Python ELF64 解析，验证仅导出两个 ABI 全局 FUNC
   符号、默认可见性、无 `yudi_gmu31_archive_test_*` 泄漏。Mach-O 单独走
   `llvm-nm`/`xcrun llvm-nm`/`nm` 分支，校验恰好两个外部 text 定义、无未解析全局
   符号、无 test seam 泄漏；Mach-O 的默认可见性/精确导出属性不由 `nm -g` 证明，
   需本地 `otool`/`llvm-nm` 复核（本沙箱 Mach-O 分支 NOT_RUN）。
3. **weak 解析 fixture**：未链接 archive 对象时弱符号解析为 NULL（返回 10）；
   链接生产对象后强解析并失败关闭返回 `-2`。
4. **arm64 对象检查**：默认目标自动选择——`CC`/`CROSS_CC` 命令含 `zig` 或
   `ziglang` 时用 `aarch64-freestanding`（ELF 检查器）；macOS 上用
   `arm64-apple-ios17.0`（Mach-O 检查器）；其它 Linux clang 用
   `aarch64-linux-gnu`。可用 `CROSS_TARGET`/`CROSS_CC` 覆盖。
5. **退出码约定**：`0` = 必需 host/对象检查全部通过（ASan 不可用时明确标注
   `NOT_RUN`，不声称 ASan 通过）；`1` = 实际检查失败；`77` = 请求的编译器/交叉
   工具链/Mach-O 符号工具缺失，输出 `NOT_RUN` 且不打印最终 PASS（导出闸内部对
   完全无法识别的对象格式也返回 `77`，但只打印 `NOT_RUN` 并继续，末行 PASS 会
   注明该项未执行；已识别的损坏对象不在此列，按 `1` 失败）。

执行命令与结果（本沙箱实际运行）：

```sh
# 独立 clang 不在本沙箱；使用本沙箱可用的 python3 -m ziglang cc（zig 0.16.0 / clang 21.1.0）。
# 默认目标无需显式指定 CROSS_TARGET：检测到 ziglang 后自动用 aarch64-freestanding。
CC="python3 -m ziglang cc" YUDI_GPU_BUILD=build/yudi-gpu-host-zig \
  bash scripts/yudi-gpu/run-board-archive-tests.sh
# rc=0
# NOT_RUN: ASan (compiler does not link/enforce -fsanitize=address)
# SANITIZER: UBSan only
# ASAN_PROBE: combined heap-only rc=0 (0 means ASan not enforced)
# host 11 组 PASS；-O2 11 组 PASS
# production-no-backend-fail-closed：PASS
# production ELF symbol gate：PASS
# weak-resolution gate：PASS
# arm64 freestanding ELF symbol gate：PASS
# 末行：PASS: board archive host suite (UBSan); NOT_RUN: ASan runtime unavailable; arm64: PASS (aarch64-freestanding)

CC="python3 -m ziglang cc" python3 scripts/yudi-gpu/mutate-yudi-gmu31-board-archive.py
# rc=0；mutations killed 21/21（含 M01–M17、N01–N04）
```

可复现的 ASan 缺失证据（同一 `python3 -m ziglang cc`）：

1. 单独 `-fsanitize=address` 编译对象探针失败：
   `undefined symbol: __asan_report_store1/__asan_init/...`，因此不启用 ASan。
2. 同时加 `-fsanitize=address,undefined` 时，对“有符号溢出+堆越界”组合探针运行
   实际 rc=134（UBSan 先触发 signed-overflow，不等于 ASan 生效）。
3. 同一组合标志改用仅堆越界探针运行 rc=0（runner 输出
   `ASAN_PROBE: combined heap-only rc=0`），证明 zig 下 ASan 未插桩/未强制。

因此 runner 将 ASan 标为 NOT_RUN，仅报告 UBSan 通过。本沙箱没有独立 clang，故
**ASan NOT_RUN（zig 无运行库）**；若本地真实 clang 可用，runner 会自动探测并运行
ASan+UBSan。

未执行（NOT_RUN）：独立 `clang` 命令（沙箱 PATH 无 clang、无网络安装）、
`xcrun llvm-nm`/macOS `arm64-apple-ios17.0` Mach-O 分支（沙箱非 macOS）、真实
XNU/Xcode 内核链接与符号检查。缺失依赖：独立 clang toolchain、macOS/Xcode SDK、
XNU 源码树。zig cc 结果不冒充 macOS 工具链结果。

## 5. archive 构建接入契约（本轮不实际接入）

本轮**没有**修改 `board.toml`、DTS、`unixnu.lock`、组件 pin 或任何 archive 列表；
以下是后续接入方必须满足的契约：

1. **源文件**：archive 必须纳入
   `scripts/yudi-gpu/yudi_gmu31_board_archive.c`（及头文件），以及其公开 API 依赖：
   `yudi_gmu31_gate.c`、`yudi_gmu31_xnu.c`、`yudi_gmu_evidence_source.c`、
   `yudi_gmu_log31.c`、`yudi_icc_release_source.c`、`yudi_icc_lease.c`、
   `yudi_hfi_contract.c`、`yudi_hfi.c`；gate 的低层符号
   `yudi_gmu_start_stage31`/`yudi_gmu_release_evidence_check` 由既有 `yudi_gmu.c`
   或其归档提供（若既有 archive 已包含 `yudi_gmu.c` 则不重复加入，避免重复定义）。
   只把 `yudi_gmu31_board_archive.c` 实际放入 archive 成员还不够，必须同时解析上述
   依赖或保持 `-O2` 下生产入口的无依赖失败关闭形态。
2. **编译宏**：生产 archive 必须**不定义** `YUDI_GMU31_ARCHIVE_HOST_TEST`（否则会导出
   `yudi_gmu31_archive_test_register/reset` 并允许注册 fake backend）；必须**不定义**
   `YUDI_IRS_HOST_TEST_READINESS`（不编译 gate 测试 seam）；真实 ICC source 接入时按
   S0 约定定义 `YUDI_IRS_TRUSTED_PLATFORM` 以启用 trusted attach，但生产 gate 仍因
   `owner_epoch` 缺失 fail-closed。建议 `-std=c11 -O2 -ffreestanding -Wall -Wextra
   -Werror` 等既有 freestanding 参数。
3. **符号可见性**：`yudi_gmu31_xnu_stage31`/`yudi_gmu31_xnu_stage32` 必须为 C linkage
   全局强定义、默认可见性；禁止 `static`、`inline`、`weak`、`visibility("hidden")`
   或改名；不得在 archive 内出现第二份同名定义。`yudi_gmu31_archive_test_*` 不得出现
   在生产对象/archive 中。
4. **weak 解析要求**：XNU 对象中对两符号的引用是 `weak_import`；缺少 archive 对象时
   链接允许，运行时符号为空，XNU 打印入口缺失并置 `retained=1 stage32=skip`。要使
   板级入口可达，必须确保包含强定义的对象被实际链接进最终 kernel：静态 archive 若
   因 weak 引用不被自动抽取，需通过 `-force_load`/整仓归档或直接对象链接保证抽取；
   不得把符号改成 XNU 侧强引用。最终链接后必须验证 kernel 中两个符号为已定义而非
   未解析弱引用。
5. **如何验证符号存在**：
   - 对象/归档（Mach-O 或 ELF）：
     `llvm-nm -g path/to/yudi_gmu31_board_archive.o` 应看到
     `T _yudi_gmu31_xnu_stage31` / `T _yudi_gmu31_xnu_stage32`（ELF 无下划线），
     且无 `U`、无 test seam 符号；
     `llvm-nm -A path/to/libYudiGpuClockProbe.a | grep yudi_gmu31_xnu_stage` 应看到
     archive 成员中的 `T` 定义（若接入该 archive）。
   - XNU 侧：`llvm-nm -m bsd_init.o` 应体现对两个符号的 weak import 引用。
   - 最终 kernel：`llvm-nm kernel | grep yudi_gmu31_xnu_stage` 应为已定义符号；
     若缺失则按 fail-closed 设计接受入口不可用，不得伪造符号表或跳过检查。
   - 本仓离线脚本 `run-board-archive-tests.sh` 的 ELF/Mach-O 符号门与 weak fixture
     可作为参考；macOS 目标需在本地用 `xcrun llvm-nm` 复核（本轮 NOT_RUN）。

## 6. 未关闭风险

1. 生产 backend 已存在（§9），但没有任何前置子系统 owner 上报 ready，因此
   `platform_prepared()` 恒为 0，两个入口在真机上仍恒 `ERR_NOT_PREPARED`
   （无 provider 链接时才是 `ERR_UNSUPPORTED`）。这是有意的失败关闭，不是硬件路径完成。
2. `owner_epoch` producer、真实 ICC/RPMh transport、GMU 平台来源、HFI 队列/ACK
   真机读取均未接入；host fake 的 stage31/32 成功只证明入口适配和固定码映射，
   不构成任何 CM3 释放、HFI INIT/ACK、DDR/SMMU 或真机证据。
3. `yudi_gmu31_board_archive.c` 生产对象在 `-O2` 下被优化为仅剩两个符号常量返回；
   若未来以 `-O0` 编译或接入真实 backend 注册，需重新做未定义符号门和 archive 依赖
   检查，不能假设本轮的零依赖结果自动成立。
4. 独立 clang/ASan、macOS Mach-O 工具链与 XNU 最终链接未在本沙箱执行（NOT_RUN），
   需在本地/CI 按 §4/§5 复核符号存在、weak 抽取与 ASan 行为。

## 7. S4 复核修复记录（追加提交）

- **M1**：`yudi_gmu31_board_archive.c` 重构为显式 phase 状态机
  （`ARCHIVE_PHASE_ENTRY_BUSY/DISABLED/STAGE31_RETAINED/STAGE31_DONE/STAGE32_RETAINED/
  STAGE32_DONE`）：boot-arg 仅首入观测一次并缓存 disabled；`platform_prepared` 仅
  stage31 首次进入调用一次；stage31 在 prepared 前、stage32 在 inputs/HFI 前置
  retained；retained/repeat/disabled 入口不再调用 boot-arg/gate/HFI。测试新增
  `test_reentry_one_shot_counts`，并强化各失败/成功路径的调用计数断言；mutation
  新增 M04/M05/M15/N03/N04。
- **M2**：runner 增加真实 sanitizer 探针；zig 下输出 `NOT_RUN: ASan` 且仅以 UBSan
  运行；文档/报告改为“UBSan 通过；ASan NOT_RUN（zig 无运行库）”，不再声称 ASan
  通过；mutation 编译也改为 UBSan。
- **M3**：runner 默认目标按编译器自动检测（zig→`aarch64-freestanding`）；ELF 与
  Mach-O 符号检查拆分为 `check_elf_symbols`/`check_macho_symbols`；缺失工具链/符号
  工具输出 `NOT_RUN` 并统一退出 77；ASan 缺失单独标注 NOT_RUN 且不冒充 PASS。
- **Minor**：新增 N01/N02/N03/N04 mutation 及对应测试（stage32 input version、
  stage31 NULL request、ticket_check/start_checked outcome）；补充 callbacks 重入
  计数测试；明确 malformed backend 在 register 阶段被拒绝且不消耗入口状态的措辞；
  删除文档中的沙箱绝对路径。

### S4 增量复核修复（M4）

- **M4**：`yudi_gmu31_board_archive.c` 的 stage32 入口在 `STAGE31_DONE` 后先置
  `STAGE32_RETAINED`，再恢复 `platform_prepared()` 检查；返回非 1 时返回
  `ERR_NOT_PREPARED` 且保持 retained，不读取 stage32 inputs/不调用 HFI；重入
  stage31/stage32 直接返回 `ERR_RETAINED`，不再调用下游。`platform_prepared` 成功
  路径在 stage31/stage32 各检查一次（总 2 次），保留 M1 的 boot-arg 单次缓存与
  retained/repeat 不回调语义。测试覆盖 prepared=1 成功走通、stage31 后 prepared=0
  返回 `ERR_NOT_PREPARED` 且 retained、重入不再调用下游；mutation M15 改为
  “skip stage32 prepared check”并被 KILLED。
- **Minor（runner/文档）**：combined sanitizer 探针按实际结果记录（signed+heap
  组合 rc=134 由 UBSan 先触发；heap-only 组合 rc=0 证明 ASan 未强制）；文档命令改用
  `CC="python3 -m ziglang cc"`，runner 对含 `zig`/`ziglang` 的 CC 命令自动选
  `aarch64-freestanding`；Mach-O 符号门收紧为恰好两个外部 text 定义、无未解析全局
  符号、无 test seam，并降低文档对可见性验证的措辞。

## 8. 2026-12-18 生产 backend 解析路径与 XNU 平台骨架

- `yudi_gmu31_board_archive.c` 增加生产 weak provider
  `yudi_gmu31_xnu_platform_backend(const YudiGmu31ArchiveBackend **out)`（C linkage，
  C++ 编译下显式 `extern "C"`）。首次进入懒解析一次；provider 缺失返回
  `ERR_UNSUPPORTED`，provider 返回非 0/NULL 或 backend 结构非法返回
  `ERR_BACKEND`，均不进入状态机、不置 retained；host test seam 注册路径保持不变。
- 新增 `yudi_gmu31_platform_xnu.cpp`：提供上述 provider 与 4 个回调；
  `boot_arg_enabled` 严格解析 `yudi-gmu31-xnu==1`；`platform_prepared` 目前恒 0
  （真实 ICC/RPMh/时钟/SMMU/GMU prepare 尚未接线），`stage31_request` /
  `stage32_inputs` 也返回失败，因此即使 boot-arg 开启也会在 prepared 处
  fail-closed（`ERR_NOT_PREPARED`），不调用 gate、不写 MMIO/CM3/HFI。
- 新增 host 用例 `test_yudi_gmu31_platform_backend.c`：覆盖 disabled 缓存、
  not-prepared retained、stage32 早于 stage31 的 order、provider 失败/NULL、
  backend 字段非法，均由弱 provider 路径触发且 gate/HFI 调用次数为 0。
- 构建：9 个 Phase B/C 合约 + 新 provider 编译进 `libYudiGpuClockProbe.a`，
  符号门要求 `_yudi_gmu31_xnu_platform_backend` 存在且无 test seam；内核构建
  通过（`39d306c3…`，0 error）。XNU 的 stage31/32 wiring 补丁仍未加入活动 series，
  `stage31_xnu_wiring_enabled=false`、`release_ready_production=0`。

## 9. 2026-12-19 阶段 2：真实平台解析路径与 GMU31 平台校验核心（host-only）

基线（历史引用）：`a1034cc6f4f7bd2117e54f8304e40bdc0a8ca86a`（tree
`5730afe5eaf398ace81617b15becba481aade0d4`）。当前复核基线：
`main @ 45d8d67d32c8f57dd6426069c3620170c299bdef`。本轮把 §8 的 provider 骨架换成真实的
平台树解析路径，并新增可离线测试的校验核心。仍未做真实 XNU 构建、未刷机、未设
boot-arg、未读真机日志。

### 9.1 审计到的 gap

| gap | 现状（基线） | 本轮处理 |
| --- | --- | --- |
| provider 不读任何平台来源 | `platform_prepared()` 是字面 `return 0`，无 ADT/IOKit 调用 | 解析 GMU/GPU 窗口、GMU 中断、firmware 名并校验 |
| 缺少“缺节点/缺值 → 明确错误”的可测核心 | 只有 provider 骨架，没有纯 C 校验层 | 新增 `yudi_gmu31_platform.h/.c`，12 个固定错误码 |
| 平台契约无 host 用例 | 只有 weak-provider 失败关闭用例（外部 fake provider） | 新增 26 条校验用例 + 11 条 mutation |
| 构建/符号门不覆盖新对象 | 只门禁 board archive 的两个入口符号 | 新增 API 导出门（host + arm64） |
| 测试脚本 CXX 探测对 zig 失效 | `*"ziglang cc"*` 不匹配 `.../zig cc` | 改为 `*zig*c*`，stub 编译不再是 NOT_RUN |

### 9.2 平台来源与映射

`yudi_gmu31_platform_xnu.cpp` 只读设备树属性，不写任何寄存器、不做映射：

| 事实 | 来源 | 缺失/畸形时的结果 |
| --- | --- | --- |
| GMU 窗口 | compat `qcom,adreno-gmu` 或 `qcom,gmu` 节点的 `reg[0]`（经 arm-io `ranges` 换算） | `ERR_NODE_MISSING` / `ERR_REG_MISSING` |
| GPU 窗口 | 上述节点的父节点（GPU）`reg[0]` | `ERR_REG_MISSING` |
| GMU 中断 | 同一节点 `interrupts` 的 cell[0] | `ERR_IRQ_MISSING` / `ERR_IRQ_RANGE` |
| 固件名 | 同一节点 `firmware-name` | `ERR_FIRMWARE_MISSING` / `ERR_FIRMWARE_NAME` |
| 前置就绪 | 由 ICC release / RPMh / clock / power / SMMU / GMU prepare 的 owner 上报 | `ERR_PREREQ` + `missing_mask` |

窗口必须与 `yudi_gmu_platform.h` 已记录的板级证据（GMU `0x03d68000+0x37000`、GPU
`0x03d00000+0x40000`）一致，且 `CM3_SYSRESET/FW_INIT_RESULT/CM3_CFG/HFI_CTRL_INIT`
与 `GBIF_HALT` 必须落在窗口内；不一致是 `ERR_WINDOW_MISMATCH`/`ERR_WINDOW`，不会
被静默接受。多个候选节点或超深度/超节点数截断是 `ERR_AMBIGUOUS`。

真实 ADT 里 `interrupts` 的 cell 语义、`firmware-name` 的实际属性名与 `qcom,gmu`
的 compatible 组合都**未经真实 XNU/ADT 验证**；三者任一不成立都会得到显式错误，
不会伪造成功。具体证据边界：

- `interrupts` cell[0] = GMU 中断这条假设没有 ADT 证据。仓库里只有 vendor 侧记录
  （`porting.toml` 的 `GPU/HFI/GMU IRQ 300/304/305`，即 GMU=305），UniXNU ADT 是否
  按 `interrupts` 小区块导出、cell 顺序是否一致均未核实。
- `dts/yudi.dts:78` 目前仍写着 gpu/gmu/gpu_smmu 保持 disabled（`sm8475.dtsi` 未导出
  GMU 节点）。因此首轮真机最可能先落的错误码是 `gmu-node-missing`，而不是窗口/中断
  相关错误；这与“失败关闭”一致，但不能当成硬件不存在或驱动写错的证据。
- 约 300 行 ADT 解析胶水（节点遍历、arm-io ranges 换算、reg/中断/固件名读取）目前
  只有 stub 头文件的**编译**覆盖，没有运行时覆盖；host 单测只测纯 C 校验核心。

### 9.3 失败关闭保证

1. `ready_mask` 在生产 provider 中恒为 0（没有任何 owner 上报），因此
   `platform_prepared()` 恒 0，archive 在 prepared 处返回 `ERR_NOT_PREPARED`，
   `ERR_DISABLED`（boot-arg 关）、`ERR_UNSUPPORTED`（无 provider）语义不变。
2. 解析结果每 boot 只做一次（`gStatusResolved`），retained 会话不会重新探测或换原因。
3. 仍然不调用 gate、不写 MMIO/CM3/HFI、不做 RPMh/DDR/SMMU 操作、不改 eligibility 与
   `release_ready()`。`stage31_request`/`stage32_inputs` 仍返回失败。
4. stage40 只读 census 语义完全未改：boot-arg 默认关闭、`write32` 仍 BLOCKED、
   三个 eligibility 仍为 0、stage31/32 不可达。

### 9.4 新增/改动文件

| 文件 | 变化 |
| --- | --- |
| `scripts/yudi-gpu/yudi_gmu31_platform.h` | 新增：record/status 结构、12 个固定错误码、观测/就绪位 |
| `scripts/yudi-gpu/yudi_gmu31_platform.c` | 新增：纯 C 校验（无 libc/IOKit/MMIO） |
| `scripts/yudi-gpu/yudi_gmu31_platform_xnu.cpp` | 重写：真实 ADT 解析 + `yudi_gmu31_xnu_platform_status` 只读导出 |
| `scripts/yudi-gpu/test_yudi_gmu31_platform_resolve.c` | 新增：26 条 host 用例 |
| `scripts/yudi-gpu/mutate-yudi-gmu31-platform.py` | 新增：11 条 mutation |
| `scripts/yudi-gpu/run-board-archive-tests.sh` | 增加平台用例、CXX 探测修复、API 导出门（host + arm64） |
| `scripts/build-yudi-gpu-clock-probe.py` | 纳入 `yudi_gmu31_platform.c`、头哈希、生产符号门与报告字段 |

### 9.5 执行结果（本沙箱）

```sh
# 本沙箱无独立 clang；使用已安装的 zig 0.16.0 作为 C/C++ 编译器。
CC="/home/trae/.local/lib/python3.13/site-packages/ziglang/zig cc" \
  bash scripts/yudi-gpu/run-board-archive-tests.sh          # rc=0
# SANITIZER: UBSan only; NOT_RUN: ASan (zig 无 asan 运行库)
# 12 archive 用例 ×2 构建、6 weak-provider 用例、26 platform 用例 ×2 构建
# production ELF 门 + 2 个 API 导出门（含 arm64 freestanding）全部 PASS

CC=... CXX="/home/trae/.local/lib/python3.13/site-packages/ziglang/zig c++" \
  bash scripts/yudi-gpu/run-stage40-board-tests.sh           # rc=0
CC=... bash scripts/yudi-gpu/run-stage40-census-tests.sh     # rc=0，mutations 39/39
python3 scripts/yudi-gpu/test_stage40_board_contract.py      # rc=0
python3 scripts/yudi-gpu/test-stage40-wiring-script.py       # rc=0，11 tests
CC=... python3 scripts/yudi-gpu/mutate-yudi-gmu31-platform.py # rc=0，11/11 killed
```

`NOT_RUN`（如实标注，不冒充通过）：

- `python3 scripts/build-yudi-gpu-clock-probe.py`：本沙箱没有 UniXNU 检出、
  `xcrun` 与 `--tree` 编译记录，运行在 `find_unixnu()` 处以
  `cannot locate a UniXNU checkout with kits/ArmSmmu4K` 退出（rc=1）。因此本轮
  **没有** archive 产物、`build-report.json` 或内核符号证据。
- ASan（zig 无运行库）、arm64 cross-nm（无 nm 工具；内建 ELF64 符号门已跑）。
- 真实 XNU 编译、内核链接、刷写、boot-arg、真机日志：全部未执行。

### 9.6 仍未关闭

1. 前置子系统 owner（ICC release authority、RPMh、clock、power、SMMU、GMU prepare）
   一个都没接线，`ready_mask` 恒 0，真机仍不可达 stage31。
2. `interrupts`/`firmware-name`/compatible 组合是待验证假设；真机首次开后必须用
   `yudi-gmu31: platform <error> missing=0x<mask> prepared=0` 日志核对落到了哪个
   错误码与哪一位缺失。
3. 无真实 XNU 构建，无法证明该 provider 在真实 SDK 头文件下编译；仅以本地 stub
   头通过语法/类型检查。

## 10. S5 复核修复（追加提交）

**Major 1（已修）**：`run-board-archive-tests.sh` 的 API 导出门此前只认 ELF64，非 ELF
直接 `exit 1`，在 macOS/Mach-O 上必然失败。现在与同脚本既有生产符号门一致地按格式
分派：

- 内建 ELF64 读取器（原逻辑）+ 新增内建 Mach-O 读取器（`LC_SYMTAB`/`nlist_64`，
  `N_EXT && N_SECT && !N_PEXT` 视为默认可见的文本定义，`__text` 段名校验，符号名
  去掉一个前导下划线后比较）。
- 无法识别的对象格式（魔数既非 ELF 也非 Mach-O）返回 `77`（`api_gate` 打印
  `NOT_RUN` 并跳过）；已识别为 ELF/Mach-O 但头/符号表不可读（含截断、非 ELF64）
  必须返回 `1`，不得降级为 NOT_RUN 静默跳过；
  真正的导出集不符、ABI 属性不符或 test seam 泄漏仍返回 `1`。
- Mach-O 分支自测（`zig cc -target aarch64-macos` 产出，本沙箱实际执行）：

```sh
zig cc  -target aarch64-macos -O2 -c scripts/yudi-gpu/yudi_gmu31_platform.c      # cffaedfe
zig c++ -target aarch64-macos -O2 -c scripts/yudi-gpu/yudi_gmu31_platform_xnu.cpp  # cffaedfe
# core   -> PASS (Mach-O; 3 exports)                        rc=0
# provider -> PASS (Mach-O; 2 exports)                      rc=0
# 期望集不符 -> unexpected exports                          rc=1
# -fvisibility=hidden -> bad ABI symbol（N_PEXT）            rc=1
# 额外导出 yudi_gmu31_platform_test_seam -> test seam leaked rc=1
# 非 ELF/Mach-O 文件 -> NOT_RUN                              rc=77
```

**导出门收尾修复（2026-12-19，host/离线）**：

- 已识别但损坏的 ELF64（保留 `\x7fELF` 魔数与 ELFCLASS64、节表被截断）此前落入
  `NOT_RUN` 被跳过；现在按魔数先分派格式，识别成功但头/符号表无法解析即返回 `1`。
  实测：正常对象 `rc=0`、截断到 300 B 的 ELF64 `rc=1`、非 ELF/Mach-O 字节 `rc=77`。
- arm64 导出门结果通过 `API_GATE_STATUS` 回传；只有该门真正通过时才在末行打印
  `arm64: PASS (...)`，对象格式无法识别时改为 `arm64: NOT_RUN (...)`，套件其余项
  通过时 rc 仍为 0。
- 注释与行为对齐：该闸只用内建读取器、不调用 `nm`；Mach-O 的 nm 交叉复核在
  `check_macho_symbols()`（生产 archive 对象），不在导出门。
- 复跑 `run-board-archive-tests.sh`（UBSan + aarch64-freestanding）、
  `run-stage40-board-tests.sh`、`test_stage40_board_contract.py` 均 rc=0；ASan 与
  交叉 nm 仍为 NOT_RUN。仍无真实 XNU 编译与真机验证。

**Minor ①（已修）**：`resolve_record()` 现在内部 `memset` 并自行设置
`struct_version`/`struct_size`/`ready_mask`，调用方只声明 record，不再依赖外部清零。

**Minor ②（已修）**：runner 不再硬编码 26。门禁改为“二进制必须打印末尾哨兵行
`PASS: gmu31 platform record validation`”（截断的用例集到不了该行），用例数只作为
日志里的观测值输出。

**Minor ③（已修）**：C++ stub 对象在条件编译前先 `rm -f`，导出门只接受本轮真正重编
出来的对象；C++ 编译器缺失时该门输出 `NOT_RUN` 而不是对旧对象 PASS。

**仅记录不改代码（Minor）**：`interrupts` cell[0] 无 ADT 证据、`dts/yudi.dts:78` 仍
禁用 gmu 所以首轮更可能落 `gmu-node-missing`、约 300 行 ADT 胶水只有 stub 编译覆盖
——三条已写入 §9.2。
