# 阶段 C 真机候选（只读 census）：MMIO 后端 host 契约与 stage40 只读核心

日期：2026-12-18
基线：`route30-baseline` = `5c5fd2af709ab94a3ce18ac6bd76dd9f3d3f9239`
（tree `9e4140a529f473a869eacc3b9d2662e1c0b43c46`）。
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
| `scripts/yudi-gpu/mutate-yudi-icc-census-core.py` | platform 与 core 的定向 mutation（33 项） |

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
- TCS 选择：`tcs_count`（1..16）与 `tcs_ids[16]`；id 必须 `< 32`、唯一，
  且整个 TCS 寄存器/16 命令槽块必须在窗口内并 4 字节对齐。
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

`yudi_icc_census_core_run()` 一次执行严格按以下顺序：

1. 校验 core/sink/boot_session；全零 16 字节 session 视为 unbound，返回
   `-80` 且不读任何寄存器。
2. 校验 ops ABI、descriptor 几何/TCS、apps-only/voter0，再校验
   command-db；任何失败都在首次 MMIO 读之前返回 `-81`（或 ABI 输入错误
   `-80`），并输出带真实失败原因的 summary。
3. 读 `HW_CONFIG`（通过 platform `read32`）。读失败/超时/部分读计入
   `read_errors=1`、对应 `timeout_reads`/`partial_reads`/`io_reads`，
   `hw_config` 保持 0 且 `hw_read_status=READ_ERROR`，`cfg_attempted=0`、
   `cfg_rc=-82`，返回 `-82`，不编码成硬件零，也不继续读 TCS。
4. 用 descriptor 的 `cells`/`drv_id` 解析 `HW_CONFIG`，要求
   `total_tcs == tcs_count`、`0 < total_tcs <= 16`、
   `max_tcs >= total_tcs`、`max_tcs <= 16` 且所有 `tcs_ids < total_tcs`；
   不满足返回 `-81` 且不进入采集。
5. 对 descriptor 选择的每个 TCS 读取 `CONTROL`/`STATUS`/`CMD_ENABLE`/
   `WAIT_COMPLETE`，全部成功才读取该 TCS 的 16 个槽位
   `MSGID`/`ADDR`/`DATA`/`STATUS`。
   - 读失败时记录 `READ_ERROR`，未尝试字段保持 `NOT_READ`、值为 0；
     该 TCS 的 `masks_valid=0` 且两个 mask 强制为 0，随后停止后续 TCS。
   - 只有该 TCS 四个头寄存器和全部 16 个命令状态读都成功时才计算
     `complete_mask`（`CMD_STATUS & (1<<16)`）与
     `cmd_status_ok_mask`（`CMD_STATUS & 1`）。
   - `read_errors` 计每个非 OK 读状态字段（含 `NOT_READ`），与既有
     stage40 `yudi-icc-census-v1` 记录/summary 口径一致。
   - 每条 TCS/CMD/summary 记录序号严格递增；序号耗尽时置
     `seq_overflow=1` 并停止，不输出 0 序号记录。
6. 输出结构化 summary（含 geometry、command-db 汇总、读失败分类与固定
   stage40 语义字段）。

### 3.1 证据语义（不放宽）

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

### 3.2 禁止访问清单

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
   `voter_index=0`。不要从 diting 或其他设备推导这些值。
3. 由板级只读路径提供 yudi stock cmd-db 字节（`cmd_db_bytes`/`len`），
   由核心只读解析器校验；不得硬编码地址或替换真实字节。
4. 由调用方解析 boot UUID 为 16 字节传入；全零 session 会失败关闭。
5. 调用 `yudi_icc_census_core_run()`，在 sink 回调中把 TCS/CMD/summary
   结构映射到既有 `yudi-icc-census-v1` emitter 字段（保持现有固定前缀、
   序号、失败 profile 与 summary 语义），并保持 `read_only=1`、
   `write_operations=0`、所有 eligibility 为 0。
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
- mutation：`33/33 killed, 0 survived, 0 not applied`（rc=0）。
- 既有 `python3 scripts/test-yudi-gpu-clock.py`：39 项通过；1 项
  `test_icc_link_anchor_toggle_is_exact_and_restorable` 因本沙箱缺少
  `../UniXNU/kits/ArmSmmu4K` checkout 失败，与本次新增文件无关。

覆盖：

- 正常只读：1 次 HW_CONFIG + 8 TCS × (4 头寄存器 + 16×4 命令寄存器) 读，
  0 次写；记录序号连续、summary 字段与固定 stage40 语义逐项断言；
  所有读偏移均属于 descriptor 选定的 HW_CONFIG/TCS/CMD 范围。
- 读失败/部分读/超时：在 TCS 头与命令字段分别注入 IO、timeout、partial，
  验证 `read_errors`、三类计数器、`READ_ERROR`/`NOT_READ` 状态、值为 0
  且不回填失败值、`masks_valid=0`/mask 清零、后续记录截断与 summary
  `rc=-82`。
- 非法 TCS/几何/command-db：越界/重复 TCS id、0/17 个 TCS、display/
  voter1、未对齐偏移、窗口不足、缺/坏 command-db 在 0 次读前拒绝；HW_CONFIG
  解析后 `total_tcs` 不匹配、`tcs_id >= total_tcs`、解析失败仅读一次
  HW_CONFIG 后返回 `-81`；零 session 返回 `-80` 且 0 次读。
- 未知 writer：registry 拒绝未知/无 kind/非 static-known 条目，
  `unknown_writers` 保持 UNKNOWN；core summary 不把 readback/complete
  位升级为 generation/owner/lock/floor。
- 写尝试拒绝：`core_write_blocked`/`platform_write32_blocked` 返回
  BLOCKED、计数递增、fake `write32` 调用次数为 0。
- mutation：platform 13 项 + core 20 项，共 33 项；每项均要求对应测试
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
