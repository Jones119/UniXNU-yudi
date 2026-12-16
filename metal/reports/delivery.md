# S3 Metal/IOGPU 交付清单

- 日期：2026-12-13
- 设备工作树：`/home/gaojie/work/UniXNU-Yudi/worktrees/gpu-metal`
- 设备基线：`gpu-metal` 从 `896d1d33` 起步；METAL-5 轮次 ff-only 到 `b36cfb15`；HostImport 上下文轮次到 `e46dd21a`；2026-12-16 已按指定目标 ff-only 到 `06e1eca5c85f9b251b0a9cdeb64cfb590b5c73a5`（未 rebase、未合并其他分支）
- 组件基线：`AdrenoMetal` @ `b25e48e51dfdf4b3889ede6e701ab7dd59929a03`（tree `d3c891f0a056ddad9fe6ba4a27cc62a66dad7ca6`）
- 组件分支/实际 HEAD：`yudi/a730-metal-transport` @ `2b49dd4ffc129786895416a426a147bfd9624cd7`（tree `0d8176f014562a2bb876667a8fccc99a9b7edb67`；`fe40dda` 仅为中间提交，不是最终 pin）
- 组件 patch：[adreno-metal-yudi-a730.patch](file:///home/gaojie/work/UniXNU-Yudi/worktrees/gpu-metal/metal/patches/adreno-metal-yudi-a730.patch)
- patch SHA-256：`9169951e0148589a629c2b1f08c198e85b1615b22969def5b09f4b4ac4ef837d`
- patch 为 `b25e48e..2b49dd4` 的合并 diff，含 stock FDT 校准后的 model/compatible/13 级功耗/初始索引 11。**不仅 `git apply --check` 通过**：已在临时 detached worktree 从 `b25e48e` 应用并 `git add -A`，`write-tree` 得到 `0d8176f0…`，与 `2b49dd4` tree 完全相同；`git diff --cached --exit-code 2b49dd4` 与 `git diff --exit-code 2b49dd4` 均为空。patch 与 `git diff b25e48e..2b49dd4` 逐字节一致。复现脚本：[verify_patch_tree.sh](file:///home/gaojie/work/UniXNU-Yudi/worktrees/gpu-metal/metal/tests/verify_patch_tree.sh)。

## 1. 交付物

| 交付物 | 路径 | 说明 |
| --- | --- | --- |
| 21H461 IOGPU ABI 报告 | [21h461-iogpu-abi.md](file:///home/gaojie/work/UniXNU-Yudi/worktrees/gpu-metal/metal/reports/21h461-iogpu-abi.md) | provider 736/215、user-client 304/189、start/发现契约；标明 E1/E2/E3 证据等级 |
| 缺失 selector/structure 清单 | [missing-selectors-structures.md](file:///home/gaojie/work/UniXNU-Yudi/worktrees/gpu-metal/metal/reports/missing-selectors-structures.md) | provider 168..214、userclient 186..188、私有结构、前端 stub、Adreno wire 4 项缺口 |
| Chip profile | [chip-profile-yudi-a730v3.json](file:///home/gaojie/work/UniXNU-Yudi/worktrees/gpu-metal/metal/reports/chip-profile-yudi-a730v3.json) | A730v3 / gen7-4-0 / chip 0x07030002 / GMEM 2 MiB / hbb 16 / UBWC 4.0 / FD725（expected） |
| 前端 fake transport 验证 | [fake_transport_test.cpp](file:///home/gaojie/work/UniXNU-Yudi/worktrees/gpu-metal/components/AdrenoMetal/tests/fake_transport_test.cpp) | 真实 `NativeAdrenoClient` + 镜像前端 tunnel/`runTest`，含失败路径 |
| ABI 静态检查 | [check_abi_contract.py](file:///home/gaojie/work/UniXNU-Yudi/worktrees/gpu-metal/metal/tests/check_abi_contract.py) | 解析 ABI 头、两张内核 dispatch 表、size switch、tunnel magic、源码 hash；区分 AGX wrapper 与核心 dispatch |
| 证据边界检查 | [check_evidence_boundaries.py](file:///home/gaojie/work/UniXNU-Yudi/worktrees/gpu-metal/metal/tests/check_evidence_boundaries.py) / [evidence-boundaries.json](file:///home/gaojie/work/UniXNU-Yudi/worktrees/gpu-metal/metal/reports/evidence-boundaries.json) | 固定 IOGPU/Metal/IOSurface/呈现/硬件能力为未验证，防止单个 query、metadata-only、fake 或 arm64 probe 被过度解释 |
| Patch 树一致性 | [verify_patch_tree.sh](file:///home/gaojie/work/UniXNU-Yudi/worktrees/gpu-metal/metal/tests/verify_patch_tree.sh) | 临时 detached worktree：`b25e48e` + patch → tree 必须等于 `2b49dd4`；退出时删除临时 worktree |
| 统一测试入口 | [run-metal-tests.sh](file:///home/gaojie/work/UniXNU-Yudi/worktrees/gpu-metal/run-metal-tests.sh) | 仅本 worktree；不接集成会话前可直接运行 |
| 本轮真实输出 | [run-results.txt](file:///home/gaojie/work/UniXNU-Yudi/worktrees/gpu-metal/metal/reports/run-results.txt) | `rc=0`，完整 PASS/GAP 行 |

## 2. 修改文件清单

组件 `AdrenoMetal`（patch 内，6 个新增文件，789 行）：

- `NativeAdrenoChipProfile.h`
- `tests/fake_transport_test.cpp`
- `tests/test_chip_profile.cpp`
- `tests/shim/IOKit/IOTypes.h`
- `tests/shim/IOKit/IOReturn.h`
- `tests/shim/mach/mach.h`

设备工作树（未提交到组件；只在本工作树）：

- `run-metal-tests.sh`
- `metal/reports/21h461-iogpu-abi.md`
- `metal/reports/missing-selectors-structures.md`
- `metal/reports/chip-profile-yudi-a730v3.json`
- `metal/reports/run-results.txt`
- `metal/reports/delivery.md`
- `metal/tests/check_abi_contract.py`
- `metal/tests/check_evidence_boundaries.py`
- `metal/reports/evidence-boundaries.json`
- `metal/tests/verify_patch_tree.sh`
- `metal/patches/adreno-metal-yudi-a730.patch`
- `components/AdrenoMetal/`：组件独立 worktree（不是设备仓库内容）

**未修改**：共享 `Adreno740`、`board.toml`、trust cache、`scripts/YudiGpuClockProbe.cpp`、`scripts/build-yudi-gpu-clock-probe.py`、`scripts/yudi-gpu/run-host-tests.sh`、`feeds.toml`、`components.toml`、`unixnu.lock`、`porting.toml`、`docs/gpu-acceleration-plan.md`、`scripts/dev/*`、其他线 worktree、`out/.../yudi/tree`。

## 3. 测试命令与真实结果

```sh
cd /home/gaojie/work/UniXNU-Yudi/worktrees/gpu-metal
./run-metal-tests.sh            # 日志只写 build/yudi-gpu-metal/run-results.txt
./run-metal-tests.sh --record   # 仅在需要更新受控验证记录时使用
```

真实结果（2026-12-13，`rc=0`；完整记录仅在显式 `--record` 时写入受控文件）：

- **Patch 树一致性**：`APPLY_CHECK_OK` → `git apply` → `INDEX_DIFF_EMPTY` → `WORKTREE_DIFF_EMPTY`；applied tree = component tree = `0d8176f014562a2bb876667a8fccc99a9b7edb67`；patch 与 raw diff 逐字节一致。临时 worktree 已清理，`components/AdrenoMetal` 未加入设备仓库。
- ABI 静态检查：`PASS abi-enum`、`PASS dispatch`（service 14 项 / publish 18 项）、`PASS sizes`（方法 1..16）、`PASS tunnel`、`PASS mirror`、`PASS profile-source`（header 与 JSON 一致）。
- 4 个 `GAP` 的准确表述：17/18 只在 AGX `runTimed` 包装层实现，核心 size/dispatch 没有；15 核心与 AGX/tunnel 已实现，但独立 `NativeAdrenoGpuClient` 直连表只有 14 项；16 在 AGX 包装层调用 `importBo`，核心 `dispatch` 仍显式 `kIOReturnUnsupported`。详见 [METAL-5](file:///home/gaojie/work/UniXNU-Yudi/worktrees/gpu-metal/metal/reports/missing-selectors-structures.md#35-adreno-user-client-wire-契约缺口metal-5)。
- fake transport：`PASS abi-layout`、`PASS frontend`（`verified=4`，17 步，fence=1）、`PASS frontend-failure`（submit 拒绝被上报，fence 保持 0）、`PASS client`（真实 `NativeAdrenoClient` 全流程）、`PASS client-failures`（版本、open 超时、submit 超时、坏 IB、记录大小、未知方法）。
- chip profile：`PASS chip-profile`（`pwr=13/11`，即 13 个 power level、初始索引 11），并明确 FD725/GMEM 未在目标读回。
- arm64：`clang++ -target arm64-apple-ios17.0` 生成 Mach-O arm64 object；新增符号：
  - `__ZN13native_adreno11kYudiA730v3E`
  - `__ZN13native_adreno14kYudi21H461AbiE`
  - `_yudi_chip_profile_probe`

## 4. Turnip / metal2vulkan 接入状态

| 项 | 状态 |
| --- | --- |
| AdrenoMetal 组件 | 实际 pin `2b49dd4`（基线 `b25e48e`，`fe40dda` 为中间提交）已固定 UniXNU/metal2vulkan fork；前端 `NativeBridgeMetalFrontend` 负责 IOGPU device/queue/command-buffer 映射 |
| Turnip 发现 | `TU_DARWIN_SERVICE=IOAcceleratorES`（`NativeTurnipSmoke.h`）；本轮未在 21H461 上运行 |
| Turnip profile | A730v3 / gen7-4-0 / chip `0x07030002`；FD725、GMEM 2 MiB、hbb 16 已写入 chip profile，但标为未在目标读回 |
| metal2vulkan 构建 | 未运行；本轮只验证它依赖的 user-client wire 契约和 tunnel 失败路径 |
| 录制日志 | 本工作树没有 21H461 GPU 录制日志；ABI 数字来自仓库内 E1/E2 记录，未用新 kernelcache 变体替代 |

## 5. 已知限制与未验证项

- ABI 数字来自仓库内 E1 证据与既往 E2 gdb 记录；本工作树缺少 `native-owner-renderbox-presentation-candidate.macho/.json` 与三份 `gdb-stop.json`，**没有重跑**五个 audit。`/home/gaojie/work/out/ipsw/21H461/kernelcache.decompressed` 是同一 build 的另一设备变体（IOGPU `__TEXT_EXEC` SHA 不同），未用于冒充 yudi 证据。
- `fd_dev_id=725` 与 `GMEM=2 MiB` 是 Mesa/profile/计划推导，未在目标读回；header 中 `*_verified=false`。
- 未执行：IOGPU provider/userclient start、Metal device/client/pipeline/drawable、GMU/HFI/ZAP/CP/fence、SMMU、display fence、任何 fastboot/adb/set_active。
- fake transport 成功只证明 ABI/前端序列与失败路径，**不是 GPU 硬件成功**。
- 邮箱路径（`Gpu::mailboxMethod`）未在 host 模拟；本轮覆盖 tunnel 路径。
- 四个 GAP 的完整阻塞矩阵见 [METAL-5](file:///home/gaojie/work/UniXNU-Yudi/worktrees/gpu-metal/metal/reports/missing-selectors-structures.md#35-adreno-user-client-wire-契约缺口metal-5)：均不阻塞当前 E1/E2；17/18/16 只阻塞各自对应的优先级、诊断、外部内存子项；15 的 yudi 真值是 Turnip 初始化的硬前置。
- 未修改共享 `Adreno740`；本轮对它的结论是静态阅读，不是内核路径执行证明。
- **Query `NativeAdrenoParamsHostImport`：推荐 B，待唯一跨 owner 批准（2026-12-16）**。核心 `query()/dispatch()` 无 task/入口上下文；`current_task()` 只在 AGX 外部方法 wrapper 可用，`importTask` 只完成调用者页面 pin，`vm_` 仅在后续 BoMap 使用。建议把该位定义为“当前连接可为 calling task 执行 BoImport”：核心/mailbox/独立 service 默认清零，AGX Query 成功后按 wrapper 能力置位。最小修改涉及 `Adreno740` 的 `NativeAdrenoUserClient.cpp`、`NativeAdrenoPublish.cpp`、`NativeAdrenoService.cpp` 与 `tests/test_userclient.cpp`，**本轮未获修改授权，未实施**。详见 [决策单](file:///home/gaojie/work/UniXNU-Yudi/worktrees/gpu-metal/metal/reports/missing-selectors-structures.md#352-query-nativeadrenoparamshostimport-专项复核2026-12-13未修复)。组件仍为 `2b49dd4`，patch 与 SHA-256 不变。
- **证据边界机器检查**：`metal/reports/evidence-boundaries.json` 与 `metal/tests/check_evidence_boundaries.py` 固定四类离线证据；IOGPU 运行、Metal 提交、IOSurface 导入、呈现和硬件能力标志均为 `false`。单个 Vulkan query/device、metadata-only ABI、fake transport 或 arm64 probe 不得解释为这些能力已验证。

## 6. 需要集成会话合并的公共改动

- **无必须合并的公共头文件改动**：本轮所有代码都在新增文件/组件独立 worktree。
- 可选集成：
  1. 将 `NativeAdrenoChipProfile.h` 作为 Turnip/FD725 profile 与前端 telemetry 的唯一常量来源；
  2. 把 `run-metal-tests.sh` 挂到集成会话的 host 测试汇总（脚本本身只读共享源码、不写公共目录）；
  3. 找回 §4 的 ABI 输入并重跑五个 audit，替换报告中的 E1/E2 证据等级。

## 7. 是否建议进入下一个真机候选

**不建议。** 建议先完成：

1. 找回并重跑 21H461 provider/userclient/start 三份 audit，确认槽集合未漂移；
2. 先让 board 给出并核验 `NativeAdrenoAbiDeviceInfo` 的 yudi 真值，保证 AGX/tunnel 的 GetDeviceInfo（15）可达；这是 Turnip 初始化前置；
3. 明确 17/18/16 是 AGX-only 还是下沉到核心/mailbox/直连路径，并修正 Query 的 host-import 能力声明；不要把“Publish 表有条目”当功能可用；
4. 在 CP/fence 稳定后分别验证优先级、Note 诊断和外部内存导入；普通自有 BO 的 stage31+ 执行探针不以 17/18/16 为前置；
5. 至少让内核侧 IB 提交/等待 fence 在 fake/真实 transport 上可观测，再谈 Metal pipeline。

在此之前，本线的结果只应作为 ABI/pipeline 对接与失败路径的基线，不能作为 GPU bring-up 候选。
