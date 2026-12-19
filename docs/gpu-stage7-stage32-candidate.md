# 阶段 7：stage32 候选（S2，离线）

- 分支：`s2/stage7-stage32-candidate`
- 父提交：`cde119ce7e5e6423ffe7f79b5e451d806ce82f25`（tree
  `feaf71c5ccbc1d20b2bc12889bc6d7287ecd2d76`，已 `git fetch` 核对 origin/main）
- 本轮范围：离线实现 + host 验证。**没有**真实 XNU 编译、ADT 解析、内核/镜像构建、
  刷机、启动、真机日志读取或 HFI 硬件访问；没有任何真机证据。
- 依赖：stage32 只能建立在 **stage31 真机成功（`rc=0`）** 之后。当前 stage31 真机结果
  仍是 `rc=-3 retained=1`（`ERR_NOT_PREPARED`，见
  `docs/gpu-stage6-stage31-candidate.md` §9），因此本候选在真机上**预期**止步于
  `stage32 rc=-4`（stage31 已失败并 retained），**不会**产生 HFI INIT。
  `-6 ERR_ORDER` 只在 stage32 先于 stage31 时出现（例如只接了 stage32 块、或入口被
  提前调用），不是 stage31 失败后的结果；两条接线路径的差异见 §6。
- 三个 eligibility（`stage31_release_eligible`、scoped、global）与 `release_ready()`
  仍为 **0**。

## 1. 审计：哪些已存在，本轮只补什么

| 位置 | 审计结论 | 本轮动作 |
| --- | --- | --- |
| `patches/xnu-ipados18/yudi-gmu31-stage31-32-wiring.patch` | 已有 stage31+stage32 两个入口，依赖原始 hunk 上下文 | 不改；`series` 注释补 stage32 脚本路径 |
| `scripts/yudi-gpu/apply-stage31-wiring.py` | 只插 stage31 块；已有 `yudi_gmu31:`/`yudi_gmu31_xnu_stage32` 等 marker，会拒绝已接 stage32 的树 | 不改 |
| `yudi_gmu31_board_archive.c` | 已有 phase 机：stage32 必须 `STAGE31_DONE`；校验 session、stage31 digest；单次、失败 retained；调用 HFI contract 的 init/request/ack | **只加** `yudi_gmu31_hfi_prep()` 门与新固定码 `-29` |
| `yudi_gmu31_hfi_prep.h/.c` | 已有固件名/IOVA/extent/表布局/空队列校验，host 已覆盖 | 不改；由 archive stage32 调用 |
| `yudi_hfi_contract.h/.c` | 已有 stage31/stage32 边界、INIT 记录、请求头与匹配 ACK、重复 ACK/序号回绕 | 不改 |
| `yudi_gmu31_platform_xnu.cpp` | `platform_prepared()` 恒 0，`stage31_request()`/`stage32_inputs()` 未实现（fail-closed） | 不改 |
| `apply-stage40-wiring.py` | stage40 只读块，独立锚点 | 不改；LIFO 测试纳入 stage32 |

即：stage32 入口、session/digest 绑定和单次 retained 语义**不重复实现**；本轮只把
“HFI 队列/固件快照必须通过 `yudi_gmu31_hfi_prep()`”接进入口，并提供独立的 stage32
接线脚本、host 测试与文档。

## 2. 入口条件与固定错误码

以下条件**全部满足**才进入 stage32，任一不满足都返回固定码、**不做 HFI 写**、本次启动
不再重试：

| 条件 | 不满足时返回 |
| --- | --- |
| boot-arg `yudi-gmu31-xnu` 严格解析为 1 | `-1 ERR_DISABLED`（终态，不重读） |
| stage31 已在同一启动内成功（phase=`STAGE31_DONE`，不是 retained） | `-6 ERR_ORDER`（stage31 之前）或 `-4 ERR_RETAINED` |
| session 与 stage31 绑定一致且非全零 | `-7 ERR_SESSION` |
| stage31 digest 一致且非零 | `-8 ERR_DIGEST` |
| `yudi_gmu31_hfi_prep()` 通过：固件名 `gmu_gen70000.bin`、表 IOVA 4 KiB 对齐且覆盖、extent 足够且不越过 4 GiB、表布局通过 `yudi_hfi_contract_table()`、三条队列 `read_index==write_index` | `-29 ERR_STAGE32_PREP`（本轮新增） |
| HFI INIT 记录 + 请求头 + 匹配 ACK（含 ACK 重复/序号回绕负例） | `-28 ERR_STAGE32_HFI` |
| 已完成过 | `-5 ERR_REPEAT` |

`yudi-hfi-prep` 门在 `yudi_gmu31_xnu_stage32()` 内、HFI contract 之前执行；
`stage32_inputs()` 因此新增 `firmware_len`/`firmware` 字段（输入版本升为 **v2**，
入口按 `struct_version` 与 `struct_size` 双重校验，旧 v1 输入返回 `-9 ERR_BACKEND`），
固件名只来自平台观测，adapter 不替换、不补默认值。`size_t` 的 `extent_bytes`
超过 32 位时同样按准备失败返回 `-29`，不做静默窄化。

## 3. 单次尝试、retained 与边界

- stage32 每启动最多一次；进入后先把 phase 置 `STAGE32_RETAINED`，任何失败（含
  `platform_prepared()!=1`、`stage32_inputs()` 出错、session/digest/prep/HFI 失败）
  都停在 retained，后续入口只返回 `-4`。
- 不进入 SMMU/CP/ZAP：archive stage32 只做上述纯校验，没有 SMMU/CP/ZAP 调用；
  失败也不会调用它们。
- 不改 eligibility 与 `release_ready()`：本模块不持有这些位，`yudi_gmu31_platform_xnu.cpp`
  未改。
- “HFI INIT → 等匹配 ACK”在 host 侧表现为：校验已观测的 INIT 记录（`hfi_status`
  bit0）、发布一个 CMD 请求头、消费一个与请求头/序号/结果匹配的 ACK。真正的等待与
  队列读写在真机侧由平台提供，本轮 **NOT_RUN**。

## 4. 接线脚本（stage32）

`scripts/yudi-gpu/apply-stage32-wiring.py`：

- 只插 stage32 块，插入点仍是唯一的 `load_init_program(p);` 锚点；不插 stage31/stage40。
- **要求 stage31 的完整插入块就在同一锚点之前**：匹配的是
  `apply-stage31-wiring.py` 输出的整段 stage31 块（唯一一份），注释里只出现
  `yudi_gmu31_xnu_stage31` 之类的函数名**不算**满足前置；缺失、重复或不在锚点前
  （例如先 stage31 后 stage40 的错误顺序）都会拒绝 apply。
- 树里已有 stage32 marker（包括已应用的 stage31+32 补丁、或任何已有 stage32 调用）
  时拒绝 apply 与 revert，即脚本路径与补丁路径互斥。
- `--check` 不写文件；`--revert` 只删除逐字节匹配的整块，回退后文件与插入前逐字节一致；
  残缺块、重复块、块不在锚点前、未应用时 revert 均拒绝。
- 与 stage40、stage31 块按 LIFO 共存：依次 apply stage40 → stage31 → stage32；revert 必须
  stage32 → stage31 → stage40，乱序被拒绝且文件不变。
- 插入块自身：默认关闭（`yudi-gmu31-xnu==1` 才进）、单次、失败 retained、weak import
  缺失时 retained；块内无 MMIO/寄存器/HFI 环/SMMU/CP/ZAP 写，也不调用 stage31。

```sh
python3 scripts/yudi-gpu/apply-stage32-wiring.py --file "$XNU/bsd/kern/bsd_init.c" --check
python3 scripts/yudi-gpu/apply-stage32-wiring.py --file "$XNU/bsd/kern/bsd_init.c"
python3 scripts/yudi-gpu/apply-stage32-wiring.py --file "$XNU/bsd/kern/bsd_init.c" --revert
```

## 5. 离线可证什么（本轮已跑，host）

| 套件 | rc | 结果 |
| --- | --- | --- |
| `run-stage32-wiring-tests.sh` | 0 | 16 个 Python 例（含 stage31 精确块前置、注释伪前置拒绝、错误顺序拒绝、补丁互斥、LIFO、CRLF、逐字节回退）+ 9 个 C 场景（absent/0/2/-1、once-ok、-6/-4/-29、entry-absent）；UBSan |
| `run-board-archive-tests.sh` | 0 | 新增 `stage32-prep-rejects-retained`：固件名/空名/队列忙/表 IOVA/表布局全部 `-29` 且 retained，并用 host 计数断言 `hfi_init/hfi_req/hfi_ack=0`；纠正后同一路径 `rc=0` 且三者各 1；ASan NOT_RUN；arm64 freestanding PASS |
| `run-stage31-wiring-tests.sh` | 0 | 14 Python + 7 C 场景，stage31 仍只接 stage31、不调用 stage32 |
| `run-stage40-board-tests.sh` | 0 | stage40 契约/只读语义/符号门；XNU glue stub 编译 PASS；arm64 PASS；cross-nm/ASan NOT_RUN |
| `test_yudi_hfi_contract`（UBSan 构建） | 0 | stage31/stage32 边界、session/digest、ACK 匹配与重复/回绕负例 |
| `mutate-yudi-gmu31-board-archive.py` | 0 | 23/23 killed（新增 N05 跳过 prep 门、N06 把 prep 失败映射成 HFI 码） |
| `mutate-yudi-gmu31-platform.py` | 0 | 11/11 killed |
| `mutate-yudi-gmu31-stage5.py` | 0 | 12/12 killed |
| `mutate-yudi-stage40-board-registration.py` | 0 | 34/34 killed |
| `run-s2-mutations.sh` | 0 | 17/17 killed |

关键 host 断言：

- stage31 未成功时 stage32 被拒绝：phase=`ARCHIVE_PHASE_IDLE`（stage31 从未进入，如只接
  stage32）返回 `-6`；phase=`STAGE31_RETAINED`（stage31 已失败）返回 `-4`；
  `stage32_inputs` 调用次数为 0；
- session 或 digest 不一致返回 `-7`/`-8`，且随后只返回 `-4`；
- 固件名、队列非空、表 IOVA、表布局任一失败返回 `-29`，不发生 HFI INIT 记录构造；
- 成功一次后重复入口返回 `-5`，`inputs_calls` 不再增加。

## 6. 真机要验证什么（本轮全部 NOT_RUN）

前置：**stage31 必须先在真机 `rc=0`**。当前 stage31 是 `rc=-3`，因此在补齐 stage5
owner/ADT 白名单（见阶段 6 文档 §10）之前，stage32 的预期结果是：

1. 无 `yudi-gmu31-xnu=1`：无任何 `yudi-gmu31:` 日志。
2. 有 opt-in、stage31 仍 `rc=-3`，按接线路径区分：
   - **脚本路径**（stage31 块 + stage32 块，二者独立）：stage31 打印
     `rc=-3 retained=1` 后，stage32 块仍会调用一次入口；此时 archive phase 已是
     `STAGE31_RETAINED`，所以 stage32 恰好一行 `rc=-4 retained=1 stage31_required=1`，
     无第二次调用。
   - **补丁路径**（stage31+32 同一块）：stage32 只在 `rc31 == 0` 分支内调用；stage31
     非 0 时**根本不会调用 stage32**，日志中不存在 stage32 行。
   - `rc=-6` 只在 stage32 先于 stage31 时出现（只接 stage32、或入口被提前调用），
     不是 stage31 失败后的结果。
3. 补丁/脚本接线后，stage32 的 weak entry 存在时不得出现 `stage32 entry absent`。
4. 无 HFI INIT 写：stage32 未成功时不存在任何 HFI 队列/INIT 记录写入；`hfi_init=1`
   只在 `rc=0` 行出现。
5. stage31 真机 `rc=0` 后，stage32 成功行应为
   `yudi-gmu31: stage32 rc=0 hfi_init=1 ack_matched=1 smmu_cp_zap=0 stage31_release_eligible=0`；
   若为 `rc=-29`，说明固件名/IOVA/extent/表布局/队列非空校验未通过；`rc=-28` 说明
   INIT/请求/ACK 不匹配。
6. 三个 eligibility 与 `release_ready` 在日志/诊断中仍为 0。

任一项不符即视为候选失败：保持 retained，不重试、不进入 SMMU/CP/ZAP、不改
eligibility，按阶段 6 的日志流程取证。

## 7. 失败如何 retained

- 接线块：`yudi_gmu32_attempted` 置 1 后只调用一次；非 0 返回置 `yudi_gmu32_retained=1`，
  打印 `stage32 rc=<code> retained=1 stage31_required=1`；后续调用打印
  `stage32 one-shot already`，不再调用入口。
- archive：失败时 phase 已是 `STAGE32_RETAINED`，之后 stage32 只返回 `-4`，stage31
  也只返回 `-4`（不会重新尝试 CM3 release）。
- “retained” 只表示本次启动不再尝试，不是硬件成功，也不改变 eligibility。

## 8. 本地构建/刷写/取日志步骤（仅步骤，未执行）

以下命令本轮**均未执行**；刷写、`set_active`、`fastboot boot`、读日志需当次明确授权。

```sh
# 1) 取本分支
git -C /path/to/UniXNU-yudi fetch origin s2/stage7-stage32-candidate
git -C /path/to/UniXNU-yudi switch s2/stage7-stage32-candidate

# 2) 在本地 XNU 树按 LIFO 插入：先 stage31，再 stage32（均先 --check）
python3 /path/to/UniXNU-yudi/scripts/yudi-gpu/apply-stage31-wiring.py \
  --file "$XNU/bsd/kern/bsd_init.c" --check
python3 /path/to/UniXNU-yudi/scripts/yudi-gpu/apply-stage31-wiring.py \
  --file "$XNU/bsd/kern/bsd_init.c"
python3 /path/to/UniXNU-yudi/scripts/yudi-gpu/apply-stage32-wiring.py \
  --file "$XNU/bsd/kern/bsd_init.c" --check
python3 /path/to/UniXNU-yudi/scripts/yudi-gpu/apply-stage32-wiring.py \
  --file "$XNU/bsd/kern/bsd_init.c"
# 回退（逆序）：stage32 先，stage31 后；或 git checkout -- bsd/kern/bsd_init.c
# 不要与 yudi-gmu31-stage31-32-wiring.patch 同时使用。

# 3) 重建 kernel / payload / vendor_boot（沿用本机既有流程与固定输入）
#    scripts/dev/build-all.sh，输出位于 OUT_ROOT（仓库外）
#    打包前核对 payload：native-ufs-root-partition=unixnu、data-persist=2、log=1，
#    且不含 data-reset=1

# 4) 真机（每次单独授权；只写 vendor_boot_b）
fastboot -s 5329c7f4 getvar current-slot
fastboot -s 5329c7f4 flash vendor_boot_b "$OUT_ROOT/vendor_boot/vendor_boot.img"
fastboot -s 5329c7f4 set_active b
fastboot -s 5329c7f4 boot "$OUT_ROOT/boot/boot.img"

# 5) 取日志（切 A 槽 + 临时 root recovery，读 unixnu 分区）
python3 scripts/read-yudi-log.py --serial 5329c7f4 --partition unixnu --output logs
# 核对：新 boot_session、crc.status=ok、kmsg-early 内 stage31/stage32 行、无重复调用
```

期望（**预测**，非实测）：在 stage31 仍为 `rc=-3` 时，脚本路径下
`yudi-gmu31: stage31 rc=-3 retained=1` 与
`yudi-gmu31: stage32 rc=-4 retained=1 stage31_required=1` 各恰好一次，且无 HFI INIT
写；补丁路径下只有 stage31 行，stage32 不被调用（因此没有 stage32 行）。

## 9. 未验证项（NOT_RUN）

- 真实 XNU 编译、真实 `git apply`（仅 fixture dry-run）、ADT 属性解析；
- 内核/payload/vendor_boot 构建与任何镜像哈希；
- 刷机、`set_active`、`fastboot boot`、真机启动、日志读取；
- CM3 release、`FW_INIT_RESULT`、真实 HFI INIT/ACK 队列读写与等待、SMMU/CP/ZAP；
- ASan（宿主编译器无 ASan runtime）、arm64 Mach-O 符号门（无 llvm-nm）、
  `cross-nm`；
- stage40 的 `run-stage40-board-tests.sh` 中依赖 `UNIXNU` checkout 的段落。

host/离线 PASS 不等于真机；`UNKNOWN`、`NOT_RUN`、`0`、idle 是不同事实。本分支没有
产生任何硬件证据，三个 eligibility 与 `release_ready` 保持 0。
