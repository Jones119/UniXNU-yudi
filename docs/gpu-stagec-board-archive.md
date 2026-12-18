# 阶段 C：stage31/stage32 板级 archive 入口契约（S1，2026-12-18，host-only）

基线：`route30-baseline` = `29c88ee231531193dc21fbb91b4fbe672df39311`
（tree `bfde04a42f569c0a4f66bf45e4f509bc6f55a93c`）。
本任务只定义/实现板级 archive 的 host 参考入口契约，不注册 archive、不改
`board.toml`/`dts`/`unixnu.lock`/组件 pin，不构建内核，不刷机、不设 boot-arg、
不接真机、不写 CM3/HFI/DDR/SMMU；所有验证均为 host/离线对象检查。

新增文件：

| 文件 | 作用 |
| --- | --- |
| `scripts/yudi-gpu/yudi_gmu31_board_archive.h` | ABI 符号、固定返回码、平台 backend 输入结构与 host-test seam 声明 |
| `scripts/yudi-gpu/yudi_gmu31_board_archive.c` | 仅入口适配的参考实现；调用 S0 gate 与 HFI contract 公开 API |
| `scripts/yudi-gpu/test_yudi_gmu31_board_archive.c` | host 负例/成功路径（host fake）测试 |
| `scripts/yudi-gpu/test_yudi_gmu31_board_archive_production.c` | 无 host-test 宏、无 backend 的生产失败关闭探针 |
| `scripts/yudi-gpu/run-board-archive-tests.sh` | host + production 探针 + 符号门 + weak 解析门脚本 |
| `scripts/yudi-gpu/mutate-yudi-gmu31-board-archive.py` | 入口守卫 mutation（17 项） |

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
| 一次性语义 | stage31 每次 boot 至多进入一次；成功后再次调用返回 `ERR_REPEAT`，不重入 backend/gate/HFI；stage32 只能在 stage31 返回 0 之后进入，成功后再次调用返回 `ERR_REPEAT` |
| 失败 retained | 除 boot-arg 关闭（`ERR_DISABLED`）与无 backend/未注册（`ERR_UNSUPPORTED`）外，任何已进入入口后的失败（未 prepare、backend 回调失败、gate 拒绝/未知状态、stage31 token 失败、顺序违规、session/digest 不符、stage32 HFI 失败）都把会话置为 retained；之后 stage31/stage32 只返回 `ERR_RETAINED`，不再调用 backend/gate/HFI |
| 禁止重试 | retained 会话不可通过重复调用恢复；XNU 侧静态 `attempted/retained` 与本模块状态机双重阻止重试 |
| boot-arg 关闭 | `boot_arg_enabled()` 必须严格返回 `1`；`0` 或其他值都在进入 backend 准备、gate、HFI 之前返回 `ERR_DISABLED`，不调用 `platform_prepared`/`stage31_request`/gate/HFI，且不消耗一次性状态 |
| stage31→stage32 顺序 | stage32 在 stage31 成功前调用返回 `ERR_ORDER` 并 retained；stage31 失败 retained 后 stage32 返回 `ERR_RETAINED` |
| session/digest 约束 | stage31 成功时把 gate request 的 `icc_expected->boot_session` 绑定为当前 boot session，并通过 HFI contract（`stage31_release(0, result.fw_init_result)`）派生 `stage31_digest`；stage32 必须提交相同 16 B session 且相同非零 digest，否则分别返回 `ERR_SESSION`/`ERR_DIGEST` 并 retained；全零 session 在 stage31 即 `ERR_SESSION`，全零 digest 在 stage32 即 `ERR_DIGEST`，不做通配 |

## 2. 固定返回码

| 值 | 符号 | 含义 |
| ---: | --- | --- |
| 0 | `YUDI_GMU31_ARCHIVE_OK` | 完整成功（生产不可达） |
| -1 | `YUDI_GMU31_ARCHIVE_ERR_DISABLED` | boot-arg `yudi-gmu31-xnu` 未观测为 `1` |
| -2 | `YUDI_GMU31_ARCHIVE_ERR_UNSUPPORTED` | 无 board backend / 未注册（生产默认） |
| -3 | `YUDI_GMU31_ARCHIVE_ERR_NOT_PREPARED` | backend `platform_prepared()` 非 1 |
| -4 | `YUDI_GMU31_ARCHIVE_ERR_RETAINED` | 之前失败/顺序违规已 retained，禁止重试 |
| -5 | `YUDI_GMU31_ARCHIVE_ERR_REPEAT` | 已完成入口的重复调用 |
| -6 | `YUDI_GMU31_ARCHIVE_ERR_ORDER` | stage32 早于成功 stage31 |
| -7 | `YUDI_GMU31_ARCHIVE_ERR_SESSION` | stage32 session 与 stage31 绑定值不符，或 stage31 session 全零 |
| -8 | `YUDI_GMU31_ARCHIVE_ERR_DIGEST` | stage32 digest 为零或与 stage31 digest 不符 |
| -9 | `YUDI_GMU31_ARCHIVE_ERR_BACKEND` | backend 结构/回调缺失，或 backend 回调返回失败/无效输入 |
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
3. stage32 先做入口顺序与 session/digest 绑定校验，再调用 HFI contract 公开 API：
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
   `platform_prepared`、`stage31_request`、`stage32_inputs`。结构需
   `struct_version == 1` 且 `struct_size == sizeof(struct)`；不合法返回
   `ERR_BACKEND`。backend 不存在/未注册返回 `ERR_UNSUPPORTED`。
6. 生产构建不定义 `YUDI_GMU31_ARCHIVE_HOST_TEST`，不存在注册入口，没有 backend
   可被安装，因此两个 ABI 符号恒返回 `ERR_UNSUPPORTED`（`-O2` 下生产对象只导出
   这两个全局函数，无门禁/HFI 依赖）。host-test 宏仅用于测试注入 fake gate 与
   fake backend，不得进入任何生产/内核编译。

## 4. host 测试与 mutation

`scripts/yudi-gpu/run-board-archive-tests.sh` 覆盖：

- boot-arg 关闭（含非 `1` 真值）→ `ERR_DISABLED`，gate/HFI 0 次；
- 未 prepare → `ERR_NOT_PREPARED`，gate 0 次，随后 `ERR_RETAINED` 不重试；
- gate 拒绝（`prepare/check/start_checked` 各失败点与未知返回码）→ 固定映射，
  失败后 retained、不重试、不进入 stage32；另以真实 S0 gate 对象验证未准备 request
  返回 `ERR_GATE_INPUT`；
- 未 prepare/token：gate OK 但 FW_INIT 结果无法形成 token、缺 expected session、
  全零 session 全部拒绝并 retained；
- stage32 在 stage31 前 → `ERR_ORDER` 且 retained，后续 stage31 不进入 gate；
- session 不符、digest 不符、全零 digest、stage32 前 prepared 掉线 → 对应固定码并
  retained、不重试；
- 重复调用（成功后再调 stage31/stage32）→ `ERR_REPEAT`，回调计数不变；
- 成功路径仅 host fake：fake gate + fake backend 返回 0，且 fake backend 提供合法
  的 HFI table/status/request/ACK；生产探针无 host 宏/无 backend 恒
  `ERR_UNSUPPORTED`；
- stage32 HFI 失败（status=0、坏 request header、非零 ACK 结果、table 越界）→
  `ERR_STAGE32_HFI` 并 retained；
- backend 缺失/结构非法/回调缺失/回调失败 → `ERR_UNSUPPORTED`/`ERR_BACKEND` 并
  retained。

脚本同时做：生产对象 ELF 符号门（仅导出 `yudi_gmu31_xnu_stage31/stage32` 两个全局
FUNC、默认可见性、无 `yudi_gmu31_archive_test_*`）；weak 解析 fixture（缺席时解析为
NULL，链接生产对象后强解析并失败关闭）；arm64 freestanding 对象同符号检查。

执行命令与结果（本沙箱）：

```sh
# 本沙箱无独立 clang 可执行文件；使用 zig 0.16.0 的 clang 21.1.0 前端 zig cc。
CC="/home/trae/.local/lib/python3.13/site-packages/ziglang/zig cc" \
CROSS_TARGET=aarch64-freestanding YUDI_GPU_BUILD=/tmp/yudi-gmu31-archive \
  bash scripts/yudi-gpu/run-board-archive-tests.sh
# rc=0
# host ASan+UBSan：10 组 PASS；-O2 ASan+UBSan：10 组 PASS
# production-no-backend-fail-closed：PASS
# production symbol gate：PASS (2 global FUNC symbols, default visibility, no test seam)
# weak-resolution gate：PASS (absent NULL, present strong fail-closed)
# arm64 freestanding symbol gate：PASS

CC="/home/trae/.local/lib/python3.13/site-packages/ziglang/zig cc" \
  python3 scripts/yudi-gpu/mutate-yudi-gmu31-board-archive.py
# rc=0；mutations killed 17/17
```

未执行（NOT_RUN）：独立 `clang` 命令（沙箱 PATH 无 clang，且无网络安装）、
`xcrun llvm-nm`/macOS arm64-apple-ios17 目标对象检查、真实 XNU/Xcode 内核链接与
符号检查。缺失依赖：独立 clang toolchain、XNU 源码树、Xcode SDK。上述 host/对象
结果均由 zig cc（clang 前端）实际执行，不冒充 macOS 工具链结果。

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
   - 本仓离线脚本 `run-board-archive-tests.sh` 的 ELF 符号门与 weak fixture 可作为
     Linux 侧参考；macOS 目标需在本地用 `xcrun llvm-nm` 复核（本轮 NOT_RUN）。

## 6. 未关闭风险

1. 当前没有真实平台 backend；生产 archive（若未来仅编译本文件）两个入口恒
   `ERR_UNSUPPORTED`，XNU 侧会 retained 且 stage32 skip。这是有意的失败关闭，不是
   硬件路径完成。
2. `owner_epoch` producer、真实 ICC/RPMh transport、GMU 平台来源、HFI 队列/ACK
   真机读取均未接入；host fake 的 stage31/32 成功只证明入口适配和固定码映射，
   不构成任何 CM3 释放、HFI INIT/ACK、DDR/SMMU 或真机证据。
3. `yudi_gmu31_board_archive.c` 生产对象在 `-O2` 下被优化为仅剩两个符号常量返回；
   若未来以 `-O0` 编译或接入真实 backend 注册，需重新做未定义符号门和 archive 依赖
   检查，不能假设本轮的零依赖结果自动成立。
4. 独立 clang/macOS 工具链与 XNU 最终链接未在本沙箱执行（NOT_RUN），需在本地/
   CI 按 §5 复核符号存在与 weak 抽取行为。
