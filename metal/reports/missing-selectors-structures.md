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

### 3.5.2 Query `NativeAdrenoParamsHostImport` 专项复核（2026-12-13，未修复）

**结论：未修改 Query，也未修改 `AdrenoMetal` 组件。** 固定源码能证明“当前标志是无条件的、与核心 dispatch 的 16 不一致”，但不能唯一确定它应当表示“核心具备导入实现”“当前连接可导入”还是“当前进程/任务允许导入”。因此不能安全地把它改成某个路径相关布尔值。

证据固定如下：

| 项 | 源码位置（共享 `Adreno740` @ `2962e289c9690aeb668072c170679e6fb28bf8de`；`components.toml` 同 pin） | 实测/阅读结论 |
| --- | --- | --- |
| 标志语义 | `NativeAdrenoABI.h:40,44`；SHA-256 `d1c8a27d…` | `NativeAdrenoParamsHostImport=1`，注释为“BoImport pins the caller's own pages (an IOSurface's) as a BO”。即它承诺的是 **BoImport 行为**，不是泛化的“系统有 IOMMU”。 |
| Query 实现 | `NativeAdrenoUserClient.cpp:204-213`；SHA-256 `5369e5ed…` | 每次 `query()` 都直接 `params->flags=NativeAdrenoParamsHostImport|…`，没有连接类型、`current_task()`、`vm_` 或 wrapper 能力判断。 |
| 核心 16 | `NativeAdrenoUserClient.cpp:570-571,595-597` | `inputSize/outputSize` 认识 16，记录大小检查可通过；随后 `case BoImport: status=kIOReturnUnsupported`。所以“size 已声明”不能推出“dispatch 可用”。 |
| 真正的导入实现 | `NativeAdrenoUserClient.cpp:276-305` | `importBo(request, task, reply)` 会校验、调用 `NativeAdrenoMemory::importTask` 并发布 handle；它是独立公有方法，**不经过 `dispatch(16)`**。`tests/test_userclient.cpp:242-265` 同时证明：直接调 `importBo` 成功，而 `dispatch(16)` 返回 `kIOReturnUnsupported`。 |
| AGX/tunnel | `NativeAdrenoPublish.cpp:1089-1106,1144-1158`；SHA-256 `03067df6…` | AGX `runTimed` 在 `runCore` 前特判 16，使用 `current_task()` 调 `core_->importBo`；`NativeAdrenoGpuPublished` 的 type `0x4147` 客户端可经直接 selector 或 `{NTNL,16}` tunnel 到达。**这条路径支持 BoImport**，但仍受 `live_`、参数、pin 页面和资源限制。 |
| mailbox | `NativeAdrenoPublish.cpp:514-521` | mailbox 直接调用 `runCore`，绕过 AGX `runTimed` 的 16 特判，因此落到核心 `dispatch(16)` 的 unsupported。**mailbox 路径不支持**。 |
| 独立 `NativeAdrenoGpuClient` | `NativeAdrenoService.cpp:598-608,615-630`；SHA-256 `7eae4570…` | 只有 1..14 的 dispatch 表；selector 16 在 `externalMethod` 的范围检查处即 `kIOReturnUnsupported`，不会进入 action，也没有 tunnel 解析。**该路径不支持 16；其 Query 也调用同一个 `NativeAdrenoUserClient::query()` 实现**（不是与 AGX 共用同一个 client 对象）。 |
| host simulation | `tests/hostsim/host_gpu_service.cpp:141-151` | 与 AGX wrapper 类似，在 `client.dispatch` 之前特判 16 并调 `importBo`；这不是 `NativeAdrenoGpuClient` 直连路径的证据。 |
| Turnip 消费方 | `UniXNU/patches/mesa/turnip-darwin-kmd.patch:494-504,1166-1187,1869`；SHA-256 `300a6be0…` | Query 后读取 flags，`device->has_host_import` 直接来自该位，并决定 `EXT_external_memory_host` 与 `darwin_bo_init_host`。若误报 1，设备会宣称支持扩展，实际导入失败；若误报 0，即使 AGX 可导入也会关闭该扩展。 |
| `AdrenoMetal` 固定组件 | `components/AdrenoMetal` @ `2b49dd4`（本轮开始时）；`git grep HostImport/BoImport HEAD` | 只有 `tests/fake_transport_test.cpp` 的 fake kernel 引用 16；**没有 Query 实现、没有连接路径选择逻辑**。真正的 Query 在共享 `Adreno740`，Turnip 消费逻辑在 `UniXNU/patches/mesa`。 |

由此得到两个可确定的结论：

1. **当前无条件置位过宽**：对 mailbox 和 `NativeAdrenoGpuClient`，Query 会承诺一个该入口实际不能执行的方法。
2. **不能只在 `NativeAdrenoUserClient::query()` 里写 `false`**：AGX/tunnel 与 hostsim 明明在 `dispatch` 外实现了 16；统一清零会让可用的 AGX/Turnip 路径错误关闭 `EXT_external_memory_host`。也不能写 `true` 后让所有入口继续报 unsupported。

待 `Adreno740`/集成 owner 明确的问题：

- `NativeAdrenoParamsHostImport` 的契约究竟是“核心 `dispatch(16)` 可用”“当前外部方法入口可用”，还是“该 client 已绑定调用任务且底层 `importTask` 可用”？
- `query()` 是否允许知道入口类别（AGX wrapper / mailbox / 独立 service / hostsim）？若不允许，应由各 wrapper 在 Query 回复上覆盖能力位，还是把 16 的实现下沉到核心 `dispatch` 后再统一置位？
- 独立 `NativeAdrenoGpuService` 是否仍是受支持的生产入口？若是，它还缺 15/16/17/18 的表项与 tunnel；若不是，应明确标注为旧/诊断入口，避免拿它的 Query 能力做产品判断。
- `current_task()` 与 `owningTask` 的生命周期/权限是否等价；导入是否还需按进程、VM 或 IOMMU 能力进一步门控。
- Query 是否应区分“编译期支持”和“本次调用可导入”（例如 pin 失败、内存压力、地址空间未建立）。当前标志显然不是逐次资源结果。

在这些问题确定前，本轮不增加“支持/不支持 BoImport”的 fake 标志测试来冒充真实路径契约：fake 可以验证任意假设，但不能证明上述哪一种语义是正确的。

#### Owner 决策单（OPEN）：Query 上下文与 A/B 语义

**有界调查结论**：`NativeAdrenoUserClient::query()` 本身**不能**获得当前入口路径。它只接收输出指针；类中没有 task、connection、wrapper 回指或入口类型字段。`dispatch()` 也只有 method/input/output/clock。`NativeAdrenoUserClient.h:131-133` 明确写着：`importBo` 只能由 IOKit wrapper 携带 calling task 调用，`dispatch()` 因没有 task 而拒绝，kernel mailbox 不能导入。

但**外层调用者有上下文**，所以不是“整个驱动都无法区分”：

| 层 | 可获得的上下文 | 位置 |
| --- | --- | --- |
| 核心 `query()/dispatch()` | 无 task、无入口类别；只有核心对象状态 | `NativeAdrenoUserClient.cpp:204-213,570-607`；`NativeAdrenoUserClient.h:55-83,116,149-150` |
| AGX `AGXDeviceUserClient` | `this`、`live_`、`handoffOnly_`、`kernel_`、`core_`；`runTimed` 能区分自己与直接调用 `runCore` 的 mailbox；direct selector 和 tunnel 在进入 `runTimed` 后不再区分，但二者对 16 的支持相同 | `NativeAdrenoPublish.cpp:455-481,981-996,1016,1089-1107,1144-1158` |
| mailbox | 持有 owner 并直接调用 `runCore`，无 `runTimed` 的 16 特判 | `NativeAdrenoPublish.cpp:514-521` |
| `NativeAdrenoGpuClient` | `task_`（由 `initWithTask` 保存）、`core_`、selector；但 `task_` 当前没有用于 import，且外部表只有 1..14 | `NativeAdrenoService.cpp:557-581,598-630` |
| hostsim | 在 `client.dispatch` 外特判 16 并调用 `importBo` | `tests/hostsim/host_gpu_service.cpp:141-151` |

因此，若要求**只修改共享 `NativeAdrenoUserClient::query()` 就让它知道入口**，答案是否定的；必须给核心增加入口/task 状态或修改调用签名。若允许在各 wrapper 覆盖 Query 回复，则可以在不实现完整 BoImport 的前提下做到如实报告。

**语义 A：`HostImport` = “核心 `dispatch(16)` 能力”**

- 则当前所有经核心 `query()` 的回答都错误地置位，因为 `dispatch(16)` 对所有调用都显式 `kIOReturnUnsupported`；AGX wrapper 在 `runTimed` 中的额外实现不能算作核心 dispatch 能力。
- 最小修正：在核心实现真正的 `dispatch(16)` 前，由 `query()` 清除该位。若 AGX/Turnip 仍需外部内存，则必须同时让 `dispatch(16)` 可用：在 mount/open 时向核心绑定一个 opaque calling-task（或扩展 dispatch 参数），case 16 复用现有 `importBo`；无 task 的 mailbox 仍拒绝。这个方案会把 task 策略带入原本设计为 host-only 的核心，改动面较大。
- 影响：Query（1）的 flags、BoImport（16）、Turnip `has_host_import` / `EXT_external_memory_host` / `darwin_bo_init_host`；不涉及 IOGPU 原生 selector。
- 测试：核心 `query` 与 `dispatch(16)`；有/无 task 绑定；AGX direct/tunnel；mailbox；独立 `NativeAdrenoGpuClient`；fake transport 的 supported/unsupported 两种 profile。

**语义 B：`HostImport` = “当前外部方法连接可为其 calling task 执行 BoImport”（推荐）**

- 该位描述**当前入口能力**，不是核心 `dispatch` 能力，也不是所有进程/资源都必然成功的保证。这与 `NativeAdrenoUserClient.h:131-133` 的现有注释一致：task-bearing IOKit wrapper 与 taskless mailbox 本来就是不同能力路径。
- 最小修正（需 owner 批准后实施，本轮未改）：
  1. 核心 `query()` 不再无条件置 `HostImport`，默认回答核心可独立保证的 flags；
  2. AGX `runTimed` 在成功的 Query 回复上按 `live_`/连接类型显式置位；direct selector 与 `{NTNL,1}` tunnel 都经过这里，无需区分二者；handoff-only/未 mount 连接不会走到成功 Query；kernel client 是否允许导入需 owner 单独确认，不能默认放行；
  3. `NativeAdrenoGpuClient` 保持清零，直到它的 wrapper 增加 selector 16 + `importBo(..., task_, ...)`；或者由 owner 决定限制/停用该旧入口，避免继续发布误导能力；
  4. mailbox 直接 `runCore`，因此保持清零；hostsim 若要模拟 AGX 的导入包装层，应在自己的 Query 包装中显式置位。
- 影响：同样是 Query（1）flags 与 16；Turnip 在 AGX/tunnel 上继续声明 `EXT_external_memory_host`，在 direct/mailbox 上正确关闭；Metal 前端没有新增 selector。若 owner 还想同时表达“核心 dispatch 能力”，应新增独立 flag 或升级 ABI version，不要复用同一位。
- 测试：`NativeAdreno740` host 测试分别覆盖 AGX wrapper、mailbox `runCore`、`NativeAdrenoGpuClient`、hostsim；核心 Query 默认不置位；AGX Query 置位且随后 16 可导入；direct/mailbox Query 不置位且 16 被拒。`AdrenoMetal` fake/前端测试增加“支持入口/不支持入口”两组 Query profile，只验证能力位与拒绝路径，不伪造完整 IOSurface 导入。

**推荐：采用 B（2026-12-16 复核后收敛）。** 新核对的调用链进一步支持“连接能力”而不是“核心 dispatch 能力”：

- `current_task()` 只在外部方法的调用上下文有意义；AGX wrapper 在 16 的现有实现中已用它取得 calling task。核心 `dispatch()` 没有 task，`NativeAdrenoUserClient.h:131-133` 也明确该路径不能 import。
- `vm_` 在 `open()` 后可用，`mapBo()` 用它把已导入的 memory 映射到 GPU；但 `importBo()` 本身只调用 `NativeAdrenoMemory::importTask` pin 住调用者页面并发布 BO，**不做 GPU 映射、提交或执行**。`importTask`（`NativeAdrenoMemory.cpp:361-389`）要求非空 task、页对齐地址/大小和成功的 `prepare()`；只读页还有降级为 read-only pin 的分支。
- Query 在 core open 后才成功，因此 AGX Query 后置处理可以安全读取 `live_`/连接状态；不需要在核心猜测 task 或 VM 状态。
- Turnip 的 `dw_open_connection` 在 Query 后只把该位用于 `has_host_import`，后者只控制 `EXT_external_memory_host` 和后续 `darwin_bo_init_host`；它不是“GPU 已能提交”或“IOSurface 已导入”的证据。

**唯一需要跨 owner 确认的问题**：是否批准把 `NativeAdrenoParamsHostImport` 正式定义为 **B：当前外部方法连接可为其 calling task 执行 BoImport**，并由 AGX wrapper 在 Query 回复中置位、核心/mailbox/独立 service 默认清零？这一个问题同时决定旧 `NativeAdrenoGpuClient` 是保持清零还是后续补 wrapper；不需要再在 A/B 的多种解释之间扩散讨论。

**最小运行时证据（仅在 owner 对 AGX 可达性有争议时需要；本轮不采集、不操作设备）**：同一授权会话中，经真实 AGX/tunnel 连接执行 Query 并记录 flags，再用一对页对齐的自有页面执行 16 + BoMap；另一连接走 mailbox/直连，记录 Query 清零与 16 拒绝。该证据最多证明“该连接的页面 pin/映射可达”，**不证明 IOSurface 互操作、GPU 执行、Metal 渲染或呈现**。

**B 获批后的最小修复边界（本轮未实施）**：

1. `UniXNU/Adreno740`（共享组件，独立 worktree）：
   - `NativeAdrenoUserClient.cpp:204-213`：核心 `query()` 默认不清空其他 flags，但不再无条件加入 `HostImport`；
   - `NativeAdrenoPublish.cpp:1016-1107`：AGX `runTimed` 在 `runCore` 成功处理 Query 后，仅对具备 task-bearing 16 wrapper 的连接置位；direct selector 与 tunnel 都经过这里，无需区分；kernel client 需按 owner 决定是否排除；
   - `NativeAdrenoService.cpp:598-630`：本轮不扩大实现，`NativeAdrenoGpuClient` 保持核心默认清零；若要支持，另加 selector 16 并用 `task_` 调 `importBo`，不能只改 flag；
   - `tests/test_userclient.cpp:247` 当前期待核心 Query 置位，需随新契约改为“核心默认不置位”，并把“AGX wrapper Query 置位且 16 可调”的测试放到 wrapper/hostsim 层。
2. `UniXNU/patches/mesa/turnip-darwin-kmd.patch`：预期无需改动；继续消费同一 flag，但报告不得把 `has_host_import` 当作已验证的 IOSurface/呈现能力。
3. `AdrenoMetal` 组件：生产代码与 pin 预期无需改动；如需要，仅在组件测试中增加“AGX-like 支持 / core-direct 不支持”两组 fake Query profile。该 fake 只验证标志和拒绝路径，不实现真实 IOSurface。
4. 集成：`components.toml` 的 `Adreno740` 新 pin 由集成会话/组件 owner 更新；本线不修改共享组件或 pin。

**状态：技术调查完成，推荐 B；等待上述唯一 owner 批准，代码修复保持未实施/OPEN。** 本轮未修改 Query、未修改 `Adreno740`、未修改 `AdrenoMetal` 组件或其 pin/patch。

### 3.5.3 建议顺序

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
