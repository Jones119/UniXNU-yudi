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
| [构建与启动](https://unixnu.com/zh/building) | 用于查询 `status`、`fetch/tree`、kernel/package/firmware/payload/bootimg 的输入和输出布局。本机 Linux/yudi 优先沿用已记录的 `scripts/dev/build-all.sh` 与 `UNIXNU_OUT`；必须核对打包后 `unixnu.toml` 的实际参数及 `payload.json`/哈希，不能照抄其他设备命令行。不要盲目执行 `clean`、`fetch --update`、`defconfig` 或覆盖活动输出配置：树中存在未提交的 GPU/PSCI 工作及候选专用 archive 链接。`UNIXNU_UNIQUE_CHIP_ID` 有 `scripts/dev/build-all.sh` 的板级默认值，可用同名环境变量覆盖；固件缓存、UniXNU 检出与 trust cache 才是必需本地输入。 |
| [设备仓库列表](https://unixnu.com/zh/devices/) | 用于查找官方及社区移植仓库，尤其是其他 SM8475/A730 设备的实现作对照。其他设备的 DTS、clock/reset、regulator vote、固件或 A740 序列，在与 yudi 运行时 FDT、stock 模块和直接证据匹配前只能作为假设；必须记录来源仓库、commit 和许可证，不得整仓照搬。 |
| [移植技术参考](https://unixnu.com/zh/reference/) | 用于确定改动归属和验证方法：板级策略在 `board.toml`/`feeds.toml`/`configs/`，硬件资源在 SoC DTSI 与板级 DTS，可复用驱动在对应组件仓库，内核改动在所选 profile/patch series，启动参数在 payload 配置，设备证据在 `porting.toml`。需要解析路径时从主仓库运行 `./unixnu status --json`，随后执行受影响领域的聚焦测试；记录真实命令、版本、输出和未闭合所有权，不得臆造文件或 API。 |

如果通用文档与 yudi 固定源码、已提取的 stock FDT 或新的可复现硬件结果冲突，应把差异和所选证据等级记录到 `porting.toml` 与 GPU 方案中，不得用其他设备的示例静默替换本板事实。

### GPU 硬件与参考仓库结论（截至 2026-12-19）

- `./unixnu status --json -D .` 显示当前没有已启用的 GPU clock/regulator 组件，不要假定 XNU 已有 `clk`/`reset`/`regulator` 框架。`UniXNU-sm8550-common` 的 `Sm8550Gcc.c`/`ShengGmu.c` 是 SM8550 专用流程，没有可直接复用的 yudi GPUCC RCG/provider。
- `nagatoquin33/UniXNU-diting`（commit `22875f51…`）只作硬件层参考：`DitingAdrenoClocks.c/.h` 为 BSD-2-Clause-Patent，但目标是 iPadOS 18.7.10/22H374，不能把其 Metal/用户态 ABI、ARC/TCS 投票、`0x9534` 或 GX/GMU/SMMU/CP 顺序直接套到 yudi 17.7.11/21H461。
- `tiann/iDroid`（commit `12e1b91adc2aa3c3543602c562298b1f099b3877`，GPL-3.0-or-later；第三方组件另计许可）只作 Metal/IOGPU 用户态兼容、iOS 进程/IOKit 边界和 Metal→Vulkan 翻译路线参考。它在 Android 应用内以 `ikernel` 替代 XNU，不是 UniXNU 裸机驱动或 yudi 硬件证据；不得据此复制代码，或推导 GMU/HFI/SMMU/时钟/电源/寄存器序列。
- 本机 gen7-4-0 的 HUB 默认 150 MHz；父源链为 GPLL0 → `gcc_gpll0_out_even /2` → GCC `0x62000` bit16 → GPUCC `gpll0_out_main_div`（bit15 为 `gpll0_out_main`）。`gcc_gpll0` 是无 `set_rate` 的 LUCID_EVO fixed PLL：只能解码 L/ALPHA、在 FSM 模式投票 `0x62018` bit0 并请求 `0x62000` bit16；RCG 必须按 `clk-rcg2.c` 的 safe-config/ROOT_EN 语义实现。
- 提交 GPU/显示改动前必须检索 [UniXNU/LLM-Docs](https://github.com/UniXNU/LLM-Docs)；已检索 `yudi`/`A730`/`gen7-4`/`GPLL0`/`RCG`/`0x62000` 无匹配，现有内容主要是 `sheng` A740，不能当 yudi 证据。未完成自测的 PR 保持 Draft。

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

The platform seed is this board's cpuid: read it with `fastboot getvar all`, and
`scripts/dev/build-all.sh` carries it as the board default. It is a board-level
value, so it must not be copied to another device, and it is not a random value
per build; `UNIXNU_UNIQUE_CHIP_ID` overrides it. The firmware checkout is not
stored in any repository. `.github/workflows/package.yml` runs the same script on
a macOS runner: run it in a fork, set the seed as the fork's secret, download the
images, then delete the run.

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

A document baseline names only `main @ <commit>` or the actual working branch
`@ <commit>`; a retired branch is never a baseline. Historical hashes may stay
only when they are marked as historical references.

## Evidence on disk

`logs/`, `.attachments/` and build outputs are ignored, so they are never
committed. Device evidence therefore has to be self-describing in the record:
boot session, rc, the decisive raw log line, the image SHA-256, and the commit
that produced the image. Every `kind = "device"` evidence entry carries
`artifact_committed` and `artifact_sha256` for its `report.md`, `kmsg-early.txt`
or `cycle.json`. Until the artifact is committed, use
`artifact_committed = false`, `artifact_sha256 = "UNKNOWN"` and
`artifact_pending = true`; do not invent a hash and do not substitute an image
hash for a log hash.

Field meaning: `artifact_committed = true` means the named artifact is inside the
repository at `reference`; `false` means it is maintainer-local only.
`artifact_sha256` is the hash of that committed artifact and stays `"UNKNOWN"`
while `artifact_pending = true`; `artifact_path_note` explains where the
maintainer-local copy lives. A device entry whose image hash is not recorded uses
`image_sha256 = "UNKNOWN"` with `image_pending = true`. These keys live inside
the `result` text because `porting.toml` has no independent schema field for
them; write them as `key = value;` fragments so they stay greppable and never
conflict with the surrounding prose.

A path that is not in the repository must not be presented as a clickable
evidence link. A maintainer-local `file:///home/...` path is only a plain-text
location note: it is not verifiable evidence and not a deliverable link. Bulk
cleanup of the existing `file:///home/...` occurrences is a separate task.

Two read-only helpers index and check this record without changing a value:
[docs/evidence-index.md](docs/evidence-index.md) lists every device entry by
R/W/E tier with session, rc, decisive line, hashes and `image_pending` state,
and `python3 scripts/yudi-gpu/check-evidence-consistency.py` validates the
artifact/image field format, the `pending`/`UNKNOWN` semantics, device-reference
uniqueness, and that the three eligibilities and `release_ready()` are never
written non-zero (any spelling: `1`, `1u`, `2`, `0x1`, ...). The injected
negative cases live in `scripts/yudi-gpu/test-check-evidence-consistency.py`.
Neither helper promotes a status or an eligibility.

Never commit raw kmsg or dumps: the conclusion belongs in `docs/` or in the
`porting.toml` text. Attachments keep only a summary and the SHA-256.

## Repository and branch hygiene

- Never commit images, credentials, per-build secrets, caches, build outputs, raw
  logs or `out/`. The board seed is not a per-build secret: it is this board's
  cpuid, committed as the board default by `scripts/dev/build-all.sh` and never
  copied to another device.
- Stage precisely with `git add <path>`; `git add -A`, `git add .` and
  `git commit -a` are forbidden.
- Platform `trae/agent-*` branches stay local and are not pushed. Before a push,
  `git log --oneline origin/main..HEAD` must contain only your own commits and
  `git status --porcelain` must be empty.
- No force-push, rebase, amend or squash; use ordinary merges.
- If automatic synchronisation pollutes an already pushed branch, do not force
  clean it; move the commits worth keeping onto a new branch and report the
  pollution range.
- A merge requires an independent review verdict of "mergeable" that names the
  commit/tree, the test commands and their rc, with blockers closed and the tree
  clean.
- After a merge, delete only your own source branch and confirm its content is in
  `main`; never delete another owner's branch.
- Credentials never go into the repository, a remote URL, a script or a log.
  Authentication comes from the platform first; a token is used only in the
  current session and is never reused from another task. Do not ask the user for
  a PAT; on an authentication failure, paste the original error and stop. On any
  suspected leak, stop immediately and report it.

## porting.toml ownership

Every area change keeps the area `id` and its matching `evidence` entry
consistent. Changing an area's `status`, `completion` or evidence level requires
the same commit to update the matching `evidence` entry. `porting.toml` has no
`owner` field: ownership is agreed in the review verdict and the commit message,
not through a schema field. This repository has no automatic ownership check, so
the reviewer confirms ownership by hand.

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

固定输入：路径固定，哈希每次用 `sha256sum` 现算并写入本次日志；本文档不保留历史候选哈希，当前候选以 `porting.toml` gpu 区最新条目为准。注意 `OUT_ROOT` 在仓库外，不是仓库内的 `out/`：

```text
OUT_ROOT=/home/gaojie/work/out/yudi/ipados-17.7.11-21H461/yudi
stock vendor_boot:  .cache/firmware/yudi-stock/images/vendor_boot.img
root recovery:       build/recovery/recovery-boot.img
UniXNU vendor_boot:  OUT_ROOT/vendor_boot/vendor_boot.img
空 ramdisk boot:     OUT_ROOT/boot/boot.img
```

```sh
cd /home/gaojie/work/UniXNU-Yudi/UniXNU-yudi
fastboot -s 5329c7f4 devices
fastboot -s 5329c7f4 getvar product
fastboot -s 5329c7f4 getvar current-slot
adb devices -l
sha256sum <待写镜像>
```

> 命令需在可访问 USB 的环境运行（文件/命令沙箱会拦截 `/dev/bus/usb`，需要沙箱外执行）。哈希一律视为占位，每次重算并记录。

#### 固定流程 1：引导进入 Android（A 槽 stock）

当前双系统约定：A 槽保留 stock `boot_a` / `vendor_boot_a`，B 槽放 UniXNU 候选。进入 Android 不需要刷写，也不需要 `fastboot boot` UniXNU 的镜像。

```sh
fastboot -s 5329c7f4 devices
fastboot -s 5329c7f4 getvar current-slot

# 仅当 current-slot 不是 a 时，在用户当次授权后切换：
fastboot -s 5329c7f4 set_active a

# 重启进入 Android（不是 UniXNU）
fastboot -s 5329c7f4 reboot
```

重启后等待 30–120 秒再查 ADB；启动早期 `adb devices` 可能先显示 `unauthorized`，不要立刻判失败，待系统完成启动后重试：

```sh
adb devices -l
adb -s 5329c7f4 shell 'getprop sys.boot_completed; getprop ro.boot.slot_suffix'
# 期望输出：1 和 _a
```

- 若 `current-slot` 已经是 `a`，直接 `fastboot reboot` 即可，不要无条件重复 `set_active`。
- 不要用 `fastboot boot out/.../boot/boot.img` 进 Android；那是 UniXNU 的空 ramdisk 入口。
- 若原厂 recovery 被意外启动，由用户手动选择 **Reboot system now**；普通 stock adb 是 shell，不等同 root。

#### 固定流程 2：刷写并引导进入 UniXNU（B 槽）

前提：已有一份经本次授权的 `vendor_boot_b` 候选镜像，以及同次构建的空 ramdisk `boot.img`。**`boot_b` 仍是 Android 原生 boot，所以 UniXNU 必须每次 `fastboot boot boot.img`，不能 `fastboot reboot`。** 每个写/切换动作（`flash`、`set_active`、`boot`）都要单独获得用户明确授权。

```sh
cd /home/gaojie/work/UniXNU-Yudi/UniXNU-yudi
fastboot -s 5329c7f4 devices
fastboot -s 5329c7f4 getvar current-slot

# 仅在需要更新 B 槽 vendor_boot 时执行；只写 vendor_boot_b，绝不写 A、boot_a/b、GPT、userdata、unixnu
sha256sum /home/gaojie/work/out/yudi/ipados-17.7.11-21H461/yudi/vendor_boot/vendor_boot.img
fastboot -s 5329c7f4 flash vendor_boot_b \
  /home/gaojie/work/out/yudi/ipados-17.7.11-21H461/yudi/vendor_boot/vendor_boot.img

# 让 ABL 使用 B 槽 vendor_boot 的 payload
fastboot -s 5329c7f4 set_active b

# 单次启动 UniXNU；boot.img 为 --ramdisk none 的入口镜像
fastboot -s 5329c7f4 boot \
  /home/gaojie/work/out/yudi/ipados-17.7.11-21H461/yudi/boot/boot.img
```

启动前应核对本次 payload（`payload/payload.json`）包含：

```text
native-ufs-root-partition=unixnu
data-persist=2
log=1
```

且**不包含** `data-reset=1`。只有明确要清空并重建 UniXNU Data 时，才允许使用一次性 `data-reset=1` 的镜像。

注意事项：

- `current=a` 时不能假定会加载 B 的 payload；启动前确认 `current-slot: b`。
- UniXNU 启动阶段没有 USB/adb 是正常的（当前未适配 USB），主机看不到设备不能判 panic。启动到锁屏通常需要数分钟；需要继续操作或读日志时，请用户手动复位到 fastboot，或从 adb 可用时执行 `adb reboot bootloader`。
- 不要为进入 UniXNU 写 `boot_b`、刷 A 槽、或修改 GPT/`userdata`/`unixnu`。

#### 固定流程 3：进入 recovery 读取 UniXNU 持久日志

推荐流程：**切回 A 槽，借助 stock `vendor_boot_a` + 临时 root recovery 读取**。这样不需要把 stock vendor_boot 临时刷进 B 槽，也不会改动 `unixnu`。

```sh
cd /home/gaojie/work/UniXNU-Yudi/UniXNU-yudi

# 1) 设备已在 fastboot；确认并切到 A 槽（需当次授权）
fastboot -s 5329c7f4 devices
fastboot -s 5329c7f4 getvar current-slot
fastboot -s 5329c7f4 set_active a

# 2) 临时启动 root recovery（不写入 recovery 分区）
sha256sum build/recovery/recovery-boot.img
fastboot -s 5329c7f4 boot build/recovery/recovery-boot.img
```

等待 ADB 上线（通常 30–190 秒；期间可执行一次 `adb kill-server && adb start-server`）：

```sh
adb devices -l
adb -s 5329c7f4 shell 'id; ls -l /dev/block/by-name/unixnu'
# 必须是 uid=0(root)，且 unixnu 节点存在
```

确认后读取日志：

```sh
python3 scripts/read-yudi-log.py \
  --serial 5329c7f4 \
  --partition unixnu \
  --output logs
```

读取结果必须核对：

- 输出中的 `partition unixnu`、`log_lba=61723392`、新 `boot_session`；
- `crc.status=ok` 且 `snapshot.crc.status=ok`；
- `kmsg-early.txt` 中有本次启动参数及 `NativeUfs: root partition is unixnu`；
- 旧 session（如 `6D861859`、`926E5090`）不得冒充本轮结果；
- `write status incomplete (mirrored ring)` 是镜像更新提示，不是读取失败。

读取后选择下一步（均需重新获得当次授权）：

```sh
adb -s 5329c7f4 reboot bootloader
# 等 fastboot 重新上线后：
# 回 Android：
fastboot -s 5329c7f4 set_active a
fastboot -s 5329c7f4 reboot

# 或回 UniXNU（vendor_boot_b 保持候选镜像不动，无需重刷）：
fastboot -s 5329c7f4 set_active b
fastboot -s 5329c7f4 boot \
  /home/gaojie/work/out/yudi/ipados-17.7.11-21H461/yudi/boot/boot.img
```

例外：如果确实不能切回 A 槽，才采用“临时刷 stock `vendor_boot_b` → `fastboot reboot-bootloader` → `fastboot boot build/recovery/recovery-boot.img`”的旧流程；读完必须在单独授权下把**本次批准的原候选 vendor_boot_b** 刷回，不能默认刷回 `out` 里的最新镜像。

#### 通用回退与排错

- **回 fastboot**：adb 可用且获授权时 `adb reboot bootloader`；`unauthorized`、USB 已消失或命令失败时请用户手动进入 fastboot，不盲刷。
- **adb no permissions / unauthorized**：当前 root recovery 应直接为 root；若报 `no permissions`，先 `adb kill-server && adb start-server` 一次，不要重复改 udev。原厂 recovery 的 unauthorized 不应通过清密钥解决，优先改用项目 root recovery。
- **fastboot 残留/超时**：先 `pgrep -a fastboot` 和 `adb devices`，只清理已确认的残留 PID，不要 `pkill -f`；不要失败后循环重试刷写。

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

Boot-argument budget: the command line stays below 1000 B with at least 40 B
left over (40 B is the standing margin, not a one-off), and the number of
switches does not grow (budget-neutral). One recorded exception: on 2026-12-20
the maintainer allowed the stage31 clock write candidate to grow the count
53 -> 54 (`yudi-gmu31-clock-write=0`, 932 B -> 957 B). That count exception is
one-off and does not relax the flat-count rule for other work; the 40 B margin
itself is permanent.
A new argument must merge or replace an existing one, or the same commit must
name the removed argument and give the byte counts before and after. Parallel
diagnostics are never deleted silently. The preflight check only validates bytes
and the remaining margin; keeping the switch count flat is the reviewer's job.
