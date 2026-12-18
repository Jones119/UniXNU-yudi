# 阶段 C：stage40 只读 census board archive 注册与平台 MMIO 绑定（S1）

基线：`route30-baseline` = `5c5fd2af709ab94a3ce18ac6bd76dd9f3d3f9239`
（tree `9e4140a529f473a869eacc3b9d2662e1c0b43c46`）；
分支：`s1/stage40-board-registration`。
本文件描述**已准备的候选输入与 host-tested 合同**，不是已构建镜像，也不是已应用
到真实 UniXNU/XNU 或已完成硬件验证的结果。本任务未刷机、未启动设备、未读设备日志。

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
| `scripts/yudi-gpu/yudi_stage40_census_adapter.h/.c` | S0 census 公开头的唯一适配缝；S0 分支未合入时 fail-closed 返回 UNSUPPORTED 且不做 MMIO |
| `scripts/yudi-gpu/yudi_stage40_platform_xnu.cpp` | XNU 平台粘合：从 ADT/IOKit 读属性、`IODeviceMemory::withRange` + `kIOMapReadOnly` 映射、向 board archive 提供 backend；候选/节点/深度超限 fail-closed |
| `scripts/yudi-gpu/test-xnu-stubs/include/**` | XNU 平台粘合的最小 stub 头（仅用于对象编译/类型检查，不是真实 XNU 头） |
| `patches/xnu-ipados18/yudi-stage40-census-wiring.patch` | XNU `bsd_init.c` 独立 opt-in weak 调用补丁（在 stage31/32 补丁之后应用） |
| `scripts/yudi-gpu/test_yudi_stage40_board_archive.c` | host 用例：boot-arg 关闭/开启、MMIO 读失败不改输出、非法 TCS/几何上限、写拒绝、注册顺序、单次/retained |
| `scripts/yudi-gpu/test_yudi_stage40_board_archive_production.c` | 生产对象无 backend 时 fail-closed；stage31/32 不可达；`release_ready()==0`；直接断言 scoped/global/stage31 三个 eligibility 为 0 |
| `scripts/yudi-gpu/test_stage40_board_contract.py` | 源码不变式（无硬编码地址/无 write/stage31 隔离/构建报告语义/stub 头）与 XNU 补丁 fixture dry-run |
| `scripts/yudi-gpu/mutate-yudi-stage40-board-registration.py` | 26 个 board/platform/mmio mutation，全部必须被 host 测试杀死 |
| `scripts/yudi-gpu/run-stage40-board-tests.sh` | 上述 host、XNU stub 编译、ELF/arm64 符号门、weak 解析门、arm64 对象检查的入口 |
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
2. ADT 属性编码为 big-endian 32-bit cells；`reg` 使用父节点
   `#address-cells`/`#size-cells`；若 UniXNU 的转换器采用不同编码，应调整
   `reg_entries()`/`property_u32()`，纯 C 几何校验不需要改。
3. `qcom,rpmh-rsc` 节点具备 `qcom,drv-id`、`qcom,tcs-offset`、`qcom,tcs-config`，
   且 apps voter 可通过“`reg` 条目最多”选出（当前 yudi 形状为多 DRV 窗口对比
   display 单窗口）；若 UniXNU 提供显式 voter 选择属性，只需替换 `read_rsc_geometry()`。
4. `qcom,cmd-db` 节点在 ADT 中存在且恰有一个；缺失/重复/编码错误均 fail-closed，
   不会退回硬编码地址。
5. 平台映射 API 使用 XNU 既有 `IODeviceMemory` + `kIOMapReadOnly`；若本地 UniXNU
   要求专用映射 helper，只需要替换 `yudi_stage40_platform_xnu.cpp` 中
   `map_read_only`/`unmap_window`/`read32_window`，board/mmio 接口不变。
6. S0 的 stage40 只读 census 公开头尚未合入本分支。`yudi_stage40_census_adapter.c`
   当前在校验 geometry/read_ops 后返回 `YUDI_STAGE40_ERR_UNSUPPORTED`，不进行
   任何 MMIO 读写（即当前候选在 boot-arg 开启时也会 fail-closed，不能采集数据）。
   S0 公开头可用后只替换该适配文件的调用体并确认 S0 源文件进入 archive 构建清单；
   不复制其 census 遍历/分类/日志逻辑，不降低任何 eligibility。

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

`yudi-stage40-census-wiring.patch` 的上下文包含 stage31/32 补丁插入后的
`#endif`，因此应在 stage31/32 补丁之后应用；若本地已应用 stage31/32 补丁则跳过前两步：

```sh
cd "$UNIXNU/xnu"   # 本地 build-all.sh 使用的 xnu checkout
git apply --check /path/to/UniXNU-yudi/patches/xnu-ipados18/yudi-gmu31-stage31-32-wiring.patch
git apply         /path/to/UniXNU-yudi/patches/xnu-ipados18/yudi-gmu31-stage31-32-wiring.patch
git apply --check /path/to/UniXNU-yudi/patches/xnu-ipados18/yudi-stage40-census-wiring.patch
git apply         /path/to/UniXNU-yudi/patches/xnu-ipados18/yudi-stage40-census-wiring.patch
```

本地验证补丁/构建命令（假设已有 UniXNU 主源码、xnu checkout、固件与
`UNIXNU_UNIQUE_CHIP_ID`；不要在本任务沙箱执行）：

```sh
cd /path/to/UniXNU-yudi
scripts/package.sh --check --os 17
scripts/dev/build-all.sh            # 按本地既有流程输出 kernel/payload/vendor_boot
# 检查 archive 与入口符号（路径按本地 OUT 调整）
nm -g build/yudi-gpu-clock-probe/libYudiGpuClockProbe.a | grep -E \
  'yudi_stage40_xnu_census|yudi_stage40_xnu_platform_backend|yudi_stage40_board_test'
# 期望：存在 yudi_stage40_xnu_census、yudi_stage40_xnu_platform_backend，无 test seam
```

注意：上述只是本地验证步骤，**不代表本分支已构建或已 apply**。在 S0 适配完成前，
boot-arg 开启也只能得到 S0 adapter 的 `UNSUPPORTED`。

### 4.2 Host 测试与 mutation 命令（本沙箱已执行）

```sh
CC="python3 -m ziglang cc" bash scripts/yudi-gpu/run-stage40-board-tests.sh
CC="python3 -m ziglang cc" python3 scripts/yudi-gpu/mutate-yudi-stage40-board-registration.py
python3 scripts/yudi-gpu/test_stage40_board_contract.py
python3 -m py_compile scripts/build-yudi-gpu-clock-probe.py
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
- mutation：26/26 KILLED（scoreboard 复位、boot-arg 门、非法几何/TCS/cmd-db
  上限与 32-bit 边界、FDT match/wait、MMIO 读失败保持输出不变/越界/对齐/写
  BLOCKED、注册顺序/重复/backend 校验）。
- `test_stage40_board_contract.py`：源码不变式（含 stub 头、构建报告语义、XNU
  命名/overflow）+ XNU 补丁按 stage31→stage40 顺序在 `bsd_init.c` fixture 上
  `git apply --check/apply` PASS；这是 fixture dry-run，不是真实 UniXNU 源码 apply。

## 5. 刷机前只读确认清单（供本地执行，不在本任务执行）

1. 确认 S0 适配已完成（`yudi_stage40_census_adapter.c` 不再返回 UNSUPPORTED）
   并审查差异；否则开启 boot-arg 也不会产生 census 数据。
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

- S0 stage40 census 公开头/实现尚未合入；当前 adapter 是 fail-closed 占位，
  因此候选可以编译链接但不能实际执行只读 census 采集。
- 本地 UniXNU/XNU 源码未在沙箱检出：`yudi_stage40_platform_xnu.cpp` 仅通过
  `test-xnu-stubs/include` stub 头完成对象编译/类型检查，**不是真实 XNU 编译**；
  ADT 路径/属性编码/父 cells/IOKit 映射 API 均为待确认契约；XNU 补丁仅做
  fixture dry-run，未在真实 `bsd_init.c` 上 apply/build。沙箱无交叉 nm 工具，
  arm64 cross-nm 门为 NOT_RUN，仅有内置 ELF64 符号门通过。
- 平台数据选择 apps voter 的规则（`reg` 条目最多）需用 yudi 实际 ADT 核实；若
  ADT 未暴露 RSC/cmd-db 节点，候选将 fail-closed 而不是采集。
- 真机只读确认、构建镜像、刷机与日志读取全部未在本任务执行；任何“通过”仅指
  host/离线测试与 arm64 对象检查。
