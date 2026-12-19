# 阶段 C 真机候选（只读 census）：MMIO 后端 host 契约与 stage40 只读核心

日期：2026-12-18
基线（历史引用，该分支已退役）：`route30-baseline` = `5c5fd2af709ab94a3ce18ac6bd76dd9f3d3f9239`
（tree `9e4140a529f473a869eacc3b9d2662e1c0b43c46`）。
当前复核基线：`main @ 45d8d67d32c8f57dd6426069c3620170c299bdef`。
本任务分支：`s0/stage40-census`，只实现 S0 所有权内的 host 契约、只读
census 核心、测试、mutation 与本文；不注册 archive（S1 负责）、不设
boot-arg、不接 XNU、不改 `board.toml`/DTS/`unixnu.lock`/组件 pin、不刷机、
不读设备日志、不执行任何设备操作。

**证据等级声明**：本文和本分支的 PASS 结果均为 host/离线对象检查。它们
不证明真实 RPMH/RSC MMIO、command-db 读取、TCS/CMD 寄存器值、硬件 RSC
generation、global owner、跨 voter 顺序、floor 或 DDR 带宽已在任何真机
上验证。本候选不是可刷写镜像，也没有启动参数。

## 1. 新增文件与边界

| 文件 | 作用 |
| --- | --- |
| `scripts/yudi-gpu/yudi_rpmh_platform.h` | 只读 platform ops/descriptor ABI、read32 状态协议、固定错误码、write 阻断声明 |
| `scripts/yudi-gpu/yudi_rpmh_platform.c` | ops/descriptor/几何与窗口范围校验、read32 转发、write32 阻断、command-db 只读解析汇总 |
| `scripts/yudi-gpu/yudi_icc_census_core.h` | stage40 只读 census 核心记录/summary 结构、sink 与固定返回码 |
| `scripts/yudi-gpu/yudi_icc_census_core.c` | 读取 HW_CONFIG、调用方选定 TCS 与 16 个命令槽的只读采集及证据汇总 |
| `scripts/yudi-gpu/test_yudi_rpmh_platform.c` | platform ops/descriptor/read 失败/部分读/超时/边界/写阻断/command-db host 测试 |
| `scripts/yudi-gpu/test_yudi_icc_census_core.c` | 正常只读、读失败/部分读/超时、非法 TCS/几何/cmd-db、未知 writer、写拒绝、证据分类、序号耗尽测试 |
| `scripts/yudi-gpu/run-stage40-census-tests.sh` | UBSan/可选 ASan 探测、host 双构建、生产安全探针、源码门、arm64 对象门与 mutation 入口 |
| `scripts/yudi-gpu/mutate-yudi-icc-census-core.py` | platform 与 core 的定向 mutation（39 项） |

本模块不修改也不替代既有 `yudi_icc_census_probe.[ch]`/`yudi_icc_census_xnu.cpp`
的 stage40 真机路径；在 S1 完成板级 ops 绑定并重新经 S4 复核之前，既有
XNU stage40 输出与 `yudi-icc-census-v1` 解析器保持不变。

## 2. 真实 MMIO 后端的 host 契约

### 2.1 platform ops

`YudiRpmhPlatformOps` 包含 `struct_version`/`struct_size`、`ctx`、必填
`read32` 与保留的 `write32`：

```c
int (*read32)(void *ctx, uint32_t offset, uint32_t *value);
int (*write32)(void *ctx, uint32_t offset, uint32_t value); /* census 永不调用 */
```

- `read32` 返回协议：`0` 成功；`-1` IO 失败；`-2` 超时；`-3` 部分/无效读。
  任何非 0 返回值都表示该 32 位值无效，**不得**当成硬件零。
- `offset` 是相对于调用方已经映射的只读窗口的 32 位偏移，必须 4 字节对齐且
  位于 descriptor 的 `window_size` 内。
- 本模块不实现 `ioremap`、`IOMemoryMap`、虚拟地址解引用或任何映射逻辑；
  映射、cache 属性、窗口生命周期和权限由平台绑定（S1/板级）负责并必须
  是只读映射。
- `validate_ops` 要求 ABI version/size 精确匹配且 `read32 != NULL`；
  `write32` 可空，且 census 契约从不调用它。

### 2.2 platform descriptor

地址、TCS、command-db 全部由 descriptor 传入，源码中没有 diting 或 yudi
的硬编码地址：

- 证据字段：`controller_base`、`drv_window_base`（仅记录，不用于映射/运算）。
- 窗口几何：`window_size`、`drv_base`、`tcs_offset`、`tcs_stride`；
  `tcs_base = drv_base + tcs_offset + tcs_id * tcs_stride`。
  `drv_base` 是加在 `tcs_offset` 之前的**窗口内字节偏移**，不是物理
  `drv_window_base`，也不用于映射；当 `ops` 映射从 DRV 块（`drv_window_base`）
  开始的窗口时 `drv_base=0`；仅当调用方窗口起点位于 DRV 子块之前时才非 0，
  且所有选中的 TCS 仍须落在 `window_size` 内。yudi stock apps 形状为
  `drv_base=0`、`tcs_offset=0xd00`、`tcs_stride=672`，即
  `tcs_base = 0xd00 + tcs_id * 672`。
- `tcs_stride` 必须 4 字节对齐，且不小于完整 TCS 块跨度 `0x16c` 字节
  （从块基址到 slot 15 的 `CMD_STATUS` 字末尾，覆盖全部 16 个命令槽），
  因此相邻 TCS 块不会重叠；更短的 stride 即使单 TCS 也按几何错误拒绝。
- TCS 选择：platform 契约允许 `tcs_count`（1..16）与唯一 `tcs_ids[16]`
  （id `< 32`、4 字节对齐）；每个选中 TCS 的完整 16 槽命令块必须在窗口内。
  stage40 核心另行收紧到既有 stock profile：`tcs_count == 8` 且
  `tcs_ids[i] == i`（严格顺序 `0..7`，见 3.1）。
- 寄存器：`hw_config_offset`、`wait_mask`（0..7）。
- 配置单元：`cells[10]`、`cells_count == 10`、`drv_id`（0..3）。
- 域选择：`rsc_domain`、`voter_index`；stage40 核心只接受 apps（0）/voter 0，
  其他值在读取前返回 `-81`，不访问 display。
- command-db：`cmd_db_bytes`/`cmd_db_len`，由平台绑定提供已读取/已验证的
  只读字节；模块通过既有只读解析器校验 header、slave 表与每个资源项的
  aux 范围，并汇总 slave/entry/BCM 数量，不发起任何 RPMh 请求。

`validate_desc` 与 `tcs_base` 在首次 MMIO 读之前拒绝非法 ABI、窗口越界、
未对齐、零/重复/越界 TCS id、非法 `cells_count`/`wait_mask`/`drv_id` 等，
绝不从默认常量补全。

### 2.3 只读写阻断

`yudi_rpmh_platform_write32_blocked()` 与
`yudi_icc_census_core_write_blocked()` 对任何写请求都返回 BLOCKED
（platform `-308`，core `-83`）；core 版本递增 `write_requests_blocked`，
两者都**不会**调用 `ops->write32`。因此写请求既不会被静默忽略，也不会
产生任何 MMIO 写。

## 3. stage40 只读 census 核心

`yudi_icc_census_core_run()` 一次执行严格按以下顺序，sink 的四个回调
（`geometry`/`tcs`/`cmd`/`summary`）全部必填：

1. 校验 core/sink 回调/boot_session；全零 16 字节 session 视为 unbound，
   返回 `-80`、不读任何寄存器，只发 summary（无 geometry）。
2. 校验 ops ABI、descriptor 几何/TCS、apps-only/voter0、stage40 descriptor
   profile（`tcs_count == 8` 且 `tcs_ids[i] == i`），再校验 command-db。
   任何失败都在首次 MMIO 读之前返回 `-81`（或 ABI 输入错误 `-80`），
   不输出 geometry/TCS/CMD，只输出带真实失败原因的 summary。
3. 读 `HW_CONFIG`（通过 platform `read32`）。无论成功或失败，之后都先通过
   `geometry` 回调发出唯一一条 geometry 记录（序号由 core 分配，通常为 8）。
   - 读失败/超时/部分读：`read_errors=1`、对应 `timeout_reads`/
     `partial_reads`/`io_reads`，geometry 中 `hw_config=0` 且
     `hw_read_status=READ_ERROR`、`hw_read_rc` 为 platform 失败码、
     `cfg_attempted=0`、`cfg_rc=-82`、`max_tcs=total_tcs=0`；不编码成硬件零，
     不继续读 TCS/CMD，随后发 summary（rc `-82`，通常 seq 9）。
4. 用 descriptor 的 `cells`/`drv_id` 解析 `HW_CONFIG`。geometry 记录先于
   失败判定发出，带真实 `hw_config`、`cfg_attempted=1`、真实 `cfg_rc`
   （0 或负的解析错误码）以及解析出的 `max_tcs`/`total_tcs`。
   - `cfg_rc != 0`：不发 TCS/CMD，发 summary（rc `-81`，通常 seq 9）。
   - 解析成功但 `total_tcs != 8`、`max_tcs < total_tcs` 或 `max_tcs > 16`：
     不发 TCS/CMD，发 summary（rc `-81`，通常 seq 9）。即既有 stage40 的
     `total_tcs == 8`、`8 <= max_tcs <= 16` 成功 profile；`total=7/6` 只能
     作为明确失败 profile，不能通过协同修改 summary 冒充成功。
5. profile 通过后，按顺序 `i = 0..7` 采集每个 TCS：读取 `CONTROL`/`STATUS`/
   `CMD_ENABLE`/`WAIT_COMPLETE`，全部成功才读取该 TCS 的 16 个槽位
   `MSGID`/`ADDR`/`DATA`/`STATUS`，然后先发该 TCS 记录、再发其 CMD 记录。
   - 读失败时记录 `READ_ERROR`，未尝试字段保持 `NOT_READ`、值为 0；
     该 TCS 的 `masks_valid=0` 且两个 mask 强制为 0，随后停止后续 TCS。
   - 只有该 TCS 四个头寄存器和全部 16 个命令状态读都成功时才计算
     `complete_mask`（`CMD_STATUS & (1<<16)`）与
     `cmd_status_ok_mask`（`CMD_STATUS & 1`）。
   - `read_errors` 计每个非 OK 读状态字段（含 `NOT_READ`），与既有
     stage40 `yudi-icc-census-v1` 记录/summary 口径一致。
   - 采集中途失败仍会发 summary（rc `-82`），summary 计数与实际已发记录
     一致；失败 TCS 的 masks 无效且不伪造后续 TCS/CMD。
6. 输出结构化 summary（含 geometry 副本、command-db 汇总、读失败分类与固定
   stage40 语义字段）作为最后一条记录。

### 3.1 记录顺序、序号与失败 profile 发射规则

调用方先自行发既有 stage40 固定 7 条前缀记录（`run`、4×`writer`、
`lock`、`floor`），把 `core.next_sequence` 设为最后一条已发记录序号
（正常为 **7**）。之后 core 独占所有序号，不再需要调用方预读/缓冲/重排
geometry 或 TCS/CMD：

| 结果 | geometry | TCS/CMD | summary | 序号（调用方设 7 时） |
| --- | --- | --- | --- | --- |
| pre-geometry 失败：unbound session、ops/desc 非法、domain/voter 非 apps0、descriptor 非 8 顺序 TCS 0..7、cmd-db 非法 | 不发 | 不发 | 发一条 | summary = 8（rc 非 0：`-80` 或 `-81`） |
| HW_CONFIG 读失败/超时/部分读 | 发一条，`hw_config=0`、`hw_read_status=ERROR`、`hw_read_rc<0`、`cfg_attempted=0`、`cfg_rc=-82`、`max_tcs=total_tcs=0` | 不发 | 发一条 | geometry = 8，summary = 9，summary rc = `-82` |
| HW_CONFIG 解析失败 | 发一条，`cfg_attempted=1`、`cfg_rc` 为真实负值 | 不发 | 发一条 | geometry = 8，summary = 9，summary rc = `-81` |
| 解析成功但 unsupported profile（`total != 8` 或 `max_tcs` 非法） | 发一条，`cfg_attempted=1`、`cfg_rc=0`、带真实 `max_tcs/total_tcs` | 不发 | 发一条 | geometry = 8，summary = 9，summary rc = `-81` |
| 成功 | 发一条（seq 8） | TCS i 与 16 个 CMD 槽按序发；TCS i seq = `9 + 17*i`，CMD seq = `10 + 17*i + slot` | 发一条 | summary = 145；总记录 138（core 部分） |
| 采集中途读失败 | 已发 | 已发部分 TCS 及其已采集 CMD（含失败槽记录；失败后不再发后续 TCS） | 发一条 | summary 紧接已发记录，rc = `-82` |
| 任意 sink 回调返回非 0 或序号耗尽 | 取决于失败发生位置 | 取决于失败发生位置 | **不发** | 立即返回 `-80`（序号耗尽置 `seq_overflow=1`）；日志截断必须被拒绝，不输出 seq=0 记录 |

`YudiIccCensusCoreGeometry` 含自身 `seq`；`YudiIccCensusCoreSummary.geometry`
保存同一 geometry 副本（含其 `seq`），`summary.seq` 为 summary 自身序号。
每次 run 开始会清零 TCS/CMD/读错误计数与 `seq_overflow`，保留
`write_requests_blocked` 累计值。

### 3.2 证据语义（不放宽）

summary 固定字段与既有 stage40 定义一致：

- `bound=1` 仅表示提供了非零 boot session；全零 session 为 `bound=0`、
  `rc=-80`。session 是软件身份，不是硬件 owner/generation。
- `unknown_writers = UNKNOWN (0)`，不会被压成 `NO_UNKNOWN_WRITERS (1)`；
  未知 writer 在既有 census registry 中继续被拒绝加入，`all_system_writers_complete=0`。
- `floor_evidence = NOT_ATTEMPTED (1)`，`floor_bound=0`、
  `floor_source_ready=0`；本核心不生成 floor 节点，也不把读回零升级为
  `STOCK_ZERO_PATH` 或 runtime floor。
- `ownership`、`rsc_generation_valid`、`rsc_generation`、`unified_lock`、
  `cross_voter_order`、`all_writers_current`、`unknown_writers_absent`
  保持 UNKNOWN/0。
- 即使所有 TCS/CMD 读成功且 `CMD_STATUS` 显示 `ISSUED|COMPL`，那也只是
  一次寄存器 readback/stable snapshot：**不等于**硬件 RSC generation、
  global owner、transaction ID、跨 voter 顺序或全局完成。因此
  `rsc_generation_valid=0`、`rsc_generation=0`。
- `commit_eligible=0`、`send_allowed=0`、`real_ddr_commit=0`、
  `absolute_commit_allowed=0` 为硬保证；本地 readback/cleanup 语义均不改变
  它们。
- `read_only=1`、`display_visited=0`、`write_operations=0`；
  `write_requests_blocked` 只记录被拒绝的写请求次数，不产生写操作。

### 3.3 禁止访问清单

本模块不读取或写入 CM3、`HFI_CTRL_INIT`、DDR、SMMU；不启动 GPU；不读取
display RSC；不选择/占用 TCS；不写任何寄存器；不执行 AMC enable、trigger、
IRQ clear、cleanup 或 send_batch/commit_run；不解析或记录设备日志。

## 4. 安全边界

- `yudi_irs_release_ready()` 生产路径仍为 0；本模块没有授权 seam。
- stage31/stage32 调用 0 次；本模块不引用 `yudi_gmu*`/`yudi_hfi*`/
  `yudi_gmu31_xnu_stage31/32`，arm64 对象门也检查这些符号字符串不存在。
- `scoped_transfer_eligible`、`global_commit_eligible`、
  `stage31_release_eligible` 保持 0；runner 重新编译运行无 host-test 宏的
  `test_yudi_phasec_production.c` 与 `test_yudi_icc_lease.c` 作为边界证据。
- 不注册板级 archive、不改 boot-arg、不接 XNU、不改任何 pin/DTS/board/
  lock 文件。
- 任何写请求返回 BLOCKED（platform `-308` / core `-83`），不会被静默忽略
  或转发。

## 5. S1 如何绑定 platform ops

S1/板级在后续板级 archive 或平台绑定中按以下方式使用本契约：

1. 由板级代码完成只读窗口映射（cache 属性、权限、生命周期由 S1 负责），
   提供 `read32(ctx, offset, &value)`；不得把映射、解引用或 ioremap 放进
   本模块。`ops.ctx` 指向该只读映射上下文，`struct_version=1`、
   `struct_size=sizeof(YudiRpmhPlatformOps)`、`read32` 必填；`write32`
   保持 NULL 或明确保留，本模块永不调用。
2. 根据 yudi 自己的 FDT/板级证据填写 `YudiRpmhPlatformDesc`：
   `controller_base`/`drv_window_base`/`window_size`、`drv_base`、
   `tcs_offset`/`tcs_stride`、`tcs_ids`/`tcs_count`、`hw_config_offset`、
   `wait_mask`、`cells`/`cells_count`、`drv_id`，并令 `rsc_domain=0`、
   `voter_index=0`。yudi stock apps 形状应使用窗口从
   `drv_window_base=0x17a20000` 映射、`drv_base=0`、`tcs_offset=0xd00`、
   `tcs_stride=672`、`tcs_count=8`、`tcs_ids[i]=i`（核心强制 8 个顺序
   TCS 0..7）；`tcs_stride` 必须覆盖完整 16 槽 TCS 块（>=0x16c）且不与
   下一 TCS 重叠。不要从 diting 或其他设备推导这些值。
3. 由板级只读路径提供 yudi stock cmd-db 字节（`cmd_db_bytes`/`len`），
   由核心只读解析器校验；不得硬编码地址或替换真实字节。
4. 由调用方解析 boot UUID 为 16 字节传入；全零 session 会失败关闭。
5. 调用 `yudi_icc_census_core_run()` 前先发固定 7 条前缀记录，并把
   `core.next_sequence` 设为最后一条前缀的序号（正常 `7`）；**不要**再自行
   预读/缓冲/重排 geometry，也不要预先把 `next_sequence` 设为 8。sink 四个
   回调全部必填：
   - `geometry`：把 `YudiIccCensusCoreGeometry`（含 `seq`）映射到 wire
     `geometry` 记录字段（`controller_base/drv_window_base/drv_id/
     tcs_offset/wait_mask/hw_config/hw_read_status/cfg_attempted/cfg_rc/
     max_tcs/total_tcs`）；非 READ_OK 时 `hw_config` 输出 null。
   - `tcs`/`cmd`：按 core 给定 `seq` 映射；调用方不得改写序号或重排。
   - `summary`：映射最后一条 `summary` 记录及固定 stage40 语义字段。
   - 任一回调返回非 0 时 core 立即返回 `-80` 且不再发 summary；调用方
     必须按截断/无效日志处理。失败 profile 与序号规则见 3.1，保持
     `read_only=1`、`write_operations=0`、所有 eligibility 为 0。
6. 写请求必须走 `yudi_icc_census_core_write_blocked()`（或直接拒绝），
   不得添加写分支；本模块不设置 boot-arg、不注册 archive、不改变
   `release_ready()` 或任何 stage gate。

## 6. 测试、mutation 与未关闭风险

实际执行命令与结果：

```sh
CC="python3 -m ziglang cc" YUDI_GPU_BUILD=build/stage40-final \
  bash scripts/yudi-gpu/run-stage40-census-tests.sh
CC="python3 -m ziglang cc" python3 scripts/yudi-gpu/mutate-yudi-icc-census-core.py
```

- runner：PASS（rc=0）。platform 与 core host 测试在 UBSan 与 `-O2` 双构建
  通过；ASan self-check 为 `NOT_RUN (cannot link -fsanitize=address)`；
  UBSan self-check PASS；生产安全探针 PASS（`release_ready=0`、
  `stage31_calls=0`、三项 eligibility=0）；production source gate PASS；
  arm64 freestanding 对象/符号门 PASS（`aarch64-freestanding`）。
- mutation：`39/39 killed, 0 survived, 0 not applied`（rc=0）。
- 既有 `python3 scripts/test-yudi-gpu-clock.py`：39 项通过；1 项
  `test_icc_link_anchor_toggle_is_exact_and_restorable` 因本沙箱缺少
  `../UniXNU/kits/ArmSmmu4K` checkout 失败，与本次新增文件无关。

覆盖：

- 正常只读：使用 yudi stock 形状 descriptor（`drv_base=0`、
  `tcs_offset=0xd00`、`tcs_stride=672`、8 个顺序 TCS 0..7），1 次 HW_CONFIG
  + 8 TCS × (4 头寄存器 + 16×4 命令寄存器) 读，0 次写；回调顺序严格为
  `geometry(seq 8) -> TCS0(9) -> CMD(10..25) -> ... -> TCS7(128) ->
  CMD(129..144) -> summary(145)`，共 138 条 core 记录；summary 字段与固定
  stage40 语义逐项断言；所有读偏移均属于 descriptor 选定的 HW_CONFIG/TCS/
  CMD 范围。
- 读失败/部分读/超时：在 TCS 头与命令字段分别注入 IO、timeout、partial，
  验证 `read_errors`、三类计数器、`READ_ERROR`/`NOT_READ` 状态、值为 0
  且不回填失败值、`masks_valid=0`/mask 清零、后续记录截断与 summary
  `rc=-82`。
- profile 收紧：`total_tcs=7`、`total_tcs=6`、descriptor `tcs_count=7`、
  倒序 `7..0`、缺 id（id 7 换为 8）、profile 外 id 9 均返回 `-81` 且不进入
  采集；descriptor 形状错误在 HW_CONFIG 前失败（0 次读、只发 summary
  seq 8），HW_CONFIG profile 失败发 geometry seq 8 + summary seq 9。
- 失败 profile 与顺序：pre-geometry 失败（零 session、坏 ops、坏 command-db、
  非法 descriptor）只发 summary seq 8；HW_CONFIG 超时发 geometry seq 8
  （`hw_config=0`/ERROR/`cfg_attempted=0`/`cfg_rc=-82`）+ summary seq 9；
  解析失败发 geometry seq 8（`cfg_attempted=1`/`cfg_rc=-1`）+ summary
  seq 9；geometry/TCS/CMD/summary sink 回调失败或序号耗尽立即返回 `-80`
  且不发 summary（截断日志）；缺失 geometry 或 summary 回调在 0 次读前
  返回 `-80`。
- 非法 TCS/几何/command-db：越界/重复 TCS id、0/17 个 TCS、display/
  voter1、未对齐偏移、窗口不足、缺/坏 command-db 在 0 次读前拒绝；零
  session 返回 `-80` 且 0 次读。
- 未知 writer：registry 拒绝未知/无 kind/非 static-known 条目，
  `unknown_writers` 保持 UNKNOWN；core summary 不把 readback/complete
  位升级为 generation/owner/lock/floor。
- 写尝试拒绝：`core_write_blocked`/`platform_write32_blocked` 返回
  BLOCKED、计数递增、fake `write32` 调用次数为 0。
- platform stride/stock 形状：`tcs_stride=0x168/0x160` 因不足以覆盖完整
  16 槽块（`0x16c`）被拒；`0x16c` 最小合法且相邻 TCS 不重叠；yudi stock
  形状 descriptor 校验通过且 `tcs_base(0)=0xd00`、`tcs_base(7)=0x1f60`。
- mutation：platform 14 项 + core 25 项，共 39 项；每项均要求对应测试
  失败或被杀死。
- arm64：对 `yudi_rpmh_platform.c` 与 `yudi_icc_census_core.c` 做
  freestanding arm64 对象编译并检查格式与禁止符号。
- ASan：本沙箱 `python3 -m ziglang cc` 无法链接/强制执行 ASan，runner
  明确打印 `NOT_RUN: ASan`，仅以 UBSan 与其他构建验证；不声称 ASan 通过。

未关闭风险：

1. 尚未有板级 archive/XNU 绑定调用新核心；真实平台的 `read32`、只读映射、
   cmd-db 字节来源和 FDT/板级 descriptor 值尚未接入，host fake 结果不是
   硬件证据。
2. 尚未在真实 yudi 上构建、刷机、启动或读取日志；不执行也不证明任何
   RPMH/DDR/CM3/HFI/SMMU/GPU 行为。
3. 新核心 summary 与既有 JSONL emitter/schema 的字段映射尚未接线；S1 接线
   时必须保持既有 stage40 严格解析器语义及固定前缀/记录顺序，并经 S4
   复核。
4. `YudiRpmhPlatformDesc` 的 `cmd_db_bytes` 要求平台绑定先完成一次只读读取；
   其来源和缓存一致性由 S1/板级证据负责，本轮不实现该读取。
5. 独立 clang/ASan、macOS Mach-O 工具链与最终内核链接未在本沙箱执行；
   仅在本地/CI 复核，zig 结果不冒充 macOS 工具链结果。
