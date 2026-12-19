# 阶段 9：Metal / 呈现离线合同与候选骨架

- 分支：`s4/stage9-metal-present`，起点 `main` `45d8d67d32c8f57dd6426069c3620170c299bdef`（tree `ed7157abdbc52c8888907cf1c82b908f973afa5b`）。
- 本轮性质：**纯离线**。只写 ABI/生命周期合同、host 负例、mutation 和 fail-closed 骨架；不刷机、不启动、不读真机日志、不写任何 GPU/显示寄存器，也不创建 IOGPU、Metal、Vulkan 或扫描输出对象。
- 注意：本文件的“阶段 9”是团队 GPU 计划的 Metal/呈现阶段；它与既有的只读时钟探针 `yudi-gpuclk=9`（`yudi_gpu_route_*` 27 项路由表）**不是同一件事**，本轮没有改动时钟探针。
- 三个 eligibility 与 `release_ready` **保持 0**；stage31/32/40 与 stage8 语义未改变。
- host 测试使用 ziglang 0.16.0（`python3 -m ziglang cc`）真实编译、链接、运行；UBSan 生效，ASan 在 zig native target 未插桩，记为 **NOT_RUN**。真实 XNU 编译、arm64 交叉编译、真机 IOGPU/Metal/Turnip/GOP 全部 **NOT_RUN**。

## 1. 现有实现审计与 gap（先看再补）

| 领域 | 已有实现 | 本轮结论 |
| --- | --- | --- |
| 21H461 IOGPU ABI | [21h461-iogpu-abi.md](../../metal/reports/21h461-iogpu-abi.md)：provider 736 B / 215 entries、user client 304 B / 189 entries、parent 216 B、槽 14/86/87/141/170；证据等级 E1/E2 | 只作为**待核对输入**，没有当作 yudi 已启动实例。本轮新增严格比对与生命周期，不重跑 audit。 |
| AdrenoMetal 前端 | `metal/patches/adreno-metal-yudi-a730.patch`、`components/AdrenoMetal`（独立仓库，本沙箱未检出） | 不修改组件 pin、patch 或第三方源码；本轮只在设备仓内新增适配层合同。 |
| HostImport | [hostimport-absorb-plan.md](../../metal/reports/hostimport-absorb-plan.md)、`NativeAdrenoParamsHostImport` 决策单 | 仍待跨 owner 批准；本轮不实现 HostImport，不声明其可用。 |
| stage40 只读 census | `scripts/yudi-gpu/yudi_stage40_*`、[gpu-stage40-board-registration.md](gpu-stage40-board-registration.md) | 保持只读、boot-arg 默认关闭；本轮不引用、不修改。 |
| GOP 呈现 | `package/display/SweetFramebuffer.cpp`、`SweetSurface.*`（CPU 拷贝/ABI 兼容层）与 `scripts/build-gop-legacy-display.py`（`IOMobileFramebufferLegacy` 派生、0x18a0 extent） | 保留为唯一参照显示路径。本轮只定义“未来 GPU→GOP 交接”合同，不替换、不包装、不初始化它。 |
| diting 参考 | `nagatoquin33/UniXNU-diting` @ `8451e9de61c5eb6144bcb888609bff5a5efc34d6` 的 `drivers/DitingMetal`：`DitingMetalAbi.h`、`DitingMetalScanout.h`、`DitingSurfaceHandoff.h`、`GpuScanoutPresenter.h`、`NativeGOPWire.h`、`NativeBridgeMetalFrontend.h`、`DitingMetalPlugin.mm` | 只读审计。其头文件为 MIT，但目标是 22H374、Diting 专属 surface/scanout wire 与 600 B `_MTLDevice`；**没有复制任何代码**，也没有把 600/528、NGP 结构、TCS/地址/固件路径、`DitingAdrenoCpProfile` 带入 yudi。 |

据此新增（不重复实现已有部分）：

- `yudi_stage9_authority.h/.c`：默认关闭、一次性、可终止的写授权门。
- `yudi_iogpu_abi.h/.c`：provider/user client 打开关闭、memory/queue 描述、提交生命周期、固定错误码。
- `yudi_turnip_abi.h/.c`：profile/版本校验与握手合同，不加载 Turnip。
- `yudi_gop_present.h/.c`：surface/framebuffer 交接、格式/尺寸/重叠校验、双缓冲与翻页合同，默认 disabled。

### 1.1 gap 清单（本轮闭合的离线部分）

1. IOGPU ABI 数字只存在于报告里，没有“实际值不等于报告值即拒绝”的可执行合同。
2. 没有 provider/user client 的打开顺序、start 失败回滚、关闭失败 retained 的离线状态机。
3. 没有 submission 的 accepted/completed 区分；旧代码容易把“提交返回”当成“GPU 完成”。
4. Turnip 只有 `TU_DARWIN_SERVICE=IOAcceleratorES` 的记录，没有 profile/版本握手合同。
5. GOP 只有 CPU 拷贝路径，没有 GPU surface → 扫描输出 buffer 的格式/尺寸/重叠/双缓冲/翻页合同。
6. 没有 stage 9 的默认关闭授权门、负例、错误注入与 mutation。

仍未闭合的见 §7。

## 2. 授权门（默认 0）

- `YudiGpuStage9Gate` 由 `yudi_stage9_gate_init()` 创建后 **armed=0**；init 本身从不授权。
- 唯一授权入口 `yudi_stage9_gate_authorize()` 要求 `magic/version/struct_size/write_enable==1/token` 与非空 domain 子集：
  - `YUDI_STAGE9_DOMAIN_METAL`：IOGPU provider/user client/queue/submission。
  - `YUDI_STAGE9_DOMAIN_TURNIP`：Turnip 握手。
  - `YUDI_STAGE9_DOMAIN_PRESENT`：GPU→GOP copy/flip。
- 一次授权后再次调用返回 `STATE`，不能扩权；`revoke` 后对象终止，init 不会重写已 stamp 的对象。
- 设备仓的 `scripts/`、`package/`、`dts/` 中没有任何 boot-arg、环境变量、默认授权或生产调用点；`test-stage9-contract.py` 扫描这三棵代码树，确认这些入口只出现在模块、测试、runner、mutation 和构建脚本中；`patches/` 单独检查，文档中的名称提及不算调用点。
- 授权只是集成门，不是硬件证明；即使授权，调用方仍必须提供真实后端和已复核的板级/运行时证据。

## 3. IOGPU provider / user client / 队列 / 提交

### 3.1 ABI 基线（输入，不是已证事实）

`yudi_iogpu_expected_abi()` 填入 21H461 报告值：

| 项 | 期望 |
| --- | --- |
| provider instance / vtable | 736 B / 215 |
| provider parent（IOAcceleratorES） | 136 B / 168 |
| user client instance / vtable | 304 B / 189 |
| user client parent（IOUserClient） | 216 B |
| 槽 | free 14、start 86、stop 87、newUserClient 141、shared descriptor 170 |
| 偏移 | device 288、subtype 296、mapping 272、shared descriptor 264 |
| open type | 低 16 位 1，高 16 位 subtype |

`yudi_iogpu_provider_abi_check()` / `yudi_iogpu_user_client_abi_check()` 对实际值做严格相等比较；任何一项不同返回 `YUDI_IOGPU_ERR_ABI`，不回落默认值。

### 3.2 生命周期

- `yudi_iogpu_device_open()`：先检查 `METAL` 授权，再检查 backend 完整性、provider/user ABI、`provider_available()==1`，最后 `provider_open()`。无 provider → `UNAVAILABLE`；未授权 → `AUTH`；ABI 漂移 → `ABI`；打开失败 → `OPEN`。已 stamp 的 device 不能重开。
- `yudi_iogpu_user_client_open()`：校验低 16 位类型与高 16 位 subtype；先 `user_client_open()` 再 `user_client_start()`，**start 成功后才发布 handle**。start 失败会关闭 provider 引用并返回 `START`；关闭也失败则 retained，返回 `RETAINED`。provider 返回成功但 `ref==0` 时按 ABI 拒绝：不尝试 `close(0)`、不发布 handle，并要求调用方把该 provider 视为不可信。
- `yudi_iogpu_queue_register()`：每个 client 一条队列；ring 2 的幂、8 KiB–1 MiB，block 4 B–4 KiB 且整除 ring，fence 4 字节对齐，entry 4/8/16 B；重复 queue id 拒绝。
- `yudi_iogpu_submit()`：要求 client、队列、`queue_id` 匹配、command 1 B–1 MiB、fence target 非零、flags/reserved 为 0；后端返回的 fence 必须等于 target。成功后状态为 `PENDING`，**只表示 accepted**。
- fence 为 0 或不等于 target 时，后端可能已经接受命令、队列已经前进，因此设备进入 **`UNTRACKED` 终态**：记录 `submit_client/submit_id/submit_target/submit_fence`，拒绝新提交、completion、abort、reset、client close 和 device close。它不是可重试错误，没有 reset 路径，只能放弃设备。
- `yudi_iogpu_submit_complete()`：observed fence 必须非零且等于 pending target，否则 `FENCE`；成功后才 `COMPLETED`。`abort` 进入 `FAILED`，`reset` 在授权下回到 `IDLE`。
- `yudi_iogpu_user_client_close()`：pending 或 untracked 属于该 client 时 `BUSY`；关闭失败 retained，后续提交被拒绝；`yudi_iogpu_device_close()` 在有 client/pending/untracked 时拒绝，provider close 失败 retained。
- 生命周期：gate 与 backend 都是调用者所有；device 只保存指针并复制 ABI/profile，不复制 gate/backend。它们必须存活到 device close 返回（或设备被放弃），且 open 后不得替换回调。

### 3.3 固定错误码

`INPUT -510`、`AUTH -511`、`STATE -512`、`ABI -513`、`UNAVAILABLE -514`、`OPEN -515`、`START -516`、`IO -517`、`FENCE -518`、`BUSY -519`、`UNSUPPORTED -520`、`RETAINED -521`。

## 4. Turnip ABI / 握手

- `YudiTurnipProfile` 固定 yudi 期望：chip `0x07030002`、FD725、GMEM 2 MiB、BO 对齐 4096、服务名 FNV-1a hash（`IOAcceleratorES`）；`api_version`/`min_api_version`/`driver_build` 由调用方提供。
- `yudi_turnip_version_check()` 只接受 API major 1、`api>=min`、非零 build；chip/FD/GMEM/对齐/服务名任一不符返回固定错误码（`CHIP/PROFILE/ALIGNMENT/VERSION`）。
- `yudi_turnip_handshake()` 先检查 `TURNIP` 授权与 backend 完整性，再调用 `driver_probe()`；probe 不存在返回 `NOT_RUN`，握手失败返回 `DRIVER`，成功也只置 `READY`。`NOT_RUN` 是该 handshake 对象的**终态**，不是“稍后重试”的中间态；同一对象再次握手返回 `STATE`，要重新探测必须使用新的零初始化对象并在驱动状态确实变化后重试。
- 即使握手成功，`verified` 与 `gmem_verified` **恒为 0**：本轮没有加载 Turnip、没有创建 Vulkan 设备，FD725/GMEM 也未在目标读回。

## 5. GPU → GOP 交接与双缓冲/翻页

- `YudiGopMode` 描述固件扫描输出：只接受 BGRA8888、宽高 1–16384、stride ≥ width×4 且 4 字节对齐、bytes ≥ stride×height、base/bytes 页对齐、无溢出。
- `YudiGopFrame` 描述源 surface：格式/宽高必须与 mode 一致、source_id 与 fence target 非零、页对齐、无溢出、**不得与扫描输出区间重叠**；提交时还不得与当前 front surface 重叠。
- `yudi_gop_present_open()` 只做合同准备，**enabled=0**；`yudi_gop_present_enable()` 再次检查 `PRESENT` 授权。没有 backend 返回 `NO_BACKEND`。
- `yudi_gop_present_submit()` 只写入 back slot 并调用一次 `copy`；front 不变。copy 失败立即 `FAILED+retained`，不翻页。
- `yudi_gop_present_complete()` 要求 pending sequence、status 0、observed GPU fence 非零且等于 target；成功后才交换 front/back 并递增 completed。非 0 status 是**终态**：丢弃 pending、置 retained/FAILED，不翻页、不重试、不允许 close；因此不存在无界重试，重试上限固定为 0 次。
- `yudi_gop_present_abort()` 丢弃 pending，不翻页；`close()` 在 pending 时拒绝。
- `write_count` 只在 copy 回调被调用时递增；未授权/未 enable/无 backend 时为 0。生产配置没有 backend，因此**默认写路径为 0**。
- 现有 `SweetFramebuffer.cpp` / `build-gop-legacy-display.py` 路径未修改，仍是默认 CPU/GOP 呈现。

## 6. 测试与真实结果

| 命令 | 结果 |
| --- | --- |
| `CC="python3 -m ziglang cc" bash scripts/yudi-gpu/run-stage9-tests.sh` | **PASS，rc=0**；4 个 C 套件真实编译+链接+运行，共 **441** 条 `CHECK` 断言通过 |
| `CC="python3 -m ziglang cc" python3 scripts/yudi-gpu/mutate-yudi-stage9-contract.py` | **PASS，rc=0**；20/20 **behavior-killed**，`compile_fail=0`、`survived=0`、`not_applied=0`；每条输出带 suite 与 rc |
| `python3 scripts/yudi-gpu/test-stage9-contract.py` | PASS（含 mutation 的 `cwd=work`/绝对路径/compile_fail 分栏检查、stage9 导出符号白名单） |
| `CC="/tmp/zig-cc" bash scripts/yudi-gpu/run-stage8-tests.sh` | PASS，rc=0；stage8 语义未变（stage8 runner 的 `CC` 需单命令，故用临时 `zig-cc` 包装器） |
| `CC="/tmp/zig-cc" python3 scripts/yudi-gpu/mutate-yudi-stage8-contract.py` | PASS；13/13 killed，0 survived |
| `python3 scripts/yudi-gpu/test_stage40_board_contract.py` | PASS（stage40 语义未变） |
| `python3 scripts/yudi-gpu/test-stage31-wiring-script.py` / `test-stage32-wiring-script.py` | PASS（stage31/32 语义未变） |
| `CC="python3 -m ziglang cc" bash scripts/yudi-gpu/run-stage40-board-tests.sh` | PASS，rc=0；生产无 backend 套件 `release_ready=0`、`scoped/global/stage31_eligible=0` |
| 真实 XNU 编译、arm64 交叉、IOGPU/Metal/Turnip/GOP 真机 | **NOT_RUN** |

本轮实际 host 结果：

- 四个 C 套件真实编译、链接、运行，`rc=0`；覆盖授权门、ABI 漂移、provider 缺失、`ref==0`、start 失败/关闭失败、队列非法、提交 fence 不符后的 `UNTRACKED` 终态、completion、retained、Turnip profile 错误与 `NOT_RUN` 终态、GOP 格式/尺寸/重叠/双缓冲/翻页/abort/copy 失败/非 0 status 终态。
- **S5 复核修正**：上一版 mutation 在仓库根用裸文件名编译，实际编译失败却被计为 killed，20/20 是假 PASS。本版改为 `cwd=work` + 绝对源路径；只有“编译成功且行为测试失败”才计入 killed，编译失败单列 `compile_fail` 并使脚本非 0。M13/M15/M20 改为保留变量使用的行为级变异，M11 补上 client close 失败后的 retained/拒绝提交断言。
- UBSan 生效（signed-overflow 探测 `rc=134`）；ASan 在 zig 0.16 native target 未插桩（stage40 runner 同样报告 ASan runtime unavailable），**ASan 覆盖 NOT_RUN**，不能据此声称内存安全已验证。
- `run-host-tests.sh` 已接入 `run-stage9-tests.sh` 与 `mutate-yudi-stage9-contract.py`；无编译器时两者都返回 77/NOT_RUN，而不是红或假 PASS。

## 7. 离线可证 / 需真机 / 需授权

**离线可证（host/静态已通过；不等于真机）**

- 默认 gate 为 0 时，IOGPU device/client/queue/submit、Turnip handshake、GOP open/enable/submit/complete 都在第一次后端回调前返回 `AUTH`。
- 无 provider、缺回调、ABI 漂移、start 失败、关闭失败、fence 不符、sequence 过期、frame 重叠都有固定错误码，且失败路径不翻页、不发布 handle、不伪造完成。
- `write_count` 在未授权/未 enable/无 backend 时为 0；生产配置没有默认后端，`scripts/package/dts` 三棵代码树中没有生产调用点。
- 20 个 stage9 mutant **全部编译成功且被行为测试杀死**（`compile_fail=0`），不再有编译级假 kill。
- stage8/stage40/stage31/stage32 合同测试仍 PASS；三个 eligibility 与 `release_ready` 仍为 0。

上述结论全部来自 host fake 后端与静态检查；没有任何一条构成真机证据。

**需真机（本轮全部未做）**

- 真实 IOGPU provider/user client 的发布、start/stop、共享 descriptor 与 mapping。
- 真实 Metal device/client、pipeline、drawable 与命令提交完成。
- 真实 Turnip/Mesa/metal2vulkan 加载、Vulkan device 创建与 FD725/GMEM 读回。
- 真实 GPU→GOP copy、fence 观测、翻页/latch 与面板扫描输出。
- 任何“Metal 可用 / GPU 呈现成功”的结论。

**需授权（本轮全部未执行）**

- 刷写、启动、`fastboot boot`、`set_active`、日志读取、data-reset。
- 任何真实 IOGPU/GPU/显示写，即使代码具备授权门。

## 8. 未闭合项

- 21H461 IOGPU 的运行输入（renderbox candidate、三份 `gdb-stop.json`）仍缺失；本轮没有重跑 provider/userclient/start audit。
- user client 私有结构、共享 descriptor 布局、mapping 语义、sandbox/entitlement 仍未恢复；本轮只固定报告中的公开数字与槽位。
- `_MTLDevice` 的 yudi 21H461 instance extent 没有审计证据；本轮**不硬编码** 528/600，也不动态创建子类。
- Turnip 的 `api_version`/`min_api_version` 由调用方提供；本轮没有固定 Turnip/Mesa/metal2vulkan 版本或构建标识。
- GOP 合同只覆盖 BGRA8888 与单扫描输出；没有 DPU 直扫、色彩管理、多显示、vsync/IRQ、面板时序或真实 flip/latch 证据。
- 生产 archive 已加入 stage9 源文件和 `STAGE9_PUBLIC_SYMBOLS` 导出白名单，但本沙箱没有 `xcrun`/UniXNU 树，真实 archive 的 nm 白名单检查是 **NOT_RUN**。
- `UNTRACKED` 是 fence 不符后的不可恢复终态；没有真实 IOGPU 后端，无法判断这种情况下队列是否真的前进，也没有恢复/重置路径。
- `ref==0` 按 ABI 拒绝且不 `close(0)`；provider 是否实际泄漏了一个引用无法离线判定，只能要求调用方丢弃该 provider。
- `write_count`、`READY`、`authorized` 都是合同状态，不是硬件能力或呈现成功。
- 未修改组件 pin、DTS、`board.toml`、`unixnu.lock`、`feeds.toml`、XNU patch series、stage31/32/40 接线或任何 eligibility。
