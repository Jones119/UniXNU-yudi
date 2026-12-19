# 阶段 C：stage40 只读 census board archive 注册与平台 MMIO 绑定（S1）

基线（历史引用，该分支已退役）：`route30-baseline` = `5c668099a6744960e7b838126314f7ba20966f01`
（tree `2c210eb583da2cf9e9227bf4a9e39f03ae8f3942`）。
当前复核基线：`main @ 45d8d67d32c8f57dd6426069c3620170c299bdef`；
分支：`s1/stage40-wiring-script`。
stage40 只读 census 与 board archive 接线已在主线基线 `5c66809` 中（S4 已完成
host/离线复核）。本分支新增独立插入脚本
`scripts/yudi-gpu/apply-stage40-wiring.py` 及其 fixture 测试，用于本地已有改动
（例如 `yudi_aks_run` 块）的 `bsd_init.c`，不要求用户先强套 stage31/32 patch。
本文件描述**已接入 S0 core 的候选输入与 host-tested 合同**，不是已构建镜像，
也不是已应用到真实 UniXNU/XNU 或已完成硬件验证的结果。未刷机、未启动设备、
未读设备日志。

## 1. 接入点与变更范围

主线已有 `yudi_gmu31_board_archive`（stage31/stage32 weak 入口）和
`patches/xnu-ipados18/yudi-gmu31-stage31-32-wiring.patch`。stage40 只读 census
作为独立 weak 入口接入同一 XNU 后初始化位置（`bsd_init.c` 的
`bsd_do_post - done` 之后），但使用独立 boot-arg：

- boot-arg：`yudi-stage40-census=1`（严格等于 1；默认关闭）。
- weak 入口：`yudi_stage40_xnu_census()`，C linkage、default visibility。
- stage31/32 仍只由 `yudi-gmu31-xnu=1` 单独 opt-in；本候选不启用，stage40 代码不
  引用、不调用、不修改 stage31/32 状态。
- 未修改 `board.toml`、`dts/`、`unixnu.lock`、组件 pin 或 `feeds.toml`。

新增/修改文件：

| 文件 | 作用 |
| --- | --- |
| `scripts/yudi-gpu/yudi_stage40_platform.h/.c` | 平台数据 → 几何校验；标准 FDT 解析（RSC/cmd-db，无硬编码地址）；TCS 偏移合法性与越界检查 |
| `scripts/yudi-gpu/yudi_stage40_mmio.h/.c` | read32-only MMIO 绑定；RSC/command-db 只读窗口映射；读失败不修改输出参数（不伪造 0/sentinel）；写尝试恒返回 `YUDI_STAGE40_ERR_WRITE_BLOCKED` |
| `scripts/yudi-gpu/yudi_stage40_board_archive.h/.c` | board archive 入口、boot-arg 门、单次生命周期、后端注册顺序、失败 retained |
| `scripts/yudi-gpu/yudi_stage40_census_adapter.h/.c` | 已接入 S0 冻结 core：7 条固定前缀后调用 `yudi_icc_census_core_run()`；geometry→descriptor 映射、只读 cmd-db 镜像、四个 sink 回调；不复制 core 解析逻辑，不提供/调用 write32 |
| `scripts/yudi-gpu/yudi_icc_census_jsonl.h/.c` | 共享现有 `yudi-icc-census-v1` JSONL emitter，由旧 stage40 XNU emitter 与 S0-backed 适配器共同使用，统一 wire 字段/空值规则/固定安全字段 |
| `scripts/yudi-gpu/yudi_stage40_platform_xnu.cpp` | XNU 平台粘合：从 ADT/IOKit 读属性、`IODeviceMemory::withRange` + `kIOMapReadOnly` 映射、向 board archive 提供 backend；候选/节点/深度超限 fail-closed |
| `scripts/yudi-gpu/test-xnu-stubs/include/**` | XNU 平台粘合的最小 stub 头（仅用于对象编译/类型检查，不是真实 XNU 头） |
| `patches/xnu-ipados18/yudi-stage40-census-wiring.patch` | stage40 XNU `bsd_init.c` 独立 opt-in weak 调用补丁；`patches/xnu-ipados18` 保留给干净树/参考，本地非干净树优先使用独立插入脚本 |
| `scripts/yudi-gpu/apply-stage40-wiring.py` | 独立插入/检查/回滚 stage40 块；只锚定唯一 `load_init_program(p);`，不依赖 `yudi_aks_run` 等前置上下文，不插入任何 stage31/32 代码 |
| `scripts/yudi-gpu/test-stage40-wiring-script.py` | 干净/带 `yudi_aks_run` fixture 的 apply/check/revert、负例、字节一致恢复与块内容断言 |
| `scripts/yudi-gpu/test_yudi_stage40_board_archive.c` | host 用例：boot-arg 关闭/开启、MMIO 读失败不改输出、非法 TCS/几何上限、写拒绝、注册顺序、单次/retained |
| `scripts/yudi-gpu/test_yudi_stage40_board_archive_production.c` | 生产对象无 backend 时 fail-closed；stage31/32 不可达；`release_ready()==0`；直接断言 scoped/global/stage31 三个 eligibility 为 0 |
| `scripts/yudi-gpu/test_yudi_stage40_census_adapter.c` | 端到端 fake read32 MMIO + S0 core + JSONL sink C 驱动：success/total7/total6/reverse/readfail_hw/readfail_mid/write/sinkfail_*/badsession |
| `scripts/yudi-gpu/test-stage40-census-adapter.py` | 编译上述驱动，用严格 `yudi_icc_census_log.py` 校验每个 JSONL profile；纯 host/fake MMIO |
| `scripts/yudi-gpu/test_stage40_board_contract.py` | 源码不变式（无硬编码地址/无 write/stage31 隔离/构建报告语义/stub 头/S0 接线）与 XNU 补丁 fixture dry-run |
| `scripts/yudi-gpu/mutate-yudi-stage40-board-registration.py` | 34 个 board/platform/mmio/adapter/JSONL mutation，全部必须被 host 测试杀死 |
| `scripts/yudi-gpu/run-stage40-board-tests.sh` | 上述 contract、adapter E2E、host、XNU stub 编译、ELF/arm64 符号门、weak 解析门、arm64 对象检查的入口 |
| `scripts/build-yudi-gpu-clock-probe.py` | 将 stage40 源文件加入本地 archive 构建清单并记录新头文件 sha256；构建报告使用候选/绑定语义（`stage40_board_candidate`、`stage40_board_mmio_binding_read_only=True`、`stage40_board_census_executable=False`），不表示已可执行 census |

## 2. 平台 MMIO 绑定与接口契约

### 2.1 已实现（纯 C，可 host 验证）

- `yudi_stage40_platform_fdt_extract()` 解析标准 DTB：查找
  `qcom,rpmh-rsc`（由父节点 `#address-cells`/`#size-cells` 解码 `reg`，按
  `qcom,drv-id` 选择 DRV 窗口，读取 `qcom,tcs-offset`、`qcom,tcs-config`、
  `bcm_voter` 的 `qcom,tcs-wait`，缺省 wait mask 按 Linux ACTIVE_ONLY=3）与
  `qcom,cmd-db` reserved-memory 窗口；源中没有任何 yudi/diting 地址常量。
- `yudi_stage40_geometry_from_properties()` / `_validate()`：校验窗口页对齐/范围、
  controller 覆盖 DRV 窗口、cmd-db 不与 controller 重叠且不超过
  `YUDI_STAGE40_MAX_CMD_DB_SIZE`（1 MiB）、cmd-db 窗口不越过 32-bit 地址上界、
  drv-id/TCS 结构/总数（1..16）、TCS 偏移对齐与最后一个 CMD_STATUS 落在 DRV
  窗口内。
- `yudi_stage40_tcs_offset()`：拒绝越界 TCS 索引、越界 command、非对齐寄存器与
  算术溢出；无 MMIO。
- `yudi_stage40_mmio_open()` 只映射 RSC DRV 窗口与 command-db 窗口；第二窗口映射
  失败会回滚第一窗口。`yudi_stage40_mmio_read32()` 做窗口/对齐/边界检查，使用本地
  临时字，只有平台回调成功后才写回结果；任何失败返回错误码并保持 `*value`
  不变（不写零、不写 sentinel、不发布回调垃圾）。
- 传给 S0 census 的 `YudiStage40ReadOps` 只有 `read32` 和 `ctx` 两个成员，没有
  write 成员；board archive 与 adapter 均不调用 write。`yudi_stage40_mmio_write32()`
  仅作为写尝试拒绝入口，恒返回 `YUDI_STAGE40_ERR_WRITE_BLOCKED`，不触碰映射回调。
- XNU 粘合（`yudi_stage40_platform_xnu.cpp`）：在 `gIODTPlane` 下按 `compatible`
  递归查找 `qcom,rpmh-rsc`/`qcom,cmd-db`，按 ADT big-endian 32-bit cells 解码，
  通过 `IODeviceMemory::withRange(base,size)->map(...|kIOMapReadOnly)` 建立只读映射；
  `read32` 回调只读取 volatile word。apps voter 选择规则为 RSC 候选中 `reg` 条目
  最多者；平局、节点不完整、候选数（`kMaxRscCandidates`）、节点数
  （`kMaxTreeNodes`）或递归深度（`kMaxTreeDepth`）超限均显式置 overflow 并
  fail-closed，不静默截断候选/节点列表。

### 2.2 接口契约与待确认项（沙箱无本地 UniXNU/XNU 源码）

以下假设必须在本地 UniXNU 源码树核对，不能当成已证实的平台事实：

1. ADT/IOKit 设备树根路径可经 `/arm-io`（或 `/`）访问，RSC 与 cmd-db 节点在
   `gIODTPlane` 下可递归找到；若实际路径/plane 不同，只需调整 `find_nodes()` 的根路径。
   本地 `dts/yudi.dts` 已声明 `unixnu,adt-name = "rsc-apps"` 的 `qcom,rpmh-rsc`
   节点和 `unixnu,adt-name = "cmd-db"` 的 `qcom,cmd-db` 节点（数值来自 yudi stock
   DTB），ADT 生成器把它们导出为 `/arm-io` 子节点；UniXNU 的 ADT 生成器白名单同时
   保留 `qcom,drv-id`、`qcom,tcs-offset` 和 `qcom,tcs-config` 数组。
2. ADT 属性编码为 **little-endian** 32-bit cells；`reg` 固定为两个 little-endian
   64-bit 值（arm-io 相对偏移、size）一组，物理地址需经 `/arm-io` 的 `ranges`
   （三个 little-endian 64-bit 值：子地址、父地址、长度）换算。`reg_entries()` 按此格式
   解码并做范围/溢出检查，`property_u32()`/`property_cells()` 使用 little-endian 读取；
   纯 C 几何校验不需要改。
3. `qcom,rpmh-rsc` 节点具备 `qcom,drv-id`、`qcom,tcs-offset`、`qcom,tcs-config`，
   且 apps voter 可通过“`reg` 条目最多”选出（当前 yudi 形状为多 DRV 窗口对比
   display 单窗口）；若 UniXNU 提供显式 voter 选择属性，只需替换 `read_rsc_geometry()`。
4. `qcom,cmd-db` 节点在 ADT 中存在且恰有一个；缺失/重复/编码错误均 fail-closed，
   不会退回硬编码地址。
5. 平台映射 API 使用 XNU 既有 `IODeviceMemory` + `kIOMapReadOnly`；若本地 UniXNU
   要求专用映射 helper，只需要替换 `yudi_stage40_platform_xnu.cpp` 中
   `map_read_only`/`unmap_window`/`read32_window`，board/mmio 接口不变。
6. S0 冻结 core 已合入并由适配器调用。`yudi_stage40_census_adapter.c` 只负责：
   将 `YudiStage40Geometry` 映射为 `YudiRpmhPlatformDesc`（stock-apps profile：
   8 个顺序 TCS 0..7、TCS stride 沿用既有 `YUDI_RSC_TCS_STRIDE`、HW_CONFIG 偏移
   沿用既有 `0x0c` 寄存器布局常量，无板级地址）、通过 `read_ops->read32` 只读镜像
   command-db 字节、把 `read32` 失败映射为平台读取错误、实现四个 JSONL sink 回调。
   遍历/分类/顺序/计数/eligibility 全由 S0 core 决定，不复制其解析逻辑。
   adapter 返回 S0 core 结果码（0 / -80 / -81 / -82），board archive 统一映射为
   `YUDI_STAGE40_BOARD_ERR_CENSUS` 并 retained；`ops.write32` 固定为 NULL，
   adapter 不调用 `yudi_stage40_mmio_write32()`。

### 2.3 S0 接线与失败 profile（host 已测，真实 XNU 未验证）

- 固定前缀：sink 运行前由 adapter 发出 run + 4 writer + lock + floor（seq 1..7），
  `core.next_sequence = 7`；随后调用 S0 `yudi_icc_census_core_run()`：
  - 成功：geometry seq 8，TCS i seq `9+17*i`，CMD `(i,slot)` seq
    `10+17*i+slot`，summary seq 145；fake MMIO 成功路径为 545 次 RSC read 与
    1024 次只读 cmd-db word read（测试 fixture cmd-db 窗口 0x1000）。
  - pre-geometry（非法 descriptor/非 8 顺序 TCS/ops/session 绑定失败/cmd-db 不可用）：
    只发 prefix 7 + summary seq 8（rc -80 或 -81）；验证在这种路径不进行 RSC/cmd-db
    MMIO 读（除非校验已通过后读取 cmd-db 本身失败）。
  - HW_CONFIG 读失败或解析/profile 非法（含 HW_CONFIG 总 TCS=7/6）：geometry seq 8
    + summary seq 9（rc -82 或 -81）；`hw_config` 失败时发 JSON null。
  - 采集中途读失败：保留已采集的 geometry/TCS/CMD 记录，追加 summary（rc -82，
    `read_errors` 与失败状态一致），不补造未读数据。
  - sink 回调失败：core 返回 -80，adapter 原样返回 -80，失败记录及后续 summary
    均不再发出；host 覆盖 geometry/tcs/cmd/summary 四类 sink 失败。
- 安全边界不变：boot-arg 仍为 `yudi-stage40-census=1` 默认关闭；boot-arg 关闭时
  board archive 不 acquire/map/read；`write32` 恒 BLOCKED；stage31/32 不可达、
  `release_ready=0`、scoped/global/stage31 三 eligibility=0。

## 3. 安全与注册语义

- **默认关闭**：`yudi-stage40-census` 缺失、0、2、-1 均拒绝；`boot_arg_enabled()`
  必须严格返回 1。XNU 补丁仅在 `PE_parse_boot_argn(...)==1` 时调用 weak 入口；
  board archive 内部再次检查，直接调用入口也无法绕过。
- **关闭时零 MMIO**：boot-arg 关闭路径只调用一次 `boot_arg_enabled`，不调用
  `platform_acquire`、不映射窗口、不读寄存器；后续调用缓存 DISABLED。
- **注册顺序**：入口在 backend 未注册时返回 `ERR_UNSUPPORTED` 且不改变状态；
  backend 结构版本/大小/回调不完整返回 `ERR_BACKEND`；重复或已进入 disabled/执行
  态后注册返回 `ERR_ORDER`（host-only 测试 seam 才能注入 backend，生产对象不含
  `yudi_stage40_board_test_*` 符号）。
- **单次与 retained**：一次入口只尝试一次；census 失败、acquire 失败、geometry
  非法、映射失败均置 retained；成功后再调用返回 `ERR_REPEAT`；重入返回
  `ERR_RETAINED`。
- **只读**：census 不提供 write 回调；写尝试恒返回 `ERR_WRITE_BLOCKED`；不写
  CM3/HFI_INIT/DDR/SMMU；不改变 ICC lease、owner_epoch 或 eligibility。
- **stage31/32 隔离**：stage40 源不引用 `yudi_gmu31`/stage31/stage32/HFI 写入
  路径；生产组合测试确认调用 stage40 入口后 `yudi_gmu31_xnu_stage31/32()` 仍
  `ERR_UNSUPPORTED`，`yudi_irs_release_ready()` 仍为 0，并直接调用 lease 模型
  断言 `scoped_transfer_eligible`、`global_commit_eligible`、
  `stage31_release_eligible` 均为 0。

## 4. 本地应用 XNU 补丁与构建

### 4.1 应用到本地 UniXNU/XNU 树（沙箱未执行真实 apply/build）

本地候选**优先使用独立插入脚本**，不依赖 `yudi_aks_run` 等前置上下文，也不会
把 stage31/32 代码插入用户树：

```sh
cd "$DEV"
XNU_WORK=${XNU_WORK:-$T/tree/.cache/xnu-work}   # 本地实际 XNU worktree，按 SOURCE_DIR 核对
python3 scripts/yudi-gpu/apply-stage40-wiring.py \
  --file "$XNU_WORK/bsd/kern/bsd_init.c" --check
python3 scripts/yudi-gpu/apply-stage40-wiring.py \
  --file "$XNU_WORK/bsd/kern/bsd_init.c"

# 构建与检查完成后恢复：
python3 scripts/yudi-gpu/apply-stage40-wiring.py \
  --file "$XNU_WORK/bsd/kern/bsd_init.c" --revert --check
python3 scripts/yudi-gpu/apply-stage40-wiring.py \
  --file "$XNU_WORK/bsd/kern/bsd_init.c" --revert
```

脚本行为与失败关闭：

- 只插入 `yudi-stage40-census-wiring.patch` 的 stage40 块，以 `bsd_init.c` 中唯一的
  `load_init_program(p);` 为锚点插在它前面；不带 `yudi-gmu31-stage31-32-wiring.patch`
  的任何 stage31/32 代码；
- 锚点缺失、重复、已有 stage40 标记、重复 apply、块不完整均返回非 0 且不写文件；
- `--check` 只校验，不修改文件；
- `--revert` 仅删除本脚本插入的精确块并校验锚点位置，恢复后文件与 apply 前逐字节一致。

`patches/xnu-ipados18/` 保留给干净树和 `git apply` 参考流程：在干净 XNU 树上，
`yudi-stage40-census-wiring.patch` 的上下文仍依赖前面的 stage31/32 patch，因此该
参考流程需要按 `series` 顺序应用两个补丁（stage31/32 代码在未设置
`yudi-gmu31-xnu=1` 时不会执行，但本只读候选禁止开启该 boot-arg）。**非干净树
（例如已有 `yudi_aks_run` 块）不要为了套 stage31 patch 去改动用户已有的
`bsd_init.c` 改动，直接使用独立插入脚本。**

本地验证和构建命令（假设已有 UniXNU 主源码、xnu checkout、固件与
`UNIXNU_UNIQUE_CHIP_ID`；不要在本任务沙箱执行）：

```sh
cd /path/to/UniXNU-yudi
scripts/package.sh --check --os 17
python3 scripts/build-yudi-gpu-clock-probe.py --tree "$T/tree" --enable-link
scripts/dev/build-all.sh            # 按本地既有流程输出 kernel/payload/vendor_boot
# 检查 archive 与入口符号（路径按本地 OUT 调整；Mach-O 符号带前导下划线）
xcrun llvm-nm -A build/yudi-gpu-clock-probe/libYudiGpuClockProbe.a | grep -E \
  'yudi_stage40_xnu_census|yudi_stage40_xnu_platform_backend|yudi_stage40_board_test'
# 期望：存在 yudi_stage40_xnu_census、yudi_stage40_xnu_platform_backend，无 test seam
```

注意：上述只是本地验证步骤，**不代表本分支已 apply 到真实 XNU 或完成真实 XNU
构建**。脚本本身只通过合成 `bsd_init.c` fixture 测试；boot-arg 开启后的 host
路径已由 fake MMIO E2E 验证；真实 XNU 平台映射仍未经编译/运行验证。

### 4.2 Host 测试与 mutation 命令（本沙箱已执行）

```sh
CC="python3 -m ziglang cc" bash scripts/yudi-gpu/run-stage40-board-tests.sh
CC="python3 -m ziglang cc" python3 scripts/yudi-gpu/mutate-yudi-stage40-board-registration.py
python3 scripts/yudi-gpu/test_stage40_board_contract.py
python3 scripts/yudi-gpu/test-stage40-wiring-script.py
python3 -m py_compile scripts/build-yudi-gpu-clock-probe.py scripts/yudi-gpu/apply-stage40-wiring.py
```

本沙箱结果（host/离线/arm64 对象，不是硬件验证）：

- `run-stage40-board-tests.sh`：UBSan host 套件 rc=0（O0/O2 均 PASS），生产
  no-backend 套件 rc=0（含三 eligibility=0 断言），production ELF 符号门 PASS
  （仅一个默认可见 FUNC 入口，无 host test seam），weak 解析门 PASS
  （absent=NULL，present 强定义返回 UNSUPPORTED）；XNU platform glue 使用
  `test-xnu-stubs/include` stub 头对象编译 PASS（明确不是真实 XNU）；arm64
  freestanding 4 个 C 对象编译 PASS，arm64 ELF64 符号门 PASS（仅入口、弱 provider
  未定义、无 test seam）；沙箱无交叉/llvm nm 工具，cross-nm 门明确记录 NOT_RUN
  （说明内置 ELF64 符号门已执行并通过）。ASan 在本沙箱 zig 不可强制启用，记为
  NOT_RUN。
- 新增 `test-stage40-census-adapter.py`：端到端 fake read32-only MMIO + S0 core +
  共享 JSONL emitter，使用严格 `yudi_icc_census_log.py` 校验 success（145 序列）、
  total7/total6（geometry 8 + summary 9）、reverse（仅 summary 8 且零 MMIO）、
  HW_CONFIG 读失败、采集中途失败、写尝试 BLOCKED、geometry/tcs/cmd/summary 四类
  sink 失败返回 -80 且无 summary、unbound session 早失败；UBSan 启用。
- mutation：34/34 KILLED（原 26 个 board/platform/mmio + 8 个 adapter/JSONL：
  前缀序列、descriptor profile、read 错误、sink 失败传播、summary rc、失败读
  空值规则等）。
- 回归：S0 `run-stage40-census-tests.sh` rc=0（含 39/39 core mutation 与 arm64
  对象/符号门）；S1 `run-stage40-board-tests.sh` rc=0；`run-board-archive-tests.sh`
  rc=0；旧 `test-yudi-icc-census-e2e.py` 在 zig c++ wrapper 下 7/7 通过。ASan
  与交叉 nm 仍为 NOT_RUN；真实 XNU 未 apply/build。
- `test_stage40_board_contract.py`：源码不变式（含 stub 头、构建报告语义、XNU
  命名/overflow、S0 接线、独立插入脚本契约）+ XNU 补丁按 stage31→stage40 顺序在
  `bsd_init.c` fixture 上 `git apply --check/apply` PASS；这是 fixture dry-run，
  不是真实 UniXNU 源码 apply。
- `test-stage40-wiring-script.py`：11 个 fixture 用例 PASS（干净形状、带
  `yudi_aks_run` 形状、apply/check/revert、字节一致恢复、重复 apply、缺锚点、
  重复锚点、已有标记、块不完整、revert 未应用、CRLF 往返）；断言插入块来自
  stage40 patch 且只含 stage40 入口，不含 `yudi-gmu31-xnu` 或 stage31/32 符号。
  仍是合成 fixture，不是真实 XNU apply/编译。

## 5. 刷机前只读确认清单（供本地执行，不在本任务执行）

1. 确认 S0 冻结 core 已包含在 archive（`yudi_icc_census_core.c`、
   `yudi_rpmh_platform.c`）且 adapter 使用 read32-only ops；未在真实 XNU 编译的
   声明/映射假设仍需本地核对。
2. 确认本地构建实际产出的 `unixnu.toml`/payload boot-args 默认**不含**
   `yudi-stage40-census`；仅在本次候选需要时显式加入 `yudi-stage40-census=1`。
   确认默认也不含 `yudi-gmu31-xnu=1`。
3. 记录目标镜像 SHA-256、构建报告 `build-report.json` 中的源/头文件哈希；确认
   archive 成员与入口符号符合 4.1 期望。
4. 核对 ADT 平台数据（只读查询或本地构建日志确认）中 RSC/cmd-db 节点存在且
   几何校验通过；若缺失，预期 fail-closed，不得临时写死 yudi/diting 地址绕过。
5. 按仓库分区/授权规则：仅在本次明确授权后操作；记录时间、fastboot
   `product=current-slot`、待写镜像 SHA-256；只使用允许的槽位/镜像，不改变
   分区、不启用 stage31/32。
6. 读回确认候选只是只读 census：无 `write`/`CM3_SYSRESET`/`HFI_CTRL_INIT`/DDR/
   SMMU 写入路径；`yudi_irs_release_ready()` 仍为 0，stage31/32 仍不可达。
7. 真机启动结果、日志与是否发生 panic 必须由本地验证记录；本文件不声称任何
   硬件结果、性能或 eligibility 提升。

## 6. 未关闭风险

- S0 core 已接入适配器并通过 fake MMIO/JSONL E2E；真实 XNU 已构建并完成一次
  真机只读 census（见 §7）；adapter 的 cmd-db 镜像仍使用静态 1 MiB 缓冲区（按
  geometry 大小只读填充），真实内核内存/延迟与多次运行稳定性未验证。
- `yudi_stage40_platform_xnu.cpp` 已按 UniXNU ADT 实际编码（little-endian cells、
  little-endian 64-bit reg 对、经 arm-io `ranges` 换算物理地址）编译并真机运行；
  仍只证明只读路径，不证明写入、RPMh/commit、owner/lock/generation/floor/DDR 或
  eligibility。
- 主线 merge 对象 `79260b08…` 在沙箱不可得；分支以 S0 `e5242a9` 本地 `--no-ff`
  merge，并已核对合并内容树与主线给定 tree `069883b1…` 一致；集成时需协调者
  核对主线 ancestry/merge 结构。
- apps voter 仍按“`reg` 条目最多”选择；当前 yudi ADT 仅导出 `rsc-apps` 一个
  `qcom,rpmh-rsc` 节点（4 个 DRV 窗口）。若未来加入 display RSC 节点，该规则需
  重新核对。
- 真机只读确认、构建、刷机与日志读取已在 2026-12-18 单独授权下完成（见 §7）；
  “通过”仍只指 host/离线测试、arm64 对象检查与一次只读 census，不代表硬件写入
  或 GPU 执行。

## 7. 2026-12-18 ADT 节点补齐与真机只读 census 结果

- 设备侧改动：`dts/yudi.dts` 新增 `rsc@17a00000`（`unixnu,adt-name = "rsc-apps"`、
  `compatible = "qcom,rpmh-rsc"`、4 个 DRV 窗口、`qcom,drv-id=2`、
  `qcom,tcs-offset=0xd00`、`qcom,tcs-config` 10 cells）与
  `aop_cmd_db_region@80860000`（`unixnu,adt-name = "cmd-db"`、
  `compatible = "qcom,cmd-db"`）；数值来自 yudi stock DTB。UniXNU
  `scripts/unixnu/devicetree.py` 白名单补充保留上述 qcom 属性并按 little-endian
  输出。
- 平台胶水：`yudi_stage40_platform_xnu.cpp` 读取 little-endian ADT cells 与
  `(u64 offset, u64 size)` little-endian reg 对，并通过 `/arm-io` 的 `ranges`
  （3 个 little-endian u64）把 arm-io 相对偏移换算物理地址；host 合同/测试通过。
- 候选 `out/yudi-gpu-parallel/candidate-stage40-adt-3df29f22/`：kernel
  `3df29f22ada77d3cef55545ab78239257c259d5424cf04ec0db0584d8aec2405`、payload
  `b59817f74f092fb5e07f3a21d013ae3de0cf174df4856a7c3c4e878e3a084b11`、
  vendor_boot `2f1a8e0ff0cd642438222ae26440e46a56c51a01175a67a71807165bace45256`、
  boot-empty `dce319bc642a8d28f0f62f5b61827b0a5938acca1d3e92e8fa2c9b7d55959b2a`；
  payload boot-args 仅临时加入 `yudi-stage40-census=1`（board.toml 与 .config 构建后
  已恢复）。
- 真机结果（2026-12-18，经单独授权）：候选刷入 `vendor_boot_b` 并单次启动，随后
  刷回 stock `vendor_boot_b` 启动 root recovery 读取 `unixnu` 日志；新 session
  `6D0B910D-BA66-4062-8184-560AE6FFC6A5`：
  - `yudi-stage40: census rc=0 read_only=1 stage31_eligible=0`
  - `scripts/yudi_icc_census_log.py` 严格校验：`success=true`、
    `profile=collection`、`sequence=145`、`read_errors=0`
  - geometry：`controller_base=0x17a00000`、`drv_window_base=0x17a20000`、
    `drv_id=2`、`tcs_offset=0xd00`、`wait_mask=3`、`hw_config=0x800c8104`、
    `max_tcs=8`、`total_tcs=8`
  - 记录计数：run=1、writer=4、lock=1、floor=1、geometry=1、TCS=8、CMD=128、
    summary=1；summary `rc=0`、`bound=1`、`floor_evidence=1`、
    `commit_eligible=0`、`send_allowed=0`、`real_ddr_commit=0`、
    `absolute_commit_allowed=0`
- 边界：本轮无写入、无 RPMh/CM3/HFI/DDR/SMMU 写入、无所有权/锁/generation/floor/
  DDR 提交结论；设备已恢复 `slot a` stock Android，B 槽 `vendor_boot_b` 为 stock。
