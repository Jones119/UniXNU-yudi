# Device agent guide

This repository owns the board DTS, peripheral wiring, component selections,
firmware inputs, partition layout, and packaging.

## Read first

Read this README and the following UniXNU documentation before changing the port:

| Task | Required reading |
| --- | --- |
| Every port | [Porting](https://unixnu.com/porting/), [device repository](https://unixnu.com/porting/device-repository), [component catalog](https://unixnu.com/reference/components), UniXNU `components.toml` |
| Hardware | [Device tree](https://unixnu.com/porting/device-tree), [matching](https://unixnu.com/drivers/device-tree-matching), selected SoC README, AGENTS, soc.toml and DTSI |
| Component | Its site page, README, catalog build command, dependencies and source |
| Kernel | [Source and patches](https://unixnu.com/xnu/source-and-patches), [patch reference](https://unixnu.com/xnu/patch-reference), selected OS profile |
| Images | [Prelink](https://unixnu.com/concepts/prelink), [payload](https://unixnu.com/concepts/payload), [UEFI](https://unixnu.com/porting/uefi-firmware) |
| Verification | [Building](https://unixnu.com/building), [bring-up](https://unixnu.com/porting/bring-up) |
| Migration | [Migration](https://unixnu.com/porting/migration) |

## 维护者指定的主要资料来源

以下中文页面是移植流程、构建启动、设备仓库和技术查询的主要入口。执行具体操作前仍需打开对应子页面；通用示例不能直接当作 yudi 的硬件证据。

| 来源 | 在本仓库中的使用备注 |
| --- | --- |
| [移植设备流程与教程](https://unixnu.com/zh/porting/) | 先理解 BootShim/UEFI、UniXNU、DarwinBoot、XNU、IPSW 用户态等层级，再按移植顺序执行。GPU 必须保留阶段门：先有资源/电源/clock 证据，再做 GMU/HFI，之后才是 ZAP/CP、fence 与 Metal/呈现。通用流程不能覆盖 yudi 的 stock FDT、固定版本 `yudi-t-oss` 源码和真机日志。 |
| [构建与启动](https://unixnu.com/zh/building) | 用于查询 `status`、`fetch/tree`、kernel/package/firmware/payload/bootimg 的输入和输出布局。本机 Linux/yudi 优先沿用已记录的 `scripts/dev/build-all.sh` 与 `UNIXNU_OUT`；必须核对打包后 `unixnu.toml` 的实际参数及 `payload.json`/哈希，不能照抄其他设备命令行。不要盲目执行 `clean`、`fetch --update`、`defconfig` 或覆盖活动输出配置：树中存在未提交的 GPU/PSCI 工作及候选专用 archive 链接。`UNIXNU_UNIQUE_CHIP_ID`、trust cache 和 Data seed 仍是必需的本地输入。 |
| [设备仓库列表](https://unixnu.com/zh/devices/) | 用于查找官方及社区移植仓库，尤其是其他 SM8475/A730 设备的实现作对照。其他设备的 DTS、clock/reset、regulator vote、固件或 A740 序列，在与 yudi 运行时 FDT、stock 模块和直接证据匹配前只能作为假设；必须记录来源仓库、commit 和许可证，不得整仓照搬。 |
| [移植技术参考](https://unixnu.com/zh/reference/) | 用于确定改动归属和验证方法：板级策略在 `board.toml`/`feeds.toml`/`configs/`，硬件资源在 SoC DTSI 与板级 DTS，可复用驱动在对应组件仓库，内核改动在所选 profile/patch series，启动参数在 payload 配置，设备证据在 `porting.toml`。需要解析路径时从主仓库运行 `./unixnu status --json`，随后执行受影响领域的聚焦测试；记录真实命令、版本、输出和未闭合所有权，不得臆造文件或 API。 |

如果通用文档与 yudi 固定源码、已提取的 stock FDT 或新的可复现硬件结果冲突，应把差异和所选证据等级记录到 `porting.toml` 与 GPU 方案中，不得用其他设备的示例静默替换本板事实。

### 2026-12-09 针对 GPU 任务的复查结论

- `./unixnu status --json -D .` 显示当前没有已启用的 GPU clock/regulator 组件，不要假定 XNU 已有 `clk`/`reset`/`regulator` 框架。`UniXNU-sm8550-common` 的 `Sm8550Gcc.c`/`ShengGmu.c` 是 SM8550 专用流程，没有可直接复用的 yudi GPUCC RCG/provider。
- `nagatoquin33/UniXNU-diting`（commit `22875f51…`）只作硬件层参考：`DitingAdrenoClocks.c/.h` 为 BSD-2-Clause-Patent，但目标是 iPadOS 18.7.10/22H374，不能把其 Metal/用户态 ABI、ARC/TCS 投票、`0x9534` 或 GX/GMU/SMMU/CP 顺序直接套到 yudi 17.7.11/21H461。
- `tiann/iDroid`（commit `12e1b91adc2aa3c3543602c562298b1f099b3877`，GPL-3.0-or-later；第三方组件另计许可）只作 Metal/IOGPU 用户态兼容、iOS 进程/IOKit 边界和 Metal→Vulkan 翻译路线参考。它在 Android 应用内以 `ikernel` 替代 XNU，不是 UniXNU 裸机驱动或 yudi 硬件证据；不得据此复制代码，或推导 GMU/HFI/SMMU/时钟/电源/寄存器序列。
- 本机 gen7-4-0 的 HUB 默认 150 MHz；父源链为 GPLL0 → `gcc_gpll0_out_even /2` → GCC `0x62000` bit16 → GPUCC `gpll0_out_main_div`（bit15 为 `gpll0_out_main`）。`gcc_gpll0` 是无 `set_rate` 的 LUCID_EVO fixed PLL：只能解码 L/ALPHA、在 FSM 模式投票 `0x62018` bit0 并请求 `0x62000` bit16；RCG 必须按 `clk-rcg2.c` 的 safe-config/ROOT_EN 语义实现。
- 提交 GPU/显示改动前必须检索 [UniXNU/LLM-Docs](https://github.com/UniXNU/LLM-Docs)；已检索 `yudi`/`A730`/`gen7-4`/`GPLL0`/`RCG`/`0x62000` 无匹配，现有内容主要是 `sheng` A740，不能当 yudi 证据。未完成自测的 PR 保持 Draft；本任务未建 PR、未同步 LLM-Docs。

## Work

Search the catalog and inspect existing component interfaces before adding code.
Match hardware scope, OS ABI, and board dependencies. Shared SoC resources and
operations belong in the selected SoC repository. Reusable drivers and libraries
belong in their component repositories. Use canonical component IDs and preserve
runtime identifiers recorded in the catalog.

Replace every `REQUIRED_` value, set the board name and firmware paths, and select
the complete dependency set. Verify memory ranges, CPU affinities, interrupts,
firmware hashes, and partition geometry from board evidence. Set `example = false`
after completing the inputs. Pin the SoC commit and inspect resolved profiles.

Build with the packaging script from the device repository; every value it needs
comes from board.toml ([package], [os_overrides], the sections the steps read):

```sh
scripts/package.sh --check --os <profile>              # deps, preflight, patches; stops before building
scripts/package.sh --os <profile> --uefi ../uefi-example
```

The platform seed (`UNIXNU_UNIQUE_CHIP_ID`) and the firmware checkout are not in
any repository. `.github/workflows/package.yml` runs the same script on a macOS
runner: run it in a fork, set the seed as the fork's secret, download the images,
then delete the run.

For a Mu-Silicium initrd payload, include `UniXNURamDiskDxe`, DiskIoDxe and
FAT support in the firmware DSC and FDF. Follow
[required firmware integration](https://unixnu.com/porting/uefi-firmware#required-integration)
before building the firmware and boot image.

Record commands, revisions, output paths, results, and unresolved inputs.
Report hardware boot, storage, display, input, and GPU results separately.
Finish both new ports and migrations with the same
[repository checklist](https://unixnu.com/porting/device-repository#completion).
Follow [publication](https://unixnu.com/porting/device-repository#publish), add
the `unixnu` GitHub topic, and update the device revision in UniXNU's
`devices.toml`. Keep this README concise.

## Porting record

Read the device's `porting.toml` and the
[record guide](https://unixnu.com/porting/records) before implementation.
For storage, also read the [UFS guide](https://unixnu.com/porting/ufs).
Update each affected area's findings or evidence with its code change.
The documentation site renders this same record. Follow its schema and
completion levels for both maintainer and agent work.

## Local builds and boot diagnosis

Copy `unixnu.example.toml` to `unixnu.local.toml` in the main checkout and fill
in device inputs using the [configuration reference](https://unixnu.com/reference/configuration#local-build-inputs).
Read [boot arguments](https://unixnu.com/xnu/boot-arguments#apply-arguments)
before changing the command line; rebuild payload and boot images after argument
changes. Use the [green-bar diagnosis](https://unixnu.com/guide/debugging#green-bar)
for loader stalls and record the last confirmed stage.

## yudi 分区与设备操作（操作前必读）

### 固定分区模型

- UFS 逻辑块为 **4096 B**。`userdata`（GPT entry 35）是 Android/Data：`3413504–29627903`（100 GiB）；`unixnu`（entry 36）是独立 UniXNU SHNGROOT/Data/日志分区：`29627904–61731583`（131496673280 B）。`super/metadata/userdata/unixnu` 均非 A/B 槽副本，禁止混称“B 槽分区”。
- `[userdata]` 保留 Android/Data 几何，`root_partition="unixnu"` 供根布局/构建消费者使用；`[unixnu]` 是实际根分区。当前日志读取默认并显式使用 `--partition unixnu`。旧 Android `userdata` 日志的分区相对窗口才需按 `last-first+1-8192` 计算。
- A/B 指 boot/vendor_boot 等启动链副本。历史为 A=stock、B=UniXNU 候选，`boot_b` 仍是 Android 原生 boot；**不得仅凭 current-slot 推断另一槽当前内容**。来源不明或哈希未核验的镜像不得刷写/启动；刷后按需回读校验。
- 本机 ABL 使用当前槽 vendor_boot 的 vendor ramdisk，UniXNU `fastboot boot` 的 `boot.img` 为 `--ramdisk none`。current=a 时不能假定会加载 B 的 payload；先核对槽位和启动链。`slot-successful/unbootable/retry-count` 是启动元数据，不是分区内容损坏证明。
- 详细历史与几何来源：`/home/gaojie/work/UniXNU-Yudi/HANDOFF-yudi-partition.md`、`out/partition/dual-100g/plan.json`。当前临时状态以最新 `porting.toml`/设备只读查询为准，不在此硬编码。

### 授权与安全边界

- serial=`5329c7f4`、product=`yudi`。每次 flash、boot、set_active、重启回 fastboot、data-reset 均需**该次明确授权**；“继续”不自动覆盖下一次操作。
- GPU/恢复流程只写 `vendor_boot_b`；未经单独批准不写 A、boot_a/b、GPT、`userdata`、`unixnu`、modem/UFS，不选 Install/data-reset，不 `set_active` 或清启动标记。
- 操作前记录时间、`pgrep -a fastboot`、fastboot/adb 状态、product/current-slot 和待写镜像 SHA-256；日志存 `logs/device-YYYYMMDD-HHMMSS-<operation>.log`。失败不循环刷写；只清理已确认的残留 PID，禁止宽泛 `pkill -f`。

### 标准路径与命令

固定输入（使用前仍重新哈希）：

```text
stock vendor_boot: .cache/firmware/yudi-stock/images/vendor_boot.img  fce671b5…
root recovery:      build/recovery/recovery-boot.img                 6ff06bbc…
空 ramdisk boot:    out/.../yudi/boot/boot.img                        dce319bc…
```

```sh
cd /home/gaojie/work/UniXNU-Yudi/UniXNU-yudi
sudo -n fastboot -s 5329c7f4 devices
sudo -n fastboot -s 5329c7f4 getvar product
sudo -n fastboot -s 5329c7f4 getvar current-slot
adb devices -l
sha256sum <待写镜像>
```

- **刷 UniXNU/候选**：仅 `fastboot flash vendor_boot_b <本次批准的镜像>`；需要 B 为活动槽时，另行授权 `fastboot set_active b`，随后单次 `fastboot boot <已核验的空 ramdisk boot>`。UniXNU 不用 `fastboot reboot` 进入。
- **读 UniXNU 持久日志**：通常需临时刷 stock `vendor_boot_b` → `fastboot reboot-bootloader` → `fastboot boot build/recovery/recovery-boot.img`；确认 `uid=0(root)` 和 `/dev/block/by-name/unixnu` 后：

  ```sh
  python3 scripts/read-yudi-log.py --serial 5329c7f4 --partition unixnu --output logs
  ```

  必须比对新 session、boot-args、CRC/流状态和关键行；旧 session 不得冒充本轮结果。读完 `adb reboot bootloader`，再按单独授权恢复指定候选；不要默认恢复 `out` 里的最新镜像。
- **进 stock Android**：使用已核验的 stock boot/vendor_boot。`fastboot boot` stock 后若进入 recovery，由用户手动选择 **Reboot system now**；普通 stock adb 是 shell，不等同 root。XNU 启动后没有 USB 支持，主机看不到 adb/fastboot 不能判 panic；由用户手动复位 fastboot 后再读日志。
- **回 fastboot**：adb 可用且获授权时 `adb reboot bootloader`；unauthorized、USB 已消失或命令失败时请用户手动进入 fastboot，不盲刷。adb `no permissions` 可重启一次 adb server；原厂 recovery unauthorized 时优先改用项目 root recovery，不清理/猜测密钥。

### 脚本注意事项

- `scripts/dev/yudi-debug.sh` 适合短超时交互流程；**默认 `SLOT=a`、`OUR_VB=$T/vendor_boot/vendor_boot.img`**。使用时显式设置 `SLOT=b`、`OUR_VB=<本次批准镜像>`、必要时 `BOOT_IMG/READER`，并传 `FB_TIMEOUT=10`。`read-log` 会自动刷 stock、启动 reader、读默认 `unixnu`、回 fastboot 并恢复 `OUR_VB`，但**不执行 set_active**；它不是只读命令。
- `scripts/dev/read-log.sh` 是无人值守变体，fastboot 超时默认 120 s、重试 3 次；`--no-build` 避免重建 recovery，`--stock-vb/--restore-vb` 指定镜像，额外参数传给日志读取器（如 `--partition userdata`）。**它刷的是不带后缀的 `vendor_boot`（当前槽），不是显式 `_b`；current=a 时可能写 A。未经单独确认 current=b 和恢复镜像，不得直接运行。**
- `scripts/build-recovery.py` 由 stock boot 内核 + stock recovery ramdisk 生成免授权 root adb reader；不要把它与 stock `boot.img` 或 UniXNU 空 ramdisk `boot.img` 混用。
- 打包 UniXNU 时 boot 使用 `--ramdisk none`，vendor_boot 使用 `--ramdisk payload.img --ramdisk-addr 0x03000000`；完整流程以 `scripts/dev/build-all.sh` 为准。

## Hardware adaptation

Follow [Port a device](https://unixnu.com/porting/) in order. Read the
[driver adaptation checklist](https://unixnu.com/porting/drivers) before selecting
components. Follow each subsystem guide for board inputs, implementation paths,
archive integration and expected results. Include board-package services such as
brightness, buttons, Wi-Fi, DSP, battery and CPU frequency in the porting record.
