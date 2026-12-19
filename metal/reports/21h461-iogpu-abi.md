# 21H461 IOGPU provider / user-client / start ABI 报告

- 任务线：S3 Metal/IOGPU
- 工作树：`/home/gaojie/work/UniXNU-Yudi/worktrees/gpu-metal`
- 基线：`gpu-metal` @ `896d1d331e3633a1443ba07056793a9281184185`（历史引用；`route30-baseline` 已退役）；当前复核基线：`main @ 45d8d67d32c8f57dd6426069c3620170c299bdef`。`896d1d33…` 的完整哈希来自仓库内 `scripts/yudi_icc_census_decode.py` 的 `topology_archive_commit` 与 `reused_decoder` 记录（前缀加上下文匹配）；本轮**未在 `gpu-metal` 工作树直接核验**该完整哈希。
- 日期：2026-12-13
- 范围：iPadOS 17.7.11 / 21H461，`com.apple.iokit.IOGPUFamily`；不包含 Metal 前端、Turnip 或硬件执行成功声明。

## 0. 证据等级

| 等级 | 含义 | 本报告中的使用 |
| --- | --- | --- |
| E1 | 仓库内已提交的派生结果或可执行断言 | `scripts/data/ioaccelerator-base-abi.json`、`drivers/AdrenoMetal/Original*.h`、`scripts/audit-target-iogpu-*.py` |
| E2 | 以前运行时采集的 gdb 证据 | `runtime_parent_evidence_sha256`、类构造与 vtable 断言；原始 JSON 当前不在本工作树 |
| E3 | 本工作树可重新读取的输入 | 没有可复现的 renderbox candidate / `gdb-stop.json`，因此本轮**没有重跑** provider/user-client/start 三个 audit |
| E4 | 硬件执行 | 无。本文任何“provider start / client start / device publication”均为契约推导，不是已执行 |

结论先行：**这些数字是 21H461 静态/既往运行时契约，不是 yudi 上已启动的 IOGPU 实例。** 内核是否能执行 IB 不影响本报告；反过来，本报告也不能证明 GPU 可用。

## 1. Provider（IOGPU）

| 项 | 值 | 来源 |
| --- | --- | --- |
| 实例大小 | 736 B（`0x2e0`） | `drivers/AdrenoMetal/OriginalGPUProviderABI.h` 的 `static_assert(sizeof(IOGPU)==736)`；`audit-target-iogpu-provider.py` 断言 `args[3]==736` |
| vtable 条目 | 215 | `audit-target-iogpu-provider.py`：`count==215` |
| 父类 | `IOAcceleratorES`，136 B / 168 entries；元类 `0xfffffff006aeb688`、vptr `0xfffffff005d439a0` | `scripts/data/ioaccelerator-base-abi.json`；`check-iogpu-checkpoints.py` 把该元类作为 IOGPU 的 parent 传入 |
| 祖父类 | `IOService` | 同上 |
| 纯虚槽 | `170,174,189,192,195,196,197,200,202,205` | `audit-target-iogpu-provider.py` 的 `pure==[...]` |
| 有实现覆盖的槽 | `14,81,82,86,87,111,141` | 同上 |
| `start` | 槽 `86`；`stop` 槽 `87` | 同上 |
| `newUserClient` | 槽 `141` | 同上 |
| 首个必需回调 | 槽 `195`，`this=x0`，provider=`x1`，结果=`w0 bit0`；`start` 先检查它再继续 | 同上 |
| 抽象工厂 | `OSMetaClass::alloc` 返回 NULL；不得强行分配抽象 IOGPU | 同上 |
| IOGPU 元类 / vptr | 本工作树未记录（provider audit 的 `runtime` 输入缺失）；不要拿父类 `0xfffffff006aeb688`/`0xfffffff005d439a0` 冒充 | `original-iogpu-provider-abi.json` 缺失 |

`IOGPU` 的私有状态为 `originalPrivateState[600]`（`OriginalGPUProviderABI.h`）。头部只声明了尾部 168..214 的占位签名；**没有恢复任何私有 tail 源签名**，也没有用零填充或复制 Apple 能力来“实现”它们。

## 2. User client（IOGPUDeviceUserClient）

| 项 | 值 | 来源 |
| --- | --- | --- |
| 实例大小 | 304 B（`0x130`） | `audit-target-iogpu-userclient.py` 的 `args[3]==304`；`check-iogpu-checkpoints.py` 记录 `userclient 0x130` |
| 父类 | `IOUserClient`，216 B（`0xd8`） | 同上，`parent[32]==216` |
| vtable 条目 | 189 | `count==189` |
| 操作覆盖槽 | `14,86,87,168,169,172,185` | `differences==[0,1,7,14,86,87,168,169,172,185]` |
| 额外虚槽 | `186,187,188` | `extra_virtual_entries` |
| 必需 provider 元类 | `IOGPU`（不是任意 `IOService`） | `start` 在 `+40` 读取 provider 元类并与 IOGPU 元类比较 |
| `start` | 槽 `86`；必须先成功，之后才把 client 发布给调用者；失败返回原始 `0xe00002c9` | `check-original-gpu-client-contract` 断言 |
| `free` | 槽 `14`；在清理前依次守卫 `+288,+272,+264,+216,+240` 的未初始化私有指针 | `audit-target-iogpu-userclient.py` 的 `guards==[288,272,264,216,240]` |
| 客户端子类型 | `+296`（`scalar subtype`），由 open type 高 16 位传入 | `audit-target-iogpu-client-contract.py` |
| 设备对象 | `+288` | 同上 |
| 共享 descriptor | `+264`；槽 `170` 返回，输出参数 `+280` | 同上 |
| 映射 | `+272`；`IOMemoryDescriptor::createMappingInTask(task, 0, 0x04001001, 0, 0, 0)` | 同上 |
| 打开类型 | 低 16 位 `1` 表示客户端；高 16 位为 subtype | `audit-target-iogpu-client-contract.py` 的 factory 断言 |
| `newUserClient` | 槽 `141` 的 `newUserClient` 工厂；输出对象在 `start` 成功后才写回 | 同上 |

## 3. Start / 发现契约

| 项 | 契约 | 来源 |
| --- | --- | --- |
| 模型属性 | `IOGPU::start` 读取 `model`（`OSData`），长度上限 4094，超过 4095 B 时截断并补 NUL | `audit-target-iogpu-start-contract.py` |
| IOSurface 依赖 | `IOService::nameMatching("IOCoreSurfaceRoot", NULL)`；`waitForMatchingService(..., UINT64_MAX)` | 同上 |
| 必需配置回调 | 槽 `192`，输出指针 `this+488` | 同上 |
| 配置字段 | `accelName` @0（8 B，非空）、`numEventChannels` @24（4 B，非零）、`waitForGPUTimeoutSeconds` @84（4 B，非零）、`maxSchedulerPriorityCount` @124（4 B，≤8） | 同上 |
| 具体厂商类 | `AGXG9G` 的 personality 类链可追到原 IOGPU；其配置体写出至少 136 B，并再分派自身槽 `262` | 同上（仅 source analysis） |
| WorkLoop | `start` 实际分配 `IOWorkLoop` | 同上 |
| 配置字符串 | `interrupts`、`interrupts-valid`、`RGXRegs`、`FenderRegs` | 同上 |

**未完成**：私有配置结构体布局、`configureDevice` 的完整源签名（当前只确认为 `virtual bool ...(IOService *)`）、provider 构造/start 的真实运行、普通系统授权与设备发布。

## 4. 与 Metal 前端的关系

AdrenoMetal 前端通过原始发现路径进入：

1. `IOAcceleratorES` 服务匹配（`scripts/audit-target-metal-discovery.py`）。
2. `MetalPluginName` / `MetalPluginClassName` → `NSBundle` → principal class → `initWithAcceleratorPort:`（`NativeAdrenoMetalPlugin.mm`）。
3. 插件在默认阶段先跑 `NativeAdrenoUserTest.h` 的用户态 GPU 测试；发布阶段才返回原生 Metal 设备。
4. Turnip 通过 `TU_DARWIN_SERVICE=IOAcceleratorES` 选择 Darwin 后端（`NativeTurnipSmoke.h:434`）。

因此本 ABI 报告的 736/215、304/189、槽 195 与槽 170/189 是前端/provider 对接的最小契约；它们不能替代 `libvulkan_freedreno.dylib` 的 FD725 profile 验证或真实 pipeline。

## 5. 复现命令（需要被找回的输入）

以下命令在原始证据齐备时应产生三个 JSON；本工作树**缺少** `build/xnu-prelink/native-owner-renderbox-presentation-candidate.macho/.json`、`build/darwinboot-owner-hvf-iogpu-gpu-class/gdb-stop.json`、`build/darwinboot-owner-hvf-iogpu-userclient-class/gdb-stop.json`、`build/darwinboot-owner-hvf-iogpu-start-contract/gdb-stop.json`，所以本轮未运行：

```sh
cd /home/gaojie/work/UniXNU-Yudi/UniXNU
python3 scripts/audit-target-accelerator-base.py
python3 scripts/audit-target-iogpu-provider.py
python3 scripts/audit-target-iogpu-userclient.py
python3 scripts/audit-target-iogpu-start-contract.py
python3 scripts/audit-target-iogpu-client-contract.py
```

期望输出：`build/gpu-analysis/ioaccelerator-base-abi.json`、`original-iogpu-provider-abi.json`、`original-iogpu-userclient-abi.json`、`original-iogpu-start-contract.json`、`original-iogpu-client-contract.json`。

本工作树内可读的替代输入：

- `/home/gaojie/work/out/ipsw/21H461/kernelcache.decompressed`（46,415,872 B）包含 `com.apple.iokit.IOGPUFamily`，但其 `__TEXT_EXEC` SHA-256 为 `3b8fa703272202809c20a447b201ea921edcf97702f463f860be75d398f3a950`，**不等于**记录值 `d372b021ff816aaf6f2e3ca991d0f88d2322af0e06e6bb739740f5d6d5f23b35`，说明它是同一 21H461 的另一个设备变体，不能冒充 yudi 证据。仅供后续独立复核，不写入报告数字。
- `scripts/data/ioaccelerator-base-abi.json` 与 `drivers/AdrenoMetal/Original*.h` 是本轮 E1 数字的直接来源。

## 6. 非声明

- 没有创建 IOGPU provider 实例、user client 实例、Metal device 或桌面。
- 没有执行 IB、GMU/HFI、ZAP、CP、fence 或 SMMU 配置。
- 没有把 `scripts/audit-target-iogpu-*.py` 的断言当成运行时观测；它们的运行时输入当前缺失，已在 §5 列出。
