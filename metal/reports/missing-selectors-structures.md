# 21H461 IOGPU 缺失 selector / structure 清单

- 工作树：`gpu-metal` @ `896d1d33`
- 对应报告：[21h461-iogpu-abi.md](file:///home/gaojie/work/UniXNU-Yudi/worktrees/gpu-metal/metal/reports/21h461-iogpu-abi.md)
- 状态含义：`契约已固定` = 槽号/大小/调用寄存器已由仓库内证据固定；`签名未知` = 只有槽位，源签名未恢复；`结构未知` = 字段/偏移未恢复；`前端已 stub` = 只在 macOS 兼容层有占位。

## 1. Provider（IOGPU，736 B / 215 entries）

槽 0..167 继承自 `IOAcceleratorES`/`IOService`，其中 0/1 是析构、7 是 `getMetaClass`，没有操作覆盖。槽 168..214 如下：

| 槽 | 声明/状态 | 说明 |
| --- | --- | --- |
| 168,169 | 签名未知 | 尾部普通虚函数；未恢复源签名 |
| 170 | 契约已固定：`IOMemoryDescriptor *abiSlot170(UInt32 *)`，纯虚 | 具体实现写 `uint32` 输出，并返回自身 `+1072` 的 descriptor |
| 171,172,173 | 签名未知 | 普通尾部 |
| 174 | 纯虚，签名未知 | 必需实现 |
| 175..188 | 签名未知 | 普通尾部 |
| 189 | 纯虚；源签名未知（header 为 `abiSlot189()`）；具体实现使用 owning task + subtype | 具体实现通过自身槽 `257` 分配 device，再调用 device 槽 `21` |
| 190,191 | 签名未知 | — |
| 192 | 契约已固定：配置回调，输出 `this+488`；纯虚，`void abiSlot192(void *)` | 具体实现写出至少 136 B，并分派自身槽 `262` |
| 193,194 | 签名未知 | — |
| 195 | 契约已固定：`bool abiSlot195(IOService *)`，纯虚 | `start` 的首个必需回调；`this=x0`、provider=`x1`、结果 `w0 bit0` |
| 196,197 | 纯虚，签名未知 | 必需实现 |
| 198,199 | 签名未知 | — |
| 200 | 纯虚，签名未知 | 必需实现 |
| 201 | 签名未知 | — |
| 202 | 纯虚，签名未知 | 必需实现 |
| 203,204 | 签名未知 | — |
| 205 | 纯虚，签名未知 | 必需实现 |
| 206..214 | 签名未知 | 普通尾部 |

**未恢复的 provider 结构**：

- `IOGPU` 私有状态 600 B 的字段布局（`originalPrivateState[600]`）。
- 槽 192 的配置输出结构：已知 4 个字段的偏移/条件，但其余字段未知（尤其 `accelName` 之后的名称/队列/中断段）。
- 槽 170 的 `shared descriptor` 具体结构与 `+1072` 字段的生命周期。
- 槽 189 的 device 对象（客户端 `+288`）与 `subtype`（`+296`）的完整布局。
- 具体 `AGXG9G` 类的 215+ 表、槽 262 与 `configureDevice` 的完整源签名；当前只确认 `virtual bool ...(IOService *)`。

## 2. User client（IOGPUDeviceUserClient，304 B / 189 entries）

| 槽 | 状态 | 说明 |
| --- | --- | --- |
| 0,1,7 | 契约已固定 | 析构与 `getMetaClass` |
| 14 | 契约已固定 | `free`；守卫 `+288,+272,+264,+216,+240` |
| 86 | 契约已固定 | `start`；要求 provider 元类为 IOGPU；失败返回 `0xe00002c9` |
| 87 | 契约已固定 | `stop` |
| 168,169 | 契约已固定为覆盖 | 签名未知 |
| 170 | 契约已固定 | 返回共享 descriptor；输出 `uint32` + descriptor |
| 171..184 | 继承 | 签名未逐项核对 |
| 185 | 契约已固定为覆盖 | 签名未知 |
| 186 | 契约已固定 | `initializeDevice`：槽 170 → 映射 → 槽 189；失败清理 |
| 187 | 契约已固定 | cleanup：释放 `+272`、`+264`，清 active 标志 |
| 188 | 仅知存在 | 签名未知 |

**未恢复的 user-client 结构**：

- `+264` shared descriptor、`+272` mapping、`+280` 输出指针、`+288` device、`+296` subtype 之外的私有字段。
- `IOGPUDeviceUserClient` 的 304 B 实例中剩余字段的类型与初始化顺序。
- 槽 170 的 `UInt32 *` 输出语义（当前仅知写 `uint32`）。
- 设备对象（IOGPUDevice，256 B / 父 `IOGPUObject` 16 B）的 256 B 布局与方法表（`check-iogpu-checkpoints.py` 记录 `0x100`，但未恢复操作槽）。

## 3. Start / 发现相关

| 项 | 状态 |
| --- | --- |
| `model` 属性 | 契约已固定：`OSData`，阈值 4094，最多 4095 B，输出含 NUL |
| `IOCoreSurfaceRoot` | 契约已固定：`nameMatching` + 无限等待 |
| 配置校验 | 契约已固定 4 个字段：`accelName`@0、`numEventChannels`@24、`waitForGPUTimeoutSeconds`@84、`maxSchedulerPriorityCount`@124 |
| 其余配置字段 | 结构未知 |
| provider 构造/start | 未执行、未验证 |
| 系统授权/sandbox/entitlements | 未验证 |

## 3.5 Adreno user-client wire 契约缺口（METAL-5）

`metal/tests/check_abi_contract.py` 直接解析 `NativeAdrenoABI.h`、`NativeAdrenoService.cpp`、`NativeAdrenoPublish.cpp`、`NativeAdrenoUserClient.cpp`，并核对实际调用链。**“Publish 表有条目”只证明 selector 的输入/输出记录大小被声明，不等于该路径有实现。** 截至本轮读取的共享 `Adreno740` HEAD `2962e28`（这四个文件无工作树修改），实际行为如下。

### 3.5.1 逐项行为、影响与阻塞结论

阻塞口径：

- **E1/E2 离线**：ABI 报告、静态断言、fake transport、chip profile、arm64 probe。
- **stage31+ 执行探针**：计划中的 GMU/HFI/ZAP/CP/fence 与提交执行验证；目前没有 stage31+ 真机日志。
- **真实提交/呈现**：Turnip 初始化与 BO/IB 提交、fence 完成、IOSurface/外部内存、Metal drawable 与显示交接。

| GAP | 实际行为与可达路径 | 方法/选择器 | 阻塞当前 E1/E2？ | 阻塞 stage31+ 执行探针？ | 阻塞未来真实提交/呈现？ |
| --- | --- | --- | --- | --- | --- |
| `SetPriority`（17） | AGX `runTimed` 在 `runCore` 之前拦截：校验 `foreground/background<=5`，调用 `core_->setPriority`；后者额外拒绝 `foreground==3`，保存两值并记录 `native_adreno_prio_log`，`submitPriority()` 据此选 ring。**仅 AGX/tunnel 路径**。`NativeAdrenoUserClient::inputSize/outputSize/dispatch` 无 17；mailbox 直接调 `runCore`，`NativeAdrenoGpuClient` 走 `core_->dispatch`，二者会得到 `kIOReturnUnsupported`。 | ABI 17；AGX publish 表第 17 项；tunnel `{NTNL,17}`；Turnip `tu_darwin_set_priority` → `dw_call(17)`；Metal 前端 `-[NBCommandQueue setGPUPriority:]` / `setBackgroundGPUPriority:`。不是 IOGPU 原生产 provider selector。 | **否**。离线报告不依赖优先级，静态检查只要求如实标注。 | **通常否**。单连接/单 ring 的 CP/fence 探针可用默认优先级；若 stage31+ 明确验证优先级切换/前后台 ring 选择，则该项成为该子项的阻塞。 | **否（基本提交/呈现），但阻塞优先级/多 ring 验收**。普通 submit 不等待 17；但前端在 `nbForwardPriority` 失败时返回 `NO` 并回滚本次优先级，不能把 setter 失败当成“已设置”。没有它，前台/后台 ring 选择保持默认，也不能声称 Metal 队列优先级生效。 |
| `Note`（18） | AGX `runTimed` 在 `runCore` 前处理：只接受 kind 1（pass）/2（pipeline）、`count<=30`、无输出；首次调用分配 512 行/类的日志，写入 count/pid/words，供 board export 的 G/L 行读取。**仅 AGX/tunnel 路径**；核心 size/dispatch 无 18，mailbox/直连 `NativeAdrenoGpuClient` 不可达。 | ABI 18；AGX publish 表第 18 项；tunnel `{NTNL,18}`；Turnip `tu_darwin_note` → `dw_call(18)`；`turnip-frame-diagnostics.patch` / `turnip-gmem-mutable-swap.patch` 的 pass/pipeline 记录。 | **否**。 | **否**。只影响诊断内容，不影响 CP/fence 执行；但会削弱 stage31+ 的 pass/pipeline 证据。 | **否（功能本身），阻塞“前端 pass/pipeline 诊断齐全”这一验收项**。Note 失败被诊断路径忽略，不阻塞 submit；没有它仍可提交/呈现，但无法从 board export 取得这些细粒度记录。 |
| `GetDeviceInfo`（15） | 核心 `inputSize/outputSize/dispatch/deviceInfo` 已实现：要求已 open 且 board 已 `attachDeviceInfo`，返回 64 B；若 client window 存在，用 `window_start_/window_bytes_` 覆盖 `va_start/va_size`。AGX publish 表第 15 项和 tunnel 可达。**`NativeAdrenoService.cpp` 的独立 `NativeAdrenoGpuClient` 表只有 14 项**，selector 15 在进入 action 前即被拒。 | ABI 15；AGX publish 第 15 项；tunnel `{NTNL,15}`；Turnip `dw_open_connection` 在 Query 后立即调用。直连 service `NativeAdrenoGpuService` 的 selector 15 不可用。 | **否**；fake transport 已覆盖 64 B 记录，但 fake 中的 yudi 值不是 board 真值。 | **否（若走 AGX/tunnel 或核心测试）**；若 stage31+ 探针设计为直接对 `NativeAdrenoGpuService` 发 selector 15，则必须先补表或改走核心/AGX。 | **是，阻塞 Turnip 初始化，从而阻塞真实提交/呈现**。`dw_open_connection` 把 Query 或 GetDeviceInfo 失败都视为 `VK_ERROR_INITIALIZATION_FAILED`；没有 chip/GMEM/UBWC/VA 事实，Turnip 不能完成 `tu_physical_device_init`。在 yudi 上还必须由 board 提供真值；“方法可达”不等于“值正确”。 |
| `BoImport`（16） | AGX `runTimed` 特判并调用 `core_->importBo(request,current_task(),reply)`：校验地址/页对齐/大小，pin 调用任务页面，成功后 handle 可再 `BoMap`；导入 BO 不允许 `BoCpuMap`。**但 `NativeAdrenoUserClient::dispatch` 的 case 16 显式返回 `kIOReturnUnsupported`**，且 size 表虽有 16，mailbox/直连 `NativeAdrenoGpuClient` 仍在 dispatch 处失败。Query 当前总是声明 `NativeAdrenoParamsHostImport`，与核心 dispatch 的能力不一致。 | ABI 16；AGX publish 第 16 项；tunnel `{NTNL,16}`；Turnip `darwin_bo_init_host`（`VK_EXT_external_memory_host` / IOSurface 外部内存导入）。直连 `NativeAdrenoGpuClient`、mailbox 不可用。 | **否**。 | **否（普通自有 BO 的 CP/fence 探针）**；若 stage31+ 要验证外部内存/IOSurface 导入，则阻塞该子项。 | **不阻塞纯内部 BO 的最小提交/离屏 pipeline；阻塞依赖外部内存导入的呈现/IOSurface 路径**。`has_host_import` 由 Query flag 宣称，应用请求 external host memory 时会走到 16；若实际连接路径不支持，会得到 `VK_ERROR_INVALID_EXTERNAL_HANDLE`。正常 Metal drawable/IOSurface 互操作是否一定经过该路径，需用真实前端日志确认，不能推断为所有呈现的硬前置。 |

### 3.5.2 建议顺序

1. **先补事实，不先扩功能**：在真实目标/board 上确认 `attachDeviceInfo` 已提供 yudi 的 `chip_id/gmem_base/uche_trap_base/va_start/va_size/highest_bank_bit/ubwc_*`，并验证 AGX/tunnel 的 15 可达。这是 Turnip 初始化的硬前置。
2. **统一能力声明与路径**：决定 `NativeAdrenoParamsHostImport` 是否按连接路径/核心实现回答；若保留 mailbox/直连 16 的“不支持”，Query 不应无条件宣称 host import。随后再决定是否把 17/18/16 的 wrapper 逻辑下沉到 `NativeAdrenoUserClient::dispatch`（新增统一核心 case + size），或明确文档化为 AGX-only。
3. **补主机回归**：在 `NativeAdreno740` 自己的测试中分别覆盖 AGX wrapper、mailbox `runCore`、`NativeAdrenoGpuClient` 三条路径；当前 fake transport 只验证“fake 支持的 ABI 记录”，不能证明这三条真实内核路径。
4. **优先级最后做硬件验证**：在 CP/fence 已稳定后，用 17 验证前后台 role → ring 选择；不要在首个执行探针里同时引入优先级变量。
5. **Note 随诊断一起验证**：在 stage31+ 日志验收中增加 G/L 行存在性与 kind/count 检查；它是可观测性增强，不是执行前置。

检查器同时确认：方法 1..16 的 `inputSize/outputSize` 与 Publish 表逐项一致；14 项直连表与 ABI 的 1..14 一致；tunnel magic `0x4e544e4c` 在驱动与 fake transport 中一致。上述 4 项以 `GAP` 输出；它们不是“四个都未实现”，也不是“四个都已可用”。

## 4. Metal 前端缺失 selector（macOS 兼容层已有 stub 的部分）

`drivers/AdrenoMetal/IOGPUMetalDeviceShim.h` 已为下列 selector 提供 stub 或值；它们仍是 21H461/iOS 前端需要核对或补实现的缺口：

| 对象 | selector | 现状 |
| --- | --- | --- |
| device | `_setAcceleratorService:` | shim 保存 service；iOS 侧需确认 ivar/生命周期 |
| device | `acceleratorPort` | shim 返回全局 port；iOS 侧是 `_MTLDevice` 的 0 |
| device | `_setDeviceWrapper:` / `_deviceWrapper` | shim 弱引用；iOS 侧未验证 |
| device | `isBuiltIn`、`supportPriorityBand`、`supportsBackgroundAppRole`、`isSlotted`、`supportsResourceDetachBacking`、`supportsVertexAmplification`、`supportsVertexAmplificationCount:` | stub/固定值；需按 21H461 IOGPU 真实回答核对 |
| device | `maxTransferRate`、`location`、`locationNumber`、`peerGroupID`、`peerIndex`、`peerCount`、`dedicatedMemorySize`、`hwResourcePoolCount`、`cmdBufArgsSize` | stub/固定值 |
| device | `kickCleanupQueue`、`updateGPUSelectionProperties`、`updateResourcePoolPurgeability` | no-op |
| device | `gpuCoreCount` | 固定 8；MPS 可读，但不是硬件证明 |
| queue | `getGPUPriority`、`getBackgroundGPUPriority`、`setGPUPriority:`、`setGPUPriority:offset:`、`_setGPUPriority:backgroundPriority:` | 关联对象保存；需与内核 `NativeAdrenoAbiPriority` 对齐 |
| command buffer | `userDictionary` | 关联对象；MPS 依赖 |
| function | `bitCodeHash` | 名称+序号 SHA-256；非真实 stitched library |
| 其他 | `resolveStub` 对 IOGPU 参考类存在但未实现的 selector 返回 0 并只打印一次 | 这是“缺失 selector 调查器”，不是功能实现 |

## 5. Turnip / metal2vulkan 侧未验证结构

- `VkPhysicalDeviceProperties` / `VkPhysicalDeviceMemoryProperties` 的 yudi 取值（GMEM 2 MiB、highest bank bit 16、UBWC 4.0、FD725）未在目标上读回。
- `tu_knl` Darwin 后端的 `TU_DARWIN_SERVICE=IOAcceleratorES` 发现契约未在 21H461 上运行。
- `VK_EXT_metal_objects` / IOSurface 导入路径未与 IOGPU 的 shared descriptor 结构对齐验证。
- `NativeAdrenoAbiDeviceInfo`（64 B）的 `gmem_base`、`uche_trap_base`、`va_start/va_size` 在 yudi 上未由 board 代码给出真值。

## 6. 建议的下一步（按成本）

1. 找回 §5 的 candidate/gdb 输入并重跑五个 audit，确认 736/215、304/189 与槽集合未漂移。
2. 只补 `shared descriptor`、`device object`、配置输出三个结构的字段级证据；不要先实现 Metal。
3. 在 fake transport 上保持现有 ABI（本工作树 `metal/tests` 已覆盖）；真机前先让 board 给出 `NativeAdrenoAbiDeviceInfo` 的 yudi 真值。
4. 前端 stub 清单与真实 IOGPU 回答逐项对照，任何非零/非布尔的“猜测值”必须删除或标为未验证。
