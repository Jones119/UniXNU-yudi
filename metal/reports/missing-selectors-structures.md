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

## 3.5 Adreno user-client wire 契约缺口（本轮静态检查实测）

`metal/tests/check_abi_contract.py` 直接解析 `NativeAdrenoABI.h`、`NativeAdrenoService.cpp`、`NativeAdrenoPublish.cpp`、`NativeAdrenoUserClient.cpp`，发现：

| 缺口 | 事实 | 影响 |
| --- | --- | --- |
| `SetPriority`（方法 17） | Publish 的 18 项 `table` 声明 `sizeof(NativeAdrenoAbiPriority)`，但 `inputSize`/`outputSize` 无该 case，`dispatch` 也无实现 | 前端若按 ABI 发优先级记录会被拒绝；当前 Metal 前端未使用 |
| `Note`（方法 18） | 同上，声明了 `sizeof(NativeAdrenoAbiNote)`，但没有 size case / dispatch | 诊断记录不可达；`report()` 也不会走该路径 |
| `GetDeviceInfo`（方法 15） | `NativeAdrenoService.cpp` 的直连 `table` 只有 14 项；方法 15 仅在 `NativeAdrenoPublish.cpp`/tunnel 路径可达 | 直连 selector 15 会返回 `kIOReturnUnsupported`；前端必须走 tunnel |
| `BoImport`（方法 16） | Publish 表声明输入 `NativeAdrenoAbiBoImport`、输出 `BoAllocReply`；`dispatch` 直接返回 `kIOReturnUnsupported` | 导入外部 BO 的能力是“已声明未实现”，不能计入完成度 |

检查器同时确认：方法 1..16 的 `inputSize`/`outputSize` 与 Publish 表逐项一致；14 项直连表与 ABI 的 1..14 一致；tunnel magic `0x4e544e4c` 在驱动与 fake transport 中一致。上述 4 项以 `GAP` 输出，不阻断 ABI 报告，但必须在真机前决定“实现/删除/继续标注”。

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
