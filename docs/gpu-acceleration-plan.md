# yudi GPU 加速单项移植方案与离线实施边界

- 设备：Xiaomi Pad 6 Max 14（yudi），SM8475 / Adreno 730v3
- 基线：iPadOS 17.7.11 / 21H461，4 KiB XNU，GOP/CPU 呈现
- 日期：2026-12-10
- 状态：**离线取证 + stage10–16 真机受限探针；GPU 仍未启用、未验证**
- 本文性质：移植路线 + 本轮离线执行记录。文中的“通过”仅指主机测试、静态核对或构建，不代表 GMU、CP、Metal 或桌面加速成功。

## 1. 结论与当前边界

官方 `Adreno740` 不能直接驱动 yudi 的 A730：两者在 GMU/HFI、电源/clock、ZAP、寄存器表、IRQ、SMMU 配置和固件上存在代际/板级差异。可行路线是：

1. 以 **yudi 原厂 FDT、原厂 `msm_kgsl.ko`、小米官方 `yudi-t-oss` 源码**为硬件事实源；
2. 复用官方 A740 驱动中经主机测试的 BO/VM、handle、ring/fence、提交和客户端骨架，但必须通过 yudi 自己的平台与 gen7-4-0 初始化实现；
3. 先完成 GMU/HFI、ZAP、CP 单 timestamp fence，再做已知图像、Metal 和呈现；
4. 默认继续使用 GOP/CPU 呈现，所有 GPU 初始化由独立构建和显式启动参数控制；
5. iPadOS 17 的 21H461 ABI 先评估；若前端 ABI 成本超过 OS 18 迁移，再由用户批准切换，不默认迁移 OS。

本轮已不需要为“找 GMU 固件、确认 GPU 型号、提取 vendor_dlkm、寻找 yudi 官方 GPU 源码”重启设备。剩余的关键未知主要是：**XNU 下电源/SCM/SMMU 是否按预期工作，以及新镜像运行后的 GMU/HFI/CP/fence 现场**。这些只能通过上机执行候选镜像或读取已启动系统获得。

### 1.1 2026-12-10 阶段 10–15 真机结果（总览）

| 阶段 | 真机结论 |
| --- | --- |
| 10 / 11 | 测量链 v1 因缺少 GCC debug CBCR、后分频编码与 CLK_OFF 校验错误而失败；v2 修复后 8 源全部 rc=0：cxo `19,200,144 Hz` 正对照通过，memnoc_gfx `600,001,336 Hz`，ahb/cx_apb/cx_gmu/hub_aon 均为 19.2 MHz，gx 两源 `no_edges` |
| 12 | HUB RCG 150 MHz 行编程成功（ahb tap 19.2 → `150,000,460 Hz`）；`0x911c` bit0 写 1 后五点回读仍为 0；`0x9430` 恒 0（只读/bypass） |
| 13 | 28 项只读审计：七个 BCR 全 0、`cx_gdscr=f822f000`、`cx_hw_ctrl=00070000`、`cx_gmu=00002221`、`hub_cx_int/hub_aon=1`、`memnoc_gfx=00004220`、`gpll0_vote=1` |
| 14 | 在 bit0 被拒时刻复采同一审计，与 stage13 空闲基线相比唯一差异是已编程的 `hub_rcg_cfg=00100603` |
| 15 | 对照 `0x9008` bit0 保持、`CLK_OFF` 1→0→1；`0x9150` bit0 保持；**只有 `0x911c` 五次拒绝 bit0 且 `CLK_OFF=0`** → AHB gate 开着，SW 位是该分支唯一不可写的控制位 |
| 恢复 | 每轮结束均已刷回 `40d176a7…`，设备停留 fastboot、B 槽可启动 |

阶段 10–15 的读数证明的是时钟/门控状态与受限写语义，**不证明 AHB 事务被接受、ICC 已投票、reset 已释放或 GMU/CP/Metal 可用**。stage16 的设计见 §4.7.21。

## 2. 证据等级与固定来源

| 标记 | 含义 |
| --- | --- |
| `Y` | yudi 自有 FDT、固件、模块、日志或已执行主机测试 |
| `O` | 小米官方 yudi 内核源码，适用于硬件事实；不等于 XNU 行为 |
| `U` | UniXNU 官方教程、组件、21H461 构建输入 |
| `R` | 第三方 SM8475/A730 移植参考，只作线索，不直接复制 |
| `?` | 尚未闭合，禁止用猜测或枚举参数替代 |

### 2.1 官方 UniXNU

- GPU 教程：<https://unixnu.com/zh/porting/gpu>；要求先完成平台 DMA 与基础显示呈现。
- 驱动接入：<https://unixnu.com/zh/porting/drivers#build-integration>。
- 移植记录：<https://unixnu.com/zh/porting/records>。
- LLM-Docs：<https://github.com/UniXNU/LLM-Docs>。将来提 GPU/显示 PR 前必须检索；自测通过前保持 Draft，代码 PR 与 LLM-Docs PR 互链。
- 官方目录：`UniXNU/components.toml` 中 `Adreno740` 固定 `2962e289c9690aeb668072c170679e6fb28bf8de`，`AdrenoMetal` 固定 `b25e48e51dfdf4b3889ede6e701ab7dd59929a03`；两者不能因目录中存在源码就声称支持 A730。

### 2.2 yudi 自有硬件证据

- 完整运行时 FDT：`UniXNU-yudi/logs/yudi-dram-20261203/runtime.dts`
  - GPU：`qcom,kgsl-3d0@3d00000`，约 L19199；`Adreno730v3`、`chipid=0x07030002`、初始功耗档 11、13 档。
  - SMMU：`kgsl-smmu@3da0000`，约 L18904；`qcom,actlr=<0 0x7ff 0x32b>`、21 个 context bank、24 个 SMR group、3 级页表、coherent。
  - KGSL IOMMU：约 L19421；user/LPAC/secure 分别为 phandle `0x221` 的 specifier `(0,0x400)`、`(1,0x400)`、`(2,0x400)`。
  - GMU：约 L19449；主窗口 `0x3d68000+0x37000`、PDC `0xb290000+0x10000`、AO `0x3d40000+0x10000`，HFI/GMU IRQ 304/305，IOMMU `(5,0x400)`。
  - ZAP 保留区：`gpu_microcode_region@8b91a000`，`0x8b91a000+0x2000`、`no-map`。
- 当前简化 SoC DTSI：`out/feeds/UniXNU-sm8475-common-dd5cd6ac/dts/sm8475.dtsi`
  - GMU 写为 `0x3d6a000+0x35000`、RSCC `0x3d50000+0x10000`、PDC `0xb290000+0x10000`。这是另一种窗口划分，**尚未证明与原厂完整 reg 等价**；不得简单替换地址后启用。
  - GPU/GMU/SMMU 全部 `disabled`，没有 A730 provider。
- 原厂模块：`.cache/firmware/yudi-stock/modules/msm_kgsl.ko`
  - SHA-256 `71d90cc1df7da38f71c4f1277616cf1aa8cb4956761ca31b421c11eb828900be`
  - Build ID `09a21574903c443ad553558e43c8558ad312416f`
  - vermagic `5.10.160-gki-gd28eeb36ae86`，未 strip，含 `adreno_gpu_core_gen7_4_0`、GMU/HFI/ZAP 符号。
  - `gpucc-waipio.ko` SHA-256 `8d09cab2deb3ab4fdc39c093c5cb1d7d74c1ebb69ef8480ec823a45b65858c9d`。
- 原厂固件：`.cache/firmware/stock-firmware/vendor/firmware/`
  - `gmu_gen70000.bin`：57,272 B，SHA-256 `b2d3f0e2a98fd6259ab9ffef16df63265542e6cc9a970d53d476e823d432042a`。
  - `a730_sqe.fw`：74,676 B，SHA-256 `e67d1829f57fc8326d806234b932dc3b78e28a9940df34c70752f17d5f38b7aa`。
  - `a730_zap.mbn`：11,608 B，SHA-256 `9a3dbbaedda3615506bf46d5069b4bda57c33b5b280fca4ba28ddefbc0b54b7b`；mdt/b00/b01/b02/elf 均已核对。
- 原厂 `vendor_dlkm_a` 由本机 `/home/gaojie/yudi-rom/super.img` 通过 `scripts/lp-extract.py` 离线提取；原 `vendor.img` 的 EROFS 用本地解包的 `dump.erofs` 读取。

### 2.3 小米官方 yudi 内核源码

- 仓库：<https://github.com/MiCode/Xiaomi_Kernel_OpenSource>
- 分支：`yudi-t-oss`
- 固定提交：`202c7eaa479bdee197467e5e9c044a0d07234bf6`（2023-08-30）
- 本地只读参考：`/tmp/yudi-kernel-oss`
- 关键事实：
  - `drivers/gpu/msm/adreno-gpulist.h` L2113-L2143：`gen7_4_0`、compatible `qcom,adreno-gpu-gen7-4-0`、2 MiB GMEM、bus width 32、highest bank bit 16、GMU FW API 4.0.7、`a730_sqe.fw` / `gmu_gen70000.bin` / `a730_zap`。
  - `drivers/gpu/msm/adreno_gen7_gmu.c`：gen7 的 PDC/RSC、FW 块加载、device start、HFI start、OOB 和电源流程。
  - `drivers/gpu/msm/gen7_reg.h`：A730/gen7 寄存器偏移，不得用 A740 表头替代。
  - `drivers/gpu/msm/adreno_hfi.h`：HFI 队列、feature 和消息结构。
- 该提交日期早于当前 OS3 原厂模块的 `gd28eeb36ae86`，因此它是**同机型硬件参考**，不是当前模块的逐字源码证明；冲突时以当前原厂 FDT、模块反汇编和运行时日志为准。

### 2.4 社区参考的使用边界

zizhan、rmx3551、mondrian、PongAdreno 可用于查找已踩过的坑，例如 RSC 安全调用、LPAC SID、BO 生命周期和 fence 误读，但它们主要对应 iPadOS 18/22H374、22G100、20G81 或其他设备。**不得直接复制其驱动代码、电源表或 OS ABI 到 yudi。**

`tiann/iDroid`（<https://github.com/tiann/iDroid>，固定 `12e1b91adc2aa3c3543602c562298b1f099b3877`，2026-12-11 核对；主体 GPL-3.0-or-later，`gpu/patches/` 等第三方代码遵循各自许可）另列为**用户态/兼容路线参考**。其 README 和 `gpu/README.md` 描述在 Android 普通应用中由 `ikernel` 接管 syscall/Mach IPC/IOKit，并通过 reims-vgpu 与 metal2vulkan 将 Metal 转到 Vulkan；这与 UniXNU 在裸机上启动 XNU、由内核 IOGPU/Adreno 驱动提交 GPU 工作的架构不同。它可用于调研 Metal/IOGPU 接口、共享内存、进程和 fence/呈现兼容层，不可作为 yudi GMU/HFI/SMMU/clock/reset/RPMh/寄存器或固件序列证据，也不意味着引入其 GPL 代码或改变当前内核驱动路线。当前本地只读浅克隆为 `/tmp/idroid-reference`，未加入 `feeds.toml`、构建脚本或子模块。

## 3. 依赖矩阵

| 项目 | 当前已知 | 仍需闭合 / 负责阶段 |
| --- | --- | --- |
| GPU 代际 | A730v3，`0x07030002`，gen7-4-0 | 已闭合；M1 |
| GMEM / bank | 2 MiB；highest bank bit 16（O） | 与 Turnip/Mesa profile 交叉核对；M6 |
| GPU 窗口 | 主窗口 `0x3d00000+0x40000`，另有 CX_DBG C、RSCC、ISENSE、CX_MISC、QDSS、RDPM | XNU 只映射实际使用窗口；M2 |
| GMU 窗口 | stock：`3d68000/37000`、PDC `b290000/10000`、AO `3d40000/10000` | 与简化 DTSI 的 RSCC 划分逐寄存器核对；M2/M3 |
| IRQ | GPU 300；HFI 304；GMU 305。Linux 虚拟 IRQ 332/336/337 是 GIC 映射后的编号，不能写入 DTS 替代 SPI | XNU GIC 映射和 mask；M4/M5 |
| GPUCC / 复位 | `gpucc-waipio.ko`；GPU GCC/GPUCC 时钟、GX/CX GDSC、reset 存在 | XNU clock/reset/secure 访问路径；M3 |
| 电源 / OPP | 13 档、初始 11；已提取每档 freq/level/cx-level/bus-min/max/ACD、12 项 DDR 与 2 项 cnoc 原始表 | command-db、RPMh ARC、interconnect、TCS 所有权；M3。原始 FDT 数值不是可直接写入 XNU 的ARC/icc 编码 |
| GMU 固件 | yudi `gmu_gen70000.bin` 已提取并哈希固定 | 块布局、TCM/cache 分配和 HFI ACK；M3 |
| SQE | yudi `a730_sqe.fw` 已固定 | 上传、DMS/ME_INIT 差异、CP microcode 执行；M5 |
| ZAP | yudi 签名 `a730_zap.*` 和 8 KiB 保留区已确认；官方 `kgsl_util.c` L88/L154-L161 证实 `GPU_PASID=13`、`qcom_mdt_load` + `qcom_scm_pas_auth_and_reset(13)`，且 MDT 展开大小不得超过保留区 | XNU SCM 调用、保留区所有权和实际认证返回；M4 |
| SMMU | SID 0/1/2/5 + stream mask `0x400`；ACTLR、CB 数已知 | phandle→SID 解码、ASID/TTBR、页表层级、coherent/fault 处理；M2 |
| IOVA / DRAM | XNU 当前仅声明高地址一段 5 GiB | GPU 可访问地址宽度、BO pool、ZAP/fw/ring/scanout 隔离；M2/M5 |
| HFI | 官方 yudi 源码和未 strip 模块可离线分析 | 队列地址、共享内存、ACK、FW_INIT_RESULT；M3 |
| CP / fence | A740 ring/fence 可复用骨架 | A730 CP init、IB 标记、RPTR/WPTR、IRQ、超时/quiesce；M5 |
| Metal ABI | 21H461 `IOAcceleratorES` 136 B/168 项基础报告和 IOGPU text hash 存在 | IOGPU provider/userclient/start/client-contract 派生；私有结构、sandbox、 entitlements；M6 |
| Turnip / m2v | 官方固定版本面向 A740，但 Mesa 有 A730 支持 | 保持 chip id，验证 FD725 profile、编译/缓存和提交；M6 |
| 显示 | GOP Legacy CPU 路径已有基础 | GPU→GOP copy 的 NGPSwap sequence/fence、IOSurface 生命周期；M7 |
| 性能 | 官方有 `[vm map]`、`[bo memory]`、gpu-trace 和帧诊断 | yudi 先接计数与时间源，再测冷/热 pipeline；M8 |
| 启动参数 | 默认 board 957/1000 B（余 43 B）、54 switches；stage6 候选实测 949/1000 B（余 51 B，当时默认仍是 932 B）；preflight 硬下限 <1000，余量门槛是常设 ≥40 B（2026-12-20 由 50 B 调整，当日即 957/1000 B、43 B free）；switch 数 53→54 也发生在当日，是经记录的一次性例外（`yudi-gmu31-clock-write=0`） | 新增参数必须 budget-neutral（合并/替换或同提交给出删除项与前后字节数），不得静默删并行诊断；M0 |

## 4. 本轮已经完成的离线事项

### 4.1 固件闭环

- `logs/e5-firmware-20261203/inventory-gpu.txt` 从 7 项增至 8 项，新增 GMU。
- `proprietary-files.txt` 固定 GMU 与 SQE/ZAP 哈希。
- `firmware_inventory.py` 修复 `--vendor-root` 同时支持 vendor 挂载根目录和直接 `.../firmware` 目录。
- `scripts/test-firmware-inventory.py` 覆盖两种布局和 GMU 哈希。
- 实际结果：`gpu: ok=8, missing=0, mismatch=0`；6 项单元测试通过。
- 机器报告：`logs/gpu-firmware-verification-20261208.json`。

复现：

```sh
cd /home/gaojie/work/UniXNU-Yudi/UniXNU-yudi
python3 scripts/test-firmware-inventory.py
python3 scripts/firmware_inventory.py \
  --vendor-root .cache/firmware/stock-firmware/vendor \
  --group gpu --strict \
  --json logs/gpu-firmware-verification-20261208.json
```

### 4.2 FDT 机器审计

新增：

- `scripts/check-yudi-gpu-fdt.py`
- `scripts/test-yudi-gpu-fdt.py`
- `logs/gpu-hardware-profile-20261208.json`

结果：3 项测试通过；提取 7 个 GPU 窗口、3 个 GMU 窗口、13 个功耗档、IRQ、SID 原始单元格、SMMU ACTLR 和 ZAP 保留区。错误的 SM8550 PDC 与 A740 chip id 会被拒绝。该工具只解析证据，不生成可直接启用的 DTS。

```sh
python3 scripts/test-yudi-gpu-fdt.py
python3 scripts/check-yudi-gpu-fdt.py \
  --output logs/gpu-hardware-profile-20261208.json
```

### 4.3 原厂模块与官方源码固定

- 模块哈希、vermagic、Build ID：`logs/gpu-stock-module-20261208.txt`。
- `vendor_dlkm.img` 已提取到 `.cache/firmware/yudi-stock/images/`，模块位于 `.cache/firmware/yudi-stock/modules/`。
- 小米官方 yudi 源码固定到上述提交，可继续离线反汇编/结构核对。

### 4.4 固件归档生成器

新增：

- `scripts/build-yudi-gpu-firmware.py`
- `scripts/test-yudi-gpu-firmware.py`

已生成被 Git 忽略的 `build/yudi-gpu-firmware/yudi-gpu-firmware.S` 和 `firmware-inputs.json`，共 131,948 B 固件输入，定义 `native_adreno_firmware_image` / `native_adreno_sqe_firmware_image` 及长度符号。2 项测试通过，篡改会因哈希不符失败。

**尚未**把该归档加入 `[kernel].archives`，也未设置 `CONFIG_XNU_NATIVE_ADRENO`，所以当前镜像不会包含或执行它。ZAP 没有并入数组。

已用 `clang -target arm64-apple-ios17.0 -c` 编译为 ARM64 Mach-O，`llvm-nm` 确认上述四个符号；最新对象 SHA-256 为 `683f03f6eeea278d68bbb15b1a1878f449db5c3141eac1391c1cd1b9f2887e91`（加入 `.p2align 3` 后；旧值 `fbe724f25a6d7e9b9584d3597655c7086803de3f78183b83b242f005403f2dd9` 仅为首次生成记录）。这是目标格式检查，不是内核链接或硬件执行验证。

`porting.toml` 的 GPU 区域已更新但保持 `planned`；`python3 /home/gaojie/work/UniXNU-Yudi/UniXNU/scripts/porting-record.py check --device /home/gaojie/work/UniXNU-Yudi/UniXNU-yudi` 返回 `yudi: 15 structured areas checked`、rc=0。

### 4.5 GMU 最小离线候选

新增 `scripts/yudi-gpu/yudi_gmu.[ch]`、`test_yudi_gmu.c` 和 `run-host-tests.sh`：

- 使用官方 `AdrenoFirmwarePlanGmu` 解析 yudi GMU 镜像；真实结果为 15 个块、11 个 prealloc metadata、4 个非空 payload（57,032 B）。11 个 metadata 中 6 个需要平台预留（4 个 cache、2 个 noncached-kernel），5 个 ITCM/DTCM 按官方规则忽略；未知 VA、同址不同大小和分配失败均拒绝。
- 强制 `init → load_firmware → prepare → CM3 start → HFI start`；未初始化、未加载、高 32 位 IOVA、非 4 KiB 对齐表地址和越界轮询均拒绝。完整启动要求当前 yudi 固件的 4 个 payload 与 6 个非忽略 prealloc 全部匹配；成功后重复 reset/HFI INIT 为 no-op，完整加载后拒绝再次加载。
- 必需块白名单只描述本次 SHA-256 固定的 `gmu_gen70000.bin`，不是所有 gen7 固件或 `c500_gmu.bin` 备份的通用表；更换固件必须重新生成并审查清单。
- 按 yudi 官方 gen7 源码写入 boot config、HFI table、AHB fence `0x80c808a0`、`CM3_CFG=0x4052` 和 cache config；等待 `FW_INIT_RESULT & 0x1ff == 0x100`、`HFI_CTRL_STATUS bit0`。
- 加载分两阶段：先校验 metadata、完成全部 prealloc 与必需块检查，再执行任何 payload 写入；metadata 出现在 payload 后直接拒绝。必须显式 `yudi_gmu_init()`，全零对象不会隐式初始化。
- 超时、I/O、prealloc 或固件加载失败后 poison，不释放可能仍被 DMA 使用的资源；poison 不能被再次 `prepare/load` 清除，活动阶段禁止重载，零轮询在任何启动写之前拒绝。`yudi_gmu_init()` 仅允许在平台已 quiesce 并处理旧资源所有权后用于新会话。真实电源/SMMU/SCM/load_block/prealloc 由调用方平台后端负责。
- ASan/UBSan 主机测试通过，ARM64 Mach-O 对象生成成功。最新对象 SHA-256 `b6d958a088d8244054b29763712d9bf6c66eba1d4f3da1918be00aa57e0572bb`（R4 修复后；早期哈希仅见审查历史），测试输出 `logs/gpu-gmu-host-tests-20261208.txt`。

复现：

```sh
cd /home/gaojie/work/UniXNU-Yudi/UniXNU-yudi
scripts/yudi-gpu/run-host-tests.sh
```

独立 ARM64 静态归档：`build/yudi-gpu-host/arm64/libyudi-gmu-offline.a`，包含 `yudi_gmu.o` 与 `AdrenoFirmware.o`，导出 `yudi_gmu_init/load_firmware/prepare/start/start_hfi` 和 `AdrenoFirmwarePlanGmu`；SHA-256 `a646ceff9a21b38dd1b4edfee6086a71a02b8adfcf37b06ae9770438a682ecba`。该归档仅供后续平台层链接，未加入内核。

**边界**：没有接入 XNU 平台后端或内核归档，没有执行 MMIO、加载真实硬件、验证 HFI ACK，也没有进入 ZAP/CP。下一步是完成真实 clock/RPMh/SMMU/load_block/prealloc 的 XNU 平台后端与候选镜像，然后在单独授权下进行首次上机验证。

### 4.6 GPUCC 只读诊断接入与真实内核链接

新增 `scripts/YudiGpuDiag.cpp`、`scripts/build-yudi-gpu-diag.py` 和 `scripts/test-yudi-gpu-diag.py`。这不是 A730 provider，也不调用上述 GMU 状态机：

- 只映射 GPUCC `0x03d90000 + 0xa000`，读取 CX/GX GDSC、CX/GX GMU branch、GMU/XO RCG 的 8 个寄存器；没有任何 MMIO 写、reset、clock vote、GMU/AO/RSCC/SMMU 窗口访问或固件加载。
- `gen7_reg.h` 的两个 KGSL 字偏移经 GPU 主窗口和 GPUCC bias 换算：`(0x26442 << 2) - 0x90000 = 0x9108`、`(0x26541 << 2) - 0x90000 = 0x9504`，与运行时 FDT 的 `qcom,gdsc@3d99108`、`syscon@3d99504` 一致；其余 6 个字节偏移直接来自 `gpucc-waipio.c` 的 `cmd_rcgr` / `halt_reg`，CFG 为 `cmd_rcgr + 4`。
- 显示探针提供 weak `yudi_gpu_diag_probe()`，默认返回 `KERN_NOT_SUPPORTED`，不会伪装成功。只有候选归档被 `force_load` 后，强定义才覆盖它。`native_legacy_display_late_probe()` 首先检查 `yudi-gmu` 并启动线程，因此即使 `pendingDisplay` 缺失或显示发布失败，诊断仍有机会运行。
- `yudi-gmu=1` 是唯一已实现阶段；其他非零值返回 `KERN_INVALID_ARGUMENT`。`yudi-gmu-delay` 默认 25 秒。未提供该启动参数时不启动线程、不初始化额外日志、不映射寄存器。源 `configs/yudi_defconfig` 和 `board.toml` 的 `kernel_args` 均未加入 `yudi-gmu`。
- board 的归档构建步骤包含 `build-yudi-gpu-diag.py`，所以常规构建会生成 archive；**源 defconfig 默认不链接它**。候选链接只修改输出目录中的活动 `.config`，可用同一脚本幂等启用/移除。

活动 `.config` 的坑：`unixnu build kernel` 不会从源 defconfig 重新生成它。修改 `configs/yudi_defconfig` 后必须先运行 `unixnu defconfig yudi_defconfig`，否则可能编译成功却仍链接旧参数。2026-12-08 第一次完整内核 `1a0aa9354a5e99d6acf6301ba7363a8a32ccdebe9db4ee8411d9c32967a06a92` 就因此只有 weak 桩，已判定为无效候选；刷新活动配置并 `--enable-link` 后，R6 前候选 `756fc736…` 验证了强链接。修复 R6 的重复键/空白/映射释放问题后，最终候选为：

```text
kernel sha256 d3e062925da22b2d1c413b0b4f229944065879427ca093e253d3ffccdc7a294d
实际链接 archive sha256 87ae3b7886f32c828e57301920b6f2c039a54a7c5a38f41792a11a5f9cd66c25
_yudi_gpu_diag_probe: external（非 weak）
8 个寄存器名称、格式串和 stage=1 边界字符串均存在
kernel log errors: 0
```

该哈希只证明候选内核编译、prelink 和链接，不证明运行、寄存器可读或 GPU 已上电。最终 GPUCC 源 SHA-256 为 `47be60a4d1770f5d1e003363c3686728025dc0c59212665b11a9287bc6da0738`，显示探针源 SHA-256 为 `05e374780edfa250080062fd17bd9dd040a9ff1c604744303e425e3dfccef104`。完整构建会把脚本复制到输出树，归档因编译路径/环境而可能得到不同哈希；后来的默认重建还会覆盖输出树归档。

**2026-12-08 基线纠正**：上述 `d3e06292…`/`ca32bfb3…` 虽通过 GPUCC 链接检查，但随后发现 ArmDTPlatform 已于 11:52:51 从交接冻结的 `5bc75bf`（PSCI `haltRestart`）切到 `main/e8bd8d5`。二进制核对显示 v11 `8ccea8dc…` 有 `ArmDTPlatform::haltRestart`，而 `d3e06292…` 没有。因此 `candidate-final/` 已加 `SUPERSEDED-missing-psci.txt`，**禁止上机**；以恢复 `5bc75bf` 后重建的 `candidate-psci/` 为准。候选验收新增两个同时成立的条件：非 weak `yudi_gpu_diag_probe` 与 `ArmDTPlatform::haltRestart`。最终哈希以 `candidate-psci/deliverable-sha256.txt` 为准。

候选复现与恢复：

```sh
cd /home/gaojie/work/UniXNU-Yudi/UniXNU-yudi
UNIXNU=/home/gaojie/work/UniXNU-Yudi/UniXNU/unixnu
OUT=/home/gaojie/work/out
T=$OUT/yudi/ipados-17.7.11-21H461/yudi

# 仅在源 defconfig 变更后需要；会重建活动 .config。
"$UNIXNU" defconfig yudi_defconfig -D . --os 17 --out "$OUT"
python3 scripts/build-yudi-gpu-diag.py
python3 scripts/build-yudi-gpu-diag.py --enable-link
JOBS=16 scripts/dev/build-all.sh kernel

# 验证强符号后保存候选 kernel，再恢复默认活动配置。
xcrun llvm-nm -m "$T/kernel/kernel.macho" | grep ' _yudi_gpu_diag_probe$'
python3 scripts/build-yudi-gpu-diag.py --disable-link
cmp build/yudi-gpu-diag/baseline/config "$T/.config"
```

`--disable-link` 要求恰好一个归档键；它只删除由启用步骤追加到末尾的 flag 和一个空格，其他空白原样保留，重复执行返回 `unchanged`。若手工移动过 flag 或编辑过其他归档，脚本拒绝猜测，必须先审查差异。候选 kernel、活动配置和改动前本地产物保存在被 Git 忽略的 `build/yudi-gpu-diag/{candidate-final,candidate,baseline}/`；其中 baseline 是改动前本地产物快照，不替代用户确认的“最近一次实际启动良好”镜像。

已另行生成**未刷写、未启动**的最终一次性候选包，放在 `build/yudi-gpu-diag/candidate-psci/`。旧 `candidate-final/` 缺少 PSCI 修复，`candidate/` 还是 R6 前版本，两者均已标记禁止上机：

| 文件 | SHA-256 | 说明 |
| --- | --- | --- |
| `kernel.macho` | `eecfc024a989e5fb1676afa7ed18094c420e5959d3af7b9e2254689749222673` | 同时含 `ArmDTPlatform::haltRestart` 和非 weak `yudi_gpu_diag_probe`；prelink 完成 |
| `payload.img` | `282f21b3c9be9a55f012979278753ceaa8dd67cedd7d8ac81e8a88aeee116991` | 64 MiB FAT；普通与安装条目均带 `yudi-gmu=1`，安装条目仍需用户确认才追加 `data-reset=1` |
| `vendor_boot.img` | `0fd2cb14f401067d62d7cd96d6b9eadbbfafaf7fbd2c5f97a3b0cf0512931144` | 100,663,296 B；ramdisk 与上述 payload 一致，stock base DTB 未变 |

PSCI 基线：ArmDTPlatform 主仓记录为 `e8bd8d5`，其工作树已应用设备仓 `patches/armdt-platform/0001-yudi-psci-halt-restart.patch`（补丁 SHA-256 `e309cd8e…`），源码 blob `ae0f084…` 与 `5bc75bf` 完全一致。该 tracked modification 会让 `feeds.update_submodules()` 跳过重置；仅 checkout 到 `5bc75bf` 而无 dirty diff 仍会被构建系统恢复为 `e8bd8d5`，不能作为复现方法。

直接从 FAT 提取的 `EFI/UniXNU/Payloads/kernel.macho` 与上述内核逐字节一致；该次 `unixnu.toml` 的命令行是 964 B，含一个 `yudi-gmu=1`，无自动 `data-reset`。这是因为一次性构建树当时还保留默认 `yudi-iocount-trace=1`；board 默认参数后来移除了该项，当前为 957/1000 B（43 B free、54 switches；2026-12-21 复核，撰写时为 932 B），不能拿旧 964 B 当作新候选的实测长度。默认 board 未加入 `yudi-gmu`，也未修改 DTS、defconfig、A/B 槽或分区。`read-yudi-log.py` 的关键节点过滤已包含 `yudi-gmu:`，完整 kmsg 始终保留全部行。

### 4.7 首次真机 GPUCC 只读结果（2026-12-08）

候选 `candidate-psci/vendor_boot.img 0fd2cb14…` 已在用户明确授权后写入 `vendor_boot_b`，并以 `boot.img dce319bc…` 执行 `fastboot boot`；未切槽、未刷其他分区、未 data-reset。用户确认进入桌面，随后手动复位到 fastboot。

- 操作记录：`logs/device-20261208-gpucc-psci-boot.log`、`logs/device-20261208-gpucc-read.log`。
- 新 boot session：`D1D23DE3-C93A-422C-8428-AF1C4C8A69AF`；`boot-args` 明确包含一个 `yudi-gmu=1`，不是旧 session。
- 完整日志：`logs/yudi-log-D1D23DE3/kmsg-stream.txt`；报告：`logs/yudi-log-D1D23DE3/report.md`。stream 2,567,890 B，`ring_overruns=0 dropped=0 overflow=0`。
- 13:30:36 临时刷 stock `vendor_boot_b` 并启动 recovery；13:34 读取日志；13:36:48 已恢复 `candidate-psci 0fd2cb14…`，设备留在 fastboot。

实际输出（kernel monotonic timestamp，不是墙钟）：

```text
[43073.332240] yudi-gmu: thread start=0x0 stage=1
[43098.651996] yudi-gmu: session stage=1 GPUCC base=0x3d90000 mapped; read-only
[43098.664108] yudi-gmu: cc+0x9108 cx_gdscr=0x0022f001
[43098.674397] yudi-gmu: cc+0x9504 gx_domain_misc3=0x003c0001
[43098.684779] yudi-gmu: cc+0x913c cx_gmu_clk=0x80002221
[43098.694614] yudi-gmu: cc+0x90bc gx_gmu_clk=0x80000000
[43098.704032] yudi-gmu: cc+0x9318 gmu_rcg_cmd=0x80000000
[43098.713298] yudi-gmu: cc+0x931c gmu_rcg_cfg=0x00000000
[43098.722402] yudi-gmu: cc+0x9010 xo_rcg_cmd=0x00000000
[43098.731289] yudi-gmu: cc+0x9014 xo_rcg_cfg=0x00000000
[43098.739927] yudi-gmu: stage=1 complete; GMU/SMMU untouched, no reset/firmware access
[43098.750354] yudi-gmu: probe rc=0x0
```

结论边界：

- **通过**：XNU 下可映射并读取 GPUCC 窗口；8 个已核对偏移均完成读取，没有在第一次访问时挂死；诊断正常返回，且本次候选可进入桌面。
- **不能据此宣称**：CX/GX 已按官方序列上电、GMU 时钟已投票、RCG 频率已确定、GMU/AO/RSCC 可访问、SMMU/RPMh/SCM 已工作或 PSCI 重启路径已在本轮实测。寄存器原始值需与官方 clock/GDSC 位定义和后续受控实验一起解释；本轮没有任何写操作。
- 下一步先离线解读这些值并完成 M1/M2 的窗口、clock/reset 与 SMMU 所有权核对。未获得新的电源/reset 证据前，不读取 GMU 窗口、不加载固件、不进入 HFI/CP。

### 4.7.1 GPUCC 值与资源归属的离线解读（2026-12-08）

以下只解释原始位，不是电源/clock 投票或硬件初始化成功的证据：

| 项目 | 原始值 | 有据解释与限制 |
| --- | --- | --- |
| `cx_gdscr` `cc+0x9108` | `0x0022f001` | bit0 `SW_COLLAPSE=1`、bit1 `HW_CONTROL=0`、bit31 `PWR_ON=0`。但 stock CX GDSC 节点有 `hw-ctrl-addr=<0x30>`，指向 `0x3d9953c`；该 Linux 版本在有 `hw_ctrl` 时从这个独立 regmap 读取供电状态。因此 `0x9108` 的 bit31 不能单独作为 CX 最终断电结论，必须补读 `0x953c`。 |
| `gx_domain_misc3` `cc+0x9504` | `0x003c0001` | bit0 为 GMEM clamp I/O；置位表示 GX/GFX rail 关闭路径中的 clamp 状态。官方 GX 上电流程会先清这个位，本次没有写操作。它不是 GX GDSCR，也不能替代 `0x905c` 的 PWR_ON/reset 状态。 |
| `cx_gmu_clk` `cc+0x913c` | `0x80002221` | bit0 请求使能为 1，但 bit31 `BRANCH_CLK_OFF=1`，对 `BRANCH_HALT` 而言 clock-off；不能声称 GMU CX clock 已运行。高位的等待/配置字段未在本轮逐项解释。 |
| `gx_gmu_clk` `cc+0x90bc` | `0x80000000` | bit0=0、bit31=1，GX GMU branch 未请求使能且 clock-off。 |
| `gmu_rcg_cmd/cfg` | `0x80000000/0` | CMD bit31 `ROOT_OFF=1`，无 UPDATE/DIRTY；CFG 的 src-sel/div/mode/hw-clk-control 全为 0。root-off 与上述 branch off 一致；CFG=0 本身不能证明实际输入频率，也不代表已配置为某个 OPP。 |
| `xo_rcg_cmd/cfg` | `0/0` | 无 ROOT_OFF/UPDATE，CFG 选择 SRC=0、div=0；按 RCG 公式 `hid_div=0` 时不分频，SRC=0 对应 BI_TCXO。仍需结合 `xo_clk_src` 的 enable 与实际父 clock，不能仅凭 CFG 断言所有 CXO 用户已开。 |

窗口结论进一步收敛为：

- stock GMU `0x3d68000+0x37000` 与简化 DTSI `0x3d6a000+0x35000` 的结束地址均为 `0x3d9f000`；后者是前者的后 `0x35000` 字节子区间，不是两个互不相关的地址。前者还覆盖 `0x3d8b000+0x2000` isense、整个 GPUCC `0x3d90000+0xa000` 和末尾 `0x3d9e000+0x1000` cx_misc。这是 stock regmap 的宽窗口重叠描述，不能解释成这些模块归 GMU 独占，也不能自行把映射范围取并集后无差别访问。
- AO `0x3d40000+0x10000` 不在 GMU 或 RSCC 内，简化 DTSI 完全缺失；RSCC `0x3d50000+0x10000` 位于 GPU 节点的 `reg-names="rscc"`，不是 GMU 的第二个 reg。官方 `gen7_gmu_reg_probe()` 只向 GMU regmap 添加 `gmu` 与独立的 `gmu_ao_blk_dec0`，RSCC 另有 `gmu->rscc_virt` 映射。
- stock GPUCC clock/reset 索引已保留在扩展 profile：GMU `gmu_clk=<&gpucc 4>`、`cxo_clk=<7>`、`ahb_clk=<0>`、`hub_clk=<22>`；SMMU 另有 `hlos1_vote_gpu_smmu=<18>`。GPU 仅显式引用 reset `freq_limiter_irq_clear=<8>`（字节偏移 `0x9538`），而 CX/GMU/GX BCR `1/5/6`（`0x9104/0x9314/0x9058`）属于 GDSC/reset 驱动职责，不能在 XNU 中无所有权地直接释放。
- CX/GX 的上游资源分别是 RPMh ARC `cx.lvl` 与 `mxc.lvl` 下的 GFX voter；GMU 还引用 AOP QMP mailbox。原始 FDT 只证明这些引用存在，不证明 XNU 已实现 RPMh ARC、command-db、AOSS QMP、interconnect 或 reset provider。`adreno_gen7_rpmh.c` 的 ARC/BCM 表必须从 yudi command-db/BCM 数据生成，不能把 `qcom,level` 数字直接写成 RPMh 命令。

SMMU 结论：该内核 `drivers/iommu/arm/arm-smmu/arm-smmu.c` 的 `arm_smmu_of_xlate()` 明确把第一个 cell 放入 SMR.ID、第二个放入 SMR.MASK。因此 `(0,0x400)/(1,0x400)/(2,0x400)/(5,0x400)` 是四组 masked stream 路由，分别匹配 SID `n` 与 `n|0x400`（bit10 被忽略），不是 `(SID, ASID)`，也不是 context-bank 编号。`GPU_PASID=13` 则只用于 ZAP 的 SCM PAS 认证。XNU 的 bank、ASID、SMR slot 仍须由平台分配、加锁并读回；现有 `ArmSmmu4K` 只支持 exact SMR，尚不能直接实现这些 masked 路由。Linux 还会对完全被已有条目覆盖的请求复用 SMR，并拒绝任何部分重叠冲突；即使复用同一 SMR，不同 master/domain 的 S2CR 与 context bank 仍需分别核对。

新增 `scripts/yudi-gpu/yudi_gpu_profile.[ch]` 固化上述窗口、偏移和路由；`test_yudi_gpu_profile.c` 覆盖包含/重叠、寄存器位和 mask 匹配，`test-yudi-gpu-fdt.py` 将 C 常量与 stock FDT 的 clock/reset 单元格交叉校验。它们不映射硬件、不执行 MMIO 写，也不启用 GPU 节点。

### 4.7.2 扩展 GPUCC 快照真机结果（2026-12-08）

`candidate-extended/vendor_boot.img 40d176a7…` 经用户明确授权写入 `vendor_boot_b`，并以 `boot.img dce319bc…` 启动；未切槽、未写其他分区、未 data-reset。用户确认进入桌面，随后手动复位 fastboot。新 session `C98C1744-1A5E-437F-84F3-B59898D9F263`，实测 boot-args 943 B、唯一 `yudi-gmu=1`、无 iocount trace。19 个寄存器全部读出，`stage=1 complete`、`probe rc=0x0`，report 无 panic、无 stream overrun/dropped/overflow。证据：`logs/yudi-log-C98C1744/`、`logs/device-20261208-gpucc-extended-boot.log`、`logs/device-20261208-gpucc-extended-read.log`。

新增 11 项：

```text
cc+0x953c cx_hw_ctrl=0x00005ff4
cc+0x905c gx_gdscr=0x0022f001
cc+0x911c ahb_clk=0x00000000
cc+0x9144 cxo_clk=0x80000001
cc+0x9148 hub_cx_clk=0x80000001
cc+0x7000 smmu_hlos1_clk=0x80000000
cc+0x9150 memnoc_gfx_clk=0x80004220
cc+0x9104 cx_bcr=0x00000000
cc+0x9314 gmu_bcr=0x00000000
cc+0x9058 gx_bcr=0x00000000
cc+0x9538 freq_limiter_bcr=0x00000000
```

解释边界：

- `cx_hw_ctrl` bit31=0；`gx_gdscr` 与 `cx_gdscr` 同为 SW_COLLAPSE=1、PWR_ON=0。这与 GPU 域当前未按完整上游序列启用一致，但不证明某个独立 RPMh 轨的电压为零，也不允许据此直接写电源序列。
- `cxo_clk`、`hub_cx_clk` 的 bit0=1 且 bit31=1；`smmu_hlos1_clk` bit0=0、bit31=1；`memnoc_gfx_clk=0x80004220`。对使用 `clk_branch2`/`BRANCH_HALT` 的分支，这些 CLK_OFF 状态表示未就绪或硬件门控/空闲，不等于所有相关逻辑都无时钟。`ahb_clk` 使用 `BRANCH_HALT_DELAY`，不能套用同一 bit31 就绪判据，故 `0` 只记录原值。
- 四个 BCR 均为 0，表示 BCR 的 BLK_ARES/复位控制位未置位；不等于 reset 已按顺序释放、电源/clock 已就绪或 GMU 可访问。
- 本次仍没有任何 MMIO 写、clock vote、RPMh/ICC 命令、reset 操作，也没有读取 GMU/AO/RSCC/SMMU 数据窗口。不能据此声称 SMMU 已工作或 GMU/HFI 可启动。

读完 recovery 后已于 17:45:31 将 `40d176a7…` 恢复到 `vendor_boot_b`，设备留在 fastboot，槽位 b。下一项若进入电源/reset 实验，必须先给出单一假设、最小写入集合、顺序/超时/回退和单独授权；不得把本次只读快照直接升级成 GMU 固件加载。

### 4.7.3 AOP command-db 离线解析与只读取证准备（2026-12-08）

`kgsl_pwrctrl_enable_cx_gdsc()` 的上游路径先经过 regulator/RPMh，而 `gen7_gmu_enable_clks()` 还要设置 GMU/HUB 频率；`gen7_gmu_first_boot()` 随后执行 AOP ACD、PDC/RSC、互连和固件步骤。现有 XNU 树未找到可直接复用的 yudi RPMh ARC/command-db/AOSS QMP/ICC provider，因此没有依据直接写 GDSC/BCR 或 clock enable。

stock FDT 的 `/reserved-memory/aop_cmd_db_region@80860000`（`compatible="qcom,cmd-db"`、`no-map`、`reg=<0x80860000 0x20000>`）提供了更安全的输入证据。`logs/keyboard-stock/cmd-db.bin` 为 0 字节失败残留，不能使用；真实 DB 尚未取得。

新增 `scripts/yudi-gpu/yudi_cmd_db.[ch]` 按固定 `202c7eaa` 的 `cmd-db.c` 解析 144 B `cmd_db_header`（8 B 固定字段 + 8×16 B `rsc_hdr`）、24 B entry、资源名与 aux 数据；所有表和目标 aux 均做边界检查。`test_yudi_cmd_db.c` 使用明确标注的合成 fixture 覆盖 ARC/BCM 查询、u16 表、magic/count/越界/长名称负例；**这些测试不代表已读取 yudi 真机 DB**。

`YudiCmdDbProbe.cpp` 是独立的只读快照，映射 `0x80860000+0x20000`，只输出 `cx.lvl/gfx.lvl/mx.lvl` 的 ARC 项、同名 VRM 项（若存在）以及 `SH0/MC0/ACV/CN0` BCM 项的地址、版本、长度和最多 32 B aux；不发送 RPMh/AOP 消息、不写 GDSC/clock/reset、不访问 GMU/AO/RSCC/SMMU。启动参数为一次性 `yudi-cmddb=1`，与 `yudi-gmu` 线程独立且默认关闭；候选不同时运行两个实验。

只有取得真实 `cx.lvl/gfx.lvl/mx.lvl` ARC 表、资源地址和 `SH0/MC0/ACV/CN0` BCM aux 后，才能把 FDT 的 `qcom,level/cx-level` 映射为 HFI/RPMh 所需的 header level、vote 和 BCM 总线编码；这些值仍不能直接当作 XNU 已具备投票能力或硬件已上电的证据。

v3 候选 kernel `dc6899b3…`/vendor_boot `5016b516…` 在 session `7EDD8F5B-36B0-4D29-94AB-F58CA24ECBF6` 完成 129 项目录枚举，证实该设备 **ARC slv_id=3、VRM=4、BCM=5**，与同提交 `include/soc/qcom/cmd-db.h` 一致。v4 候选 kernel `2dd5edff…`/vendor_boot `195b98d7…` 在 session `88C492BC-5808-4283-ADDC-55A4230A5D76` 取得目标 aux；原始值与离线映射见 `logs/yudi-log-88C492BC/cmd-db-values.json`：

- `cx.lvl addr=0x30000`：`[0,0x10,0x40,0x80,0xc0,0x100,0x180,0x1a0,0x1b0,0x1c0]`；
- `gfx.lvl addr=0x30050`：`[0,0x30,0x38,0x40,0x50,0x60,0x80,0x90,0xc0,0xe0,0x100,0x140,0x180,0x1a0]`；
- `mx.lvl addr=0x30010`、`mxc.lvl addr=0x300a0`：均为 `[0,0x10,0xc0,0xe0,0x100,0x140,0x180,0x1a0,0x1c0]`；
- `SH0=0x50004`、`MC0=0x50000`、`ACV=0x50058`、`CN0=0x50038`，aux 解出 `unit=4096,width=4`，vcd 分别为 3/3/2/1。

FDT 的 13 个 GPU power levels 全部能映射到 `gfx.lvl`，其 CX 请求也全部能映射到 `cx.lvl`。**ARC TCS data 是 `hlvl` 索引，不是 `vlvl` 原始值**：例如 `cx.lvl` 的 `vlvl=0x180` 对应 `hlvl=6`，所以 ACTIVE vote 的数据必须是 6。HFI dependency vote 则是另一套位域：`cur_vlvl[31:16] | mx_sec[15:8] | gfx_pri[7:0]`，不能与 RPMh TCS 的 `hlvl` 混用。

stock FDT 还明确：GPU `vddcx`/GMU CX 为 `0x3d99108` 的 CX GDSC，父 supply 是 `cx.lvl/pm8350c-s6-level`；`vdd`/GX 为 `0x3d9905c` 的 GX GDSC，父 supply 是 `mxc.lvl` 的 GFX voter，其上游为 `gfx.lvl/pm8350-s5-level`。因此不能只投一个 `gfx.lvl` 就宣称 GX 已按序上电。

首次候选 `11795254…` 在 session `100D3DD9-8DFB-4D60-AF9B-F2547F1C2FA2` 中证明 `0x80860000` 可映射且初始化返回 0、无 panic/stream loss，用户确认进入桌面；但所有目标查询均为 `lookup=-1`。独立复核随后发现该版把 `rsc_hdr` 误作 12 B、`data[]` 误作 128 B；固定源码实际为 `reserved[3]` 使 `rsc_hdr=16 B`、`data[]=144 B`。因此“未找到资源”不能解释为 DB 没有这些项。修正版使用真实布局、允许非终止 slave 的零 count、拒绝奇数 header offset，并输出每个 slave 的原始 header/data/count/version；旧候选结果只作为内存可访问证据，不作为 ARC/BCM 表。读完 recovery 后已于 18:51:29 恢复 `40d176a7…` 到 `vendor_boot_b`。

### 4.7.4 CX 上电后的 clock 快照与最小 AHB/SMMU gate 候选（2026-12-08）

`yudi-gpuclk=1` 候选 kernel `71e9e064…`、payload `90e9edf9…`、vendor_boot `1c75bcf2…` 在 session `A74D8623-88B0-4605-8B7E-A551F2CB0F2C` 完成 16 项只读快照；无 panic、ring loss，`probe rc=0`。这次不是沿用旧 session：boot-args、日志 UUID 和 clock 行均属于本次启动。

CX vote/enable 成功后：

```text
cx_gdscr=f822f000 cx_hw_ctrl=80001fe0
cx_gmu=00002221 cxo=00000001 hub_cx=00000001 hub_aon=00000001
ahb=00000000 smmu_hlos1=00000000 memnoc_gfx=00004220
gx_gmu=80000000
gmu_rcg_cmd=00000000 hub_rcg_cmd=00000000 xo_rcg_cmd=00000000
collapse: gdscr=f822f001 hw_ctrl=00001fea
```

解释边界：`cx_gmu/cxo/hub_cx/hub_aon` 的 `CLK_OFF` 已清除，GMU/HUB/XO RCG 的 ROOT_OFF 也为 0；这不等于 GMU 已上电、固件可访问或频率已按 OPP 配置。`ahb=0` 对 `BRANCH_HALT_DELAY` 只记录原值，不能把 bit31 套用到它；`smmu_hlos1=0` 表示 bit0 未请求且原值没有 `CLK_OFF`，仍需在有请求后按 `BRANCH_HALT_VOTED` 检查。`gx_gmu=0x80000000` 与 GX 尚未处理一致。

新增 `scripts/yudi-gpu/yudi_gpu_clock.[ch]` 和主机测试。`stage=2` 的唯一 clock 写范围为：

| 目标 | 偏移 | 操作与完成判据 |
| --- | --- | --- |
| `gpu_cc_ahb` | `0x911c` | 读改写仅置/清 bit0；enable/disable 后 `IODelay(10)`，不把 bit31 当失败 |
| `gpu_cc_hlos1_vote_gpu_smmu` | `0x7000` | 读改写仅置/清 bit0；enable 按 `!(val&BIT31) || (val&0x70000000)==0x20000000` 轮询 200×1 µs；voted disable 走 10 µs 延迟路径 |

enable 返回 `1` 仅表示本次新增请求，`0` 表示进入前已有请求，负值为错误。探针只撤销自己新增的 bit0，不清掉其他消费者的既有请求；SMMU 超时也只在本次置位时回退。任一步失败仍继续撤销本调用请求并执行 CX collapse。没有 RCG/PLL/BCR/GX/GMU/AO/RSCC/SMMU 数据窗口或固件访问。

候选 `build/yudi-gpu-clock-probe/candidate-stage2/`：kernel `6a6b921d…`、payload `10ba7da8…`、vendor_boot `7e80a929…`、boot `dce319bc…`；普通/Install 参数均 946 B 且只有一个 `yudi-gpuclk=2`。FAT kernel 与 vendor ramdisk 已逐字节核验，实际链接对象/归档哈希见 `seal.json`。该镜像已上机，结果见下一小节；**整体 rc=0 不代表 AHB 已使能或 GPU 加速可用**。

读完 stage1 recovery 日志时，B 槽是临时 stock `fce671b5…`，不是已恢复的 `40d176a7…`。任何恢复、stage2 刷写或启动均需重新确认设备状态和逐次授权。

#### Stage 2 真机结果：SMMU vote 通过，AHB 不能称已使能

经单独授权，23:05 仅写 `vendor_boot_b=7e80a929…`，23:12:54 `fastboot boot dce319bc…`；用户返回 fastboot 后，23:26 又经单独授权临时启动 stock recovery 读日志。新 session 为 `2EA920E3-4CB8-4BFB-B316-E6ED14506A47`，无 panic、ring loss，进入桌面，`probe rc=0`。实际 gate 行：

```text
gate ahb enable rc=1 value=00000000
gate smmu_hlos1 enable rc=1 value=00000001
gate ahb disable rc=0 value=00000000
gate smmu_hlos1 disable rc=0 value=00000000
collapse-write rc=0 gdscr=f822f001 hw_ctrl=00001fea
end rc=0 gate=0 collapse=0
```

- **SMMU HLOS1**：本次新增 bit0 请求，回读为 1，官方 halt 轮询通过；撤销后为 0。这只证明该 branch vote 路径在本次 CX 窗口可写且状态检查通过，不证明 SMMU context、页表或 DMA 已工作。
- **AHB**：函数返回 1 只表示本次把 bit0 从 0 改为请求值；10 µs 后回读仍为 0。由于 `BRANCH_HALT_DELAY` 本来就不检查 bit0/CLK_OFF，`gate=0` 和 `probe rc=0` **不等于 AHB 已使能或时钟已运行**。也不能仅凭回读 0 判定 MMIO 写失败；`memnoc_gfx=0x4220` 同样 bit0=0。
- 量产 `gpucc-waipio.ko`（BuildID `cf1800e6…`）的原始 `clk_branch`/`clk_regmap` 结构已离线核实：AHB `hwcg=0, halt/enable=0x911c, mask=1, halt_check=2(DELAY)`；SMMU `halt/enable=0x7000, mask=1, halt_check=0x80(VOTED)`，与固定源码一致。GPUCC FDT 节点没有 protected-clocks/HWCG 属性。
- 官方 `gen7_gmu_first_boot()` 在 CX 后先设置 `gmu_clk` 和 `hub_clk`，再 `clk_bulk_prepare_enable()`；KGSL 还会按节点和 IOMMU 列表启用其他时钟。**yudi 的 gen7-4-0 core 未设置 `gmu_hub_clk_freq`，`gen7_init()` 使用默认 150 MHz；200 MHz 是 A740/gen7-6-0 等其他 core 的值，不能套用。** 150 MHz 对应 HUB 频率表的 `GPLL0_OUT_MAIN_DIV / 2`。当前 HUB divider/RCG CFG=0 不能证明完整父时钟配置。因此下一步转为还原完整 GMU/HUB clock-reset 顺序和 GX 前置条件，不重复盲写 AHB，也不直接映射 GMU 或加载固件。

独立审查无已证实 major；其“无其他 GPUCC 并发写入者”前提经活动链接配置和源码核对。审查建议的 SMMU 超时回滚 10 µs、缺 delay 拒绝 disable、200 次/NOC-FSM 测试已补入后续源码与主机测试，**没有改写已上机的 stage2 镜像或哈希**。

23:45:26 经单独授权已将 `40d176a7…` 恢复到 `vendor_boot_b`，`current-slot=b`，设备留在 fastboot，未启动或 set_active。

### 4.7.5 完整 GMU/IOMMU clock 与 GX reset 离线矩阵（Task 16）

新增 `scripts/check-yudi-gpu-clock-sequence.py` 和 `scripts/data/yudi-gpu-clock-reset-matrix.json`，由固定源码、stock FDT 与量产 `gpucc-waipio.ko` 生成/核对；Task16 初版为 7/7，Task17 增加 GPLL0/safe-CXO/bulk 顺序及函数体负例后为 **9/9**。它是分析产物，不是可执行的 XNU clock provider，也不包含设备写路径。

**时钟分组不能混用：**

| 组 | 成员与关键偏移 |
| --- | --- |
| GMU bulk | GPUCC `gmu_clk=4`、`cxo=7`、`ahb=0`、`hub=22`；GCC `axi=25` 实际是 `gcc_ddrss_gpu_axi @0x81154 / HALT_SKIP`，`memnoc=45 @0x81010 / VOTED` |
| IOMMU bulk | 单独的 CX GDSC + `gpu_cc_cx_gmu`、`gpu_cc_hub_cx_int`、`hlos1_vote=18`、GCC MEMNOC45、`snoc_dvm=46 @0x81018 / DELAY`、GPUCC AHB；访问 SMMU 寄存器前由 `kgsl_iommu_enable_clk()` 开启。驱动候选表有 10 个名称，`devm_clk_get` 失败即跳过；stock FDT 引用其中 6 个，实际成功获取/启用数需运行时确认，不能固定写成 6 个 |
| GCC GPU 配置 AHB | `gcc_gpu_cfg_ahb=42 @0x81004`，不是 GPUCC `0x911c`，也不是 GCC25 |
| `apb_pclk` | FDT `<0x8c>` 指向 AOSS QMP provider；`CONFIG_QCOM_KGSL_QDSS_STM=n` 时 GMU probe 将其置 NULL。不能自行改成 QDSS 窗口或新增 MMIO |

**频率事实：** GMU 默认首档 200 MHz、次档 500 MHz；gen7-4-0 未设置 `gmu_hub_clk_freq`，所以 HUB 使用 `gen7_init()` 的默认 **150 MHz**，不是其他 core 的 200 MHz。200M GMU 行和 150M HUB 行都选 `P_GPLL0_OUT_MAIN_DIV`，parent map 硬件 `src_sel=6`，`F()` 展开的 raw pre_div 分别为 2 和 3；在 `HW_CLK_CTRL_MODE` 下推导 CFG 字段分别为 `0x00100602`、`0x00100603`。量产 `.ko` 的 freq table、`cmd_rcgr=0x9318/0x93ec` 和 parent map 已核对一致，但 **GPLL0 实际输出、当前运行时 CFG、set-rate 的 safe-config/update 过程尚未验证**，不能把推导值直接写入。

**GPLL0 父源链（待实测）：** `gcc_gpll0` 的 `MODE/L_VAL/ALPHA/USER_CTL` 分别在 GCC `0x0/0x10/0x14/0x18`；`gcc_gpll0_out_even` 的 post-div 字段 shift=10，`raw 1` 对应 /2。GCC `0x62000` bit15/bit16 分别是 GPU GPLL0 main/main_div branch request，不能把 bit15 当作 div。频率解码使用 LUCID_EVO 的 `L[15:0]` 和 16-bit ALPHA：`19.2 MHz*L + (19.2 MHz*ALPHA >> 16)`，向上取整 kHz；未锁定或 L=0 时不得声称频率有效。stage3 只读快照用于闭合这些输入，`measured_rate_hz` 仍为 null。

**safe-config 不是单次 CFG 写：** GMU/HUB/XO 都设置了 `enable_safe_config=true`。未 prepared 时 `set_rate` 只缓存 `current_freq`；真正切换发生在 enable：force `CMD.ROOT_EN` → CFG/UPDATE → 清 force。disable 同样先 force，再切到独立 `cxo_f`（source 0、`pre_div=1`，因此 raw 也为 1），最后清 force。**source 0 不设置 `CFG.src_sel[10:8]`，所以 CXO 目标字段是 `0x00100001`，不是 `0x00100101`。** HUB 频率表没有 CXO，不能调用会返回最低 150 MHz 行的查找来代替 `cxo_f`。UPDATE 轮询为 500×1 µs、超时 `-EBUSY=-16`；底层 `configure()` 不自行管理 ROOT_EN，也不回滚 CFG。`force_root()` 仅 RMW bit1，尚未实现 Linux 对 `ROOT_OFF` 的开启轮询；父源 prepare/enable、CBCR、prepared/enable 状态和 GCC 投票仍需完整 sequenced candidate。离线 `yudi_gpu_rcg` 主机测试与 arm64 编译已通过，但未接入任何内核镜像、未上机。

**GX regulator 序列：** `gpu_cc_gx_gdsc` 的父轨是 `mxc.lvl/pm8350c_s2_gfx_voter`（上游 `gfx.lvl/pm8350_s5_level`）。`gdsc-regulator.c` 的开启顺序为：三个 BCR `0x9058/0x9358/0x958c` bit0 assert、至少 1 µs 后 deassert；`0x9504` GMEM_RESET bit4 置位至少 1 µs 后清除；清 CLAMP_IO bit0；清 `0x905c` SW_COLLAPSE bit0；等待至少 1 µs 后轮询 bit31，按 stock `qcom,gds-timeout=<0x1f4>` 超时 500 µs；GX 无 hw_ctrl，失败后额外等待 500 µs 记录终态，不做第二轮轮询。关闭时先 collapse 并轮询 PWR_ON=0，再置 CLAMP_IO。不能只写 `0x905c`，也不能复用 CX 的独立 `0x953c` 状态寄存器。

**启动路径：** `gen7_gmu_first_boot()` 先 ACD AOP、CX，再设置/启用 GMU bulk clocks，加载固件并配置 GMU，随后通过 GMU 窗口的 `CM3_SYSRESET=0x1f800` 释放 M3，轮询 `FW_INIT_RESULT=0x1f81c`；首次启动再加载 PDC/RSC ucode 并启动 HFI。通用 `kgsl_pwrctrl_pwrrail/clk` 在 `gmu_core_gpmu_isenabled()` 时提前返回，因此非 GMU 路径的“先开 GX 再开通用 GPU clocks”不能套到这里。`CM3_SYSRESET` 不是 GPUCC GMU BCR `0x9314`；没有 GMU/AO 映射和固件上下文时不得访问。之后 `gen7_gpu_boot()` 先 `kgsl_mmu_start()`，再经 OOB/HFI 和 `gen7_start()` 进入 GPU 启动，仍不等于 CP/fence/Metal 已验证。

Task 16 仅关闭离线还原。Task 17 已选择 **A：最小 GMU/GCC clock provider 子集**，先完成只读 GPLL0/GCC 实测门，再评审受控写序列；不会在同一实验中混入 GMU 映射、固件、IOMMU 和 CP。

### 4.7.6 SM8475/A730 `diting` 参考复查（2026-12-09）

设备仓库列表中的 `diting` 不只是 UEFI 移植。`nagatoquin33/UniXNU-diting` 固定记录 `22875f514e73c84ef464989b58d0cd63dcf3de5b` 的 `docs/STATUS.md` 记录了 Diting 真机 `CP_ME_INIT`、PAS13 ZAP、CP ready、Vulkan device、真实提交/fence 与 scanout；这证明同代 A730 路线值得优先研究，**不是 yudi 已完成这些阶段**。其系统是 iPadOS 18.7.10/22H374，yudi 是 17.7.11/21H461，用户态/Metal ABI、内核 profile、内存布局和启动打包不能混用。

对当前 A1 直接有用的源码是 `drivers/DitingAdreno/DitingAdrenoClocks.c/.h`（逐文件 `BSD-2-Clause-Patent`，根 LICENSE 为 UniXNU contributors）：

- GMU `0x9318` CFG `0x100602`、HUB `0x93ec` CFG `0x100603`、XO `0x9010` CFG `0x100001` 与 yudi 固定 `gpucc-waipio.c` 一致；其头文件明确要求实际 GPLL0=600 MHz、div parent=300 MHz、TCXO=19.2 MHz，而不是把寄存器配置当成实测频率。
- GPUCC PLL0/1 为 `0x0/0x1000`，Cape fixup 使用 PLL0 `L/ALPHA=0x1d/0xb000`、PLL1 `0x34/0x1555`，`CONFIG_CTL_HI1=0x82aa299c`，TEST_CTL_HI/HI1/HI2 为 `3/0x9000/0x34`；`0x9534=0` 是 `gpu_cc_waipio_probe()` 的最后一步。上述均在 yudi 同 commit 源码中逐项核实。
- Diting 在 clock enable 前要求父级 CX/MX ARC vote、GCC CFG AHB 和 stopped/exclusive master 前提；失败后 poison 并保留资源，不盲目撤销可能已被部分启动 master 使用的 clock/vote。

**不可直接复制的部分：** Diting 的 APSS DRV2 TCS2 与 CX/MX AUX corner 是其板级 RSC/command-db 所有权；yudi 已验证的是 APPS RSC `0x17a20000` 的单个 CX `0x30000` ACTIVE vote，不能据此增加 MX 或占用其他 TCS。yudi GMU 的 `vddcx=<0x220>` 是 CX GDSC，`vdd=<0x22b>` 是 GX GDSC；`gen7_gmu_first_boot()` 在 GMU clocks 前只显式启用 CX，不能把 Diting 的完整父轨/GX/GMU 启动链并入 A1。Diting `source()` 延迟清 ROOT_EN 到 branch 后，且带自定义 ROOT_OFF 等待；这与 Linux `clk_rcg2_enable/disable` 的立即清 force 不同，只能作为另一实现策略审查，不能覆盖本任务已核对的官方语义。其行内把 `0x100602/0x100603` 写成 300 MHz 的注释与文件头及 `calc_rate` 不符，频率仍按 GMU200/HUB150 和实测 parent 计算。

已把 stage3 的源码只读范围扩大到 GPUCC PLL0/1 的 `MODE/OPMODE/STATE/STATUS/L/ALPHA/USER_CTL*/CONFIG_CTL*/TEST_CTL*`（每块 `0x0–0x38`）和 `0x9534`，并增加 `GPLL0_OPMODE`，用于在首次写前判断 PLL 已运行/未配置。该增强只增加 read。stage3b 已在明确授权下构建并封存：kernel `707193a2…`、payload `739859bb…`、vendor_boot `0fb25743…`、boot `dce319bc…`，命令行 946 B 且恰好一个 `yudi-gpuclk=3`；活动 `.config` 的临时 force-load（`eea9f8fc…`）只用于内核链接，之后已逐字节恢复为 `02f41f75…`。未上机，刷写/启动/读日志仍逐次授权。旧 `5b4ec1bf…` 不含 opmode 与 PLL 扩展，保留但不再作为本轮首选。

### 4.7.7 GPLL0 父源分析与 A1 写入序列设计（2026-12-09）

本节只做离线设计。GPLL0 的 register 语义来自固定 `gcc-waipio.c`、`clk-alpha-pll.c` 与 `clk-rcg2.c`；实际 L/ALPHA、vote 和 `0x62000` 状态仍需 stage3 日志。没有新的真机结果。

**固定源码结论**

- `gcc_gpll0` 是 `clk_alpha_pll_fixed_lucid_evo_ops`：只有 prepare/enable/disable/is_enabled/recalc_rate，**没有 set_rate**。因此 XNU 不得编程 L/ALPHA/PCAL/OPMODE/RESET_N；频率由更早固件决定，驱动只能解码和投票。
- enable 票在 `0x62018` bit0，与 GPLL2/3/4/9 共寄存器。任何写入必须是只改 bit0 的 RMW，不能整字写。
- `USER_CTL` bit25 是 `LUCID_EVO_ENABLE_VOTE_RUN`：置位时 enable 只投票 bit0 并等 `MODE` bit31；未置位时官方 enable 会执行 RESET_N/OPMODE/OUTCTRL 编程。A1 只允许前者；若 PLL 未处于 RUN+OUTCTRL，直接放弃，不替代固件启 PLL。
- 运行判定 `trion_pll_is_enabled()` 为 `OPMODE` bit0 RUN **且** `MODE` bit0 OUTCTRL；锁定是 `MODE` bit31。
- `gcc_gpll0_out_even` 的 `post_div_shift=10`、`width=4`，表只有 `{raw 1 → /2}`。recalc 为 `round_up_khz(19.2e6*L + (19.2e6*ALPHA>>16))`，再除 post-div。LUCID_EVO 路径总是读 16-bit ALPHA，不能套通用 `PLL_ALPHA_EN` 门。
- `0x62000` bit15=`gcc_gpu_gpll0_clk_src`、bit16=`gcc_gpu_gpll0_div_clk_src`，两者都是 `BRANCH_HALT_DELAY`：写 1 只是请求，没有可轮询的 ready 位，不能把置位当运行证据。
- GPUCC `gpu_cc_parent_map_1` 把 `P_GPLL0_OUT_MAIN` 映射为 src_sel 5、`P_GPLL0_OUT_MAIN_DIV` 映射为 src_sel 6；GMU/HUB 目标行都选 src_sel 6。
- `clk_rcg2` 的 `calc_rate()`：`pre_div_raw != 0` 时 `rate = parent * 2 / (raw + 1)`。所以 GMU 200 MHz 行（raw 2）等于 out_even×2/3，HUB 150 MHz 行（raw 3）等于 out_even×2/4。

**数值链（假设，必须由 stage3 日志确认）**

若 GPLL0 = 600 MHz（`L=31`、`ALPHA=0x4000`），则 out_even = 300 MHz，GMU = 200 MHz、HUB = 150 MHz，与固定频率表完全一致。若固件给的是 614.4 MHz（`L=32`、`ALPHA=0`），同一 RCG 行会得到 GMU 204.8 MHz、HUB 153.6 MHz；Linux 也会接受这个实际值，但 A1 不应在未复核时运行该配置。`scripts/yudi_gpu_pll.py` 现在输出 `parent_chain`，用 `derived_matches_freq_table` 明确区分“父源符合 600 MHz 假设”和“仅表算术可算但不符名义值”，后者以 `parent_rate_not_nominal` 阻断 A1。两种情况的频率都**不是实测**。post-div 原始值不在表内时按官方 fabia recalc 默认除 1，而不是当作未知分频。

**A1 写入前门（任一不满足则候选不运行）**

1. `gpll0_mode` bit31=1、`L!=0`。FSM 模式（`USER_CTL` bit25=1）下以 vote 寄存器可读且 bit0=1 为就绪条件；**OPMODE=0 是 FSM 接管后的观测值，不是阻断项**。直接模式（bit25=0）才要求 `OPMODE` bit0=1 且 `MODE` bit0=1。
2. FSM 模式下若 `0x62018` bit0=0，允许 RMW 置 1；若该寄存器未采到则终止。不得在 FSM 模式写 OPMODE/RESET_N。
3. `0x62000` 快照存在；bit16 为 0 才置 1，bit15 不动。置位只记录为 request。
4. L/ALPHA/post-div 能解出非零 out_even，且派生 GMU/HUB 必须分别等于 200/150 MHz；不一致（例如父源 614.4 MHz）以 `parent_rate_not_nominal` 终止并等待复核。缺任何字段（包括非 FSM 模式的 opmode）都视为未知并终止。
5. stage3b 实测已满足锁/L/600 MHz/vote 条件，但 `0x62000` bit16=0；A1 应只补该请求，不重复投票。

**建议的单一 A1 序列**（默认关闭、独立 force_load；每步写前/写后/延时采样）

| 顺序 | 动作 | 依据 |
| --- | --- | --- |
| 0 | 保存 `0x62000`、`0x62018`、`0x9318/0x931c`、`0x93ec/0x93f0`、`0x9010/0x9014`、`0x911c`、`0x9144`、`0x913c` 等 | 失败时只撤销自己新增的位 |
| 1 | 如 bit25=1 且 vote=0：`0x62018` RMW bit0=1 | `gcc_gpll0.enable_reg/enable_mask` |
| 2 | 如 bit16=0：`0x62000` RMW bit16=1 | `gcc_gpu_gpll0_div_clk_src`，`BRANCH_HALT_DELAY` |
| 3 | gmu RCG safe_enable(raw=2, src=6) | `set_rate(200M)` + `enable()` 的等价单一序列 |
| 4 | XO RCG safe_enable(raw=1, src=0)，再置 `0x9144` bit0 | `gpu_cc_cxo_clk` 父链；`BRANCH_HALT` 有状态位 |
| 5 | `0x81154` bit0（GCC DDRSS AXI） | `BRANCH_HALT_SKIP`，无 halt 轮询 |
| 6 | `0x81010` bit0（GCC MEMNOC GFX） | `BRANCH_HALT_VOTED`；halt 位是投票状态，须按 `clk-branch.c` 实现并测试，不能套用 DELAY 的“置位即成功” |
| 7 | `0x911c` bit0（GPUCC AHB） | `BRANCH_HALT_DELAY`，置位即请求 |
| 8 | hub RCG safe_enable(raw=3, src=6) | 对应 `set_rate(150M)` + `enable()` |
| 9 | APB：`CONFIG_QCOM_KGSL_QDSS_STM=n` 时为 NULL，跳过并记录 | 不能伪造 QDSS_STM 访问 |

该顺序对应 Linux 的“先 set_rate（未 prepared 时只缓存）→ bulk prepare_enable 按 FDT 顺序”。A1 把两步合成显式序列，不实现完整 provider，也不缓存 current_freq。

**失败与结束状态（经独立复核修订）**

- RCG 目标配置失败：停止后续步骤，对已写 CFG 的 RCG 强制 ROOT_EN、UPDATE 回进入前 CFG，再清 ROOT_EN。恢复成功后才允许既有 CX collapse。
- **恢复 UPDATE 失败：立即保留该 RCG 的 ROOT_EN、GCC/AHB 共享请求和 CX 电源，跳过 collapse**，标记 `fatal/keep_cx`，把现场留给 recovery/后续只读诊断。此时不得假设 mux 已恢复，也不得继续撤父源。
- **共享 GCC `0x62000` bit16 与 AHB `0x911c` bit0 一旦由本候选置位，本轮不自动清除**。没有全局 clock lock/owner 计数，无法排除启动期间其他 owner 置位；宁可在本次启动内保留请求，也不清除可能属于他人的引用。`retained` 位图记录保留项（1=AHB、2=GCC）。
- 全部完成：GMU/HUB CFG 通过 UPDATE 恢复为进入前值、ROOT_EN 清除；GCC/AHB 请求保留，随后 CX collapse。A1 是写-观测实验，不是 GMU 启动；不得映射 GMU、加载固件、碰 IOMMU/CP/GX，也不初始化 GPUCC PLL。
- 每个观测点记录 `0x62000`、GMU/HUB CMD/CFG、AHB；结束日志记录 `phase/error_phase/rollback_rc/created/attempted/cfg_written/ahb_readback/held/retained/fatal/keep_cx`。
- 若 A1 之后要继续 M3，必须另开候选并保留 A1 的 clock 状态，不能复用本序列的撤销步骤。

**实现前仍需补齐的主机测试（TR-17.1）**

- 每个写入的假寄存器断言精确 mask/值：`0x62018` 只改 bit0、`0x62000` 只改 bit16、RCG CFG 精确字段；负例覆盖 opmode 缺失、未锁、非 RUN/OUTCTRL、bit25=0 且未 enabled。
- `clk_rcg2_set_force_enable()` 的 `!ROOT_OFF` 轮询（500×1 µs）目前在 `yudi_gpu_rcg_force_root()` 中**未实现**；A1 要么补轮询与超时负例，要么把“未轮询”作为显式已知限制并在序列中采样 `CMD` 记录，不能静默略过。
- 撤销测试：模拟进入前已置位的 vote/branch，确认失败路径不清除他人请求；模拟本候选置位，确认只清自己新增的位。
- 并发 ownership：GCC AXI/MEMNOC 是否被 ICC 或其他驱动持有仍未知；stage3 只读值只能说明当时状态，不能推出独占权。
- 镜像门：默认关闭、<1000 B 且剩余 ≥40 B（常设门槛，2026-12-20 由 50 B 调整；当前 957/1000 B、43 B free）、开关数量不增（budget-neutral；2026-12-20 的 53→54 是一次性记录例外）、strong 符号、FAT kernel/ramdisk 与哈希核对；任何刷写/启动/recovery 仍逐次授权。

### 4.7.8 stage3b 实测结果与 A1 范围收缩（2026-12-09）

已按授权完成：刷 `vendor_boot_b=0fb25743…`、`fastboot boot dce319bc…`、stock recovery 读取、恢复 `vendor_boot_b=40d176a7…`。新日志会话 `55EC11C7-A0A9-4A50-BFF3-7770CB35D913`（sequence 88，CRC OK，无流丢失），probe 输出完整并以 `end rc=0` 结束。主机在 09:11 重新看到 fastboot；这个时间不能当作精确的启动后存活时长：持久日志使用跨多次启动的单调时间戳拼接，且包含明显晚于 probe 的用户态活动。可以确定的是采集流中没有本次启动的 panic 记录，不能据此认定 probe 导致或排除回 fastboot，原因仍未闭合。B 槽保持 `b`，恢复后未切槽。

**实测值（CX enable 后、probe collapse 前）**

| 项目 | 值 | 解释 |
| --- | --- | --- |
| GPLL0 MODE/OPMODE | `e0000005` / `00000000` | bit31 LOCK=1、OUTCTRL=1；FSM 模式下 OPMODE=0，不能按直接模式判失败 |
| GPLL0 L/ALPHA | `4444001f` / `00004000` | 低 16 位 L=31、ALPHA=0x4000 → 600 MHz |
| USER_CTL | `02000403` | bit25 FSM vote-run=1；post-div raw=1 → /2 |
| GPLL0 vote `0x62018` | `00000001` | 已投票，A1 不应重复写 |
| `0x62000` | `00e0257f` | bit15=0、bit16=0；GPU GPLL0 main/div 请求均未置位 |
| GPUCC PLL0/1 | PLL0 全 0；PLL1 L/ALPHA=0、MODE=0x100、CONFIG 有值 | 未出现 Linux probe 后的 Cape L/ALPHA fixup；`0x9534=1` 而非 Linux probe 写入的 0，与“XNU 未执行该 GPUCC 驱动 probe”一致 |
| GMU/CXO/HUB RCG | `0x9318/1c=0`、`0x93ec/f0=0`、`0x9010/14=0` | 均未配置目标频率；CFG=0 是 src0/bypass 状态，不等于 200/150 MHz |
| branch | cx_gmu `0x913c=0x2221`、cxo `0x9144=1`、hub_cx `0x9148=1`、hub_aon `0x93e8=1`、ahb `0x911c=0` | GMU/CXO/HUB branch bit0 已置；GPUCC AHB 未置 |
| GCC branches | cfg_ahb `0x81004=1`、axi `0x81154=0x00300001`、memnoc `0x81010=1`、snoc `0x81018=1` | 请求位已置；VOTED/SKIP 的真实状态仍不能由 bit0 单独证明 |

由此 A1 的实际写集合应收缩为“按需补齐”，而不是重放整套上电。下列编号是**缺失项清单，不是最终执行顺序**；最终顺序仍须按 `gen7_gmu_enable_clks` 的 set_rate→bulk 顺序、FDT 依赖和失败回滚评审确定：

1. `0x62000` 仅当 bit16=0 时 RMW 置 1；实测需要。
2. `0x911c` 仅当 bit0=0 时置 1；实测需要，但 `BRANCH_HALT_DELAY` 只能记录请求。
3. GMU RCG 写 `CFG` 目标字段 `0x00100602` 并执行 safe-config/UPDATE；HUB 写 `0x00100603`。这两个 RCG 当前为 0，且 ROOT_OFF/ROOT_EN 状态需在写入前再采样。
4. CXO RCG 当前 CFG=0 且 branch=1，**默认不重写**；只有后续证明 XO 父源不满足访问要求时才单独评审。
5. GMU/HUB branch 已为 1，不重复置位，回滚时也不得清除这些进入前已存在的位。
6. GPLL0 vote 已为 1，不写 `0x62018`；不得写 GPLL0 L/ALPHA/OPMODE。
7. GCC AXI/MEMNOC/SNOC 已置位，A1 不重复写、不在失败时清除；其投票/ICC 所有权仍未知。

**A1 前置仍未闭合**：GCC AXI/MEMNOC 的 ICC/总线所有权仍未知；本轮以“进入时请求位已在且 halt 状态可读”为受限前提，不声称获得独占权。分频器 `0x942c/0x9430` 官方为只读、raw+1，本候选只接受实测的 0（/1），其他值或 branch `CLK_OFF` 未清即零写入退出。回滚与 ownership 的独立复核已促成上述保留/CX 策略；镜像构建前还需一次针对最终代码的复核。A1 必须先完成默认关闭的独立镜像与全部符号/参数核对，再单独申请刷写/启动授权。

### 4.7.9 A1 真机结果：RCG 成功、AHB 不保持（2026-12-09）

会话 `D742F523-3EA6-4FF0-9838-24685B09A1EB`（sequence 91，CRC OK，无流丢失）。授权流程完成后 B 槽恢复 `40d176a7…`，current-slot=b。

- `0x62000`：`00e0257f → 00e1257f`，bit16 请求置位。
- GMU：CMD=`00000002`、CFG=`00100602`；HUB：CMD=`00000002`、CFG=`00100603`。ROOT_ON/UPDATE 轮询均通过。
- AHB `0x911c`：写 bit0 并等待 10 µs 后回读仍为 `00000000`，与配置 GMU/HUB 之前相同；`held=0`，A1 返回 -5。
- 回滚：GMU/HUB 均恢复 CMD/CFG=0，`rollback_rc=0`；`retained=3`（GCC+AHB 请求保留），`fatal=0`、`keep_cx=0`；CX collapse 正常执行。

因此“GMU/HUB 父 RCG 未配置导致 AHB CBCR 写不保持”的假设**不成立或至少不充分**，不得重复同一 AHB 写入。现有证据只有写后 10 µs 的一次回读，不能区分“写未被接受”和“被其他主体快速清除”，也不能把 bit0=0 直接解释为 clock-off。

**无写入复核补充（2026-12-09，仅源码/FDT/既有日志，未访问设备）**

- `0x9534` 在 waipio/anorak/diwali/parrot/ravelin 的 probe 中都位于两组 PLL 配置之后、`qcom_cc_really_probe()` 之前，写入值均为 0；yudi stock `gpucc-waipio.ko` 的 Cape 分支反汇编也一致。没有找到命名、注释或公开证据说明其功能。它与相邻 `0x9538` frequency-limiter reset 的地址关系不能推出 AHB 语义，因此仍记为“未命名 probe 写”，不得把它当成已证实的 AHB 开关。
- GPUCC PLL0/1 不是首轮 GMU/HUB 200/150 MHz 配置的必要父源：GMU 表使用 `P_GPLL0_OUT_MAIN_DIV`（src=6）达到 200 MHz，HUB 的三档也都使用 GPLL0 main/div。Linux probe 配置 PLL 和写 `0x9534` 是真实差异，但“缺这两步导致 AHB 不保持”没有证据，不能继续作为领先根因。
- `gen7_gmu_first_boot()` 的顺序仍是 CX GDSC → `gen7_gmu_enable_clks()`（先设 GMU/HUB rate，再 bulk enable）→ load FW。stock FDT 的 GMU bulk 项为 `gmu_clk=4`、`cxo=7`、GCC AXI/MEMNOC、`ahb=0`、`hub_clk=22`；IOMMU 另含 CX_GMU、HUB_CX_INT、HLOS1 vote 和 SNOC_DVM。XO_AON、CX_APB、CRC_AHB、HUB_AON 不是该 GMU bulk 列表中的额外必需项。diting 额外配置 XO/PLL/`0x9534` 并启用更多分支，是更宽的整组序列，不能反推 yudi A1 漏了哪一个具体前置。
- stage2 session `2EA920E3` 在 GMU/HUB RCG 仍为 0 时就得到相同的 AHB 写后回读 0；A1 在 RCG UPDATE 成功后仍为 0。两次写入口都使用 `0x911c` bit0，XNU MMIO 写回调含 `dsb sy`，且同一窗口的 RCG 写值可保持。因此不是已查明的 offset/mask/barrier 错误，也不是 A1 回滚才把 AHB 清掉。
- stock FDT 的 CX GDSC 明确有 `qcom,clk-dis-wait-val=<8>` 和 `qcom,retain-regs`；Linux probe 会清 HW_CONTROL/SW_OVERRIDE、把 `CLK_DIS_WAIT` 设为 8，并在 power-on 成功后设置 `RETAIN_FF_ENABLE`。实测 XNU 进入前 `0x9108=0022f001`、使能后 `f822f000`，两者 `CLK_DIS_WAIT` 都为 15（raw `0xf`），且 bit11 retain=0。当前 helper 只清 SW_COLLAPSE 并轮询权威 `0x953c`，没有执行上述 probe 配置。**这是明确的实现差异，但等待时序和寄存器保持位均未被证明会导致本次 AHB bit0 不保持**；retain 更直接影响 collapse 后的寄存器保持，不能在未验证前称为根因。
- stock GPUCC 节点没有 protected/critical clock 属性；FDT 中 GPUCC reset 只有 GPU 节点的 frequency-limiter IRQ clear（index 8），没有 GMU/CX/FAST_HUB BCR 消费者。Linux 也没有在 GPUCC probe 中额外 enable AHB。既有 session `C98C1744` 还直接读到 `cx_bcr(0x9104)=0`、`gmu_bcr(0x9314)=0`、`gx_bcr(0x9058)=0`、`freq_limiter_bcr(0x9538)=0`，因此这些 BCR 在该快照中没有保持复位；只有 `fast_hub_bcr(0x93e4)` 尚未采样。故不能把已读的 CX/GMU/GX BCR 当成 AHB 不保持的已知根因，也不能宣称所有 hub reset 均已排除。

**只读 hub-audit 真机结果（session `AEAFB9F6-7CEC-4AF3-AC7F-66ADB863863F`，sequence 90）**：候选 `37bddad0…` 经授权刷入 `vendor_boot_b` 并由 `dce319bc…` 启动；用户确认进入桌面并完成 3–5 次滑动后手动回 fastboot。新日志 CRC OK、`ring_overruns=0/dropped=0/overflow=0`，`yudi-gpuclk=3` 于启动约 120 s 后执行，CX vote/enable rc=0、collapse rc=0、probe rc=0。新增读数为 `0x93e4 fast_hub_bcr=00000000`、`0x9120 crc_ahb=00000000`、`0x912c cx_apb=00000000`；AHB `0x911c` 仍为 0，其他 stage3b 快照基本复现。由此排除了“FAST_HUB_BCR 明显保持复位bit0=1”这一具体假设；但 BCR 寄存器为 0 不等于已验证整个 hub reset 拓扑/时钟运行，`CRC_AHB=0`、`CX_APB=0` 也只是未置请求的原始值。本轮没有 AHB/GDSCR/PLL/BCR/GX 新写入，不能据此判断 GMU 可访问。设备随后经授权临时刷 stock `vendor_boot_b` 并启动 recovery 读日志；恢复 `40d176a7…` 需另行授权。

下一步不应盲目补写 PLL、`0x9534`、XO 或整组 BCR。若需要区分“写未被接受”与“写后被快速清除”，最小诊断候选应保存 AHB 写前及写后立即/1/10/50/100/500/1000 µs 的采样，而不是只记录一次 10 µs 回读；同时记录 `0x9120/0x912c` 等少量相邻 CBCR 作对照。另一个单变量候选可先只对齐 CX GDSCR 的 stock probe 配置，再重复一次 AHB 诊断，以检验该差异；不得同时改 PLL、GMU/HUB 频率和 GX。任何 GDSCR/AHB 写入、刷写和启动都必须另行授权，且 `ahb_held=0` 不得单独作为 GMU 不可访问或 clock-off 的结论。

**stage5 离线候选（2026-12-09，未上机）**：diting 对照显示其 `DitingAdrenoClocks.c` 对 AHB 同样只使用 delayed branch 的 10 µs 等待，不检查 bit0，因此没有提供“PLL/`0x9534`/GDSCR 导致 AHB 不保持”的直接证据；其 GMU/HFI/ZAP/CP/SMMU/fence/scanout 硬件层可后续拆分参考，IOKit/user-client/Metal 仍按 yudi 的 21H461 适配。已实现独立 `yudi-gpuclk=5`：只做一次 `0x911c` bit0 RMW（已置位则不写），在标称 0/1/10/50/100/500/1000 µs 采样，并记录 `0x9120/0x912c` 前后值；不重试、不 disable/rollback，不写 RCG/GCC/PLL/GDSCR/BCR/GX，不启用 SMMU，不访问 GMU，结束仍执行原 CX collapse。主机测试覆盖精确写入、6 段增量延时、7 个样本、已置位只采样和缺 delay 零写入；GPU Python 61/61、7 组 ASan/UBSan、arm64 通过。候选 `build/yudi-gpu-clock-probe/candidate-ahb-trace/`：kernel `b9de2a6d…`、payload `261b24cd…`、vendor_boot `58c13249…`、boot `dce319bc…`，946 B 唯一 `yudi-gpuclk=5`，活动 `.config` 已恢复。设备当前在 fastboot、slot=b、B 槽仍为临时 stock；刷写/启动与 recovery/恢复需逐次授权。

**stage5 真机结果（session `787BCB13-E20D-4323-AC60-E185B7AC6551`，sequence 87/reason=early）**：授权刷写 `58c13249…` 并 boot `dce319bc…` 后，新日志 CRC OK、无检测到的流丢失。`yudi-gpuclk=5` 于 CX vote/enable rc=0 后执行：`before=00000000`、`write=00000001`、`created=1`，从第一次读（标称 0 µs）到 1/10/50/100/500/1000 µs 的七个样本全部为 `00000000`；`CRC_AHB 0x9120` 与 `CX_APB 0x912c` 前后也均为 0。probe/collapse rc=0。由此可排除“10 µs 后才被其他主体清除”这一具体时间窗解释；结果与“写请求未被硬件保持/接受”一致，但尚不能区分写保护、自动 vote/HW 行为、父级/电源条件或对该寄存器的特殊语义，不能据此断言 MMIO 写失败、时钟关闭或 GMU 不可访问。下一步若继续单变量排查，应只对齐 stock CX GDSCR 的 `CLK_DIS_WAIT=8` 与 `RETAIN_FF_ENABLE=0x800`，在写 AHB 前先读其是否变化，必要时重复同一七点 trace，并在 collapse 后恢复原 GDSCR 字段；不得同时改 PLL/`0x9534`/RCG/XO/GX/BCR。当前已临时刷 stock B 槽并启动 recovery 读完日志，恢复 `40d176a7…` 与下一轮刷写均需另行授权。

**B 槽恢复（2026-12-09 14:36–14:37）**：经用户明确授权，从 stock recovery `adb reboot bootloader`，确认 product=`yudi`、current-slot=`b` 后，仅向 `vendor_boot_b` 写入已校验的 `40d176a726a7a0a123fb7b8a6a972a2d1b175eeb3b7b29f04669a1d7d8e1222e`，fastboot 返回 OKAY。未 `set_active`、未 `boot`，未写 A/GPT/userdata/unixnu/modem/UFS；设备留在 fastboot、current-slot=b。操作日志为 `logs/device-20261209-ahb-trace/04-restore-40d176a7.log`。

**stage6 CLK_DIS_WAIT=8 离线候选（2026-12-09，未刷写/未启动）**：新增独立 `yudi-gpuclk=6`，stage1–5 路径不变。CX ARC vote 后、CX GDSC enable 前，只把 `0x9108` 的 `CLK_DIS_WAIT[15:12]` 改为 8；保留其他位，**不设置 retain bit11**。CX enable 后、AHB 写前回读 wait；若读取失败或不等于 8，则跳过 AHB trace 并记录错误。回读符合时复用 stage5 的一次 bit0 RMW 和 0/1/10/50/100/500/1000 µs 七点采样，以及 `0x9120/0x912c` 前后快照。随后仍执行原 CX collapse，并在统一出口基于当前 GDSCR 只恢复原 wait 字段；CX enable 失败也会尝试恢复，恢复失败保持 pending 并返回错误。未写 PLL/`0x9534`/RCG/XO/GX/BCR，未启用 SMMU，未访问 GMU。

TDD 先因缺少 stage6/API 失败，再实现并通过；新增主机测试覆盖 `15→8` 精确 mask、bit11/bit0 保留、enable/collapse 顺序、当前值恢复、非法参数和清理失败。GPU Python **62/62**（clock 9、sequence 9、diag 20、FDT 5、firmware 2、PLL 13、power 4），7 组 ASan/UBSan 与 arm64 编译通过，内核构建 0 error，活动 `.config` 恢复为 `02f41f75…`。候选目录 `build/yudi-gpu-clock-probe/candidate-wait8/`：kernel `018b073acd4eab645be81b53e2af932270b8201c3656b86f2a5876236b624907`、payload `902bc2d4075ddf32b58b1e1bde5dede5bd447c0630f0f76027a2ba3e602ae52c`、vendor_boot `ffdee61f26ad9737b08fa7af2d6bc426728f400f9657f5b7e774248161c5d44e`、boot `dce319bc…`；946 B 且唯一 `yudi-gpuclk=6`。FAT 内 kernel 与构建产物一致，vendor ramdisk 与 payload 一致，实际链接 archive 为 `cff3e475…`。这些仅证明主机构建/静态范围与产物一致性，不证明 wait 在真机保持，也不证明 AHB、clock、GMU 或 GPU 可用。设备当前在 fastboot、slot=b、B 槽为 `40d176a7…`；stage6 刷写和启动仍需逐次明确授权。

**stage6 真机结果（session `0805B1C1-7C42-41E8-BB4A-ED2064AC57A5`，sequence 142/reason=early）**：用户授权后于 16:07:55 仅刷写 `vendor_boot_b=ffdee61f…`（OKAY），16:08:13 `fastboot boot dce319bc…`（OKAY）。用户随后复位到 fastboot；16:17 经“读日志”授权临时刷 stock `fce671b5…` 并启动 recovery `6ff06bbc…`，root adb 成功读取新 session。boot-args 确认含唯一 `yudi-gpuclk=6`，CRC OK、无检测到的 stream loss/overflow，report panic=(none)。

- `wait set rc=1 original=0022f001 gdscr=00228001`：只改 wait 字段的写入被接受，bit11 retain 未设置。
- CX enable rc=0：`f8228000`，`0x953c=80001fe0`；`wait before ahb rc=0 value=8 gdscr=f8228000`，证明 wait=8 在 CX 上电后仍可回读。
- AHB：`before=00000000`、`write=00000001`，标称 0/1/10/50/100/500/1000 µs 七点仍全部为 `00000000`；`0x9120/0x912c` 均 `0→0`。
- collapse rc=0：`f8228001`、`0x953c=00001fea`，未轮询 off；随后 `wait restore rc=1 original_wait=15 gdscr=5022f001`，即原 wait 字段已写回，其他当前位由硬件更新为 `5022f...`。probe rc=0。

**结论：CX GDSCR `CLK_DIS_WAIT=15→8` 能被写入、保持到 AHB 前并在 collapse 后恢复，但没有改变 AHB bit0 立即回读为 0 的现象。因此“wait=15 是该现象的充分/主要原因”未获支持，不能再重复同一 AHB 写，也不能把 probe rc=0 当 clock-ready。** 本轮没有设置 retain bit11；这只排除 wait=8 这一具体变量，并未单独测试 retain，也未排除寄存器访问/写保护语义、CBCR 自动 vote/HW 行为、父级/总线/ICC 所有权或其他 hub 条件。`yudi-perf` 继续报告 `gpu=0`，显示仍为 legacy/GOP 路径；没有进行 GMU/HFI、SMMU、ZAP、CP/fence 或 Metal 初始化。日志中 watchdogd 反复退出是既存系统问题，不能在没有对照和因果证据时归因于本次探针。

设备读取后曾临时处于 stock recovery；未 set_active、未写 A/userdata/unixnu/GPT/modem/UFS。**18:11:25 经用户明确授权，已从 recovery 回到 fastboot 并仅恢复 `vendor_boot_b=40d176a7…`，写入 OKAY；18:11:34 确认 current-slot=b，设备停留 fastboot，未 boot。** 下一步优先离线核查 stock 运行时的 AHB 所有者/访问语义和 CBCR 自动行为，而不是继续补 PLL、`0x9534`、RCG、XO、GX 或整组 BCR。

**AHB 语义复核与方向修正（2026-12-09，仅离线）**：

- 固定 `gpucc-waipio.c` 中 AHB 父级是 `gpu_cc_hub_ahb_div_clk_src`（`0x9430`，raw+1）→ `gpu_cc_hub_clk_src`（`0x93ec`），不是 GMU RCG；`CRC_AHB 0x9120` 共用该 AHB divider。`clk_branch2_ops` 对 AHB 就是普通 `regmap_update_bits(0x911c, BIT(0), 1)`，随后 `BRANCH_HALT_DELAY` 只 `udelay(10)`，**不读取/检查 bit0 或 CLK_OFF**。
- 直接读取 stock `gpucc-waipio.ko`（SHA-256 `8d09cab2…`）的局部符号结构：`gpu_cc_ahb_clk` 位于 `.data+0x388`、168 B；重定位前原始字段为 `hwcg_reg=0`、`halt_reg=0x911c`、`sreg=0`、`halt_check=2(DELAY)`、`enable_reg=0x911c`、`enable_mask=1`、`enable_is_inverted=0`。CRC/APB 的 `halt_check=0x80(VOTED)`，也没有额外 HWCG/SREG。GPUCC regmap 无 readable/writeable/volatile 特殊表，运行时 FDT 节点没有 protected/critical/remote-control 属性。
- A1 在 HUB RCG UPDATE 成功后、HUB force-root 仍置位时才写 AHB；diting 同样在 GMU/HUB/XO source 配置后、清 root force 前按 `0x9004/0x9144/0x93e8/0x913c/0x9148/0x911c/0x7000` 顺序写 branch，并对 `0x911c` 只等待 10 µs。因此“漏掉 HUB 配置或 force 时序”不能解释所有 A1/stage2 结果，diting 也没有证明 AHB bit0 保持为 1。
- `gen7_gmu_enable_clks()` 只检查 GMU/HUB `clk_set_rate` 与 `clk_bulk_prepare_enable` 的返回值；AHB delayed branch 不因 bit0 回读 0 返回 `-EBUSY`。**A1/stage2 把 `ahb_held=1` 当成功并在为 0 时返回 -5，是本项目自设的额外门，不是官方 GMU 启动要求。** 现有证据仍不能证明 AHB 已运行、MMIO 写成功或 GMU 可访问，但也不能再把该回读 0 单独当成阻断后续调查的充分理由。
- 2026-12-04 的 Android recovery `clk_summary.txt` 显示 `gpu_cc_hub_clk_src`、AHB、CRC_AHB、HUB_CX/AON 的 prepare/enable count 均为 0，软件计算 rate=19.2 MHz。这只说明当时未使用/未使能，不是 GPU 活跃时的寄存器或实测频率证据；同目录 `clk-registers.txt` 只有 `adb: device unauthorized`，不能作为寄存器快照。
- 首次 GMU 启动仍需要 CX GDSC、GMU bulk（GMU/CXO/GCC AXI/MEMNOC/AHB/HUB）、IOMMU clocks（含 CX_GMU/HUB_CX/HLOS1/SNOC_DVM）、ICC 最小 DDR BW，以及 `GEN7_GBIF_HALT 0x3c45=0` 等条件。`gen7_gmu_register_config()` 在 firmware load 之后、CM3 reset 之前才清 GBIF halt；diting 在上传固件后、CM3 boot 前清该位并回读 0。**不能把“忽略 AHB 回读”误解为可以跳过这些前提或直接释放 CM3 reset。**
- 寄存器换算：gen7/KGSL 的 `0x1f800`、`0x3c45` 等是 **dword offset**，不是 GMU 窗口字节偏移。diting `offset(word)=word*4-0x68000`：GMU core 映射 `0x3d68000+0x37000`，故 `CM3_SYSRESET` 对应窗口内 `0x16000`（物理 `0x3d7e000`；`0x1f800<<2=0x7e000`），`GBIF_HALT` 走 GPU 主窗口 `0x3d00000+0x40000` 的 word `0x3c45`（字节 `0xf114`，物理 `0x3d0f114`）。任何候选必须复用经测试的地址换算和窗口边界，不得直接 `base+0x1f800`。

下一步不再重复 AHB 写，也不同时补 PLL/`0x9534`/RCG/XO/GX/BCR。先形成一个**单独评审的 GMU/GBIF 可访问性候选**：仅在已有 CX/clock/总线前提满足时做有界只读快照，必要时只清 `GBIF_HALT` 这一项并回读；不加载固件、不释放 CM3 reset、不访问 AO/RSCC/PDC、不启用 SMMU。映射 GMU/GPU 窗口及任何新写、刷写、启动都需另行明确授权。若只读访问本身挂死/总线错误，则停止并回到 ICC/parent-hub/保护语义，而不是继续写 clock。

**7A 离线实现（2026-12-09，尚未内核链接/打包/上机）**：`yudi-gpuclk=7` 在 CX vote/enable 和常规 GPUCC 快照后，先只读 GCC 并筛查 `0x913c/0x9144/0x9148/0x93e8` 与 `0x81154/0x81010/0x81018` 的已有请求及 CLK_OFF；AHB 和 RCG 不作为必要条件。缺项非零时不映射 GPU/GMU。全部通过才映射 GPU `0x03d0f000+0x1000` 与 GMU `0x03d7e000+0x1000` 两个只读页，逐条打印 index 后读取 `1f800/1f81c/1f980/3c45/3c46`，输出物理地址、窗口偏移和值；无 GBIF 写、无固件/CM3/AO/RSCC/PDC/SMMU 操作，结束仍 collapse CX。新增 `yudi_gpu_access.[ch]` 和 KGSL word 地址转换测试，修正并固定 CM3 offset=`0x16000`、GBIF offset=`0xf114`；GPU Python 63/63、8 组 ASan/UBSan 与 arm64 编译、preflight 7/7 通过。`YudiMmio.read` 无总线错误/超时返回，因此这些测试不证明真机读取不会挂死；ICC 也未由该筛查建立。独立复核未发现功能性安全缺陷；其提出的文件头过时和页偏差缺测试两项已修正，新增 `f000/16000`、五个目标偏移及越界负例后重测通过。

**7A 候选已封存（2026-12-09，未刷写/未启动）**：目录 `build/yudi-gpu-clock-probe/candidate-access7/`，kernel `d659d4fc678c381815a59829bfd8570cd52f82fda2f16630aad27548be6c2594`、payload `c257cd28ff3d96e6c03c78fe4b60b5e19c222d686b0fdf88367e8f4a8f76824f`、vendor_boot `cee9937e33d49a514f6f3a1ff48d71e6e85ed768cce89f702277d339bc9665c7`、boot `dce319bc…`；946 B 且唯一 `yudi-gpuclk=7`。完整内核构建 0 error，活动 `.config` 已恢复 `02f41f75…`；FAT kernel 一致、vendor ramdisk=payload，参数相对 stage6 仅 `6→7`，trust/Data seed 未变，实际链接 archive `cd7902b3…`。设备仍在 fastboot、slot=b、B 槽为 `40d176a7…`；刷写和启动需分别明确授权，日志读取/恢复另行授权。

**7A 真机结果（session `9455A9C4-29D1-4AB4-BA66-9C197EE2283D`，sequence 107/reason=early）**：19:08:30 经授权刷写 `cee9937e…`，19:08:56 boot `dce319bc…`，均 OKAY。用户返回 fastboot 后授权读日志；19:15:13 临时刷 stock `fce671b5…`，19:15:24 启动 recovery `6ff06bbc…`，成功读取新 session。boot-args 确认唯一 `yudi-gpuclk=7`，CRC OK、无检测到的流丢失，panic=(none)。

- 前置：`access prerequisites rc=0 missing=00000000`，CX enable rc=0（`f822f000/80001fe0`）；AHB 仍为 0，但未作为门。
- GMU 页读取完成且未观察到挂死：`CM3_SYSRESET(1f800)=00000001`、`FW_INIT_RESULT(1f81c)=00000000`、`HFI_CTRL_STATUS(1f980)=00000000`。这与 CM3 仍处于 reset/未启动一致，但不证明所有权、固件可加载或 HFI 可用。
- GPU 页：`GBIF_HALT(3c45)=00000008`、`GBIF_HALT_ACK(3c46)=00000003`。当前只核对到 `CLIENT_HALT=bit0`、`ARB_HALT=bit1`，不能解释 HALT 的 bit3，也不能把 ACK=3 当成全部 halted 或总线就绪；不得据此盲目写 0 或断言清除后会成功。
- collapse rc=0（`f822f001/00005ff2`，未轮询 off），probe/access rc=0。`yudi-perf` 仍为 `gpu=0`，没有 GMU/HFI/CP/Metal 初始化。

**结论：GPU `0x3d0f000` 与 GMU `0x3d7e000` 两个目标页在当前 CX 状态下可完成寄存器读取；AHB=0 没有阻止这些读。** 这不等于 GMU 可启动、ICC 已投票或 SMMU/固件前提已满足。设备读取后曾在 stock recovery；**19:21:07 经单独授权已回到 fastboot 并恢复 `vendor_boot_b=40d176a7…`，19:21:10 确认 slot=b、停留 fastboot，未 boot/set_active。**

**GBIF_HALT/ACK 语义核查（2026-12-09，仅离线）**：

- 固定 yudi `gen7_reg.h:972-977` 与 `a6xx_reg.h:850-855` 只定义 `GEN7/A6XX_GBIF_CLIENT_HALT_MASK=BIT(0)`、`ARB_HALT_MASK=BIT(1)`；`RBBM_GBIF_HALT/ACK=0x16/0x17` 的 GX mask 也是 bit0。**没有 `GBIF_HALT bit3` 的命名或 mask。** stock `msm_kgsl.ko`（SHA-256 `3f9b102e…`）的 `gen7_halt_gbif` 反汇编与源码一致：向 `0x3c45` 依次写 `1`、`2`、`0`，每次以 `0x3c46` 的 bit0/1 为 ACK；没有 bit3 单独操作。对整个固定源码树的 `GBIF.*BIT(3)` 等限定搜索也没有给出定义。Mesa XML/公开代码索引本次未成功取得（404/429），因此只能说“当前固定源码、stock 二进制和已检索公开资料未命名 bit3”，不能声称硬件保留、无害或已穷尽所有公开描述。
- `adreno_wait_for_halt_ack()` 的条件是 `(ACK & mask)==mask`、间隔 100 µs、超时 100 ms，失败打印 `GBIF/VBIF Halt ack timeout`。因此 ACK bit0/1 的含义是 **client/arb halt 完成/确认状态位**，不是“必须为 0 才表示 halted”。本轮 `ACK=3` 表示两个已定义确认位均为 1；由于没有先发 halt 请求且只有单次快照，不能判断它们是上电/复位残留、锁存状态还是此前 halt 的结果，也不能据此证明当前总线事务已完全停止。
- `HALT=8`：已定义的请求 bit0/1 都是 0，bit3=1 来源未知。官方释放路径是整字写 0（不是只清 bit0/1 的 RMW），随后 yudi KGSL **不等待 ACK 归零**；`gen7_gmu_register_config()` 也在 CM3 启动前写 `0x3c45=0`。
- 外部较新的 freedreno 补丁（Konrad Dybcio，v5 10/10，2023-09-25，<https://www.mail-archive.com/freedreno@lists.freedesktop.org/msg27729.html>）明确说 A7xx unhalt 可能较慢，在 `hw_init` 清 HALT 后等待整个 `GBIF_HALT_ACK==0`，否则继续写“ essentially dead GPU”可能导致 GMU 超时。该补丁不是 yudi KGSL 已采用路径，也不是本项目的实测结果，但为 `ACK=3` 增加了一个具体风险假设：**若要释放 GBIF，应观察 HALT=0 后 ACK 是否及何时归零，而不是写 0 后立即进行 GMU 大量访问。** diting 注释“ACK 不是 release prerequisite”与其实现只写/回读 HALT、不等待 ACK 一致，但不能覆盖上述 A7xx 公开风险。
- 因此 7B 的最小候选应是：在相同 CX/ICC 尚未建立的条件下，**只对 `0x3c45` 整字写 0，随后有界轮询 `0x3c45/0x3c46`（例如立即、10 µs、100 µs、1 ms、10 ms、50 ms、100 ms；具体间隔在实现时固定）**，不写 `RBBM_GBIF_HALT`，不访问 GMU 其他寄存器，不加载固件/释放 CM3。若 HALT 写 0 后仍读 8，不重复写；若 ACK 从 3 归零，只记录时间，不把它等同于 GMU 就绪。由于 bit3 未知，此写入仍是“按官方整字释放语义清除未知请求/状态”的实验，需单独评审和授权；也可先做**纯只读的第二次时间序列**（不写，观察 8/3 是否自然变化）来区分静止残留与动态状态。优先选择无写入的只读时间序列，除非用户明确希望直接验证释放路径。

**7A2/stage8 只读时间序列候选已封存（2026-12-09，未刷写/未启动）**：用户同意优先执行无写入序列。`yudi-gpuclk=8` 复用 stage7 的七项非 AHB 前置筛查；通过后只映射 GPU `0x03d0f000+0x1000` 只读页，按名义 `0/10/100 µs、1/10/50/100 ms` 采样 `0x3c45 HALT` 与 `0x3c46 ACK` 共 7 组（增量延时 `10/90/900/9000/40000/50000 µs`，共 14 次读取）。无 HALT/ACK 写、无 RBBM `0x16`、无 GMU 映射、无固件/CM3/SMMU/PLL/RCG/GX/BCR/AHB 写；结束仍 collapse CX。新增测试先因 API 缺失失败，再验证精确时序、14 次读取、0 次写、参数负例和 `sample_count` 失败清零；独立复核无功能性安全缺陷，其建议已闭环。GPU Python **64/64**（clock 11）、8 组 ASan/UBSan、arm64、preflight 7/7、完整 kernel 0 error，`.config` 恢复 `02f41f75…`；FAT kernel、vendor ramdisk=payload 和唯一参数 `7→8` 校验通过。

候选目录 `build/yudi-gpu-clock-probe/candidate-gbif8/`：kernel `60f2d925da0e90ef4091d32e41aba76fce00cd31f7d4fb39bc9520a963f7a1ac`、payload `6ec7842315b1549084aa56db4498e2ba5c1a4bae70f31e304798035a90939581`、vendor_boot `bd63dabc5db0018382d83a1e18773ec5b2349cd3f5d744655937998008d5a2fd`、boot `dce319bc…`，946 B 唯一参数，实际链接 archive `773d4bca…`。以上为构建封存信息；上机前 `hardware_tested=false`，随后已完成授权刷写、启动和日志读取，真机结果如下。

**7A2/stage8 真机结果（session `C6DB899E-EB68-4813-97E1-851AC2F14F26`，sequence 87/reason=early）**：19:53:30 preflight 确认 `5329c7f4/product=yudi/current-slot=b` 与镜像哈希；19:53:36 经授权仅写 `vendor_boot_b=bd63dabc…`，19:53:51 `fastboot boot dce319bc…`，均 OKAY，未 set_active 或写其他分区。用户返回 fastboot 后，为单独授权的日志读取，19:57:45 临时刷 stock `fce671b5…` 并正常重启 bootloader，19:57:57 启动 recovery `6ff06bbc…`；19:58:05 确认 root adb，19:58:22 成功读取新 session。boot-args 确认唯一 `yudi-gpuclk=8`，header CRC OK、无检测到的流丢失/溢出，panic=(none)。

- 前置：`access prerequisites rc=0 missing=00000000`；CX vote/enable rc=0（`f822f000/80001fe0`）。AHB 仍为 0，但该项本来就不是此筛查的必要条件；ICC 带宽仍未证明。
- `gbif trace rc=0 samples=7`：名义 `0/10/100 µs、1/10/50/100 ms` 七组全部为 `HALT=00000008 / ACK=00000003`，没有观察到任何变化。共 14 次 MMIO 读，无 HALT/ACK 写。
- 时间口径：上述时间是请求的采样间隔，不是每次读取的硬件时间戳；样本在全部读完后统一打印。前置日志 `2136.518383` 到 trace 返回日志 `2136.622776` 约 104.393 ms，包含 GPU 页映射、MMIO 和 trace 本身，不能把该差值当成精确的寄存器保持时间测量。
- collapse-write/probe rc=0（`f822f001/00005ff2`，未轮询 off）；`yudi-perf` 仍报告 `gpu=0`，未进行 GMU/HFI/SMMU/ZAP/CP/fence/Metal 初始化。系统日志中的 watchdogd、PosterBoard 扩展等用户态退出不属于本探针的 GPU 验证结果，也不能据此归因于 GPU。

**结论：在本次约 100 ms 的名义观察窗口内，`HALT=8 / ACK=3` 是静止/保持值，而不是自然变化的瞬时值。** 这仍不能区分复位残留、锁存状态或持续 halt，也不能证明当前总线事务已停止、GBIF/ICC/clock 已就绪或 GMU 可启动。本轮没有执行 `HALT=0` 写入，因此不能推断释放后 ACK 是否或何时归零。

设备读完日志后曾处于 **stock recovery**；经单独授权，20:15:28 正常重启回 fastboot，20:15:37 复核 `product=yudi/current-slot=b`，镜像哈希确认为 `40d176a726a7a0a123fb7b8a6a972a2d1b175eeb3b7b29f04669a1d7d8e1222e` 后，于 20:16:08 仅刷写 `vendor_boot_b`，20:16:11 确认 OKAY、fastboot 在线且 slot=b；未 set_active、未 boot，未写 A/GPT/userdata/unixnu/modem/UFS，日志 `logs/device-20261209-stage8-gbif/10-restore-40d176a7.log`。后续延迟探针测试由用户进入系统后继续运行约 2 分钟再手动回 fastboot，以覆盖 120 秒延迟。若继续 7B，需另做只整字写 `0x3c45=0` 一次并有界轮询的候选和安全评审；若暂不做写实验，则转回 ICC/parent-hub/保护语义、CBCR 自动 vote/HW 行为和 stock 运行时所有权，不重复 AHB 或盲补 PLL/RCG/GX/BCR。

**stage8 后离线复核：ICC、CBCR 与保护语义（2026-12-09，未访问设备）**：

- **ICC 路径和时机**：运行时 FDT 的 GPU 节点只有 `interconnects=<0x49 0x15 0x46 0x200>` / `gpu_icc_path`，即 `gem_noc` master `0x15` 到 `mc_virt` `0x200`；GPU clock 引用是 GCC MEMNOC/SNOC_DVM、GPUCC AHB 和可选 APB，GMU 另有 `gmu_clk/cxo_clk/axi_clk/memnoc_clk/ahb_clk/hub_clk`。固定源码 `kgsl_bus_init()` 只 `of_icc_get()`，`kgsl_bus_update()` 经 `gpu_bus_set` 投带宽；`gen7_gmu_first_boot()` 在 CX GDSC、`gen7_gmu_enable_clks()`、固件加载和 `gen7_gmu_register_config()` 之后才以默认档 `bus_min` 投最小 DDR BW，并在 HFI start 后归零。因此 **ICC 带宽仍可能影响后续 AXI/GMU 启动，但该函数顺序不支持“没有 ICC 带宽就不能写 AHB CBCR”这一简单必要条件**；也不能排除其他调用者已持有总线投票。
- **GCC 前置并非全缺**：stage3b 新 session `55EC11C7` 已读到 `gcc_gpu_cfg_ahb(0x81004)=00000001`、`ddrss_gpu_axi(0x81154)=00300001`、`gpu_memnoc_gfx(0x81010)=00000001`、`gpu_snoc_dvm(0x81018)=00000001`。`gcc_gpu_cfg_ahb` 是 `CLK_IS_CRITICAL` 且有 HWCG bit1；`gcc_ddrss_gpu_axi` 是 `BRANCH_HALT_SKIP`。这些值不证明 ICC BW 或实际频率，但排除了“漏掉 GCC CFG_AHB 请求位”这一具体假设。
- **不能把 bit0=0 直接称为 clock-off**：`clk_branch2_check_halt()` 的 enable 状态看 `CLK_OFF=BIT(31)` 与 NOC FSM ON，而不是 bit0；`BRANCH_HALT_DELAY` 更只延时 10 µs、完全不调用 halt 状态检查。实测 AHB `0x911c=0`，其 bit31 也是 0；`CRC_AHB 0x9120` 与 `CX_APB 0x912c` 写后同样为 0、bit31=0。故当前只能说 **软件 enable 请求位没有保持**，不能说已观察到 `CLK_OFF=1`，也不能反证时钟正在运行。`CLK_DONT_HOLD_STATE` 只标在 CX_GMU/CXO/HUB_CX 等项，AHB 本身没有该 flag；Linux `sync_state`/unused-clock 语义不能直接解释成“硬件自动清掉 AHB bit0”。
- **保护与特殊访问表的边界**：固定 `gpucc-waipio.c` 的 regmap 只有 32-bit/stride4、`max_register=0x98b4`、`fast_io=true`，没有 readable/writeable/volatile 特殊表；运行时 GPUCC FDT 没有 `protected-clocks`。`qcom_cc_drop_protected()` 只是让 Linux 不注册受保护 clock，并不配置硬件防火墙，所以这些事实 **不能证明 XNU 的所有 MMIO 写一定被硬件接受**，只能排除已检查的 Linux regmap 表和该 FDT 声明。CX GDSCR、GCC GPLL0 branch 和 GMU/HUB RCG 已有写入/状态变化，也不能笼统归因于“整个 GPUCC 映射只读”；但不同寄存器仍可能有独立保护或所有权语义。
- **stock 活跃对照仍缺失**：recovery `dmesg.txt` 只有 GPUCC 注册、SMMU/IOMMU group 和 KGSL/GMU component bound，没有活跃 GMU/HFI 或 GPUCC 寄存器值；recovery `clk_summary.txt` 的 GPU 项 enable/prepare count=0，是未使用/恢复环境的软件计数，不是寄存器快照。旧 `clk-registers.txt` 只有 `adb: device unauthorized`。正常 Android bugreport 显示 `gpucc_waipio` 与 `msm_kgsl` 已加载/有引用，但没有可用于本问题的同组 GPUCC 寄存器值，单独 `dmesg.txt` 也只有权限拒绝。diting 的 XNU 实现使用相同类型的 uncached 映射和 DSB，但其完整流程还包含 parent votes、retain、PLL、XO、RCG 等，且 AHB 同样只写后延时、不检查回读；现有 diting 记录没有给出可直接对比的 AHB 回读值，不能作为“AHB=0 也能启动”的实证。

**下一步优先级**：不再重复 AHB 写，也不把 7B 当成已确定根因的修复。最高信息量的是 **stock 正常运行且 GPU 活跃时，对同一组 GPUCC/GCC CBCR/RCG 做只读对照**。已有 props 显示 stock 为 `user/release-keys`、`ro.debuggable=0`、`ro.secure=1`、`ro.adb.secure=1`，普通 adb 是 `uid=2000(shell)`，不能直接假定可 `adb root` 或读 `/dev/mem`。但 2026-12-09 复查 bugreport 另有具体事实：stock 内核声明启用 **writeable clk DebugFS**，`CONFIG_DEBUG_FS=y`、`CONFIG_DEBUG_FS_ALLOW_ALL=y`，且 `debugcc_waipio` 已注册；bugreport 的 mountinfo 只显示 `tracefs`，没有 `debugfs` 挂载记录。因此 **shell 能否挂载/访问 debugfs、`/sys/kernel/debug/clk/clk_summary` 或 `clk_measure` 仍属未知**，不能仅凭 `ro.secure=1` 排除免 root 路径，也不能假定可读。需要在已授权进入 stock 后执行最小只读探测；任何 mount/重启/切槽/刷写均分别授权，不擅自 root、修改 stock boot 或关闭安全限制，也不能用 recovery 的 `clk_summary` 替代活跃对照。

**debug-mux/XO4 测量路线评审（2026-12-09，仅离线，未实现/未上机）**：

- 固定 `debugcc-waipio.c` 的链路由 GPUCC mux `0x9564`、post-div `0x9270`、debug CBCR `0x9274` 与 GCC mux `0x72000`、post-div `0x72004`、debug CBCR `0x72008` 组成；AHB 选择值 `0x16`，GPU debug mux 到 GCC 的选择值 `0x16e`，两级 `post_div_val=2`。XO/4 CBCR=`0x7200c`，测量控制/状态=`0x72038/0x7203c`。
- 标准 `clk-debug.c` 每轮先清 `CNT_EN(bit20)`、置/清 `CLR_CNT(bit21)`，写 `TERM_CNT[19:0]`（短测 `0x1000`、长测 `0x20000`），置 `CNT_EN`，轮询 status bit25，再清 `CNT_EN` 并读 `MEASURE_CNT[24:0]`；短/长计数相同则报 clock off，否则按 4.8 MHz 参考和两级各 2 分频计算。**它不写目标 AHB CBCR，也不碰 PLL/RCG/GX/BCR/GMU。**
- 不能照抄 Linux 实现：完成位等待无超时；测量期间持 IRQ 自旋锁；mux/post-div/CBCR/XO4 不保存恢复，测量后只清 debug CBCR enable，失败路径不完整，runtime PM/cxo 引用也不能直接移植。XNU 当前没有跨所有者 clock 锁；若测量超时，继续 collapse/unmap 会丢失现场并可能留下被改变的 debug 路由。
- 即使测量成功，也只证明所选 debug tap 有跳变及平均频率，**不能证明发生了 AHB 事务、写保护为何生效、软件请求位为何不保持或 GMU/ICC 可启动**。它不能替代 stock 活跃对照，也不能解决 GBIF `8/3` 的语义未知。
- 独立复核建议 **先做纯只读 debug 寄存器快照**：在既有 CX vote/enable 后读取 `0x9564/0x9270/0x9274`、`0x72000/0x72004/0x72008/0x7200c/0x72038/0x7203c`，并与 AHB/CRC/APB、`0x9430`、HUB RCG、CX GDSCR/`0x953c`、GCC `0x62000` 同次记录。该快照不证明时钟活动，但能确认 handoff 的 mux/div/CBCR/计数状态，避免盲目改测量链。
- 若之后实现测量候选，必须单所有者、先备份全部将改寄存器、用已知运行的 XO/AON 或 XO/4 做正对照、短/长重复采样、有界完成位等待（建议上限 100 ms），超时/计数异常/正对照失败即不重试；先停计数器并尽力恢复 mux/div/CBCR/XO4。恢复失败则保留 CX 和共享请求供验尸，不强行 collapse，恢复完成后才 unmap。任何实现、刷写、启动仍需单独评审和明确授权，不得顺带加载固件/释放 CM3/写 GX/BCR/PLL。

**stock Android 活跃对照真机尝试（2026-12-09，未取得寄存器值）**：经授权，21:52:29 仅刷 stock `vendor_boot_b=fce671b5…`，21:52:47 单次 `fastboot boot` stock boot `231ed7e5…`。启动后进入 recovery；用户确认该状态需手动选择 Reboot system now 才会进入 Android，不能把 recovery 本身误判为镜像错误。首次 adb 长时间 unauthorized，重启 adb server 并在用户手动进入 Android、完成授权后，22:21 确认 `device`、`sys.boot_completed=1`、stock OS3 user/release-keys，`uid=2000(shell)`；SurfaceFlinger 报告 `Adreno (TM) 730`，证明当时 stock GPU 活跃。

- `/sys/kernel/debug` 为 `dr-xr-xr-x root root u:object_r:sysfs:s0`，其下没有 `clk/`；mountinfo 只有 tracefs，没有 debugfs。两次 shell `mount` 尝试均因 toybox 先报 `bad /etc/fstab` 而失败，未形成已挂载 debugfs。随后 `/sys/class/kgsl/kgsl-3d0` 目录本身对 shell `Permission denied`。**未读取 `clk_summary`、`clk_measure` 或 GPUCC/GCC 寄存器，未做任何 clock 写、root、SELinux 或系统分区修改。** 因此 stock 活跃同组对照仍缺失；不能用这次尝试给出 AHB/ICC 结论。
- 22:23:51 经授权 `adb reboot bootloader`，22:24:01 回到 fastboot。**此时发现 `current-slot=a`，不是此前的 b**；在 22:24:38 恢复刷写前后均为 a。用户曾在 recovery/fastboot 手动操作，槽位变化具体发生时点和操作者不能从现有日志确定；本轮没有执行 `set_active`，也没有写 vendor_boot_a。
- 22:24:38 经单独授权，仅向 `vendor_boot_b` 写入哈希核验的 `40d176a726a7a0a123fb7b8a6a972a2d1b175eeb3b7b29f04669a1d7d8e1222e`，22:24:41 OKAY，未 boot。随后只读 fastboot 状态：`current-slot=a`、`slot-successful:a=yes`、`slot-unbootable:a=no`、`retry-count:a=7`；**`slot-successful:b=no`、`slot-unbootable:b=yes`、`retry-count:b=0`**。这些值是启动控制元数据，不是 B 分区内容哈希或损坏证明；B 的 vendor_boot 已完整写入并返回 OKAY。不得未经授权执行 `set_active b`、清除 unbootable 或改 retry count。操作日志 `logs/device-20261209-stage8-gbif/11-stock-active-debugfs.log`、`13-stock-clock-readonly.log`、`12-restore-after-stock-attempt.log`。

**分区与 A/B 槽模型复核纠错（2026-12-09 深夜）**：

- **GPT 分区不是 A/B 两份**：`userdata`（GPT entry 35）为 `3413504–29627903`，100 GiB Android/Data；`unixnu`（entry 36）为 `29627904–61731583`，131,496,673,280 B，是独立 SHNGROOT/UniXNU 根、Data store 与日志所在分区。`metadata`、`super`、`userdata` 和 `unixnu` 都不能称为“B 槽分区”。依据 `board.toml [userdata]/[unixnu]`、`out/partition/dual-100g/plan.json` 与 `HANDOFF-yudi-partition.md`。
- **A/B 主要对应 boot/vendor_boot 等启动链副本**：2026-12-04/07 的项目模型是 `vendor_boot_a=stock fce671b5…`、`vendor_boot_b=UniXNU 候选`，`boot_b` 保持 Android 原生 boot，未写 `boot_a/boot_b`。但这是历史归属；本次没有回读 `vendor_boot_a`，所以 **不能仅凭 current-slot=a 断言 A 当前仍是 stock**，也不能把 `40d176a7` 说成 A 槽镜像。
- **UniXNU 启动方式**：使用空 ramdisk `dce319bc…` 执行 `fastboot boot`，不是 `fastboot reboot`。`board.toml` 记录本机 ABL 会把当前槽的 vendor_boot vendor ramdisk 作为 initrd，而忽略 boot.img ramdisk；历史上也要求“只写 B、set_active b，再 fastboot boot”。因此 current=a 时直接测试可能取不到刚写入 B 的 payload，属于错误启动链风险；但不能笼统说成“fastboot boot 绝对禁止”或“会损坏 userdata/unixnu”。首次动作应是只读核对并在获授权后恢复明确的 B 启动状态，而不是盲目 boot。
- **`[userdata]` 段名不等于实际 root 分区名**：它保留 Android/Data 几何，同时以 `root_partition="unixnu"` 指示构建/根布局消费者；`[unixnu]` 给出实际 SHNGROOT 容量。日志读取默认且本轮实际使用 `--partition unixnu`，不能把该日志窗口称为 Android userdata 末尾。
- **槽位变化时间线**：22:15:15 第二次 stock boot 前仍为 b；22:24:01 从 Android 回 fastboot 后为 a。期间本项目没有执行 `set_active`，但漏采了 Android `ro.boot.slot_suffix`，且用户在 recovery/fastboot 手动操作过，故不能确定是菜单选择、正常启动后的标记变化还是 bootloader 回退。B 的 successful=no/unbootable=yes/retry=0 也不能反推具体原因。下一步如需继续 B 路径，先只读复核，再由用户明确授权 `set_active b`；是否还需其他 boot-control 操作应先查 fastboot/bootctl 语义，不擅自清标记。

### 4.7.10 yudi-t-oss 厂商源码事实清单（2026-12-09）

只读检视 `/tmp/yudi-kernel-oss`（`MiCode/Xiaomi_Kernel_OpenSource` 分支 `yudi-t-oss`，commit `202c7eaa479bdee197467e5e9c044a0d07234bf6`，Linux 5.10.160）。该快照只含 `drivers/{clk,gpu,soc}` 的厂商子集：**没有 DTS、没有 `drivers/iommu`（arm-smmu 在 GKI common）、没有 GPU/GMU 固件 blob**；许可证为 GPL-2.0，只能提取硬件语义，不能把代码复制进 XNU。

| 主题 | 已核实事实 | 位置 |
| --- | --- | --- |
| HFI 队列 | 每队列 4 KiB（`SZ_4K`，需 4 dword 对齐）、单消息上限 1 KiB；默认 3 队列 CMD/MSG/DBG，优先级 10/10/40；`queue_size` 以 dword 计，队列状态 0=disabled/1=enabled | `adreno_hfi.h:12,15,37-41`、`adreno_gen7_hfi.c:17-21,178-201` |
| HFI 消息 | V2 `CMD=0/ACK=1`，V1 `POST=1/ACK=2`；CMD/MSG/DBG index 0/1/2，legacy MSG index=4；中断 `HFI_IRQ_MSGQ_MASK=BIT(0)`；feature 0..27（含 HW_FENCE=25、DMS=27） | `adreno_hfi.h:17-31,53-79,364-367,410` |
| GMU CX 电压表 | CX 固定 3 级：0、`vlvl[0]`、`vlvl[1]`；rail 表由 `cmd_db_read_aux_data` 读取，主/从 rail 匹配后生成 vote；`to_cx_hlvl` 以 vlvl 在 ARC 表中的下标作为 GMU 侧 hlvl | `adreno_gen7_rpmh.c:55,73-111,267-311` |
| GX/CX 上电 | 先 CX GDSC，再把 GX 父 regulator 设到 min corner，再 enable GX GDSC；GX vote 由 pwrlevel 的 `cx_level/voltage_level/gpu_freq/1000` 构建；BW vote 用 BCM aux 与 `cmd_db_read_addr` | `kgsl_pwrctrl.c:1322-1392`、`adreno_gen7_rpmh.c:196-246,352-374` |
| GPUCC RCG/分支 | GMU RCG `0x9318/0x931c`、HUB RCG `0x93ec/0x93f0`、XO RCG `0x9010/0x9014`、HUB AHB divider `0x9430`；AHB `0x911c`、CRC_AHB `0x9120`、CX_APB `0x912c` 均为 bit0 enable；AHB 是 `BRANCH_HALT_DELAY`（写后仅 10 µs，不检查回读），CRC/APB 是 `BRANCH_HALT_VOTED` | `gpucc-waipio.c:250,282,312,350,395-434` |
| debug mux | GPUCC mux/postdiv/CBCR=`0x9564/0x9270/0x9274`；GCC mux/postdiv/CBCR=`0x72000/0x72004/0x72008`，XO/4=`0x7200c`，measure ctl/status=`0x72038/0x7203c`；AHB 在 GPUCC mux 的选择值 `0x16`，GPUCC→GCC 为 `0x16e`，两级 post-div=2 | `debugcc-waipio.c:23,606,624-626,668-670,696-698` |

**不可直接取用**：源码不含 yudi 的 DTS/PMIC/RSC 槽位、IOMMU 拓扑和固件 blob，GMU 电压档、TCS 槽位与 rail ID 必须来自运行时 FDT/既有实机证据；HFI 常量只是协议候选，需与 stock `msm_kgsl.ko` 反汇编交叉核对。Linux probe 对 `0x9534`、GPUCC PLL0/1 的写入属于厂商 probe 流程，不能据此推断 AHB 不保持的根因，也不能凭本快照释放 CM3 reset 或加载固件。

**stage9 只读候选已封存（2026-12-09，未刷写/未启动）**：基于上述清单新增 `yudi_gpu_route_*` 固定只读路由表，共 27 项（GPUCC 15 + GCC 12），覆盖 debug mux/postdiv/CBCR、GPUCC AHB/CRC/APB、HUB/GMU/XO RCG、CX GDSCR/HW_CTRL、GCC debug/XO4/measure 和 GPU GCC 分支。`yudi-gpuclk=9` 复用 stage7/8 的七项非 AHB 前置筛查，通过后仅映射 GPUCC 与 GCC 只读并逐条打印；**不映射 GPU/GMU 页面、不产生任何写**，结束仍执行 CX collapse。主机测试先因 API 缺失失败，再验证 27 项顺序/名称/偏移、15/12 分窗读取、零写、越界与空参不触 MMIO；GPU Python 65/65（clock 12）、8 组 ASan/UBSan 与 arm64 编译、preflight 7/7 通过。

候选目录 `build/yudi-gpu-clock-probe/candidate-route9/`：kernel `90cfe6f8616d71681b5cf8752e49f11f0852feda2bf0a9e6ea4300f1f30a154e`、payload `795032ffa7a32fd540b46e29c1f1ec7499db29f9687c6f5c6eea30324d4d1a4b`、vendor_boot `981fa4a9587f8a96ed9cc82697f9d86acb2ccddaa66b2602fc8e00fd63f7935a`、boot `dce319bc…`；946 B 且唯一 `yudi-gpuclk=9`，实际链接 archive `62ecd2e8…`。完整内核构建 0 error，活动 `.config` 恢复 `02f41f75…`，`board.toml` 恢复原哈希；FAT kernel 一致、vendor ramdisk=payload，参数相对 stage8 仅 `8→9`，trust cache/Data seed/setup/panic 未变。2026-12-09 23:27:05–23:27:07 经用户明确授权，仅向 `vendor_boot_b` 刷入 `981fa4a9…`，Sending/Writing 均 OKAY（rc=0）；23:27:21 只读复核 product=yudi、current-slot=a，B 仍 unbootable=yes/successful=no。随后经用户单独授权，23:29:07 `set_active b` OKAY 并确认 current-slot=b，23:29:15 `fastboot boot dce319bc…` OKAY；探针结果待另行授权读日志确认。

**stage9 真机结果（session `70B8288A-7FB6-478B-9BDA-B315327DE307`，sequence 99/reason=early）**：用户返回 fastboot 后，为单独授权的日志读取，23:33:37 临时刷 stock `vendor_boot_b=fce671b5…` 并重启 bootloader，23:33:55 启动 recovery `6ff06bbc…`；23:39:26 以 root 读取新 session。boot-args 确认唯一 `yudi-gpuclk=9`，header CRC OK、`ring_overruns=0/streamDropped=0/streamOverflow=0`、panic=(none)。探针于 `[3937.211]` 启动、120 s 后执行：CX vote rc=0 tcs=0、enable rc=0（`f822f000/80001fe0`）、prerequisites rc=0 missing=0；27 项路由读取全部 rc=0。

- GPUCC：`gpu_debug_mux=0`（未选中 AHB）、postdiv=1、debug CBCR=`80000000`；AHB/CRC_AHB/CX_APB=0；hub_ahb_div=0；HUB/GMU/XO RCG CMD/CFG 全 0；`cx_gdscr=f822f000`、`cx_hw_ctrl=80001fe0`。
- GCC：`gcc_debug_mux=0000014b`、debug CBCR=`80000000`、XO/4 CBCR=`80000000`、measure ctl/status=0；`gpu_gpll0_branches=00e0257f`、`gpll0_vote=1`、`gpu_cfg_ahb=1`、`ddrss_gpu_axi=00300001`、`gpu_memnoc=1`、`gpu_snoc_dvm=1`。
- collapse-write rc=0（`f822f001/00001fea`），probe end rc=0；`yudi-perf` 仍为 `gpu=0`，无 GMU/HFI/SMMU/ZAP/CP/fence/Metal 初始化。

**结论**：debug mux 当前没有指向 AHB（值为 0，而非选择值 `0x16`），debug CBCR 为 `80000000`，测量控制/状态均为 0，说明该测量链在 handoff 时未启用。快照同时确认 GCC GPU 分支已置请求、HUB/GMU/XO RCG 与 AHB 请求为 0，但不证明任何时钟正在运行、ICC 已投票或 GMU 可访问；不能据此改变既有 AHB 结论。23:42:07 经单独授权从 recovery 回到 fastboot；23:42:31–23:42:34 仅向 `vendor_boot_b` 恢复已知良好镜像 `40d176a7…`（OKAY，rc=0），复核 current-slot=b、B `unbootable=no/successful=no`，设备停留 fastboot，未再 boot/set_active。

### 4.7.11 离线补齐 GX 电源与 HFI 队列模块（2026-12-09）

本轮继续只做离线实现与主机验证，没有构建内核、链接候选或访问设备。

- **GX GDSC**：stock FDT `qcom,gdsc@3d9905c` 的 `domain-addr` 解析为 `0x9504`，`sw-reset` 为 `0x9058/0x9358/0x958c`；`gdsc-regulator.c` 的顺序是 HW_CONTROL 检查 → 三路 BCR bit0 脉冲（间隔 1 µs）→ `0x9504` GMEM_RESET bit4 脉冲 → 清 CLAMP_IO bit0 → 清 `0x905c` SW_COLLAPSE → 有界轮询 PWR_ON bit31（`gds-timeout=500`，每次 1 µs）→ 置 RETAIN_FF bit11。disable 先置 SW_COLLAPSE、轮询 PWR_ON 为 0，再置 CLAMP_IO；stock 在轮询超时后仍会置 CLAMP_IO。
- **HFI 队列**：表头 6 dword、每个队列头 12 dword、固定预留 17 个队列头，总计 840 B（210 dword）；三个默认队列为 CMD id0/pri10、MSG id1/pri10、DBG id2/pri40，`queue_size=1024` dword，队首地址为 `table_iova+848+i*4096`。消息头 id 8 bit、dword 长度 8 bit（最大 255 dword=1020 B）、type 4 bit、sequence 12 bit；ACK 必须匹配 id/sequence 且 type 为 V2=1 或 V1=2。ring 写入按 4 dword 对齐并用 `0xfafafafa` 填充，始终留一个空槽；读取只消费编码长度后对齐到 4 dword。
- **实现**：[yudi_gx.c](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/yudi_gx.c)、[yudi_hfi.c](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/yudi_hfi.c) 及对应头文件；所有写均为 RMW，不包含 ICC/regulator/clock 投票，也不包含真实 MMIO 映射。
- **主机验证**：TDD 先因符号缺失失败；实现后 6 个 GX 用例覆盖精确写序列、HW_CONTROL 拒绝、500 µs 超时不写 retain、disable 轮询/超时仍 clamp、非法参数零 MMIO；HFI 用例覆盖表初始化/篡改校验、17 头预留、队首偏移、消息头编解码边界、ACK 匹配，以及 ring 的满/空、回绕、填充和越界读取。另新增 `a730_zap.mdt` ELF32 PT_LOAD 回归：`p_vaddr=0x1000`、`p_memsz=0x8bc`，最大相对结束 `0x18bc`，不超过 `0x2000` 保留区。GPU host 现有 10 组 ASan/UBSan 全部通过，arm64 10 个对象编译通过，GPU Python 66/66。

**仍未离线闭合**：ZAP 的 SCM 调用约定，以及 M6 的 renderbox/Metal ABI 证据。它们需要新的源码/二进制证据或真机数据，不能用本轮主机模块替代。

### 4.7.12 ArmSmmu4K masked SMR 离线支持（2026-12-10）

`ArmSmmu4KStream` 增加 `uint16_t mask`，`mask=0` 完整保留原 exact-match 行为。masked 路由要求 `sid & mask == 0`、`sid|mask` 不超出 ID0 的 SID 宽度；任意两个目标路由的 SID 集合相交即返回 `ArmSmmu4KOverlap`，不隐式选槽。SMR 发布、attached observe、owned observe 和 quarantine 都使用同一期望值 `VALID | mask<<16 | sid`；扫描其他活跃 SMR 时同时考虑双方 mask。

验证：`check-smmu4k-streams.py` 用 pinned Linux `arm-smmu.c` oracle 对比 SMR/S2CR，覆盖 legacy/EXIDS、368 个逐调用 I/O 失败、32 个预写拒绝、masked attach/observe/fault、非规范输入、重叠路由和 foreign masked collision，全部通过；arm64 反汇编、SIMD 检查、静态分析和归档也通过。Adreno740 各调用点已显式补 `mask=0`，保持原行为。**该结果仍是软件寄存器 fixture，不证明真机 SMMU 表或 masked 路由在硬件上工作。**

**2026-12-10 离线测试矩阵**：为 oracle 补齐并校验了 pinned `arm-smmu.c/.h`、`arm-smmu-qcom.c`、`io-pgtable-arm.c`、`io-pgtable.h`、`iommu.h`、`msm_gem.c`、`a6xx_gmu.c`，哈希均匹配 `scripts/data/adreno-inputs.json`。`check-smmu4k-audit.py`、`context.py`、`permissions.py`、`live.py`、`streams.py` 全部通过；`program.py` 因 `ArmSmmu4KMmio.c` 要求小端 AArch64、当前 x86_64 主机无法执行 host fixture 而阻塞；`checkpoints.py` 需要 `build/xnu-prelink/native-owner-smmu4k-outer-candidate.*`、`build/smmu4k-probe/*` 和 HVF `gdb-stop.json`，这些产物不在当前工作区，无法离线重建。上述两个阻塞项没有用替代 fixture 冒充通过。

### 4.7.13 GPUCC 时钟测量链的离线语义（2026-12-10 调研）

stage9 的结论是“debug mux 未指向 AHB、测量链未启用”，因此没有证明任何 GPUCC 时钟在运行。本轮从固定源码补出了完整的测量链语义，可作为下一阶段真机实测的规范输入。

来源：`.cache/yudi-kernel-oss`（`202c7ea`）的 `drivers/clk/qcom/clk-debug.c`、`debugcc-waipio.c`、`gpucc-waipio.c`；本机 stock DTB 的 `debugcc` 节点 `compatible = "qcom,waipio-debugcc"`、`gpucc` 节点 `compatible = "qcom,cape-gpucc"`，说明 yudi 使用的正是这一套 debug 驱动。

- **两级 mux**：GCC `0x72000` 的 `gcc_cc_debug_mux` 选择表中 `gpu_cc_debug_mux = 0x16E`；GPUCC `0x9564` 再把 23 个 GPUCC 源之一接到测量器。`0x9270` 是 postdiv（mask `0xF`，测量时写 `2`），`0x9274` bit0 是测量分支（`gpu_cc_freq_measure_clk`）使能。
- **测量计数器在 GCC**：`ctl = 0x72038`、`status = 0x7203c`、`xo_div4_cbcr = 0x7200c` bit0。`ctl` 位：`CNT_EN` bit20、`CLR_CNT` bit21、`XO_DIV4_TERM_CNT` 19:0；`status` 位：`XO_DIV4_CNT_DONE` bit25、`MEASURE_CNT` 24:0。
- **流程**（`clk_debug_mux_measure_rate`）：清 `CNT_EN` → 置 `CLR_CNT` → ≥1 µs → 清 `CLR_CNT` → 写 term ticks → 置 `CNT_EN` → 轮询 `DONE` → 清 `CNT_EN` → 读 `MEASURE_CNT`。先跑 1 ms（`0x1000`）再跑 27 ms（`0x20000`）；两次原始计数相同即判定时钟关闭（ring counter 不复位的行为）。频率按 `((full*10 + 15) * 4800000) / ((0x20000*10) + 35)` 计算，参考时钟为 XO/4 = 4.8 MHz。
- **GPUCC 源选择值**（`gpu_cc_debug_mux_sels`）：`ahb 0x16`、`crc_ahb 0x17`、`cx_apb 0x1A`、`cx_ff 0x21`、`cx_gmu 0x1E`、`cx_snoc_dvm 0x1B`、`cxo_aon 0xB`、`cxo 0x1F`、`demet 0xD`、`freq_measure 0xC`、`gx_ff 0x13`、`gx_gfx3d_rdvm 0x15`、`gx_gmu 0x12`、`gx_vsense 0xF`、`hub_aon 0x2F`、`hub_cx_int 0x20`、`memnoc_gfx 0x22`、`mnd1x_0_gfx3d 0x29`、`mnd1x_1_gfx3d 0x2A`、`sleep 0x1C`、`measure_only_cx_gfx3d 0x25`、`measure_only_cx_gfx3d_slv 0x26`、`measure_only_gx_gfx3d 0x0E`。

与 stage9 真机读数一致：`gpu_debug_mux=0`（0 不在选择表中）、`gpu_debug_postdiv=1`、`gpu_debug_cbcr=80000000`（bit0=0，测量分支关）、`gcc_measure_ctl/status=0`。这解释了为什么 stage9 只能证明“测量链未启用”，不能证明时钟状态。

边界：本节仍是固定源码与 stock DT 的软件语义，且测量需要写 GCC/GPUCC 的 debug 与测量分支寄存器（不碰 PLL、BCR、GDSC、GX）。用于真机前需单独授权并保留回写原值；实测频率才是时钟运行证据。

### 4.7.14 stage10 GPUCC 测量链候选（2026-12-10，已封存、未上机）

按 §4.7.13 的语义实现了单所有者、带回写的测量模块：[yudi_gpu_measure.h](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/yudi_gpu_measure.h)、[yudi_gpu_measure.c](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/yudi_gpu_measure.c)。固定 23 项源表与 `gpu_cc_debug_mux_sels` 同序；`yudi-gpuclk=10` 在 stage7/8/9 的非 AHB 前置筛查与 CX vote/enable 之后：

- 备份 GPUCC `0x9564/0x9270/0x9274` 与 GCC `0x72000/0x72038/0x7200c` 六个寄存器，RMW 写入 GPUCC mux 源选择、postdiv=2、测量分支 bit0、GCC mux `0x16e`、XO/4 CBCR bit0。
- 对 8 个源（`cxo 0x1F`、`ahb 0x16`、`cx_apb 0x1A`、`cx_gmu 0x1E`、`hub_aon 0x2F`、`memnoc_gfx 0x22`、`gx_gmu 0x12`、`measure_only_gx_gfx3d 0x0E`）各跑短（`0x1000`）/长（`0x20000`）两次计数，按 `((full*10+15)*4800000)/((0x20000*10)+35)` 计算平均频率；短==长判 clock off。
- 完成位轮询上限 100 ms（4000×25 µs），超时先清 `CNT_EN` 再恢复；恢复后逐项读回校验，失败返回 `YUDI_GPU_MEASURE_RESTORE` 并保留 CX 不 collapse，便于验尸。
- 不写 PLL/BCR/GDSC/GX，不映射 GPU/GMU 页面，不加载固件、不释放 CM3。`cxo` 作为正对照：若 `cxo` 读数不在 18–20 MHz 量级，则该轮其余读数不作为时钟证据。

主机验证：`test_yudi_gpu_measure.c` 7 组（源表、写序/恢复、clock-off、超时恢复、非法输入、恢复失配、公式）在 ASan/UBSan 下通过；host 11 组、arm64 8 个对象、GPU Python 67/67、clock 13 项通过。

候选目录 `build/yudi-gpu-clock-probe/candidate-route10/`：kernel `43d084779a757ba34bd5f5f3fd20017ba194a35fb57a6ae1d97805a8bc9e9355`、payload `3b2dc45354d779df7e903e28c73a5d0ca8992db27b4d5e39495bef923ad1c259`、vendor_boot `39fad1a77950ee20f3901a680f7efaf3d239c4ccf11d2072eaf56ca68cca4f07`、boot `dce319bc…`（未变）；947 B 且唯一 `yudi-gpuclk=10`，实际链接 archive `191b5c63…`。完整内核构建 0 error，活动 `.config` 恢复 `02f41f75…`，`board.toml` 先恢复到构建前 `1b739ccc…`、随后仅补了一条 `=10` 注释（工作区哈希 `4cdee7c2…`，仍无 `yudi-gpuclk` 启动参数）；FAT kernel 与 kernel.macho 一致、vendor ramdisk=payload，参数相对 stage9 仅 `9→10`，trust cache/Data seed/setup/panic 未变。**截至本节写入时 `hardware_tested=false`，未刷写、未启动、未读日志。**

**仍不能证明**：即使某一源测到非零频率，也只说明该 debug tap 有跳变及其平均频率，不能证明 AHB 事务发生、写请求位为何不保持、ICC 带宽已投票或 GMU 可启动；`clock_off` 只在短/长计数完全相同时成立。`YudiMmio.read` 无法报告总线错误或挂死，轮询超时可以恢复寄存器，但总线级挂死无法在软件内恢复。

**上机进展（2026-12-10 01:45，经单独授权）**：仅向 `vendor_boot_b` 刷入 `39fad1a7…`，Sending/Writing 均 OKAY（rc=0）；只读复核 `product=yudi`、`current-slot=b`、`slot-unbootable:b=no`、`slot-successful:b=no`。由于 B 已是活动槽，无需 `set_active`；未 boot、未写其他分区。日志 `logs/device-20261210-stage10-route10/`。随后经单独授权，01:47 执行 `fastboot boot dce319bc…`（Sending 952 KB OKAY 0.026 s、Booting OKAY 0.316 s，rc=0）；探针在 120 s 延迟后执行 `yudi-gpuclk=10`。

**stage10 真机结果（session `43D0B9A4-F2C6-460E-9724-F434C4E704F7`，sequence 96/reason=spi，采集 2026-12-10 02:41:55）**：用户返回 fastboot 并授权读日志；02:40:35 确认 `product=yudi/current-slot=b` 与 stock `fce671b5…`、recovery `6ff06bbc…` 哈希，临时刷 stock `vendor_boot_b`（OKAY，rc=0）、`reboot-bootloader`、02:41 启动 recovery，`uid=0(root)` 后以 `--partition unixnu` 读取。boot-args 确认唯一 `yudi-gpuclk=10`，header CRC OK（computed `0x064249ba`）、`ring_overruns=0/streamDropped=0/streamOverflow=0`、panic=(none)。探针 `[10480.213]` 启动，`[10600.5]` 执行：

- CX：vote rc=0 tcs=0、enable rc=0（`f822f000/80001fe0`）。GPUCC 快照：`cx_gmu=00002221`、`cxo=1`、`hub_cx=1`、`hub_aon=1`、`ahb=0`、`memnoc_gfx=00004220`、`smmu_hlos1=0`、`gx_gmu=80000000`；HUB/GMU/XO RCG 与 `hub_cx_div=0`。
- 测量：`measure[0] cxo sel=1f rc=-3 short=0 full=0 rate_hz=0 clock_off=0 polls=26/562 restored=0`。两次测量都等到了 `DONE`（短 26 次、长约 562 次轮询，量级与 1 ms/27 ms 相符），但 `MEASURE_CNT` 均为 0，即所选 tap 没有计到跳变；因为 `rc=RESTORE` 在 `clock_off` 判定之前返回，本轮不能把 0/0 解读为“clock off”，也没有取到 cxo 正对照（18–20 MHz 未成立）。
- 恢复校验：写回六个保存值后 `mux=00000000`、`postdiv=00000001`、`gcc_mux=0000014b`、`ctl=00000000`、`status=00000000` 与保存值一致，但 `cbcr=00000000` 与保存的 `80000000` 不符。按设计返回 `YUDI_GPU_MEASURE_RESTORE`，**保留 CX 不 collapse、共享请求不清除**供验尸，`probe rc=0x5`；未写 PLL/BCR/GDSC/GX。系统此后继续运行（frame 5 等日志正常），未 panic。

**解读**：`0x9274` 的 bit31 是 CLK_OFF 实时状态，不是可写回读字段；在关闭 debug 分支后立即整字比较会把“状态尚未翻转”误判成恢复失败。因此下一步应（离线）把恢复校验改为只比较可写位（至少 bit0），或对有界时间内允许 bit31 变化，并对 `MEASURE_CNT=0` 做源码级复核：确认 GPUCC debug 分支实际根时钟、GCC debug mux `0x16e` 是否需要自身 enable、以及该目标是否要求先读计数再清 `CNT_EN`。本轮仍未取得任何时钟频率或 clock_off 证据。

02:47:50–02:47:53 经单独授权 `adb reboot bootloader` 后仅向 `vendor_boot_b` 恢复 `40d176a7…`（OKAY，rc=0）；复核 `product=yudi`、`current-slot=b`、`slot-unbootable:b=no`、`slot-successful:b=no`，设备停留 fastboot，未再 boot/set_active，未写 A/userdata/unixnu/GPT/modem/UFS。

### 4.7.15 测量链 v2：补齐父级 GCC debug mux（2026-12-10，离线）

stage10 的 0 计数与恢复失配回到 pinned `202c7ea` 源码逐行对照，确认三处实现偏差，而不是“时钟必然关闭”：

1. **漏开父级 GCC debug 分支**：`clk_debug_measure_get()` 对两级 mux 调用 `enable_debug_clks()`，后者沿父链递归，除 GPUCC `0x9274` 外还置位 GCC `0x72008`（`gcc_debug_mux` 自己的 CBCR）。stage9 读到该寄存器为 `0x80000000`（bit0=0、CLK_OFF=1），与计数为 0 相符。
2. **两级 postdiv 都要配置且编码为 val−1**：`gcc_debug_mux` 与 `gpu_cc_debug_mux` 的 `post_div_val` 都是 2，分别位于 `0x72004` 和 `0x9270`，`clk_debug_mux_set_parent()` 写入 `(2-1)<<shift`；`get_mux_divs()` 在读数后递归乘两个 postdiv，即最终频率为原始计数公式的 **4 倍**，stage10 只写/乘了 GPUCC 一级。
3. **CBCR bit31 不可按保存值整字恢复**：`clk-branch.c` 定义 `BRANCH_CLK_OFF=BIT(31)`，它是实时状态；软件只写 bit0 `CBCR_ENA`。恢复校验改为只比较三个 CBCR（GPUCC `0x9274`、GCC `0x72008`、GCC XO/4 `0x7200c`）的 bit0，其余 mux/divider/ctl 仍整字比较。

另外把 `DONE` 后的最终计数读取明确放在清 `CNT_EN` 之后（与厂商 `run_measurement()` 一致），并区分两种零值：`short==full!=0` 才是厂商的 clock-off 特征；`short==full==0` 记为 `no_edges=1`，不再误标 clock off，也不计算频率。

接口新增 `YUDI_GPU_MEASURE_GCC_POSTDIV=0x72004`、`YUDI_GPU_MEASURE_GCC_DEBUG_CBCR=0x72008`、`saved_gcc_postdiv/saved_gcc_debug_cbcr/no_edges`；每次运行备份/恢复 **8** 个寄存器。`yudi-gpuclk=11` 使用 v2，`=10` 作为历史参数别名也执行同一 v2 代码（但新候选应使用 11，避免与 stage10 镜像混淆）。

TDD：先扩展 `test_yudi_gpu_measure.c` 并确认因缺少新接口编译失败，再实现；新增/更新覆盖两级写序、val−1 编码、×4 公式、CLK_OFF 状态位模型、`count_after_disable` 和 0/0→`no_edges`。当前 ASan/UBSan 11 组、arm64 对象、clock Python 13/13 与全部 GPU Python 脚本通过。仍未证明任何真实频率；只有真机 cxo 正对照（约 19.2 MHz，允许测量误差落入 18–20 MHz）通过后，其余源的读数才有意义。

**stage11 候选已封存（`hardware_tested=false`）**：[candidate-route11/seal.json](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/build/yudi-gpu-clock-probe/candidate-route11/seal.json)。kernel `859ea030c25540b965577b4f1f868c6dcb3bea075e692c410ba83d3680036f86`、payload `cc5e98c7a1506807c2aeb3cf0b749cec104afdff5562876cf5355070db6f6da5`、vendor_boot `180b263b49848d5e54f3ca640068f230152bb41b53470c2b80f5d79d75023137`、boot `dce319bc…`（未变）；947 B 且唯一 `yudi-gpuclk=11`，链接 archive `a7df6199…`。完整 `build-all.sh all` 成功、kernel 0 error，`.config` 恢复 `02f41f75…`，`board.toml` 临时启动参数已移除（只保留 =11 注释）；kernel/payload 哈希一致、vendor ramdisk=payload、内核含 v2 日志格式串。尚未对设备执行任何命令。

**stage11 真机结果（session `18BB6908-B2A3-4967-939B-58A76E2F5337`，sequence 132/reason=early，读取 2026-12-10 11:31:35）**：经两次单独授权，11:22 仅写 `vendor_boot_b=180b263b…`（OKAY，rc=0），11:25 `fastboot boot dce319bc…`（OKAY）；用户复位 fastboot 后，11:30 临时刷 stock `fce671b5…` 并启动 recovery `6ff06bbc…`，root adb 读取新 session。boot-args 唯一 `yudi-gpuclk=11`，header CRC OK（computed `0xfcbd59df`），`ring_overruns=0/streamDropped=0/streamOverflow=0`，panic=(none)。

| # | 源 | sel | short/full | rate_hz | 判定 |
| --- | --- | --- | --- | --- | --- |
| 0 | cxo | 0x1f | 4100 / 131075 | 19,200,144 | 正对照 **ok** |
| 1 | ahb | 0x16 | 4099 / 131075 | 19,200,144 | XO 同频 |
| 2 | cx_apb | 0x1a | 4100 / 131076 | 19,200,292 | XO 同频 |
| 3 | cx_gmu | 0x1e | 4099 / 131076 | 19,200,292 | XO 同频 |
| 4 | hub_aon | 0x2f | 4100 / 131075 | 19,200,144 | XO 同频 |
| 5 | memnoc_gfx | 0x22 | 128103 / 4096117 | 600,001,336 | 非 XO，约 600 MHz |
| 6 | gx_gmu | 0x12 | 0 / 0 | 0 | no_edges |
| 7 | measure_only_gx_gfx3d | 0x0e | 0 / 0 | 0 | no_edges |

八个源全部 `rc=0 restored=1`；恢复后 `mux=0`、`postdiv=1`、`gcc_mux=0x14b`、`gcc_postdiv=0`、`ctl=0`、`status=0`、`gcc_cbcr=80000000`、`xo4=80000000`，CX collapse rc=0（`f822f001/00001fea`），`probe rc=0x0`。

**这证明了什么**：测量链本身已被硬件验证——`cxo` 命中 19,200,144 Hz，说明计数、两级 postdiv 与 ×4 换算正确；v2 的三处修正（父级 GCC debug CBCR、val−1 编码、CBCR_ENA-only 恢复校验）全部成立。`memnoc_gfx` 读到一个约 600 MHz 的非 XO 速率，是首次观测到 GPLL0 域 GPU 分支在跳变。

**这不证明什么**：`ahb/cx_apb/cx_gmu/hub_aon` 同为 19.2 MHz，只说明这些 tap 的根是 XO；debug tap 可能取在 branch/RCG 门之前，因此 **不能**据此认为 AHB 分支已使能（`0x911c` bit0 仍为 0），也不能说明 AHB 事务被接受。`memnoc_gfx` 的 600 MHz 同样不含分支 owner 信息。`gx_gmu`/`gx_gfx3d` 无跳变与 GX 掉电、无 GMU 固件一致，但 `no_edges` 本身不证明域已关闭。下一步若要判定 AHB 分支状态，应做“有界使能 + 立即回读 + 重测 ahb tap”的单变量候选，而不是从 19.2 MHz 推断。

11:35:31–11:35:34 经单独授权 `adb reboot bootloader` 后仅向 `vendor_boot_b` 恢复 `40d176a7…`（OKAY，rc=0）；复核 `product=yudi`、`current-slot=b`、`slot-unbootable:b=no`、`slot-successful:b=no`，设备停留 fastboot，未再 boot/set_active，未写 A/userdata/unixnu/GPT/modem/UFS。

### 4.7.16 stage12：HUB RCG 单变量 + ahb tap 判别（2026-12-10，离线实现）

stage11 把 `ahb` tap 测到 19.2 MHz，回到 `gpucc-waipio.c` 得到完整父链：

```
gpu_cc_hub_clk_src (clk_rcg2, cmd 0x93ec/cfg 0x93f0, 150/240/300 MHz 表, enable_safe_config)
  -> gpu_cc_hub_ahb_div_clk_src (只读分频 0x9430, width 4)
  -> gpu_cc_ahb_clk (clk_branch2, 0x911c bit0, BRANCH_HALT_DELAY)
```

`clk-rcg.h` 的 `F(f,s,h,m,n)` 把 `pre_div` 存成 `2*h-1`，所以 150 MHz 行是 **raw 3（÷4）**、源 6（`P_GPLL0_OUT_MAIN_DIV`）、`HW_CLK_CTRL`；`clk_rcg2_enable()` 的顺序是“强制 root → 配置行 → 清强制 root”。RCG 被 safe-config 停在 CXO 时输出就是 19.2 MHz，与 stage11 的 4 个 XO 同频读数一致。A1 曾在别的 boot 里写过这一行，但没有同时测 tap，也没有解释只读分频仍为 0。

stage12 因此只改一个变量：**重新配置 HUB 150 MHz 行，并用已验证的测量链观察 ahb tap 是否离开 19.2 MHz**，之后再请求 AHB bit0 并做 5 点回读。实现为独立模块 [yudi_gpu_hub_ahb.h](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/yudi_gpu_hub_ahb.h) / [yudi_gpu_hub_ahb.c](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/yudi_gpu_hub_ahb.c)：

- 快照 `0x93ec/0x93f0/0x9430/0x911c`，先测一次 ahb tap 作为基线
- 置 `ROOT_EN` → 有界 `ROOT_OFF` 轮询（500×1 µs）→ 写 150 MHz 行 → `UPDATE` 轮询 → 读 `0x9430` 与 `cmd` → 清 `ROOT_EN`
- 再测 ahb tap；`rcg_configured` 只以“只读分频变为非 0”为直接证据，tap 频率单独记录，避免把 tap 变化当成使能证明
- 仅当 bit0 原本为 0 时才写 `0x911c`（`ahb_ours`），在 0/1/10/50/100 µs 五点回读；已在 1 的请求绝不代他人清除
- 恢复：RMW 只还原 `0x911c` bit0（bit31 是实时 CLK_OFF），`0x93f0`/`0x93ec` 精确写回并脉冲 `UPDATE`，逐项回读校验；`0x9430` 只读，仅记录，不参与恢复判定
- 超时（`-16/-17`）和恢复失配（`-3`）分别返回；恢复失配同样保留 CX 不 collapse 供验尸；不碰 PLL/BCR/GDSC/GX，不映射 GPU/GMU，不加载固件

TDD：先写 [test_yudi_gpu_hub_ahb.c](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/test_yudi_gpu_hub_ahb.c) 并确认桩实现下 25 项检查失败，再实现；覆盖 RCG 生效/不生效、`UPDATE` 超时、`ROOT_OFF` 超时、他人已置位 bit0、恢复失配、非法输入。现有 host 12 组（ASan/UBSan）、arm64 12 个对象、GPU Python 全部通过，clock 14/14。**尚未上机**：结论（tap 是否跳到 150 MHz、bit0 是否保持）必须由真机日志给出。

**stage12 候选已封存（`hardware_tested=false`）**：[candidate-route12/seal.json](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/build/yudi-gpu-clock-probe/candidate-route12/seal.json)。kernel `837473b927bcadc5db96c5216589de1d80028de12229aa3d72666655f4cf8fe3`、payload `e94c55a57351bc6a2e1123222640b87552e9d39abb598212733923db93afac25`、vendor_boot `e59f766fd18b292578413dd0ab36817a5fb419677d8506aca891ea6e94e214b9`、boot `dce319bc…`（未变）；947 B 且唯一 `yudi-gpuclk=12`。第一次完整构建链接的是 ROOT_EN 顺序修正前的 archive，已重建 archive（`source_sha256` 记录 `22b7c5ed…`）并重新链接；最终 0 error，`.config` 恢复 `02f41f75…`，`board.toml` 临时参数已移除（回到 932/1000 B，仅留 =12 注释）。镜像一致性、内核内 hubahb 日志串与 archive 符号均已校验。尚未对设备执行任何命令。

**stage12 真机结果（session `345C9DAF-0919-43C0-BFDF-A66EFF755D2E`，sequence 109/reason=early，读取 2026-12-10 12:00:03）**：经两次单独授权，11:52 仅写 `vendor_boot_b=e59f766f…`（OKAY），11:56 `fastboot boot dce319bc…`（OKAY）；用户复位 fastboot 后，11:59 临时刷 stock `fce671b5…` 并启动 recovery `6ff06bbc…`，root adb 读取新 session。boot-args 唯一 `yudi-gpuclk=12`，CRC OK（computed `0x5e5e307a`），零流失、panic=(none)。

- 基线：`cmd=0 cfg=0 div=0 branch=0`，ahb tap **19,200,144 Hz**
- 配置 HUB 150 MHz 行：`root_rc=0 cfg_rc=0 programmed=00100603`（pre_div raw 3、源 6、HW_CLK_CTRL），`cmd` 读回 `00000002`，只读分频仍为 0，ahb tap **150,000,460 Hz**
- AHB 请求：`ours=1 writes=1 write=00000001`，0/1/10/50/100 µs 五点回读**全为 0**（`held=0`），tap 仍 149,999,876 Hz
- 恢复：`cmd=0 cfg=0 div=0 branch=0 restored=1`，CX collapse rc=0（`f822f001/00001fea`），`probe rc=0x0`

**结论**：HUB RCG 确实生效——同一 tap 从 19.2 MHz 跳到 150.0 MHz，说明 tap 观测的是 `hub_ahb_div` 之后的路径，AHB 的父时钟已经在跑。**但 `0x911c` bit0 仍然立刻被清回 0，五点都是 0**，所以“父 RCG 停在被 safe-config 的 CXO”**不是** AHB 分支从未使能的原因。另外只读分频 `0x9430` 全程为 0，说明它并非“路径关闭”的指示（应是无分频/硬件管理），tap 频率才是唯一可靠的判据——本轮 `rcg_configured=0` 是判据选错，日志里的 `rate_after_rcg` 已纠正这一点。

**仍未解释**：父时钟 150 MHz 运行时 bit0 仍被拒绝。剩余假设是 HWCG 硬件门控改写 CBCR、HUB/fabric 仲裁 BCR 或投票尚未授予、以及 CX GDSCR retention 状态。下一步应**只读**采集 hub BCR/CBCR 门控与 HWCG 字段，而不是继续写更多时钟使能。

### 4.7.17 stage13：hub 门控只读审计（2026-12-10，离线实现）

`gpucc-waipio.c` 里没有任何 GPUCC 分支声明 `hwcg_reg/hwcg_bit`，所以“HWCG 改写 CBCR”缺少源码支持；但 reset 表给出了可用于只读核对的 BCR 地址：XO `0x9000`、GX `0x9058`、CX `0x9104`、GFX3D_AON `0x9198`、GMU `0x9314`、FAST_HUB `0x93e4`、FF `0x9470`、ACD `0x9358`。stage13 因此不做任何写，只用**独立的只读映射**采集 28 个地址：

- 7 个 reset/BCR（上列，除 ACD 以避免与 PLL 侧混读）+ GDSCR `0x9108` + HW_CTRL `0x910c`
- 10 个分支 CBCR：`0x911c/0x9120/0x912c/0x913c/0x9148/0x93e8/0x9150/0x9004/0x9008/0x900c`
- HUB/XO RCG 与分频：`0x9010/0x9014/0x93ec/0x93f0/0x942c/0x9430`
- HLOS1 投票 `0x7000` 与 GCC `0x62018/0x62000`

实现为 [yudi_gpu_hub_audit.h](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/yudi_gpu_hub_audit.h) / [.c](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/yudi_gpu_hub_audit.c)：固定表 + `count/name/window/offset/read`，`read` 只调用对应窗口的 `read` 回调；探针为 GPUCC 与 GCC 各建一个 `kIOMapReadOnly` 映射，即便代码有缺陷也无法写入。

TDD：先写 [test_yudi_gpu_hub_audit.c](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/test_yudi_gpu_hub_audit.c)，桩实现下链接失败；实现后覆盖表结构（CX/FAST_HUB/GX BCR、`0x9430`、`0x911c`、GCC 投票）、窗口派发、**写入计数必须为 0**、非法索引与空回调。host 13 组、arm64 13 个对象、clock Python 15/15 通过。`yudi-gpuclk=13` 尚未上机；即便读数齐全，BCR 读 0 也不证明 reset 已释放，CBCR 读数不证明门控归属。

**stage13 候选已封存（`hardware_tested=false`）**：[candidate-route13/seal.json](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/build/yudi-gpu-clock-probe/candidate-route13/seal.json)。kernel `755727a7f5d8407495a3390f82512961effcffeb8435bc68ddef8d5a36f8487b`、payload `d0143f6be22cbf7fb7b62b58769d99bfc4c984566a56072fbc850cd17abc00ad`、vendor_boot `1918591ecfe9228184dc239779a01ee424524b093dfb96457d3ad655becff848`、boot `dce319bc…`（未变）；947 B 且唯一 `yudi-gpuclk=13`，链接 archive 含 `yudi_gpu_hub_audit_read`。完整构建 0 error，`.config` 恢复 `02f41f75…`，`board.toml` 回到 932/1000 B（仅留 =13 注释），镜像/日志串/符号一致性已校验。尚未对设备执行任何命令。

**stage13 真机结果（session `82B092FA-0FAF-478F-B685-04033E447BC7`，sequence 135/reason=early，读取 2026-12-10 12:30:17）**：经两次单独授权，12:21 仅写 `vendor_boot_b=1918591e…`（OKAY），12:23 `fastboot boot dce319bc…`（OKAY）；用户复位后 12:29 临时刷 stock `fce671b5…` 并启动 recovery `6ff06bbc…`，root adb 读取。boot-args 唯一 `yudi-gpuclk=13`，CRC OK（computed `0xef3153ec`），零流失、panic=(none)。28 项只读全部 `rc=0`：

- reset/BCR：`xo/gx/cx/gfx3d_aon/gmu/fast_hub/ff` 全为 `0`（这些寄存器是写 1 复位、无状态字段，**读 0 不证明 reset 已释放**）
- `cx_gdscr=f822f000`、`cx_hw_ctrl=00070000`
- 分支 CBCR：`ahb/crc_ahb/cx_apb=0`、`cx_gmu=00002221`、`hub_cx_int=1`、`hub_aon=1`、`memnoc_gfx=00004220`、`cxo_aon=0`、`freq_measure=80000000`（CLK_OFF）、`demet=1`
- RCG/分频：XO/HUB RCG 与 `hub_cx_div/hub_ahb_div` 全 0
- 投票：`hlos1_vote=0`、`gpll0_vote=1`、`gpu_gpll0_branches=00e0257f`

**这批读数的价值与边界**：我它是在 HUB RCG 仍停在 CXO 的空闲基线采集的，因此**没有捕捉到 stage12 请求 bit0 被拒那一刻的状态**；它只与既有事实自洽（测量分支关、hub_cx_int/hub_aon 分支已置位、GPLL0 已投票且有 GPU 分支位），不能解释 bit0 为何被拒。要建立关联，下一轮应把 stage12 的序列与这 28 项审计合并：在 bit0 被拒后、恢复前立即采样（stage14 设计问题）。

### 4.7.18 stage14：把审计钉在拒绝点（2026-12-10，离线实现）

stage14 把 stage12 的 HUB/AHB 序列与 stage13 的 28 项审计合并，关键在于**采样时机**：hub/AHB 模块新增可选观察者 `yudi_gpu_hub_ahb_run_observed()`，在五点 bit0 回读之后、AHB 后 tap 测量与恢复之前恰好调用一次，此时 RCG 行仍是编程态、bit0 写入已发出、恢复尚未开始。`yudi_gpu_hub_ahb_run()` 保持为 `observer=NULL` 的包装，stage12 行为不变。

观察者 `observeHubAudit()` 只通过 GPUCC/GCC 的 **kIOMapReadOnly** 映射读取同一张 28 项表，逐条打印 `hubaudit14[...]`，因此拒绝点的 `cx_gdscr/cx_hw_ctrl/ahb_cbcr/hub_rcg_cfg/div/投票` 与 stage13 的空闲基线可以直接对比。写入范围仍是 stage12 的同一组（HUB RCG cfg/cmd、`0x911c` bit0），没有任何新增写寄存器。

TDD：先在 [test_yudi_gpu_hub_ahb.c](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/test_yudi_gpu_hub_ahb.c) 加观察者测试并确认 `run_observed` 链接失败，再实现；测试断言回调**只调用一次**、在五点回读之后（fake 写计数为 5）、`restored=0` 且能看到 `held`，并确认 NULL 包装不触发回调。host 13 组、arm64 13 个对象、clock Python 16/16 通过。尚未上机。

**stage14 候选已封存（`hardware_tested=false`）**：[candidate-route14/seal.json](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/build/yudi-gpu-clock-probe/candidate-route14/seal.json)。kernel `171c3e54c4f1722278dc77a9233993876e2c20cacf34cf6687774fa2af275cf2`、payload `ef4c32331521982182992de43722bdb3ebde756214b46f9b766c82f2137ecbb5`、vendor_boot `658b4abd764902617122d46a7c4ee75627aef3fc2a27367b85d05ace0e02e1b0`、boot `dce319bc…`（未变）；947 B 且唯一 `yudi-gpuclk=14`。构建 0 error，`.config` 恢复 `02f41f75…`，`board.toml` 回到 932/1000 B（仅留 =14 注释），内核含 `hubahb14/hubaudit14` 串、archive 含 `yudi_gpu_hub_ahb_run_observed`。

**stage14 刷写步骤 1（2026-12-10 12:48:59–12:49:02，单独授权）**：仅向 `vendor_boot_b` 写入上述 `658b4abd…`，fastboot 返回 OKAY、rc=0；12:49:13 只读复核 product=`yudi`、current-slot=`b`、`slot-unbootable:b=no`、`slot-successful:b=no`。未 set_active、未重启，也未写其他分区。

**stage14 启动步骤 2（2026-12-10 13:33:01，单独授权）**：启动前再次确认 fastboot 产品/B 槽和 `dce319bc…` 哈希后，仅执行一次 `fastboot -s 5329c7f4 boot build/yudi-gpu-clock-probe/candidate-route14/boot.img`，Sending/Booting 均 OKAY、rc=0。日志位于 `logs/device-20261210-stage14-route14/`。

**stage14 真机结果（2026-12-10，session `C45AA089-374C-4C92-B8A3-3F4D05C8165B`，sequence 112/reason=early，读取 13:39:30）**：经单独授权临时刷 stock `fce671b5…`、`reboot-bootloader` 并启动 root recovery（`uid=0`，`unixnu → /dev/block/sda36`）后读取日志。唯一 `yudi-gpuclk=14`，header CRC 计算 `0x23568846` 匹配，`ring_overruns=0/streamDropped=0/streamOverflow=0`，`panic=(none)`，探针 `rc=0x0`。CX vote/enable rc=0（`gdscr=f822f000`、`hw_ctrl=80001fe0`）；`hubahb14`：基线 tap `19,200,144 Hz`，HUB 150 MHz 行编程 `00100603`（root/cfg rc=0）后 tap `150,000,608 Hz`，`0x911c` 写 `1` 在 0/1/10/50/100 µs 回读全为 0（held=0），AHB 后 tap `150,000,460 Hz`，恢复 `cmd/cfg/div/ahb=0`、restored=1。**拒绝点 28/28 审计读取 rc=0**：七个 BCR 全 0；`cx_gdscr=f822f000`；`cx_hw_ctrl=00070000`；`ahb/crc_ahb/cx_apb CBCR=0`；`cx_gmu=00002221`、`hub_cx_int=1`、`hub_aon=1`、`memnoc_gfx=00004220`、`cxo_aon=0`、`freq_measure=80000000`、`demet=1`；XO/HUB RCG（`hub_rcg_cfg=00100603`）与 `hub_cx_div/hub_ahb_div=0`；`hlos1_vote=0`、`gpll0_vote=1`、`gpu_gpll0_branches=00e0257f`。与 stage13 空闲基线相比，**唯一不同的是已编程的 `hub_rcg_cfg`**，其余 GDSCR/HW_CTRL/投票/CBCR 完全相同。因此 bit0 被拒既不能用可见的 CBCR/HWCG 重写、BCR 复位、GPLL0 投票或父 RCG 停驻解释；阻塞机制在该寄存器集之外（候选方向：CX retention/GDSC 协议、其他子系统的 vote，或硬件托管的 AHB gate——其 divider `0x9430` 同样恒 0）。这是单点快照，不是 gate 所有权证明。collapse rc=0（`f822f001/00001fea`）。**stage14 恢复步骤 3（2026-12-10 13:43，单独授权）**：`adb reboot bootloader` 后仅刷 `vendor_boot_b=40d176a7…`（OKAY、rc=0）；13:43:51 复核 product=`yudi`、current-slot=`b`、`slot-unbootable:b=no`、`slot-successful:b=no`，设备停留 fastboot。未 boot、未 set_active、未写其他分区。stage14 流程结束。

> 注意：下文 §4.7.19 根据源码与既有读数修正了对 `0x911c bit0` 的解释——它不是“AHB 被拒绝”，而是该 SW 位在硬件托管分支上不可置位，而 gate 实际处于开启状态（`CLK_OFF=0`，tap 150 MHz）。

### 4.7.19 AHB 所有权追查：SW enable 不是控制点（2026-12-10，离线）

**源码事实（pinned `202c7eaa`，`drivers/clk/qcom/`）**

- `gpucc-waipio.c` L394-410：`gpu_cc_ahb_clk` 用 `clk_branch2_ops`，`halt_reg=enable_reg=0x911c`、`enable_mask=BIT(0)`、`halt_check=BRANCH_HALT_DELAY`；父链 `gpu_cc_hub_ahb_div_clk_src`（只读 divider `0x9430`）→ `gpu_cc_hub_clk_src`（RCG `0x93ec/0x93f0`）。
- `clk-branch.h` L33-40：`BRANCH_HALT_DELAY=2` 注释即 “No bit to check; just delay”；`clk-branch.c` L83-84 对 DELAY 分支只 `udelay(10)`、从不轮询状态；`BRANCH_CLK_OFF=BIT(31)`（L47）是实时状态位。
- GPUCC 内**没有任何** `hwcg_reg/hwcg_bit`（全文 grep 无匹配），因此不存在 Linux 侧 HWCG 重写 bit0 的路径。
- 对照分支类型：`crc_ahb` `0x9120`、`cx_apb` `0x912c`、`cxo_aon` `0x9004` 为 `BRANCH_HALT_VOTED`；`hub_aon` `0x93e8`、`hub_cx_int` `0x9148` 为 `clk_branch2_aon_ops`+`BRANCH_HALT`；`memnoc_gfx` `0x9150`、`freq_measure` `0x9008` 为普通 `clk_branch2_ops`+`BRANCH_HALT`。
- stock 侧唯一会打开 AHB 的代码是 kgsl：`kgsl_pwrctrl.c` L29-49 的 `clocks[]` 第 16 项为 `"ahb_clk"`，L1272-1274 在 GPU 上电循环中 `_gpu_clk_prepare_enable()`。DELAY 分支不校验 bit0，所以 stock 也不会发现“写不进”。
- GDSC 不在 clk 驱动里，而由 DTS 的 `qcom,gdsc`（`gdsc-regulator.c` L1071）声明；`gdsc.c` L20-28 定义 `PWR_ON=BIT(31)`、`SW_COLLAPSE=BIT(0)`、`HW_CONTROL=BIT(1)`、`SW_OVERRIDE=BIT(2)`，L65-67 对 `POLL_CFG_GDSCR` 读 `gdscr+4`（即 `0x910c`）并用 `BIT(16)` 判 power-up complete。按此：`cx_gdscr=f822f000` = PWR_ON、未 collapse、SW 控制；`cx_hw_ctrl=00070000` = `CFG_GDSCR` 的 power-up complete，**不是** veto/clamp。
- RPMh：`logs/yudi-log-88C492BC/cmd-db-values.json` 只有 `cx.lvl/gfx.lvl/mx.lvl/mxc.lvl`，没有 GPU AHB/BCM 投票资源。

**对既有读数的重新解释**（全部来自 stage13/14 的 28 项审计）

| CBCR | raw | bit0 | bit31 | 实际时钟证据 |
| --- | --- | --- | --- | --- |
| `0x90bc` gx_gmu | `80000000` | 0 | **1** | GX 关闭，符合 |
| `0x911c` ahb | `00000000` | 0 | 0 | tap 150,000,460 Hz → 在跑 |
| `0x9150` memnoc_gfx | `00004220` | 0 | 0 | stage11 tap 600,001,336 Hz → 在跑 |
| `0x9004` cxo_aon | `00000000` | 0 | 0 | CXO 常开 → 在跑 |
| `0x93e8` hub_aon | `00000001` | 1 | 0 | 在跑 |
| `0x9148` hub_cx_int | `00000001` | 1 | 0 | 在跑 |
| `0x9008` freq_measure | `80000000` | 0 | **1** | 关闭（对照候选） |

结论：**bit0 只是“SW 请求”，在多个分支上并不代表 gate 状态；bit31 才与实测频率一致。** 因此 stage12/14 的“bit0 被拒”应改述为：`0x911c` bit0 不可置位，但 `CLK_OFF=0` 且 tap 在 150 MHz，说明 AHB gate 由硬件保持开启，SW 位不是控制点；`0x9430` 恒 0 同理（只读/bypass）。stage14 与 stage13 空闲基线的唯一差异仍只是已编程的 RCG 行。

残留不确定性：bit31 在 `0x911c` 上是真实状态位还是恒 0，需要 stage15 的对照分支验证。本节的读数是单点快照，不等于 AHB 事务被接受、ICC 已投票或 GMU/CP 可用。

> **stage15 实测修正（2026-12-10）**：对照 `0x9008` 与 `0x9150` 的 bit0 都能保持，只有 `0x911c` 不能。因此“memnoc/ahb 同属硬件托管类、SW 位无效”的表述需收窄：`bit0=0` 确实不代表 gate 关闭（`memnoc` 运行时 bit0 仍为 0），但 `memnoc` 的 bit0 可写，`0x911c` 才是唯一写不进 bit0 的分支。详见 §4.7.20 真机结果。

### 4.7.20 stage15 写探针（离线实现，未上机）

**目标**：用一次最小写实验判定 `0x911c bit0` 不可置位的性质，同时验证 `bit31` 的状态语义；不试图“让 AHB 工作”。

**假设**

- H1：分支 CBCR 可写，但 `memnoc_gfx/ahb` 属“硬件托管 gate”类，SW 位无效。
- H2：`0x911c` 被单独 veto（对照分支可写）。
- H3：当前状态下所有分支 CBCR 写入都被丢弃（XPU/ABL 配置等）。

**对照选择**：`gpu_cc_freq_measure_clk` `0x9008` 当前 `0x80000000`（bit0=0、bit31=1、off），普通 `clk_branch2_ops`+`BRANCH_HALT`，父为常开 XO/div，只服务测量逻辑。写 bit0 后若 `bit31` 1→0、恢复后 0→1，即同时证明“CBCR 可写”与“bit31 是真实状态”。

**写序列**（每步 RMW 保留其它位，只动 bit0，绝不写 bit22/bit31）

1. 只读基线：`0x9008`、`0x9150`、`0x911c`、`0x90bc`（状态参照）。
2. 对照：`0x9008 ← orig|BIT(0)`；0/1/10/50/100 µs 五点回读；恢复写 `orig`；再回读。
3. 同类验证：`0x9150 ← orig|BIT(0)`（原 bit0=0、gate 已开，功能无变化）；五点回读；恢复。
4. 目标：`0x911c ← orig|BIT(0)`；五点回读；恢复。
5. 打印 `branchprobe15[...]` 与 summary（`stick_freq/stick_memnoc/stick_ahb/clk_off_*`），随后照常 CX collapse 与 `probe rc`。

**风险与缓解**

- `0x9150/0x911c` 写 bit0 对已开 gate 无功能变化；任何变化由恢复写原值撤销；采样有界（≤100 µs×5），不做长轮询。
- **不写 `0x911c` bit22（force-off）**：AHB 同时是 GPUCC 寄存器接口时钟，force-off 可能切断自身 APB 访问。
- 不写 BCR/GDSC/PLL，不映射 GPU/GMU，不加载固件。
- 对照若不 stick（H3），立即停止，不再对 `0x911c` 写任何值。

**判定矩阵**

| freq sticks | memnoc sticks | ahb sticks | 结论 | 下一步 |
| --- | --- | --- | --- | --- |
| Y | N | N | H1：AHB 硬件托管、gate 已开 | 关闭“bit0 拒绝”议题，转向 GMU/RCG 与固件 |
| Y | Y | N | H2：`0x911c` 单独 veto | 查 XPU/ABL/clamp 或 secure vote |
| Y | Y | Y | 此前非 stick 是瞬态 | 复核采样时序并重复一次 |
| N | — | — | H3：分支 CBCR 写被整体丢弃 | 停写探针，转向 ABL/secure 证据与 tap |

**测试（TDD，先失败后实现）**：新模块 `yudi_gpu_branch_probe.{h,c}` + `test_yudi_gpu_branch_probe.c`，fake MMIO 可为每个寄存器配置“stick/不 stick”。用例：①对照正常；②ahb 不 stick、其余 stick；③全不 stick；④目标已为 1 时跳过写；⑤写失败返回错误；⑥NULL 返回 `-22`；⑦断言所有写值 bit22=0；⑧恢复失配记 `restored=0`；⑨采样顺序 0/1/10/50/100；⑩写次数与 RMW 值精确匹配。另加 arm64 对象、`test-yudi-gpu-clock.py` stage15 用例（参数、日志格式、拒绝 >15）与 host ASan/UBSan 全组。

**产物与门**：候选 `candidate-route15`、`yudi-gpuclk=15`；构建封存后仍需分别授权 flash / boot / log-read / restore。

**离线实现（2026-12-10）**：新增 [yudi_gpu_branch_probe.h](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/yudi_gpu_branch_probe.h) 与 `yudi_gpu_branch_probe.c`，按上述顺序实现：只读 `0x90bc` 参照 → `0x9008` 对照（`probed/stuck/clk_off_before/clk_off_held/clk_off_restored`）→ 仅在对照 bit0 保持时才写 `0x9150`、`0x911c`；每个通道先保存原值，`CLK_DIS` 置位则拒绝写，bit0 已置位则只观察；写入为 `raw|BIT(0)`，恢复写精确原值，恢复后最多 100×1 µs 等待 `CLK_OFF` 回到基线；`restored` 只比较 bit0（bit31 是实时状态）。返回 `-22`（参数/回调缺失）、`-3`（恢复失配）；对照失败时 `aborted=1`，后续通道零写入。`YudiGpuClockProbe.cpp` 新增 stage15 分支与 `branchprobe15[...]` 日志，restore 失配时保留 CX 供验尸；`stage>15` 拒绝。测试 `test_yudi_gpu_branch_probe.c` 覆盖 8 组：对照正常+AHB 拒绝、memnoc 拒绝而 AHB 保持、对照失败中止、已置位只观察、`CLK_DIS` 保护（控制与非控制通道）、恢复失配、采样/写值与“GX 永不写、bit22 永不置位”、无效参数。结果：host **14 组** ASan/UBSan 通过、**14 个** arm64 对象编译、clock Python **17/17** 且全部 `test-yudi-gpu-*.py` 通过；`build-yudi-gpu-clock-probe.py` 成功生成 arm64 静态库 `c977b39a…`，报告内源文件/头文件哈希与实际一致。**尚未构建内核候选、未封存、未上机**。

**stage15 候选已封存（`hardware_tested=false`）**：[candidate-route15/seal.json](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/build/yudi-gpu-clock-probe/candidate-route15/seal.json)。kernel `d3a1c22999d0e5f6a08e43e5e7bc5abd0cb8581802f3679d82d0f71cff406f97`、payload `981811dd22407065b38053f5bbd63a9a78f041a5a708de414cb334b21682b4e0`、vendor_boot `6923813e4829af6a123939b838949a81a23567a43105f0f00747bda94eb39511`、boot `dce319bc…`（未变）；947 B 且唯一 `yudi-gpuclk=15`。`build-all.sh all` 0 kernel errors，`.config` 恢复 `02f41f75…`，`board.toml` 回到 932/1000 B（仅留 =15 注释）；内核含 `branchprobe15` 串、archive 含 `yudi_gpu_branch_probe_run`，vendor_boot 偏移 `0x1000` 处 ramdisk 与 `payload.img` 一致，seal 内哈希与实际文件逐一相符。尚未对设备执行任何命令；flash/boot/log-read/restore 均需分别授权。

**stage15 刷写步骤 1（2026-12-10 18:02:26–18:02:29，单独授权）**：仅向 `vendor_boot_b` 写入 `6923813e…`，fastboot 返回 OKAY、rc=0（Sending 2.592 s / Writing 0.167 s）；18:02:36 只读复核 product=`yudi`、current-slot=`b`、`slot-unbootable:b=no`、`slot-successful:b=no`。未 boot、未 set_active、未重启、未写其他分区；设备停留 fastboot。日志在 `logs/device-20261210-stage15-route15/`。尚无 stage15 探针结果。

**stage15 启动步骤 2（2026-12-10 18:03:32，单独授权）**：启动前再次确认 fastboot 产品/B 槽与 `dce319bc…` 哈希后，仅执行一次 `fastboot -s 5329c7f4 boot build/yudi-gpu-clock-probe/candidate-route15/boot.img`，Sending/Booting 均 OKAY、rc=0。该结果只表示 fastboot 接受启动命令，**不证明 XNU 或 stage15 探针已执行**；尚未读日志。日志在 `logs/device-20261210-stage15-route15/`。需用户手动回到 fastboot；临时刷 stock、启动 recovery 读日志及恢复 `40d176a7…` 均须分别授权。

**stage15 真机结果（2026-12-10，session `F0368837-F17D-4871-A329-B927BFBB813F`，sequence 124/reason=early，读取 18:10:51）**：经单独授权临时刷 stock `fce671b5…`、`reboot-bootloader` 并启动 root recovery（`uid=0`，`unixnu → /dev/block/sda36`）后读日志。唯一 `yudi-gpuclk=15`，CRC 计算 `0xbe2477bb` 匹配，`ring_overruns=0/streamDropped=0/streamOverflow=0`，`panic=(none)`，探针 `rc=0x0`。

- **对照 `0x9008` freq_measure**：`raw=80000000` → 写 `80000001`，五点回读全为 `00000001`，`stuck=1`，`CLK_OFF` **1→0**；恢复后 `after=80000000` 且 `CLK_OFF` 回到 1，`restored=1`。
- **`0x9150` memnoc_gfx**：`raw=00004220` → 写 `00004221`，五点回读全为 `00004221`，`stuck=1`，`CLK_OFF 0/0`；恢复 `00004220`，`restored=1`。
- **`0x911c` ahb**：`raw=00000000` → 写 `00000001`，五点回读全为 `00000000`，`stuck=0`，`CLK_OFF 0/0`；恢复 `00000000`，`restored=1`。
- 参照 `0x90bc gx_gmu=80000000`（`CLK_OFF=1`，GX 关）；collapse `rc=0`（`f822f001/00005ff2`）。

**判定（H2）**：对照同时证明“该 block 的分支 CBCR bit0 可写”和“bit31 是实时状态”（1→0→1），`memnoc_gfx` 在同一状态下也接受 bit0；只有 `0x911c` 五次回读都拒绝 bit0，而其 `CLK_OFF=0`。因此 AHB gate 并未关闭，SW enable 只是**该分支唯一不可写**的控制位（硬件绑带或独立保护），既不是总线/写路径故障，也不是“所有分支都不可写”。此前“AHB 使能被拒绝”的议题到此关闭：AHB 时钟在跑，SW 位不是控制点。仍有边界：这是单点快照，不证明 AHB 事务被接受或 GMU/CP 能用总线。

**恢复待办**：`vendor_boot_b` 当前仍是临时 stock `fce671b5…`，恢复 `40d176a7…` 需单独授权。

**stage15 恢复步骤 3（2026-12-10 18:19，单独授权）**：`adb reboot bootloader` 后仅刷 `vendor_boot_b=40d176a7…`（OKAY、rc=0）；18:19:51 复核 product=`yudi`、current-slot=`b`、`slot-unbootable:b=no`、`slot-successful:b=no`，设备停留 fastboot。未 boot、未 set_active、未写其他分区。stage15 流程结束。

### 4.7.21 stage16 设计：GMU/XO RCG 与 0x911c 写保护追查（2026-12-10，离线设计）

**A. 源码事实（pinned `202c7eaa`，`drivers/clk/qcom/gpucc-waipio.c`）**

- `gpu_cc_gmu_clk_src`：`clk_rcg2`，`cmd_rcgr=0x9318`（CFG 在 `0x931c`），`hid_width=5`，`enable_safe_config`，`HW_CLK_CTRL_MODE`；`parent_map_1` 为 `{BI_TCXO→0, PLL0→1, PLL1→3, GPLL0→5, GPLL0_OUT_MAIN_DIV→6}`；频率表 `19.2 MHz (BI_TCXO, h=1)`、**`200 MHz (GPLL0_OUT_MAIN_DIV, h=1.5)`**、`500 MHz (PLL1, /2)`。
- `F(f,s,h,m,n)` 存 `pre_div=2h-1`，故 **GMU 200 MHz 行 = pre_div raw 2（÷3）、src 6、HW_CLK_CTRL**；XO 行 = raw 1（÷2）、src 0。父源为 `gpll0_out_main_div`（out_even）：stage11 测得 GPLL0 out_main `600,001,336 Hz`，out_even 为其一半 `300 MHz`；stage12 用 raw 3、src 6 得到 `300×2/4 = 150 MHz`，故 200 MHz 行应得到 `300×2/3 = 200 MHz`。
- `gpu_cc_xo_clk_src`：`cmd_rcgr=0x9010`（CFG `0x9014`），`parent_map_3` 只有 `BI_TCXO(0)`，唯一 19.2 MHz 行 = raw 1、src 0。
- 分支：`gpu_cc_cx_gmu_clk` `0x913c` bit0（`clk_branch2_aon_ops` + `BRANCH_HALT`，父 = gmu RCG，当前 `00002221` 已置位）；`gpu_cc_gx_gmu_clk` `0x90bc` bit0（普通 `clk_branch2` + `BRANCH_HALT`，父 = gmu RCG，当前 `80000000` 关闭）。
- 测量源（`yudi_gpu_measure.c`）：`cx_gmu=0x1e`、`gx_gmu=0x12`、`cxo=0x1f`；测量链已由 stage11 的正对照验证。
- `0x911c` 仍是该 block 唯一拒绝 bit0 的分支（stage15），而 `0x9008`/`0x9150` 接受；`CLK_OFF=bit31` 已被对照证明是实时状态。

**B. Part A：GMU / XO RCG 单变量探针**

目标：把 GMU RCG 从 safe-CXO 驻留状态编程到 200 MHz 行，用 `cx_gmu` tap 验证父频；XO RCG 作为低风险对照（唯一行仍是 19.2 MHz，`cxo` tap 不应变化）。只写 RCG 的 cmd/cfg，不写分支、不启动 GMU。

1. 基线：读 `0x9318/0x931c/0x9010/0x9014/0x913c/0x90bc/0x9108/0x910c`；测量 `cxo(0x1f)`、`cx_gmu(0x1e)`、`gx_gmu(0x12)`。
2. GMU：置 `ROOT_EN` → 等 `ROOT_OFF` 清（500×1 µs）→ 写 200 MHz 行（raw 2、src 6、`HW_CLK_CTRL`）→ UPDATE 轮询（500×1 µs）→ 清 `ROOT_EN`；回读 cmd/cfg；再测 `cx_gmu`（期望 ≈200 MHz）。
3. XO：同法写唯一行（raw 1、src 0、`HW_CLK_CTRL`），回读并测 `cxo`（期望仍 ≈19.2 MHz）。
4. 恢复两个 RCG 的 cmd/cfg 整字并回读；失配返回 `-3` 并保留 CX 供验尸。
5. 不写 BCR/GDSC/PLL/GX，不映射 GPU/GMU，不加载固件，不重试失败的 ROW/UPDATE 轮询。

判定：`cx_gmu` tap 从 19.2 MHz 移到 ≈200 MHz 即证明 GMU RCG 行生效；若 tap 不动而 cfg 读回正确，说明父源或安全配置仍未放行，与 HUB 的 stage12 结果区分记录。

**C. Part B：`0x911c` 写保护追查**

目标：区分“32 位写被吞/需要重试”与“该位被硬件或安全侧固定”。三种有界变体，全部只动 bit0、全部恢复精确原值：

1. **重复写**：32 位写 `raw|BIT(0)`，读回；再写一次同值，五点回读（0/1/10/50/100 µs，外加 1 ms 一次）。排除首次写被吞或需要重复请求。
2. **字节写**：以 8 位写 `0x01` 到 `0x911c` 的最低字节，读回 32 位。
3. **半字写**：以 16 位写 `0x0001`，读回 32 位。
4. 写前后只读 `0x9120/0x912c/0x9148/0x93e8/0x9108/0x910c`，确认没有其他 gate/电源状态变化。

判定矩阵：

| 结果 | 结论 |
| --- | --- |
| 重复写或字节/半字任一命中 | 之前是访问方式或重试问题；记录命中路径，AHB 不再需要 SW enable |
| 全部不命中 | 该 bit 由硬件/安全侧固定（stock kgsl 对 HALT_DELAY 也不校验），关闭 `0x911c` 议题，AHB 以 `CLK_OFF=0` + 150 MHz tap 为准 |

风险与约束：字节/半字写只影响最低字节/半字，绝不触碰 bit22/bit31；每次写后立即回读并恢复；**不做 bit22（force-off）实验**；任何异常立即停止并保留 CX。现有 `YudiMmio` 只有 32 位写回调，Part B 需要新增 `write8`/`write16`（或独立变体回调），仅用于本探针。

**D. 测试与产物**

- 候选模块：`yudi_gpu_rcg_probe.{h,c}`（GMU/XO 行编程 + tap）与 `yudi_gpu_ahb_variant.{h,c}`（三种写变体）。
- fake MMIO 用例：行编程成功/`ROOT_OFF` 超时/`UPDATE` 超时、tap 不动、字节写命中/被吞、半字写命中/被吞、重复写第二次命中、恢复失配、字节/半字写不得触碰高位（断言写值掩码）、无效参数、`0x911c` 只读参照不被写。
- `yudi-gpuclk=16`，日志前缀 `rcgprobe16` / `ahbvariant16`；写入集合仅为 `0x9318/0x931c/0x9010/0x9014` 与 `0x911c` 的低字节/半字，全部恢复；不写 BCR/GDSC/PLL/GX、不映射 GPU/GMU。
- 测试通过后再构建封存 `candidate-route16`；flash/boot/log-read/restore 仍需分别授权。

**离线实现与封存（2026-12-10，`hardware_tested=false`）**：新增 [yudi_gpu_rcg_probe.h](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/yudi_gpu_rcg_probe.h)/`.c`（GMU 200 MHz 行 + XO 唯一行、ROOT_EN/ROOT_OFF/UPDATE 有界轮询、`cx_gmu`/`cxo`/`gx_gmu` tap、整字恢复）与 [yudi_gpu_ahb_variant.h](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/yudi_gpu_ahb_variant.h)/`.c`（重复 32 位写 + 8/16 位写、六点采样、上下文寄存器前后对比、精确恢复）。为避免改动共享 `YudiMmio` 及其既有初始器，Part B 使用独立的 `YudiAhbVariantMmio` 回调表；`CLK_DIS` 置位或 bit0 已有 owner 时只观察不写。测试：`test_yudi_gpu_rcg_probe.c` 7 例、`test_yudi_gpu_ahb_variant.c` 9 例；host **16 组** ASan/UBSan、**16 个** arm64 对象、clock Python **18/18** 全部通过。候选 `candidate-route16` 已封存：kernel `0284f7776950d5a70e397ef328260fa31d4c1918e2f235144c2795668c32fe2e`、payload `4293c58c0b103d5ba6311fde5deaaa1c176e25d7a06cb7354dd297d2a5d8cc79`、vendor_boot `b839cd829e000088b7d2f51c5f67b21e8578cbabd3b4b41f2efcb105ff254c0c`、boot `dce319bc…`（未变）；947 B 且唯一 `yudi-gpuclk=16`；`build-all.sh all` 0 kernel errors，`.config` 恢复 `02f41f75…`，`board.toml` 回到 932/1000 B，内核含 `rcgprobe16`/`ahbvariant16`，vendor_boot `0x1000` 处 ramdisk 与 payload 一致。**尚未对设备执行任何命令。** **stage16 刷写步骤 1（2026-12-10 18:41:39–18:41:42，单独授权）**：仅向 `vendor_boot_b` 写入 `b839cd82…`，fastboot 返回 OKAY、rc=0（Sending 2.604 s / Writing 0.133 s）；18:41:48 只读复核 product=`yudi`、current-slot=`b`、`slot-unbootable:b=no`、`slot-successful:b=no`。未 boot、未 set_active、未重启、未写其他分区；设备停留 fastboot。日志在 `logs/device-20261210-stage16-route16/`。

**stage16 启动步骤 2（2026-12-10 18:42:43，单独授权）**：启动前确认 fastboot 产品/B 槽与 `dce319bc…` 哈希后，仅执行一次 `fastboot -s 5329c7f4 boot build/yudi-gpu-clock-probe/candidate-route16/boot.img`，Sending/Booting 均 OKAY、rc=0。该结果只表示 fastboot 接受启动命令，**不证明 XNU 或 stage16 探针已执行**；尚未读日志。需用户手动回到 fastboot；临时刷 stock、启动 recovery 读日志及恢复 `40d176a7…` 均须分别授权。

**stage16 首次真机尝试（2026-12-10，session `91BFDACD-E6AC-4234-822A-E515858EDC3A`，sequence 82/reason=early，读取 18:59:44）**：唯一 `yudi-gpuclk=16`、CRC `0x132216be` 匹配、无流丢失、`panic=(none)`。boot-args 在 `t=1412.67 s`，探针线程 `t=1414.10 s` 启动，120 s 延迟应在 `t≈1534 s` 执行；但日志流在 `t=1529.19 s` 的 userland 活动中**突然中断**（SpringBoard/PosterBoard/`yudi-display frame` 均在运行），没有关机或 `MACH Reboot` 记录——即 **SoC 在探针执行前约 5 s 自动复位**，`rcgprobe16`/`ahbvariant16` 一行都没有。`watchdogd` 每约 10 s 被重新拉起并 critical 退出（pid 51/225/231/237/256）。**根因追查**：`patches/xnu/yudi-persistent-log.patch` 在 `load_init_program` 的 arm64 钩子里只调用 `yudi_log_flush`/`yudi_log_start`，从未调用标准的 `sheng_boot_watchdog_policy()`；而会调用它的共享 BootProgress 门在 yudi 上未被选中，`board.toml` 也注明 `disable-watchdogd=1` 在本板是空参数。因此 launchd 的 `watchdogd` 在没有硬件看门狗后端时反复以 `sig=5` critical 退出（本 boot 5 次；运行更久的 stage14/15 为 14 次），launchd 反复重拉，最终系统重启；重启时根卷卸载使持久日志在写入 `MACH Reboot` 之前就停止，解释了日志“突然中断”。复位触发细节（launchd/SpringBoard 升级 vs 其他原因）仍未证明，pstore 为空、无内核崩溃转储；但这是**预先存在的用户态稳定性问题**，不是 stage16 代码（当时尚未执行）。参考仓库已有 yudi 形式的 `BootWatchdogPolicy.c` 与对应的 weak 调用补丁，本仓库尚未接线。**本轮没有得到 stage16 数据**；`vendor_boot_b` 为读日志已临时刷成 stock `fce671b5…`。

**根因修复与 stage16b（2026-12-10，离线构建，`hardware_tested=false`）**：新增 [BootWatchdogPolicy.c](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/BootWatchdogPolicy.c)（MIT，来自参考仓库的 yudi 形式），由 `disable-watchdogd=1` 驱动写 launchd `disabled.plist` 并创建 `disabled.migrated`；[build-yudi-boot-log.py](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/build-yudi-boot-log.py) 用 `bsd_init` 编译记录生成 `BootWatchdogPolicy.o` 并归档进 `libYudiBootLog.a`；[yudi-persistent-log.patch](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/patches/xnu/yudi-persistent-log.patch) 在 `load_init_program` 的 arm64 钩子里加入 weak 调用。与参考实现的差异：策略失败只 `printf` 不 `panic`，避免新增 panic 路径。验证：`build-all.sh all` 0 kernel errors；`nm` 可见 `sheng_boot_watchdog_policy`；内核含 `yudi bring-up watchdogd launch policy`、`com.apple.watchdogd`、`yudi watchdog launch policy error` 串；工作树 `kern_exec.c` 已应用调用。候选 `candidate-route16b`：kernel `0288951c5510e4929c7166c73d1c5dce73f8711bcf44abb1ad5a9b7c4b5a2a23`、payload `017c61abbba62a08de394202138b7f5f31ae5aee69c5a5193d27218c5eb1b3be`、vendor_boot `e8a057e33ac1b0a7aed82113a7acba677b08be2a82bb4998d34aa84c679c4c14`、boot `dce319bc…`；仍为 947 B、唯一 `yudi-gpuclk=16`，**保持 120 s 延迟**，以便同一次启动同时验证“复位是否消失”和 stage16 探针。尚未上机。

**stage16b 刷写步骤 1（2026-12-10 19:20:13–19:20:16，单独授权）**：从 root recovery `adb reboot bootloader` 后仅刷 `vendor_boot_b=e8a057e3…`，fastboot OKAY、rc=0；19:20:16 复核 product=`yudi`、current-slot=`b`、`slot-unbootable:b=no`、`slot-successful:b=no`，设备停留 fastboot。未 boot、未 set_active、未写其他分区。

**stage16b 启动步骤 2（2026-12-10 19:22:20，单独授权）**：仅执行一次 `fastboot -s 5329c7f4 boot build/yudi-gpu-clock-probe/candidate-route16b/boot.img`，Sending/Booting OKAY、rc=0。只表示 fastboot 接受启动命令；watchdog 策略与 stage16 探针是否执行需读日志确认。设备需保持 ≥150 s 再复位。

**stage16b 真机结果（session `1E32E4DC-D5B0-40A5-83E7-DCADBCA901D5`，sequence 82，读取 19:33:46）**：唯一 `yudi-gpuclk=16`、CRC `0x138baf33` 匹配、无流丢失、`panic=(none)`。**watchdog 策略成功**：`yudi bring-up watchdogd launch policy: 0`，`watchdogd` 退出次数 **0**（stage16/15 分别为 5/14），说明策略已修复该崩溃循环。但设备仍在探针时间点复位。关键发现：日志最后一条在 `t=265.79 s`，探针（线程启动 +120 s）应在 `t≈270.4 s`，差 4.6 s；YudiLog 固定每 **5 s** 刷新（`YudiBootLog.cpp` `IOSleep(5000)`），stage16 首次尝试的差值也是 4.91 s。因此**探针确实执行了，SoC 在其第一个未刷新窗口内复位**；此前“固定 ~117 s 自动重启”是日志刷新假象。由于 cpp 只在 `yudi_gpu_rcg_probe_run` 返回后才打印，崩溃发生在 **Part A（GMU/XO RCG 行）**，尚未走到 AHB 访问宽度测试。**根因收窄为 Part A 的某个 RCG 写操作**；watchdog 策略与本复位无关（但仍是有效的独立修复）。

**stage16b 恢复（2026-12-10 19:37，单独授权）**：从 recovery `adb reboot bootloader` 后仅刷 `vendor_boot_b=40d176a7…`（OKAY、rc=0）；19:37:29 复核 product=`yudi`、current-slot=`b`、B 槽可启动，设备停留 fastboot。未 boot、未 set_active、未写其他分区。

### 4.7.22 stage16c：逐步持久化刷新，定位复位写操作（2026-12-10，离线实现并封存）

**设计**：stage16b 已把复位收窄到 Part A 的 RCG 序列，但 cpp 只在 `yudi_gpu_rcg_probe_run()` 返回后打印，复位时没有任何一行落盘。stage16c 不改变任何寄存器顺序和写入集合，只给两个探针增加 observer，并在每个步骤后调用 weak 的 `yudi_log_flush_wait()`（`YudiBootLog.cpp` 提供；weak_import 保证没有日志归档时仍可链接），让持久日志的最后一条 reason 指向复位时正在执行的写组。

- [yudi_gpu_rcg_probe.h](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/yudi_gpu_rcg_probe.h)/`.c`：新增 `YudiRcgProbeObserver` 与 12 个步骤（enter、baseline、GMU root/cfg/programmed/measured、XO root/cfg/programmed/measured、before-restore、restored）；`yudi_gpu_rcg_probe_run_observed()` 接受 NULL observer，`yudi_gpu_rcg_probe_run()` 保持为 wrapper。GMU/XO 的 root 轮询、cfg 写入（先回读强制完成）、UPDATE 轮询和 root 清除各自成为一个可见步骤；UPDATE 超时也先发 programmed 标记再回滚。
- [yudi_gpu_ahb_variant.h](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/yudi_gpu_ahb_variant.h)/`.c`：新增 9 个步骤（enter、baseline、repeat before/after、byte before/after、half before/after、restored）；窄写回调缺失时跳过对应 before/after；只观察的 baseline 只发 enter/baseline/restored。
- [YudiGpuClockProbe.cpp](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/YudiGpuClockProbe.cpp)：stage16 改用两个 `*_run_observed()`，observer 先 `IOLog` 当前部分结果，再 `yudi_log_flush_wait("rcg16c-…"/"ahb16c-…")`；日志前缀改为 `rcgprobe16c`/`ahbvariant16c`。reason 长度控制在 24 字节头字段内。
- 写入边界不变：仍只写 `0x9318/0x931c`、`0x9010/0x9014` 与 `0x911c` 低位（32/8/16 位），全部恢复；不写 PLL/BCR/GDSC/GX，不映射 GPU/GMU，不加载固件。新增的只有 UFS 持久日志写入和 GPUCC 只读回读。

**TDD 与验证**：先给两个测试文件加入 observer 序列/部分状态断言，编译在旧头文件上失败（`YUDI_*_STEP_*`、`*_run_observed` 未声明）；实现后 RCG 11 例、AHB 14 例全部通过。host 16 组 ASan/UBSan、16 个 arm64 对象（freestanding，不含 libc 头）、clock Python **19/19** 及其余 `test-yudi-gpu-*.py` 全部通过。归档 `libYudiGpuClockProbe.a=1079b35d…`，`YudiGpuClockProbe.o` 含未定义 weak `_yudi_log_flush_wait` 与全部 `rcg16c-*`/`ahb16c-*` 字符串。

**候选 `candidate-route16c`（`hardware_tested=false`，未执行任何设备命令）**：kernel `2e7d3d7d1b7ecb5bd59384b5eccafa22b6b27d36419bbc108e5fdbb0de4c5d57`、payload `e7b92a8ddeb1fbf91fb325557670214fed5d66b99a33ef56297ea59baa80bb07`、vendor_boot `0ac9c7a8aab0dd515e58a7226b0ea88447578b89b3d66d388c036d4af3fbc841`、boot `dce319bc…`；947 B，唯一 `yudi-gpuclk=16`。`build-all.sh all` 0 kernel errors；内核实际定义 `_yudi_log_flush_wait` 且包含步骤字符串；`.config` 恢复 `02f41f75…`；`board.toml` 移除临时参数后 preflight 回 932/1000 B；payload 内 kernel 哈希与 `kernel.macho` 一致，vendor_boot `0x1000` 处 ramdisk 与 payload 一致。**下一步（刷 `0ac9c7a8…`、boot `dce319bc…`、读日志、恢复 `40d176a7…`）必须分别获得明确授权**；boot 后至少等待 150 s，再读取最后一条 `rcg16c-*`/`ahb16c-*` 标记。

**stage16c 刷写步骤 1（2026-12-10 19:53:25–19:53:30，单独授权）**：确认镜像哈希 `0ac9c7a8aab0dd515e58a7226b0ea88447578b89b3d66d388c036d4af3fbc841`、product=`yudi`、current-slot=`b`、`slot-unbootable:b=no`、`slot-successful:b=no` 后，仅刷 `vendor_boot_b=0ac9c7a8…`；fastboot 返回 OKAY、rc=0（Sending 98304 KB 2.599 s / Writing 0.157 s）。19:53:31 只读复核 product=`yudi`、current-slot=`b`、`slot-unbootable:b=no`、`slot-successful:b=no`，设备停留 fastboot；未 boot、未 set_active、未写其他分区。日志 `logs/device-20261210-stage16c-route16c/flash-20261210-195325.log`。下一 boot `dce319bc…`、读日志和恢复 `40d176a7…` 仍需分别授权。

**stage16c 启动步骤 2（2026-12-10 19:54:48，单独授权）**：确认 boot 镜像哈希 `dce319bc642a8d28f0f62f5b61827b0a5938acca1d3e92e8fa2c9b7d55959b2a`、product=`yudi`、current-slot=`b`、B 槽可启动后，仅执行一次 `fastboot -s 5329c7f4 boot build/yudi-gpu-clock-probe/candidate-route16c/boot.img`；Sending 952 KB OKAY 0.027 s、Booting OKAY 0.315 s、rc=0。该结果只表示 fastboot 接受启动命令，**不证明 XNU、逐步刷新或探针已执行**；需保持设备 ≥150 s 后再读日志。临时刷 stock、启动 recovery 读日志及恢复 `40d176a7…` 均须分别授权。日志 `logs/device-20261210-stage16c-route16c/boot-20261210-195446.log`。

**stage16c 真机结果（session `B19D3C1E-3CB6-482F-BEB9-A87C336B1957`，sequence 99，读取 2026-12-10 20:03:08）**：经单独授权，20:02:44 临时刷 stock `fce671b5…` 后启动 root recovery `6ff06bbc…`（uid=0），读到新 session。唯一 `yudi-gpuclk=16`，CRC 计算 `0xd734d4f1` 匹配，`ring_overruns=0/streamDropped=0/streamOverflow=0`，`panic=(none)`，最后一条记录 reason=`ahb16c-byte-before`。时间线：stage 行 `t=1065.699`（delay=120 s），探针步骤 `t=1185.754–1185.797`，复位紧接 `ahb16c-byte-before` 之后，与“苹果 LOGO 后复位”一致。**Part A（GMU/XO RCG）完整执行且安全**：`rc=0`、`restored=1`，GMU 行 `prog=00100602`（cmd after=00000002、cfg after=00100602），XO 行 `prog=00100001`（cmd after=00000002、cfg after=00100001），两行均恢复为 `00000000/00000000`。**Part B**：baseline raw=`00000000`，32 位重复写与恢复完成（`writes=3`，`repeat-after` 已落盘）；复位发生在对 `0x911c` 的 **8 位写**（`ahb16c-byte-before` 之后、任何 `byte-after` 之前）。watchdog 策略行 `t=1073.705`（rc=0，硬件看门狗未实现），无 watchdogd 复位、无 `MACH Reboot`、无 panic 记录。本轮三个 baseline tap 均返回 `rc=-1`、速率为 0，未产生频率证据（待跟进），但 RCG CFG 回读已证明两行被接受。**结论修正**：stage16/16b 的自动复位不是 Part A 的 RCG 行，而是 AHB 访问宽度探针里的 **8 位写 `0x911c`**；所有 32 位 RCG/`0x911c` 写都已完成并恢复，8 位访问会立即硬复位 SoC，**不得重复**。此前“复位发生在 Part A”的判断到此纠正。设备当前在 recovery，`vendor_boot_b` 为临时 stock；恢复 `40d176a7…` 待单独授权。

**stage16c 恢复（2026-12-10 20:09:44–20:09:54，单独授权）**：从 recovery `adb reboot bootloader` 后仅刷 `vendor_boot_b=40d176a726a7a0a123fb7b8a6a972a2d1b175eeb3b7b29f04669a1d7d8e1222e`（OKAY、rc=0）；20:09:54 复核 product=`yudi`、current-slot=`b`、`slot-unbootable:b=no`、`slot-successful:b=no`，设备停留 fastboot。未 boot、未 set_active、未写其他分区。日志 `logs/device-20261210-stage16c-route16c/restore-40d176a7-20261210-200944.log`。

### 4.7.23 stage16d：移除 0x911c 的 8/16 位写（2026-12-10，修正并离线封存）

**修正依据**：session `B19D3C1E` 的逐步刷新把复位点锁定在 `ahb16c-byte-before` 之后，即对 `0x911c` 的 8 位写；Part A 的 RCG 行和 32 位重复写都已完整完成并恢复。因此不再保留任何窄写实验，避免后续 boot 再次触发硬复位。

**代码修改**：
- [yudi_gpu_ahb_variant.h](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/yudi_gpu_ahb_variant.h)/`.c`：删除 `write8`/`write16` 回调、`YudiAhbVariantMmio` 专用表和 byte/half 结果字段；改用共享 `YudiMmio`，只做 32 位重复写 + 六点回读 + 精确恢复；步骤缩减为 enter、baseline、repeat-before、repeat-after、restored，并在注释中记录 8 位写会硬复位 SoC、禁止重新引入。
- [YudiGpuClockProbe.cpp](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/YudiGpuClockProbe.cpp)：删除 `writeMmio8`/`writeMmio16`、`Mapping::write8/write16`、`variantOps`；stage16 直接使用 `cc_io` 调用 32 位探针；`kAhbSteps` 去掉 byte/half 标记。
- [test_yudi_gpu_ahb_variant.c](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/test_yudi_gpu_ahb_variant.c)：重写为 11 例，覆盖 32 位重复写、第二次写命中、already-set/force-off 只读、恢复失配、上下文变化、无效参数和四个 observer 用例；所有写值只能是 baseline 或 `baseline|bit0`。
- [test-yudi-gpu-clock.py](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/test-yudi-gpu-clock.py)：新增回归测试，禁止 `write8`/`write16`、`YudiAhbVariantMmio`、byte/half 字段及 `ahb16c-byte-*`/`ahb16c-half-*` 标记重新出现。

**验证与封存**：host 16 组 ASan/UBSan、16 个 arm64 对象、clock Python **20/20** 及其余 `test-yudi-gpu-*.py` 全部通过；归档 `libYudiGpuClockProbe.a=17e814bb…`。候选 `candidate-route16d`（构建时 `hardware_tested=false`，未执行设备命令）：kernel `2687b503ae576b6c2c8aa19d434c14d6ec258ec1e148631baf482d3bcb42c97a`、payload `9785c0ab73e1fd7b8c0be5776caa7142f04306dfd3ec67ba4e5ed0abcdb63a06`、vendor_boot `ddba300f5f36f79106c179f73b78d403c19c1274e2b496096dcd13b4b73d92bb`、boot `dce319bc…`；947 B、唯一 `yudi-gpuclk=16`。`build-all.sh all` 0 kernel log errors；内核定义 `_yudi_log_flush_wait`、包含 `rcg16c-gmu-programmed`/`ahb16c-repeat-before`，且不含 `ahb16c-byte-before` 或 `writeMmio8`；`.config` 恢复 `02f41f75…`；`board.toml` 回 932/1000 B；payload 内 kernel 哈希与 `kernel.macho` 一致，vendor_boot `0x1000` 处 ramdisk 与 payload 一致。遗留项：本轮三个 baseline tap 均 `rc=-1`，测量链失败原因尚未定位，与本次复位修正无关。

**stage16d 真机结果（session `2B854F2C-B38E-400A-AD4D-38EBA5E3CF2F`，sequence 109，读取 2026-12-10 20:20:35）**：经整链授权，20:16:32–20:16:35 刷 `vendor_boot_b=ddba300f…`，20:16:36 启动 `dce319bc…`（均 OKAY、rc=0）。唯一 `yudi-gpuclk=16`，CRC 计算 `0xda3a18a7` 匹配，`ring_overruns=0/streamDropped=0/streamOverflow=0`，`panic=(none)`。stage 行 `t=428.859`，探针 `t=549.019–549.024`，之后用户态继续到 `t≥587`（touch/keyboard 活动），**用户确认进入桌面，未再复位**。Part A：`rc=0`、`restored=1`，GMU `prog=00100602`、XO `prog=00100001`，两行恢复 0/0。Part B：纯 32 位，`raw=00000000`，两次 enable 写 + 一次恢复（`writes=3`），六点采样（0/1/10/50/100/1000 µs）全部 `00000000`，`repeat_stuck=0`、`restored=1`，最后标记 `ahb16c-restored`；`probe rc=0x0`、collapse rc=0（`f822f001/00001fea`）。**结论**：32 位-only 序列存活并进入桌面，确认 stage16/16b 的硬复位就是 8 位写 GPUCC `0x911c`；RCG 行、32 位重复写和精确恢复均安全。`0x911c` bit0 仍从不保持（六点全 0），与 stage15 一致。三个 baseline tap 仍 `rc=-1`，测量链问题保留为独立跟进项。20:20:54–20:21:00 已恢复 `vendor_boot_b=40d176a7…`（OKAY、rc=0），复核 product=`yudi`、current-slot=`b`、B 槽可启动，设备停留 fastboot。日志 `logs/yudi-log-2B854F2C/` 与 `logs/device-20261210-stage16d-route16d/`。

### 4.7.24 baseline tap 失败根因与 stage16e（2026-12-10，离线定位）

**根因**：`yudi_gpu_measure_run(gpucc, gcc, source, out)` 的 `source` 参数是 `yudi_gpu_measure.c` 固定 `kSources[]` 表的**下标**，不是硬件 `sel` 值。RCG 探针此前把选择值当下标传入：

| tap | 旧常量 | 作为下标 | 结果 |
| --- | --- | --- | --- |
| cxo | `0x1f` (31) | 31 ≥ 23 | `INVALID(-1)` |
| cx_gmu | `0x1e` (30) | 30 ≥ 23 | `INVALID(-1)` |
| gx_gmu | `0x12` (18) | 18 有效但指向 `mnd1x_1_gfx3d` | 测错源 |

表内正确下标：cx_gmu=4（sel `0x1e`）、cxo=7（sel `0x1f`）、gx_gmu=12（sel `0x12`）。stage11 调用一直用 `7u/4u`，所以测量链正常；stage16 的 `rate_before_rc=-1` 正是两个越界查询造成的，`gx_gmu` 只是静默测错源。

**修正**：[yudi_gpu_rcg_probe.h](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/yudi_gpu_rcg_probe.h) 把三个常量改为表下标 `7/4/12` 并写明 sel 仅作注释；寄存器序列、32 位-only AHB 探针和逐步刷新均不变。测试：`test_yudi_gpu_rcg_probe.c` 增加常量钉死（12 例）；[test-yudi-gpu-clock.py](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/test-yudi-gpu-clock.py) 解析 `kSources[]`，断言三个常量等于对应下标、且选择值仍为 `0x1f/0x1e/0x12`（21/21）。host 16 组、arm64 16 个对象全部通过。

**候选 `candidate-route16e`（`hardware_tested=false`）**：kernel `9baf79eec8cae2aeec7fc4449e8a8801fdff69520cd86e251389b7518771d983`、payload `68e2dbabf522573274cfccd454bbb5ba4afb96bab889d3bb825f1f3986da48fc`、vendor_boot `ffc9fe22065a084b22d1de62e032470e5f2a6f1e9c28d05deff655e4120c0167`、boot `dce319bc…`；947 B、唯一 `yudi-gpuclk=16`。`build-all.sh all` 0 kernel log errors；`.config` 恢复 `02f41f75…`；`board.toml` 回 932/1000 B；payload 内 kernel 哈希与 `kernel.macho` 一致，vendor_boot `0x1000` 处 ramdisk 与 payload 一致。**刷 `ffc9fe22…`、boot `dce319bc…`、读日志、恢复 `40d176a7…` 均需分别授权**。预期：`cxo≈19.2 MHz`、GMU 行后 `cx_gmu≈200 MHz`、`gx_gmu` 为 no_edges 或 0，`probe rc=0x0`，最后标记 `ahb16c-restored`。

**stage16e 真机结果（session `2E788D3F-E4C7-4452-9E89-4C6CC3724B04`，sequence 127，读取 2026-12-10 20:33:29）**：经整链授权，20:27:57–20:28:00 刷 `vendor_boot_b=ffc9fe22…`，20:28:02 启动 `dce319bc…`（均 OKAY、rc=0）。唯一 `yudi-gpuclk=16`，CRC 计算 `0x2bcbe741` 匹配，`ring_overruns=0/streamDropped=0/streamOverflow=0`，`panic=(none)`。stage 行 `t=447.792`，探针 `t=568.181–568.184`，之后用户态继续到 `t≥692`，**未复位**。三个 tap 全部 `rc=0`：`cxo=19,200,292 Hz`（正对照）、基线 `cx_gmu=19,200,292 Hz`、`gx_gmu=0`（GX off，无 edge）、GMU 200 MHz 行后 **`cx_gmu_after=199,999,808 Hz`**、`cxo_after=19,200,144 Hz`。Part A：`rc=0`、`restored=1`，GMU `prog=00100602`、XO `prog=00100001`，两行恢复 0/0。Part B：32 位-only，`writes=3`、六点采样全 0、`repeat_stuck=0`、`restored=1`、最后标记 `ahb16c-restored`；`probe rc=0x0`、collapse rc=0（`f822f001/00001fea`）。**结论**：tap 索引修正有效，**GMU RCG 200 MHz 行已在真机验证**（`cx_gmu` 从 19.2 MHz 移到 199,999,808 Hz，`cxo` 对照稳定）；XO 行频率中性符合预期；GX 仍无时钟；`0x911c` bit0 仍不保持。20:33:48–20:33:55 已恢复 `vendor_boot_b=40d176a7…`（OKAY、rc=0），设备停留 fastboot。日志 `logs/yudi-log-2E788D3F/` 与 `logs/device-20261210-stage16e-route16e/`。stage16 至此关闭。

### 4.7.25 GMU/HFI bring-up 路径设计（2026-12-10，离线设计，M3.1–M3.5）

**目标**：在不启用 GX/CP/ZAP/Metal 的前提下，让 yudi 的 GMU 固件完成 CM3 启动并建立 HFI 队列，得到 `FW_INIT_RESULT & 0x1ff == 0x100`、`HFI_CTRL_STATUS bit0=1`，再完成一次有界 HFI 查询。所有阶段默认关闭、独立候选、逐次授权。

#### A. 现有资产

| 资产 | 状态 | 用途 |
| --- | --- | --- |
| [yudi_gmu.c](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/yudi_gmu.c) | 主机 15 组测试通过，未链接内核 | `prepare` 写 9 个启动寄存器；`load_firmware` 解析 15 块/11 metadata/4 payload（57,032 B）/6 prealloc；`start` 清 CM3 reset 并轮询；`start_hfi` 置 INIT 并轮询 |
| [yudi_hfi.c](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/yudi_hfi.c) | 主机测试通过 | 840 B 表 + 3×4 KiB 队列（CMD/MSG/DBG），消息头/ACK/ring 语义 |
| [yudi_gx.c](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/yudi_gx.c) | 主机测试通过 | 仅 M4/M5 使用；本路径**不调用** |
| `build-yudi-gpu-firmware.py` | 生成 `native_adreno_firmware_image`/`_size`，未链接 | 候选需新增 force-load 归档（131,948 B） |
| 时钟/电源 | stage2/11/12/16 真机验证 | CX vote/enable、GMU 200 MHz、HUB 150 MHz、XO 19.2、AHB 运行、GCC GPU 分支已在请求态 |
| SMMU | `ArmSmmu4K` masked SMR 主机测试；**未绑定 yudi** | M3.2 的硬前置；GMU SID `(5,0x400)` |
| 窗口/IRQ | 运行时 FDT + stage7 只读真机 | GMU `0x3d68000+0x37000`、PDC `0xb290000+0x10000`、AO `0x3d40000+0x10000`、GPU `0x3d00000+0x40000`；HFI/GMU IRQ 304/305 |

#### B. 目标启动序列（全部走 `YudiGmuOps`）

| 步 | 动作 | 寄存器/值 | 模块 |
| --- | --- | --- | --- |
| 1 | CX vote + GDSC enable（stock wait=8） | `0x9108/0x910c` | `yudi_cx_power` |
| 2 | GMU/HUB/XO RCG 行 | `0x9318/0x931c=00100602`、`0x93ec/0x93f0=00100603`、`0x9010/0x9014=00100001` | 已验证序列 |
| 3 | 内存/SMMU：固件 cache/noncached 区 + HFI 表 | 固件 VA 见下；HFI IOVA 4 KiB 对齐、<4 GiB | 新平台层 |
| 4 | 读初态 | `CM3_SYSRESET=1`、`FW_INIT_RESULT=0`、`HFI_CTRL_STATUS=0` | 只读 |
| 5 | 固件 prealloc + 4 payload | 6 个 prealloc（4 cache + 2 noncached-kernel），57,032 B | `yudi_gmu_load_firmware` |
| 6 | 清 GBIF halt（GPU 窗口 word `0x3c45`） | 整字写 0，回读 0 | 平台步骤 |
| 7 | `prepare` | boot cfg=2、QTBL addr=iova、QTBL info=1、AHB fence=`0x80c808a0`、CM3_CFG=`0x4052`、bus/icache/dcache=1 | `yudi_gmu_prepare` |
| 8 | 释放 CM3 | `CM3_SYSRESET=0`；轮询 `FW_INIT_RESULT & 0x1ff == 0x100` | `yudi_gmu_start` |
| 9 | HFI init | `HFI_CTRL_INIT=1`；轮询 `HFI_CTRL_STATUS bit0` | `yudi_gmu_start_hfi` |
| 10 | 只读复核 | HFI 队列 index/表头、FW_INIT、HFI status | 平台 |

寄存器换算是 **dword×4−0x68000**，不是 `base+dword`。关键窗口偏移：`CM3_SYSRESET 0x16000`、`FW_INIT_RESULT 0x16070`、`CM3_BOOT_CONFIG 0x16004`、`CM3_CFG 0x160b4`、`SYS_BUS_CONFIG 0x1503c`、`ICACHE 0x15000`、`DCACHE 0x15004`、`HFI_CTRL_STATUS 0x16600`、`HFI_QTBL_INFO 0x16610`、`HFI_QTBL_ADDR 0x16614`、`HFI_CTRL_INIT 0x16618`、`AHB_FENCE_RANGE_0 0x26c44`。GBIF halt 在 GPU 窗口字节 `0xf114`（物理 `0x3d0f114`）。

固件 GMU VA 区域（`classify_prealloc` 已实现）：ITCM `0x0-0x4000`、CACHE `0x4000-0x1000000`、DTCM `0x10004000-0x10008000`、NONCACHED_KERNEL `0x60000000-0x80000000`、NONCACHED_EXTENDED `0xc0000000-0xe0000000`。平台必须按固件给出的精确地址预留并映射，不能改成任意 IOVA。

#### C. 平台层接口草案（新文件，未实现）

```c
struct YudiGmuPlatform {
    void *cookie;                         /* probe instance */
    int (*map_windows)(void *);           /* GMU/GPU/PDC/AO/RSCC */
    int (*cx_on)(void *);                 /* vote + GDSC enable, wait=8 */
    int (*clocks_on)(void *);             /* GMU/HUB/XO rows + AHB path */
    int (*smmu_bind)(void *);             /* SID 5 + mask 0x400, 3-level */
    int (*mem_reserve)(void *, unsigned region, uint32_t va,
                       uint32_t bytes, unsigned persistent);
    int (*mem_write)(void *, uint32_t va, const void *data, size_t bytes);
    int (*mem_flush)(void *);
    int (*hfi_alloc)(void *, uint64_t *iova, void **cpu);
    int (*gbif_unhalt)(void *);           /* GPU word 0x3c45=0, read 0 */
    void (*wait_us)(void *, unsigned);
};
```

`YudiGmuOps` 的 `read32/write32` 由平台按 `(window, dword)` 翻译；`load_block/prealloc_block` 由 `mem_reserve/mem_write` 实现；`hfi_table_iova` 来自 `hfi_alloc` 并在 `prepare` 前用 `yudi_hfi_table_init` 初始化、flush。

#### D. 分阶段门（每阶段独立候选/授权）

| 门 | 内容 | 写入 | 通过判据 | 失败处理 |
| --- | --- | --- | --- | --- |
| M3.1 | 只读 preflight：GMU/PDC/AO/GPU 窗口、初态、GBIF HALT/ACK、固件符号、HFI 表本地构建 | 无 | 全部读 rc=0；CM3 reset=1、FW_INIT=0、HFI=0；HFI 表 validate 通过 | 直接 collapse CX |
| M3.2 | 内存与 SMMU dry-run：按固件 VA 预留/映射、HFI 表/队列落内存、SMR/TTBR 回读 | SMMU/内存 only | prealloc 6/6、payload 4/4 计划匹配；表校验；SMMU 回读一致 | 解除映射、释放、collapse |
| M3.3 | 首次 CM3 启动：步 1–9，**不发 HFI 命令** | 上述全部 | `FW_INIT=0x100` 且 `HFI_STATUS bit0=1` | 超时：CM3 可能已 DMA，**poison、不释放、不 collapse** |
| M3.4 | 一次 HFI 查询：需先离线提取命令 ID/结构 | HFI ring | ACK 的 id/sequence/type 匹配，100 ms 有界 | 同上，保留现场 |
| M3.5 | 复核/恢复策略：多次状态采样，确定运行后如何回退 | 只读 | 状态稳定、无 reset | 重启恢复，不在本会话拆资源 |

每步用 stage16c 的逐步 `yudi_log_flush_wait("gmu-...")` 模式：在 CM3 释放、FW_INIT、HFI INIT、HFI 查询前后强制落盘，避免复位/挂死时只剩 5 秒刷新窗口。

#### E. 离线必须先闭合的阻塞项

1. **SMMU/IOVA 所有权**：yudi GPU SID 0/1/2/5 + mask `0x400`、CB 选择、TTBR/ASID、3 级页表、coherent 属性和 fault 处理；当前 `ArmSmmu4K` 只有 masked SMR 主机支持，未绑定 yudi。
2. **ICC/DDR BW**：stock first-boot 顺序在 CM3 前需要最小 DDR BW vote；XNU 尚无 ICC provider。先只读审计现有 `memnoc_gfx`/GCC 分支状态，明确“无显式 vote 直接尝试”的风险与失败归因，或补一个最小 RSC/command-db vote。
3. **PDC/RSC/AOP ACD**：stock `gen7_gmu_first_boot` 会做 AOP ACD 与 PDC/RSC 初始化；本路径先只读审计，若 CM3 不启动再决定是否补写。
4. **载入语义**：cache 区是否 cacheable、`load_block` 后如何 flush/barrier、noncached 区属性；必须与 GMU 读取一致。
5. **HFI 首条命令**：M3.4 前从固定源码/stock 模块提取消息 ID、payload 和 ACK 结构；`yudi_hfi` 目前只有编码/校验，没有命令表。
6. **IRQ**：首版只用轮询，不安装 HFI 304/GMU 305 IRQ；IRQ 路径留到 M5。

#### F. 明确不做

- 不启用 GX GDSC/BCR、不写 GPU PLL、不加载 ZAP/PAS、不启动 CP/SQE、不发布 Metal provider。
- 不在 SMMU 映射和固件载入完成前释放 CM3 reset；不在 CM3 可能 DMA 后释放内存或 collapse CX。
- 不把 `yudi-gmu=1` 只读诊断扩展成隐式 bring-up；新路径使用独立的 `yudi-gmuhfi=<1..5>`（约 14 B，需在 1000 B 限制内复核），默认不加入 board。

#### G. 验证计划

- 主机：新增平台层 fake（窗口翻译边界、prealloc/payload 计划、HFI 内存布局、SMMU 回读、失败矩阵），复用 `yudi_gmu`/`yudi_hfi` 现有 15+ 组测试；Python 增加候选字符串/禁用写集合/固件符号断言。
- 候选：新 builder + archive（GMU/HFI/固件），force-load，默认关闭；seal 记录窗口、写入集合、firmware hash 与逐步 flush 标记。
- 真机：M3.1 → M3.5 逐门授权；每次 ADB/recovery 读日志后恢复 `40d176a7…`。

### 4.7.26 stage17 只读 GMU/HFI preflight（2026-12-10，离线实现并封存）

按 §4.7.25 的 M3.1 实现首个可执行门：

- [yudi_gmu_platform.h](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/yudi_gmu_platform.h)/`.c`：GMU 窗口换算 `dword*4-0x68000`、GPU 窗口 `dword*4`、固件 VA 五区分类、HFI IOVA 校验（4 KiB 对齐、32 位、840 B 表 + 3×4 KiB）和固定 SMMU 路由（SID 0/1/2/5，mask `0x400`）。
- [yudi_gmu_audit.h](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/yudi_gmu_audit.h)/`.c`：26 项只读表——GPUCC 12 项、GMU 12 项（CM3 reset/boot/fw-init/config、HFI status/table/init、cache/bus/AHB fence）、GPU 2 项（GBIF HALT/ACK）；只调用 read 回调。
- [YudiGpuClockProbe.cpp](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/YudiGpuClockProbe.cpp)：新增 `yudi-gpuclk=17`，只读映射 GMU `0x03d68000+0x37000` 与 GPU `0x03d00000+0x40000`，逐项打印审计值，本地构建并校验 840 B HFI 表（`0x60100000`）与三个队列起始地址，打印四条 SMMU 路由；不写任何 GPU 寄存器、不加载固件、不释放 CM3。仅复用既有 CX vote/GDSC enable/collapse 使窗口可读。

**验证**：平台/审计新测试覆盖换算边界（`CM3_SYSRESET 0x16000`、`FW_INIT 0x16070`、`HFI_STATUS 0x16600`、`AHB fence 0x26c44`、`GBIF 0xf114`）、固件区跨界/回绕、HFI IOVA 对齐/越界、四条路由和 26 项分窗读取；host **17 组** ASan/UBSan、**18 个** arm64 对象、clock Python **22/22** 全部通过。候选 `candidate-route17`（构建时 `hardware_tested=false`）：kernel `fa34e8da22dd5e330cd1a3a8679aa1b53529a3c4e72c49ef37fd5d704a07cc1b`、payload `1d91d459633609e649e33ce2c5cb6640cda529269bf1e08a7f1009bcb9ecd8ae`、vendor_boot `24ad3a3fdc5b85866f76b76bec3de12982148fc5c6283dec4cf277a5a8f710d6`、boot `dce319bc…`；947 B、唯一 `yudi-gpuclk=17`。`build-all.sh all` 0 kernel log errors；`.config` 恢复 `02f41f75…`；`board.toml` 回 932/1000 B；payload 内 kernel 哈希与 `kernel.macho` 一致，vendor_boot `0x1000` 处 ramdisk 与 payload 一致。**刷 `24ad3a3f…`、boot `dce319bc…`、读日志、恢复 `40d176a7…` 均需分别授权**。预期：26 项 `rc=0`，CM3 reset=1、FW_INIT=0、HFI=0、GBIF 8/3，HFI table init/validate/iova 全 0，四条路由 valid。

**stage17 真机结果（session `2AC2385D-63FB-49B3-96C4-3BCD5F0AF846`，sequence 102，读取 2026-12-10 20:57:11）**：经整链授权，20:52:33–20:52:36 刷 `vendor_boot_b=24ad3a3f…`，20:52:38 启动 `dce319bc…`（均 OKAY、rc=0）。唯一 `yudi-gpuclk=17`，CRC 计算 `0x557323c3` 匹配，`ring_overruns=0/streamDropped=0/streamOverflow=0`，`panic=(none)`。stage 行 `t=1149.628`，探针 `t=1269.679`，之后用户态继续到 `t≥1352`，**用户确认进入桌面，未复位**。**26/26 审计读取 `rc=0`**：CM3_SYSRESET=`00000001`、BOOT_CONFIG=`00000000`、FW_INIT=`00000000`、CM3_CFG=`00004052`、HFI status/QTBL info/addr/init 全 0、ICACHE/DCACHE/SYS_BUS/AHB fence 全 0、GBIF HALT=`00000008`/ACK=`00000003`；GPUCC 为 `cx_gdscr=f822f000`、`cx_hw_ctrl=00070000`、`cx_gmu=00002221`、`gx_gmu=80000000`、GMU/XO/HUB RCG=0、ahb=0、`memnoc_gfx=00004220`。HFI 本地表 `init=0 validate=0 iova=0`，`size=210 num_q=3 active=3`，队列起点 `0x60100350/0x60101350/0x60102350`；四条 SMMU 路由（user 0、lpac 1、secure 2、gmu 5，mask `0x400`）全部 valid。`probe rc=0x0`、collapse rc=0（`f822f001/00005ff2`）。**M3.1 真机合格**：GMU 仍处复位、未加载固件、HFI 空闲，GBIF 8/3 与已知空闲基线一致，HFI 表/路由计划可构建；无 GPU 写入、无复位。20:57:31–20:57:38 已恢复 `vendor_boot_b=40d176a7…`（OKAY、rc=0），设备停留 fastboot。日志 `logs/yudi-log-2AC2385D/` 与 `logs/device-20261210-stage17-route17/`。

### 4.7.27 stage18：M3.2 内存/SMMU dry-run（2026-12-10，离线实现并封存）

M3.1 只证明了 GMU 窗口可读和 HFI 表可构建；M3.2 把“固件块、HFI、GMU log 如何落到 SMMU stage-1 表”变成可主机验证的计划。新增：

- [yudi_gmu_memory.h](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/yudi_gmu_memory.h)/`.c`：解析固定的 `gmu_gen70000.bin`，把所有非 TCM 的 prealloc/payload、HFI 背衬和可选 GMU log 变成 4 KiB 对齐的 IOVA 区间，按调用者给的物理页顺序分配 PA，并用 `ArmSmmu4KBuild` 生成真实 native-4K 表。payload 必须落在同区 prealloc 内（对应 stock `find_gmu_memdesc`）；ITCM/DTCM payload 只走 CM3 TCM 窗口，不生成 SMMU 映射。拒绝未知块、缺失背衬、页级重叠、表池冲突、容量/leaf 预算不足。
- [test_yudi_gmu_memory.c](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/test_yudi_gmu_memory.c)：用真实固件断言 8 个块（4 个 SMMU 固件块 + 2 个 persistent NONCACHED + HFI + log）、59 个 leaf、6 个表页、物理页顺序，逐块走表检查 PTE 的 PA/AF/nG/outer-shareable/privileged/NC/PXN-UXN；另测 metadata-only、截断固件、payload 越出 prealloc、HFI/log 重叠、表池碰撞、容量和非法参数，并用合成 ID0/ID2 检查 `ArmSmmu4KEncodeContext` 的 TTBR0/TTBR1、TCR/TCR2、SCTLR、MAIR。
- [yudi_hfi.h](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/yudi_hfi.h)/`.c`：记录 M3.4 需要的 H2F/F2H 命令 ID 和构建器——`FEATURE_CTRL 0x0b`、`SET_VALUE 0x0d`、`CORE_FW_START 0x0e`、`ACD_TBL 0x07`、`START 0x0a`；feature `LM 7 / IFPC 9 / BCL 11 / ACD 12`；固定表大小 ACD 37、DCVS 59、BW 160 dwords。主机测试断言 header 为 `0x40b/0x20e/0x40d`。

**SMMU 绑定决策**（依据固定 202c7ea 源码与 stock FDT）：

- 固定路由仍是 SID 0/1/2/5 + mask `0x400`，`sid & mask == 0`；`ArmSmmu4K` 的 masked SMR 支持已在 2026-12-10 主机/软件寄存器层通过（canonical、重叠拒绝、observe/quarantine），kit 自测 368 个 I/O 失败用例通过。
- FDT 没有固定的 SID→context bank 映射；节点只给出 21 个 CB、24 个 SMR group、3 级表、coherent 和 ACTLR `<0 0x7ff 0x32b>`。因此 bank、ASID、slot 都是调用者输入，M3.2 不猜、不写、不 attach；`0x400` 不是 ASID，`GPU_PASID=13` 只属于 ZAP SCM。
- 映射属性对齐 stock `gen7_reserve_gmu_kernel_block`：`IOMMU_READ|IOMMU_WRITE|IOMMU_PRIV` 且无 `IOMMU_CACHE` → stage-1 为 normal non-cacheable、outer shareable、privileged；GMU 域为 no-stall（`stall_on_fault=0, continue_after_fault=1`），表 walk 为 coherent（inner WB）。
- 计划结果：固件 4 块（`0x4000+0xdcac`、`0x100000+0x88b0`、`0x200000+0x12a80`、`0x300000+0x6e28`）、`0x60000000/0x60001000` 两个 persistent 4 KiB、HFI `0x60100000+0x3350`、log `0x60104000+0x4000`；合计 59 leaf、6 表页。

**范围决定**（本轮不实现，均需单独候选与设备授权）：

- **ICC/BW**：stock first boot 在 CM3 前只做一次最小 DDR BW `icc_set_bw(..., ddr_table[default.bus_min])`，HFI 启动完成后清零；HFI DCVS/BW 表（ID 4/3，59/160 dwords）包含 RPMh command-db 的地址和数据，yudi FDT 的原始档位不提供这些编码。M3.2 不投票、不构造假表。
- **PDC/RSC**：stock 在 `gen7_gmu_device_start` 之后、`gen7_gmu_hfi_start` 之前加载 PDC（`gmu_pdc` 窗口，`PDC_GPU_SEQ_START_ADDR`/`PDC_GPU_ENABLE_PDC`）和 RSC ucode（RSCC uSEQ）。M3.2 不碰这两个窗口，stage18 甚至在 CX enable 前返回。
- **AOP ACD**：ACD 表由每个功耗档的 `acd_level` 生成（HFI ID 7，37 dwords），启用还要求 AOP mailbox（FDT `mboxes=<0x90 0>`）；没有 mailbox 时 `acd_enabled` 保持 false，HFI ACD feature/table 不发送。M3.2 只记录格式，不启用。

**stage18 执行位置**：在 RSC vote、CX GDSC enable、任何窗口映射之前直接返回，因此 `0x03da0000`（SMMU）、GPUCC、GMU/GPU 都没有任何访问；唯一的“物理地址”是 0x80000000 backing 和 0x90000000 表池这两个合成输入，日志明确标注 synthetic。真实 PlanGmu、真实固件字节和真实表项构造仍在目标内核里执行，验证的是代码在 arm64/XNU 目标上的解析、页表布局和容量。

**验证**：host **18 组** ASan/UBSan（新增 `test-yudi-gmu-memory`）、**20 个** arm64 对象（含 `yudi_gmu_memory.o`、`ArmSmmu4K.o`）、clock Python **23/23**、gpu-firmware 3/3、gpu-fdt 5（1 skipped）、smmu 7/7、firmware-inventory 6/6、preflight 7/7；`build-all.sh all` **0 kernel log errors**，`.config` 恢复 `02f41f75…`，`board.toml` 回 932/1000 B。封存 [candidate-route18](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/build/yudi-gpu-clock-probe/candidate-route18/seal.json)：kernel `9f473d92da1bde808292c24a58425f0566cfc72a3ec0d5c0f8b917af816ad6ee`、payload `4c0137c9d6f5af9c4dd920bb41a987e0ac999e04afe49df3585c2d90a0b15d86`、vendor_boot `dceb33ef4e900af439e52589d814247d9587455bf84f7d9fee6b159ef861d58f`、boot `dce319bc…`、947 B 唯一 `yudi-gpuclk=18`、linked archive `ed956d28…`；payload 内 kernel 哈希一致，vendor_boot `0x1000` 处 ramdisk 与 payload 一致，kernel 内含 `native_adreno_firmware_image` 与 stage18。**封存时尚未做任何设备操作**；后续刷写、启动、读日志与恢复的真机结果见下一段。

**stage18 真机结果（session `13170A2C-5983-4905-B306-0B68E3C061D1`，sequence 119，读取 2026-12-10 21:59:25）**：经授权，21:52:27–21:52:30 刷入 `vendor_boot_b=dceb33ef…`（OKAY、rc=0），21:52:43 `fastboot boot dce319bc…`（OKAY、rc=0）。唯一 `yudi-gpuclk=18`，CRC 计算 `0xb717d289` 匹配，`ring_overruns=0/streamDropped=0/streamOverflow=0`，`panic=(none)`。stage 线程 t=3331.596 启动，dry-run 在 t=3331.853–3332.366 完成：`plan rc=0 blocks=8 leaves=59 tables=6 root=90000000 backing_end=8003b000`；8 个块的 IOVA/原始大小/页对齐大小/PA/region/persistent 与主机计划逐项一致（`0x4000→80000000`、`0x100000→8000e000`、`0x200000→80017000`、`0x300000→8002a000`、两个 `0x60000000/0x60001000`、HFI `0x60100000→80033000`、log `0x60104000→80037000`），`probe rc=0x0`。之后 watchdog policy、显示、触摸、键盘和 perf 日志持续到至少 t≈3621 s，未观察到复位。**M3.2 的目标代码与真实固件在 arm64/XNU 上通过；这不等于 SMMU 已读取真实 ID、context 已编程或流已 attach，也不证明真实物理页所有权/缓存维护。** 21:58:32 临时刷 stock `fce671b5…` 并启动 root recovery 读日志；22:00:23 从 recovery 重启 fastboot，22:00:33 恢复 `40d176a7…`（OKAY、rc=0），`current-slot=b`、B unbootable=no/successful=no，设备停留 fastboot。日志 `logs/yudi-log-13170A2C/` 与 `logs/device-20261210-stage18-route18/`。

### 4.7.28 stage19：真实 GPU SMMU 只读所有权审计（2026-12-10，离线实现并封存）

stage18 只验证了合成 PA 下的页表构造，不能回答“哪个 CB/SMR slot 可用”。新增 [yudi_smmu_audit.h](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/yudi_smmu_audit.h)/`.c`，严格按固定的 yudi-t-oss `arm-smmu.h/.c` 解码：

- GR0：`sCR0=0x0`、ID0/1/2=`0x20/0x24/0x28`、sGFSR/SYNR0/1=`0x48/0x50/0x54`、TLBGSTATUS=`0x74`、SMR=`0x800+4n`、S2CR=`0xc00+4n`。
- `ID1.PAGESIZE` 决定 4K/64K stride；`NUMPAGENDXB` 先按 `1<<(n+1)` 得到 `numpage`，**GR1 页基址是 `1<<pgshift`，CB 页基址才是 `numpage<<pgshift`**。主机 fixture 专门覆盖此前容易混淆的 GR1/CB 两个基址。
- 校验 S1TS/SMS/4K PTFS、IAS/OAS、SMR/CB 数量（本板上限 24/21）和窗口边界；不合理即 `UNSUPPORTED`，不推测扫描。
- 扫描全部已实现 SMR/S2CR：valid（legacy SMR.V 或 EXIDS S2CR.EXIDVALID）、mask/SID、S2CR type、CB index，并按 masked 集合交集判断与 SID 0/1/2/5 + `0x400` 的重叠；区分 faulted 与有效路由。
- 读取每个 CB 的 CBAR/CBA2R/SCTLR/**ACTLR=0x4**/TCR/TCR2/TTBR0/1 lo-hi/MAIR0/FSR/FAR，区分 stage-2 bank、enabled、faulted 和半配置占用；`occupied` 统计包括 TCR/MAIR 等非零配置。
- 全局策略只按 kit 已验证的 `(sCR0&0x407)==0x406` 与 EXIDS 一致性评估，不自行写“修复”全局配置。FDT 的 ACTLR `<0 0x7ff 0x32b>` 仅作为平台输入；本轮读的是 **CB_ACTLR**，不猜全局 ACTLR 偏移。

`yudi-gpuclk=19` 在 CX enable 后先调用已验证的 `yudi_gpu_smmu_hlos1_enable()`；失败则不映射 SMMU。成功时保留共享 HLOS1 请求，然后以 `kIOMapReadOnly` 映射 `0x03da0000+0x40000`，只调用 `read32`。**没有 SMMU 写、fault clear、TLB、context 编程或 stream attach，也没有 GMU 固件/CM3/HFI 操作**；结束仍走既有 CX collapse。日志逐行输出 ID/几何、全局状态、所有有效或 faulted 路由、所有非空 CB，空槽只计数。

**验证与封存**：host **19 组** ASan/UBSan、**21 个** arm64 对象、clock Python **24/24**，其他 `test-yudi-gpu-*.py`、`test-yudi-smmu.py`、firmware-inventory 和 preflight 全部通过；完整 `build-all.sh all` 0 kernel log errors，`.config` 恢复 `02f41f75…`，board 回 932/1000 B。[candidate-route19 seal](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/build/yudi-gpu-clock-probe/candidate-route19/seal.json)：kernel `76a20ebb5444c376a30cf0e877584bbcf0a8ccac3b0b30100b5cef9a76ef1dfb`、payload `29f355b747c913b060eedc57af3479c2130b77048c099af65dd076087f00bde8`、vendor_boot `c91660b6b59fa24ad3764c45bd463893968b2eca17c4197b4706c41be7f30d3b`、boot `dce319bc…`、947 B 唯一 `yudi-gpuclk=19`；payload/kernel 与 vendor ramdisk 一致性已校验。**尚未做 stage19 设备操作**；刷写、启动、读日志、恢复分别需要授权。

**真机判读规则**：若目标 SID 已被其他有效 CB 占用、目标路由冲突、候选 CB 非空/faulted 或全局策略不满足，stage21 不得直接复用或抢占；先保留现场并确定平台所有者。只有拿到唯一空闲 slot/bank/ASID 与真实 ID2 宽度后，才进入 stage20 真实页分配/declared-context audit。

**route19 首次真机结果（session `9C5B9C0D-47F2-4D2F-A13A-618283E81449`，sequence 97，读取 22:44:00）**：22:39:32 刷入 `c91660b6…`、22:39:48 启动 `dce319bc…`，均 OKAY。唯一 `yudi-gpuclk=19`，CRC `0x9a3dfef4` 匹配，无 stream 丢失/溢出、`panic=(none)`，用户操作回 fastboot 后以 stock+recovery 读日志。HLOS1 `rc=1 cbcr=00000001`，但审计在 phase 1 以 `rc=-3`（UNSUPPORTED）停止，仅完成三次 ID 读取，没有进入 SMR/CB 扫描。真实值：

```text
ID0=4c017e18  ID1=40000016  ID2=00005511
```

解码修正：`ID2.UBS/OAS` 的 code 5 是 **48 位**（原查表漏掉）；`ID1.NUMCB=0x16=22`，不是 FDT override 的 21。`PAGESIZE=0`、`NUMPAGENDXB=4` → 4 KiB stride、32 页、CB base `0x20000`；`NUMS2CB=0`；ID0 SMR=24、SID 宽度字段 15、EXIDS=0、S1TS/SMS/CTTW=1；ID2 UBS=48/OAS=36/IAS=32、4K PTFS。22 与 FDT 的 21 不矛盾：Linux 用 `qcom,num-context-banks-override=<21>` 限制可分配数量，第 22 个原始 bank 只可观察，**不得作为 yudi 候选**。

22:43:29 刷 stock `fce671b5…` 读日志，22:44:48 已恢复 `40d176a7…`（OKAY），current-slot=b、B 可启动，设备回 fastboot。日志 `logs/yudi-log-9C5B9C0D/`、`logs/device-20261210-stage19-route19/`。

**route19b 修正版（2026-12-10 22:50 封存，尚未刷机）**：接受 code 5→48；`YUDI_SMMU_MAX_CB=32` 以扫描真实 22 个 bank；每个 bank 增加 `fdt_eligible=(bank<21)`，bank21 永不进入后续分配。新增真机 ID 向量主机测试，19 组 host、21 arm64、clock 24/24 通过，full build 0 errors。kernel `13d569693c9ce4701e52d511a20c6c9b0a63cd17a3ea78b6a49f073c29840484`、payload `ab37481c0e1dfbd1d246e1712a42e01a6863df441413e2a57def04454d7e6291`、vendor_boot `d1400d315105562ed48d089e1c691b4369a8826b40080b0ad01d6be46cf05fd1`，boot `dce319bc…`，947 B 唯一 `yudi-gpuclk=19`。刷写/启动/读日志/恢复仍需另行授权。

**route19c 分类修正版（2026-12-10 23:11 封存，尚未刷机）**：route19b 原始证据表明 24 个槽位均为 `SMR=00000000 / S2CR=00020000`，即 legacy `V=0`、`TYPE=FAULT`，不代表 24 个目标冲突；disabled CB 的 TCR/TCR2/TTBR/MAIR/FAR 可为任意 UNKNOWN 值，也不能作为占用证据。修正后：

- `available slot = !V && TYPE==FAULT`，无效 SMR 的 SID 位不参与目标重叠；
- `available bank = bank<21 && M=0 && FSR=0 && CBAR=0 && CBA2R=0`；
- `occupied` 只统计 enabled 或 CBAR/CBA2R 非零；
- 新增 `available_slots/available_banks` 日志和真机 reset-state 回归向量。

route19b 实测：session `BD138A62-85A6-4545-949B-1E850BF54918`，sequence 110，CRC `0xb69895ee`，无丢失/溢出、panic none；`audit rc=0 phase=5 reads=364`，`scr0=002f0406 gfsr=0 policy_ok=1`，22 个 CB 全部 `M=0/FSR=0/CBAR=0/CBA2R=0`。因此**没有活跃 stream/context 冲突证据**；bank0–20 满足 kit 的 disabled 前置状态，bank21 超出 FDT 21-bank 分配上限。设备 23:01:16 刷 stock 读日志，23:02:21 恢复 `40d176a7…` 并停 fastboot。日志 `logs/yudi-log-BD138A62/`、`logs/device-20261210-stage19b-route19b/`。

**ACTLR 门禁**：固定 qcom `qsmmuv500_init_cb()` 对匹配 `qcom,actlr` 的 group 在 enable 前写 `CB_ACTLR` 并 flush TLB；yudi 对应值为 `0x32b`（表项 `<0 0x7ff 0x32b>`）。实测各 bank  reset 值为 `3`。stage21 必须把 `ACTLR=0x32b` 纳入“写 context → ACTLR → TLB sync → enable/readback”的 reviewed 顺序，不能直接套用不含 ACTLR 的通用 `ArmSmmu4KProgramDisabledContext`。此外 qcom 对 GPU SID0/1 优先分配 bank0/1，其他设备从 bank2 起；GMU SID5 不属于该 GPU 特判，可把 bank2 作为后续所有权评审的首选，但不是自动授权。

route19c 仅改变统计/日志分类，MMIO 读取与 route19b 相同，因此无需为同一原始证据重复刷机。host 19 组、arm64 21 对象、clock 24/24 通过，full build 0 errors。kernel `2dddd831f68069a1f9a80f7337792c0e2736c378959400cd8141a316fc1180cd`、payload `078604ed9ffe6d6b71d224cf703324a6bf33c9f22c40ded91b39c259f28648d5`、vendor_boot `af1fb0156b3963aa95b26aefe6d1c52f0fdfbddd7bfe29a1cdec6a9cbb88d616`，boot `dce319bc…`，947 B 唯一 `yudi-gpuclk=19`。下一阶段是 stage20 真实页分配与 declared-context audit，不是 CM3 release。

### 4.7.29 stage20：真实连续页与 declared-context 表审计（2026-12-10，离线实现并封存）

stage19b 已确认 OAS=36，因此 planner 的 `physical/backing_base/backing_end` 全部从 u32 扩为 **u64**，并新增 >4 GiB PA 主机用例。stage20 在 CX/RSC vote 之前运行，不映射 SMMU、不访问 GPUCC/GMU：

- [yudi_smmu_memory_io.cpp](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/yudi_smmu_memory_io.cpp)：用 `IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, kIODirectionInOut|kIOMemoryMapperNone|kIOMemoryPhysicallyContiguous, 384 KiB, (1<<36)-4096)` 分配并 wire 一个 cacheable 连续缓冲区；`getPhysicalSegment` 验证真实 PA、长度和对齐。前 32 页作表池，后 64 页作 backing（59 leaf 实际使用），结束 `complete()+release()`；因为没有安装 context，不需要 quarantine。
- [yudi_gmu_memory.c](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/yudi_gmu_memory.c)：新增 `yudi_gmu_memory_audit_declared()`，从成功 plan 重建 ranges/config/result，经 `ArmSmmu4KAuditDeclaredContext` 和真实 `read_descriptor` 回调遍历完整描述符图，拒绝缺页、别名、额外映射、属性不一致、环和读取预算耗尽。
- 主机测试用真实固件验证完整 audit、描述符篡改和预算失败，并验证 `0x1_0000_0000` 以上 PA。

**边界**：stage20 的 descriptor 读取来自 CPU 的 cacheable 映射，证明的是“真实分配 + CPU 可见表图与声明一致”；它**不证明 SMMU 硬件 walk、coherent 性能、TLB 或 context 可用**。未做 cache clean/invalidate，因为 FDT 声明 coherent，但这一假设仍需 stage21 硬件 readback 验证。384 KiB 连续内存在真实系统上可能分配失败；失败只记录 rc，不盲目重试。

**验证与封存**：19 组 ASan/UBSan、25 个 clock Python 测试及其他 GPU/SMMU/inventory 测试通过，full build 0 errors，`.config` 恢复 `02f41f75…`，board 回 932/1000 B。[candidate-route20](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/build/yudi-gpu-clock-probe/candidate-route20/seal.json)：kernel `1c00612a9588bb747934415abcc8b3f04c930d3d7cae5aac5ac6d5ec69dbfdac`、payload `268240437508efa188d190366ce15bbd5cdb774408974f2f3f1674ad69cdbe1e`、vendor_boot `5525359f4c228eabbf05a7eb7e89bbf8e2d25add930391913b36a05d164fcabe`、boot `dce319bc…`、947 B 唯一 `yudi-gpuclk=20`；payload/kernel 与 vendor ramdisk 一致。**尚未刷机**；刷写、启动、读日志和恢复需分别授权。预期 `alloc rc=0`、`plan rc=0 blocks=8 leaves=59 tables=6`、`audit rc=0 complete=1`。

**stage20 真机结果（session `0F9D41D4-1C13-4F0F-BAC6-270A732F65BA`，sequence 88，读取 23:40:52）**：23:37:00 刷入 `5525359f…`、23:37:14 启动 `dce319bc…`，均 OKAY。唯一 `yudi-gpuclk=20`，CRC `0xddded9d6` 匹配，无 stream 丢失/溢出、`panic=(none)`。启动早期实测：

```text
alloc rc=0 pa=84a7a5000 bytes=393216
plan rc=0 blocks=8 leaves=59 tables=6 root=84a7a5000 backing_end=84a800000
table audit rc=0 complete=1 table_pages=6 leaf_pages=59 descriptors=3072 phase=4
```

真实 PA 高于 4 GiB 且低于 OAS36；8 个块的 PA 从 `0x84a7c5000` 到 `0x84a7fc000`，与 plan 的连续布局一致。缓冲区随后释放，没有安装 context。23:40:29 临时刷 stock 并启动 recovery 读日志，23:41:26 恢复 `40d176a7…`（OKAY），current-slot=b、B 可启动，设备停 fastboot。**这证明真实连续页分配、u64 PA、CPU 可见描述符图和释放路径在 XNU 上工作；仍不证明 SMMU 硬件 walk、coherent/TLB 或 context 已激活。** 日志 `logs/yudi-log-0F9D41D4/`、`logs/device-20261210-stage20-route20/`。

stage21 才会在 stage19 选出的 bank（首选评审 bank2）上写入 disabled context，并必须在 enable 前加入 `CB_ACTLR=0x32b`、TLB sync、完整 readback 和 SID5 masked slot attach；任一失败保留资源并 poison，不释放表、不 collapse CX、不释放 CM3。

### 4.7.30 stage21：SID5 最小 GMU context 与一次性 attach（2026-12-11，离线实现并封存，未刷机）

stage21 是本系列第一个允许写 GPU SMMU 的候选，但仍不是 GMU 启动。新增 [yudi_smmu_context.h](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/yudi_smmu_context.h)/`.c` 与 `test_yudi_smmu_context.c`，把 stage19 的快照作为准入输入，并在第一次写前重新扫描完整 SMR/S2CR/CB：

- 固定评审输入为 **bank2、ASID5、SID5、mask `0x400`**；slot 不硬编码，而是从所有 `!V && TYPE=FAULT` 的空闲槽中选择第一个。ASID5 是本次调用的独占 lease，不是 FDT/SID 推导值；若另一 enabled bank 的 TTBR0/1 ASID 已为 5，则拒绝。disabled bank 的旧 TTBR 仍按 UNKNOWN 处理，不据此宣称 ASID 冲突。
- 要求 `phase=5`、全局 `policy_ok=1`、`GFSR=0`、目标 masked route 无有效重叠、bank2 `<21` 且非 stage-2、`M=0/FSR=0/CBAR=0/CBA2R=0`；任何有效非 fault 路由已指向 bank2 也拒绝。第二次完整审计的 ID 必须一致，否则零写停止。
- 写 SMMU 前只读 GMU `CM3_SYSRESET/FW_INIT_RESULT/HFI_CTRL_STATUS`，要求 CM3 仍在 reset、FW_INIT=0、HFI 未启动；否则视为 SID5 master 可能活动，不写 SMMU。
- 复用 stage20 的 384 KiB 连续缓冲和真实固件 plan，重新执行 declared-descriptor audit；随后按 CTR_EL0 的 CPU cache line 对实际 table pages 执行 `dc cvac + dsb sy`，再允许 TTBR enable。该维护只发布 CPU 描述符写，不等于证明 SMMU walk coherent。
- context 为 lower-only native-4K、ASID5、coherent walk、no-stall/continue-fault 配置。顺序为 SCTLR=0 → CBA2R/CBAR → TCR2/TCR → TTBR0/1 → MAIR0/1 → FSR W1C → **ACTLR=0x32b** → 立即读回 → `IODelay(100us)` → 再次读回 → TLBIASID/TLBSYNC 轮询 → M=0 完整镜像与 FSR 校验 → SCTLR enable → 完整 enabled readback/FSR 校验 → SID5 masked attach 及其 observe。`0x32b` 与 stock FDT `qcom,actlr=<0 0x7ff 0x32b>` 的第三项由 Python 测试交叉固定。
- 从第一次 context 写开始，任何成功或失败都设置 `retain_resources/keep_cx`：不释放连续缓冲及其 IOKit descriptor、不释放 bank/route lease、不执行 CX collapse；attach 失败由 kit quarantine 并 poison。失败后的 best-effort disable/TLB 只用于停止翻译，不能把“未确认 disable”当成可回收。首次写之前的参数、所有权、分配、建表、audit 或 cache-publish 失败仍可正常释放并 collapse CX。
- 不加载/解析执行固件到 GMU、不写 CM3 reset/boot config、不构建或提交 HFI 命令、不释放 CM3、不访问 GX/BCR/PLL/ZAP/PAS/CP。stage21 结束后设备没有可用的 GMU 执行路径。

**验证与封存**：主机 **20 组** ASan/UBSan、**27 个** arm64 对象、clock Python **26/26**、其余 GPU/SMMU/inventory/preflight 与 porting-record 15 区检查通过；ArmSmmu4K masked-stream 套件的 **368** 个 I/O failure case 和 **32** 个 pre-write refusal 通过。完整 `build-all.sh all` **0 kernel errors**，`.config` 恢复 `02f41f75…`，board 回 932/1000 B；payload/kernel 与 vendor ramdisk 一致性已校验。[candidate-route21 seal](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/build/yudi-gpu-clock-probe/candidate-route21/seal.json)：kernel `c7d6d3a8974118781716d8e10ea1c0b884b2a6eec28389248d7c7e8f8957492e`、payload `8d4dfa5c31c5eb5d30c00518f869532aa8e0ff2b18b174164a061fb7565d1a44`、vendor_boot `3f73c0ffdf1a771e43d649c7f9d8403d188a8d5f798587333d0713162a9cdadf`、boot `dce319bc…`、947 B 唯一 `yudi-gpuclk=21`。每条 SMMU 32/64 位写都会输出偏移/值并调用持久日志 flush，便于把复位定位到最后一条写。

**验证边界**：主机 fixture 使用真实 reset-state ID/SMR/CB 向量，覆盖空闲 slot/bank 选择、路由与 ASID 冲突、GMU 非静默、过期快照零写、ACTLR 两次读回、写序、TLB timeout、enable FSR fault、attach 失败 quarantine 和资源保留。软件 fixture 与 arm64 编译本身**不是真机 SMMU 写入证据**。

**stage21 真机结果（session `0BEA7239-4E30-4EA9-9CA2-CA1098CD400C`，sequence 122，读取 2026-12-11 01:13:18）**：经逐次单独授权，01:08:02 刷入 `3f73c0ff…`、01:08:38 启动 `dce319bc…`，均 OKAY；随后临时刷 stock、启动 root recovery 读取 `unixnu`，01:13:46 返回 fastboot。唯一 `yudi-gpuclk=21`，header CRC computed `0x39f64ad0` OK，`ring_overruns=0/streamDropped=0/streamOverflow=0`，`panic=(none)`。stage 线程在 t=5259.881 启动，CX enable/GMU quiesce/审计后：

```text
gmu reset=00000001 fw_init=00000000 hfi=00000000 rc=0
audit rc=0 phase=5 available_slots=24 available_banks=21
alloc rc=0 pa=84d450000 bytes=393216
plan rc=0 blocks=8 leaves=59 tables=6 root=84d450000
declared rc=0 complete=1 descriptors=3072
publish tables=6 rc=0
ACTLR before=00000003 after=0000032b delayed=0000032b
TLB polls=1 synchronized=1
final cbar=0001f300 cba2r=00000001 sctlr=00000167
tcr=80803520 tcr2=00038071 mair0=0000ff44
ttbr0=000500084d450000 ttbr1=0005000000000000 fsr=00000400
rc=0 phase=9 enabled=1 attached=1 poisoned=0 retain=1 keep_cx=1
writes=14
```

SMR0=`84000005`（legacy V=1、mask `0x400`、SID5），S2CR0=`00000002`（bank2、translation）；没有其他 SMR/S2CR 写。`SCTLR=0x167` 是写入 `0x1167` 后 ASIDPNE(bit12) 读回 0，`TCR2=0x38071` 含 TBI 位读回 1，均属于 kit 明确允许的只读差异；`FSR=0x400` 不在 `0xc00001fe` 故障掩码内。连续表内存与 IOKit descriptor 按设计未释放，CX 未 collapse；probe `rc=0x0`，之后显示/perf/输入日志持续到至少 t≈5442 s，未见复位。

**结论边界**：这证明 yudi 真机接受了 bank2 context、ACTLR、TLB、TTBR 和 SID5 masked route 的写入并通过 kit readback/observe；**仍未证明 SMMU 实际页表 walk、cache coherence、任何 master DMA、GMU 固件执行或 HFI**。没有释放 CM3、没有加载 GMU 固件、没有 HFI/GX/CP 操作，也没有验证保留内存/CX 的长期运行与后续拆除。

01:17:51–01:17:54 经单独授权恢复 `vendor_boot_b=40d176a726a7a0a123fb7b8a6a972a2d1b175eeb3b7b29f04669a1d7d8e1222e`（注意完整哈希是 `40d176a726a7…`，不是交接摘要误写的 `40d176a7a0a123…`；首次恢复命令在哈希预检处停止，未写设备），OKAY、rc=0，current-slot=b、unbootable=no、successful=no，设备停 fastboot。日志 `logs/yudi-log-0BEA7239/`、`logs/device-20261211-stage21-route21/`。

### 4.7.31 stage22：不释放 CM3 的固件装载与回读（2026-12-11，真机装载/回读成功，未释放 CM3）

stage22 复用 stage21 的完整准入、真实表构建、ACTLR/TLB/context 和 SID5 masked attach，只在 `rc=0 && context_enabled && attached && !poisoned` 后继续。新增 [yudi_gmu_load.h](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/yudi_gmu_load.h)/[.c](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/yudi_gmu_load.c) 和 [test_yudi_gmu_load.c](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/test_yudi_gmu_load.c)，不重新分配内存、不改变 IOVA 或页表。

- 第一遍由既有 `yudi_gmu_load_firmware()` 完成全部结构检查与 prealloc；6 个请求中 5 个 ITCM/DTCM 元数据按官方状态机忽略，只有 CACHE 对应 1 个 DRAM block。全部检查通过后才进入第二遍 payload 写。
- 4 个 payload 共 **57,032 B**：CACHE `0x4000+0xdcac` 拷入既有 block 的 CPU backing，并按实际目标区间执行 `dc cvac + dsb sy`；ITCM `0x0+0x1dc`、DTCM `0x10007f98+0x28` 和 `0x10007fdc+0x18` 通过 GMU MMIO 按 32 位写入并逐字回读。合计 DRAM `0xdcac`、TCM `0x21c`、135 个 TCM 字。
- TCM 地址证据已闭合：未剥离 `msm_kgsl.ko` 的 `gen7_gmu_load_fw` 在 `0x7c41c` 将 `w23` 置 `0xb400`，随后在 `0x7c428` 执行 `movk w23,#1,lsl#16`，所以 ITCM 初始 dword offset 是 **`0x1b400`**，不是此前误读的 `0x1000b400`；DTCM 路径增加 `0x1000`，为 **`0x1c400`**。
- `adreno_device_probe` 使用 GPU platform device 和 `kgsl_3d0_reg_memory` 初始化全局 regmap；`gen7_gmu_probe` 再注册 `gmu` 与 `gmu_ao_blk_dec0`。`kgsl_regmap` 的 region offset 为 `(res.start-GPU_BASE)>>2`，访问 byte offset 为 `(offset-region->offset)<<2`。GPU/GMU 物理基址分别为 `0x3d00000/0x3d68000`，故 GMU region bias 为 `0x1a000`：ITCM `0x1b400` 对应 **GMU+0x5000**，DTCM `0x1c400` 对应 **GMU+0x9000**；两个窗口各 16 KiB。
- stage22 回调只接受 `0x1b400..0x1c3ff` 和 `0x1c400..0x1d3ff`，其他编号一律拒绝，包括 `CM3_SYSRESET=0x16000`、`HFI_CTRL_STATUS=0x16600` 和 GBIF。每次 TCM 写前调用现有日志 flush；全部 payload 后复用状态机的最终 barrier。
- context 成功后，IOKit descriptor 与 plan 按值移交给 stage22 session，stage21 局部不再释放。初始 backing 先整体清理一次，随后每个 DRAM payload 再按写入区间清理。无论加载成功、映射失败还是 cache/MMIO/verify 失败，均保留 descriptor、表/backing、ASID、route 和 CX；只释放临时 GMU mapping，不执行 teardown。

**验证与候选**：最终实现通过 **21 组 host ASan/UBSan**、**27 个 arm64 独立对象**、clock Python **27/27**、其余 GPU/SMMU/firmware/inventory/dual-system/preflight Python、ArmSmmu4K **368 个 I/O 失败用例 + 32 个写前拒绝**及 porting **15 areas**；完整 `build-all.sh all` 为 0 kernel error。候选目录 `build/yudi-gpu-clock-probe/candidate-route22/`：

```text
kernel       e1c6c4a2485405fac4a9a5ff53e1e7c160b69f38c2ad9eec1ae28a94169fed52
payload      b562b4b829cf146a83c6f16bdd89447e9163834f289a7639882c8cff5a06e333
vendor_boot  fb5c389e422b2a34c93f04b3275f38296cc34c0831b0a09ff9046db2f559ffdb
boot         dce319bc642a8d28f0f62f5b61827b0a5938acca1d3e92e8fa2c9b7d55959b2a
archive      93a380695be426413a12451bb21f8af00385f7b540995cf47c3588fb7c44e215
```

实际 payload 命令行为 **947 B**，只有一个 `yudi-gpuclk=22`；默认 board 已恢复 **932 B/53 项**，SHA-256 `6ca36428a2b76fd051d5fd4b7a96dab7b090b359b0c8cd73ce8b5dd3d69a6bde`，`.config` 恢复为 `02f41f757adfb6b67ea11993af1561fab3b46884ecd60d1766c53430cd873d35`。payload 内 kernel 与 `kernel.macho` 相同，vendor_boot `0x1000` ramdisk 与 payload 相同；probe 归档没有 `prepare/start/start_hfi` 未定义符号。

调查中途因错误立即数解码生成的旧镜像已移至 `withdrawn-route22-tcm-unresolved/` 并标记 **DO_NOT_FLASH**；其撤回原因“TCM region 未闭合”已被上述证据纠正，但旧二进制不是最终候选，不得刷写。

**设备步骤 1（已单独授权）**：04:43:54–04:43:57 仅刷写一次 `vendor_boot_b=fb5c389e…`，Sending/Writing OKAY、rc=0；04:44:11 复查 product=yudi、current-slot=b、unbootable=no、successful=no，设备仍在 fastboot。没有启动、重启、set_active、读日志、恢复或写其他分区。日志为 `logs/device-20261211-stage22-route22/flash-vendor-boot-b-20261211-044354.log` 及同目录 preflight/postflash 记录。这只证明刷写命令被接受，`hardware_tested` 仍为 false。

**设备步骤 2（已单独授权）**：04:47:05–04:47:06 执行唯一一次 `fastboot boot dce319bc…`，Sending/Booting OKAY、rc=0。随后没有查询设备、重启、进入 recovery 或读取日志，因此 XNU 是否启动、stage21/22 是否执行以及是否发生 reset 均未验证。日志为 `logs/device-20261211-stage22-route22/boot-20261211-044705.log`；设备应静置至少 150 秒。

**设备步骤 3：日志读取与真机结果（已单独授权）**：用户确认设备已复位到 fastboot。04:52:56–04:52:59 为 recovery 临时刷入 stock `vendor_boot_b=fce671b5…`，04:53:09 `reboot-bootloader`，04:53:27 引导 `6ff06bbc…` recovery；ADB 立即为 root，`unixnu -> sda36`。04:53:52 读出 session **`237BE0AC-AC01-4666-9651-6C77BC60F42C`**、sequence 267，header CRC `0x42a760a2` OK，stream 无检测到的丢失/溢出。boot-args 含唯一 `yudi-gpuclk=22`，因此这是本次候选启动，不是 route21 旧记录。完整日志：[kmsg.txt](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/logs/device-20261211-stage22-route22/yudi-log-237BE0AC/kmsg.txt#L5208-L5220)、[cycle.json](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/logs/device-20261211-stage22-route22/yudi-log-237BE0AC/cycle.json)。

真机在探针延迟约 120 秒后记录：

```text
smmu21 rc=0 phase=9 ... actlr=.../0000032b/0000032b enabled=1 attached=1
        poisoned=0 retain=1 keep_cx=1 ... fsr=00000400
load22 initial backing publish rc=0 pa=84c872000 bytes=393216
load22 status=0 stage=3 poisoned=0 prepared=0 fw_loaded=1
        prealloc=6/11 ignored=5 payload=4 bytes=57032
load22 io failure=0 addr=10007fdc dram_blocks=1 dram_bytes=56492
        tcm_blocks=3 tcm_writes=135 readbacks=135 tcm_bytes=540
load22 stage rc=0 keep_cx=1
yudi-gpuclk: probe rc=0x0
```

`prealloc=6/11` 表示 **6 次 prealloc 调用、固件共 11 个元数据 block**，其中 5 个被忽略，不是 6/11 成功或失败。`fw_loaded=1` 也只是既有 GMU 状态机的“固件装载步骤完成”，不表示 CM3 已运行。未见 `load22` 失败、本次 SMMU fault 或内核 panic；探针之后系统继续运行并产生 userspace/display/perf 记录。持久流后段混有其他时间基的旧 userspace 片段，不能把其中的进程崩溃或看门狗事件直接归因于 stage22。

04:55:04 通过 `adb reboot bootloader` 返回，04:55:12 确认 product=yudi、current-slot=b。随后在单独授权下，05:02:43–05:02:46 仅刷写一次已知良好 `vendor_boot_b=40d176a726a7a0a123fb7b8a6a972a2d1b175eeb3b7b29f04669a1d7d8e1222e`，Sending/Writing OKAY、rc=0；05:02:54 复查 product=yudi、current-slot=b、unbootable=no、successful=no，设备保持 fastboot，未启动、set_active 或写其他分区。恢复日志为 `logs/device-20261211-stage22-route22/restore-vendor-boot-b-20261211-050243.log`。

**结论边界**：本次真机证明 stage21 context/attach 写入与回读、CACHE CPU backing 拷贝、cache-maintenance 调用、TCM MMIO 写入/逐字回读、loader 状态机返回成功及资源保留；没有执行 CM3 release/prepare/start/HFI/GBIF/GX/BCR/PLL/ZAP/PAS/CP。它**不证明 SMMU 硬件页表 walk、coherence、GMU DMA、ICACHE/DCACHE 有效性、CM3 实际执行、固件可启动或 HFI 可用**。`hardware_tested=true` 仅限定为上述已观察的装载路径。已知良好镜像已恢复；下一阶段 CM3/HFI 动作必须另行设计、验证并逐项授权。

### 4.7.32 stage23：HFI/log backing 与 prepare-only 寄存器回读（2026-12-11，已下发 boot、结果未读取）

stage23 复用一次 stage21+22 的 context、SMMU 表/backing、固件 prealloc/load/readback 和资源所有权，不会二次执行 one-shot context。新增 `yudi-gpuclk=23`，默认 boot args 不保留该参数。候选已离线封存于 `build/yudi-gpu-clock-probe/candidate-route23/`。随后在单独授权下于 2026-12-11 09:51 仅完成一次 `vendor_boot_b=f318953a…` 写入，Sending/Writing OKAY、rc=0；09:51:33 仍为 fastboot、current-slot=b、unbootable=no、successful=no。09:55:52 在单独授权下通过 `yudi-debug.sh boot` 下发一次 `dce319bc…`，Sending/Booting OKAY、rc=0。**尚未读取日志或恢复，也没有任何 XNU 启动或真机 prepare 结果；`hardware_tested=false` 仅表示只有 flash/boot 命令证据。**日志位于 `logs/device-20261211-stage23-route23/`。

最终候选哈希：

```text
kernel.macho   7efb060e4846ef1bd5579f46d425ff54be9b0d3244370007abd5223da5ffe0e7
payload.img    ca63a45d8e114707c399eec871abe42110d486d2bee7b4b3acbdc6d13963a41b
vendor_boot    f318953a04baf4178536a34e70ea9337b4dfc488e8c8f3d87ce7438dc7eba317
boot.img       dce319bc642a8d28f0f62f5b61827b0a5938acca1d3e92e8fa2c9b7d55959b2a
linked archive eeca41746e6ad6b98589206e9c2fbe45b7fb4cb6407c59da3b80b07a692f1783
```

payload 参数为 947/1000 B（53 B free），只有一个 `yudi-gpuclk=23`。FAT 内 kernel 与最终 `kernel.macho` 相同，vendor_boot v4 在 `0x1000` 的 64 MiB ramdisk 与 `payload.img` 逐字节相同；最终 kernel 已直接检出 `prepare23 postcheck` 等新字符串。默认 `board.toml` 已恢复为 932 B、53 项且无 `yudi-gpuclk`（`6ca36428…`），active `.config` 恢复为 `02f41f75…`。构建时必须在临时加入 boot arg 之外显式执行 `build-yudi-gpu-clock-probe.py --enable-link`；只恢复 board 或只重建归档不会保证 probe 被 force-load。此前两个 kernel 哈希相同的构建因此判定为未链接探针并作废，不得刷写。

实现边界：

- 从同一个 `YudiGmuMemoryPlan` 找到 HFI block（预期 IOVA `0x60100000`、`bytes=13,136`）和 log block（`0x60104000`、16,384 B），通过真实 PA 反查连续 CPU backing。HFI 由 840 B 表、4 B 间隔/padding 和三个 4,096 B 队列组成；初始化及 clean 的精确长度是 13,136 B，SMMU 页映射按 16,384 B 建立，末尾 3,504 B 页对齐余量不在初始化/clean 范围内。先初始化并校验 HFI 表，再清零其余队列/padding 和完整 GMU log；HFI 与 log 两个范围分别按实际 CPU cache line 执行 `dc cvac + dsb sy`。不写 doorbell、不提交命令，也不声称 GMU log 可被固件消费。
- 新增独立 `0x03d9e000+0x1000` cx_misc 映射；`TCM_RET_CNTL` 使用该区域自身的 dword 0x39（字节 0xe4），不是 GMU 窗口偏移。stock FDT 同时明确 `0x03d50000+0x10000` 是 `rscc`，二者不得混用；平台转换对 cx_misc 强制 `byte < 0x1000`，dword 0x400 起越界。GPU GBIF_HALT 仍使用 `0x03d00000` 全局窗口。
- `yudi_gmu_prepare()` 首先只读要求 `CM3_SYSRESET==1`，捕获 `GENERAL_9` 的 retained log wptr，然后执行 stock 反汇编确认的 16 项非 BCL 序列并逐项 32 位回读：FALNEXT/FAL、cx_misc TCM retention、FW_INIT=0、BOOT_CONFIG=2、QTBL_ADDR/INFO、AHB_FENCE_RANGE_0=`0x80c808a0`、CM3_CFG=`0x4052`、GBIF_HALT 整字清零、GENERAL_9 保留值、GENERAL_10 chipid 编码、GENERAL_8 log IOVA|3、SYS_BUS/ICACHE/DCACHE=1。任一写入或回读失败立即毒化并保留全部资源。
- `GENERAL_10` 按 stock 的两个 BFI 操作编码：`(chipid & 0xffff0000) | ((chipid & 0xf00)<<4) | ((chipid & 0xf)<<8)`，所以 `0x07030002` 的输出是 `0x07030200`，不是原样 chipid。`GENERAL_8` 要求 4 KiB 对齐的 log IOVA，低 2 位为 16 KiB 长度编码 3。
- probe 的独立写白名单由 `yudi_gmu_platform_prepare_write_allowed()` 实现，明确拒绝 `CM3_SYSRESET`、`HFI_CTRL_INIT` 以及 RSCC/PDC/GCC 等未列出窗口；完成后再次只读核对 CM3 reset=1、HFI INIT=0。没有 `yudi_gmu_start()`、`start_hfi()`、HFI INIT、IRQ、ICC 投票、PDC/RSC ucode、AOP、GX/PAS/ZAP 或 CP 路径。
- 只记录 GCC `gpu_memnoc=0x81010`、`gpu_snoc_dvm=0x81018` CBCR 和 GPUCC `0x9150` memnoc 时钟作为只读证据；**ICC/DDR bandwidth 仍标记 `icc=unproven`**。本轮没有读取 PDC/RSC ucode 状态，也没有读取或操作 AOP；这些项目是“未执行、未审计、未闭合”，不是“已验证正常”。本地可访问性/CX 已由 stage21/22 证明，不被冒称为完整 ICC、PDC、AOP 或带宽前置闭合。

TDD 与验证：新增 HFI/log backing、完整顺序、非零 retained wptr、chipid/log 编码、reset 前置、回读失败毒化和写白名单测试；先确认新接口缺失导致 RED，再实现。独立静态审查随后发现 HFI/log 初始化误要求未安装的 MMIO 回调、GENERAL_8/9/10 原始回读偏移错位，以及 cx_misc 物理基址/窗口边界问题；均先补失败断言再修复并复审。最终 **22 组 host ASan/UBSan**、**28/28 clock Python** 和其余 GPU/SMMU/firmware/inventory/dual-system/log/preflight Python 测试通过；SMMU 软件故障注入重新通过 368 个 per-call I/O failure、32 个 pre-write refusal 和 86 个 program I/O failure controls（`test_streams` 的 host 软件运行包含其全部 368+32 项；`test_program` 的 86 项软件控制通过独立临时副本运行，未执行末尾的直接 AArch64 adapter 测试，也未将 host 桩结果算作通过）。最终 `build-all.sh all` 为 rc=0、kernel log errors=0，并检查了 force-link 后的 kernel 内容。

成功路径的计数口径是 2 次前置只读加 16 次写后回读，`prepare_readbacks=18`；只有 16 项全部写入且回读一致才设置 `prepared=1`。完成后的 CM3/HFI/QTBL/GENERAL 只读复核不增加该计数。缺失 HFI/log block 或映射失败时只释放本阶段临时 CPU MMIO mapping，不释放 SMMU/backing/route/ASID。

**route23 真机结果（session `CB580E16-13DF-4796-990C-AB7F25C75080`，sequence 264）**：XNU 正常启动，boot-args 含唯一 `yudi-gpuclk=23`，无本次探针 panic。stage21 context/attach、stage22 firmware load 和 HFI/log 初始化均 rc=0；前 11 项 prepare 写入/回读通过，但第 12 项 `GENERAL_10` 写入 `0x07030200` 后读回 0，`status=YUDI_GMU_VERIFY(8)`、`prepared=0`、`poisoned=1`、`readbacks=14`。因此 GENERAL_8、SYS_BUS/ICACHE/DCACHE 未写；postcheck 仍为 CM3 reset=1、HFI INIT=0，QTBL_ADDR/INFO 正确，资源和 CX 保留，probe rc=5。日志：`logs/yudi-log-CB580E16/kmsg.txt`。

**根因是软件地址翻译错误**：stock `gen7_gmu_register_config` 的 `w21=0x1f400`，GENERAL_8/9/10 分别为 `w21+0x5cd/0x5ce/0x5cf`，正确 dword 是 **`0x1f9cd/0x1f9ce/0x1f9cf`**，不是最初误算的 `0x1f5cd/0x1f5ce/0x1f5cf`。错误地址对应 GMU 字节偏移 `0x15734/0x15738/0x1573c`；正确偏移为 `0x16734/0x16738/0x1673c`。所以 route23 的失败不能解释为芯片拒绝 chipid 或特殊读回语义。route23b 已修正这些常量并加入精确地址回归；route23 原镜像与 seal 保留为失败证据，不得当作 16/16 成功候选。route23b 封存于 `candidate-route23b/`，初始为离线候选，现依据上述真机结果标记 `hardware_tested=true`：kernel `07f312a310e5444c0a0d3638bcca45de80d4789d5f7b99d757f90afc67a2d8ee`、payload `2259745170203a0f75f243be2b0625c6a5b7697fbe0c0db9d406f904edc420ee`、vendor_boot `dbce9eb73a00394cc45d771be950004714bd7796be683e4ae6f491cda8f3a285`、archive `87f97afc12337b2865c0fceacbffb88c90bd9c69b11c0edb7a35c59808d6d811`。build-all 0 错误，FAT/ramdisk/唯一参数/符号与默认 board/config 均复核通过。随后在单独授权下，于 11:24:45 仅完成一次 route23b `vendor_boot_b=dbce9eb7…` 刷写，Sending/Writing OKAY、rc=0；11:24:59 仍为 fastboot、current-slot=b、unbootable=no、successful=no。11:33:50 在单独授权下又下发一次 `fastboot boot dce319bc…`，Sending/Booting OKAY、rc=0。随后授权读取的新 session `3F2B9828-7B2D-4595-8409-CDBD9B7D1781`、sequence 288 确认 route23b **16/16 写入及回读全部成功**，`status=0`、`prepared=1`、`poisoned=0`、`readbacks=18`、`probe rc=0`。正确地址依次为 `0x1f9ce/0x16738`、`0x1f9cf/0x1673c`、`0x1f9cd/0x16734`；postcheck 为 `GENERAL_8=60104003`、`GENERAL_9=0`、`GENERAL_10=07030200`、CM3 reset=1、HFI INIT=0。stage21/22、HFI/log init 均成功，资源和 CX 保留，未见本次探针 panic。日志：`logs/yudi-log-3F2B9828/kmsg.txt`。

**结论边界**：route23b 的 16/16 回读只证明这些寄存器/CPU backing 在该次运行中可写可读；不证明 SMMU 硬件 walk、cache coherence、GMU DMA、HFI 表被固件读取、GMU log 有效、CM3 可启动或 HFI ready，也不证明 ICC/PDC/RSC/AOP 前置完整。prepare 成功后仍保持 CM3 reset=1/HFI INIT=0，不能进入 HFI 命令或释放 CM3，除非下一阶段另行设计、验证并取得设备授权。任何失败均不得释放 backing/table/route/ASID 或 collapse CX。route23 与 route23b 的 stock/recovery 日志读取及各自候选恢复均已在授权下完成；route23b 于 11:39:55 恢复 `dbce9eb7…`，之后 B 槽仍为 fastboot、unbootable=no、successful=no。known-good `40d176a7…` 尚未在本轮恢复；如需恢复它或启动下一阶段，仍须单独授权。

### 4.7.33 stage24：PDC/RSC/AO 只读前置审计（2026-12-11，离线）

route23b 之后不直接释放 CM3、不写 HFI INIT。新增独立 `yudi-gpuclk=24`，只复用既有 CX vote/enable/collapse 和只读 clock screen，不执行 stage21–23 的 SMMU context、固件装载、HFI/log backing 或 prepare。若 GCC 映射、clock screen 回调或七项前置时钟检查失败，则不映射/读取 PDC、RSCC 和 GMU；本阶段不额外打开 AHB vote，不发 ICC 带宽请求、AOP mailbox、PDC/RSC ucode、CM3 release 或 HFI 操作。结束后释放临时 MMIO mapping，并走普通 CX collapse；它不保留 stage21–23 资源。

stock 顺序已从固定提交 `202c7eaa479bdee197467e5e9c044a0d07234bf6` 复核：`gen7_gmu_device_start()` 先写 `CM3_SYSRESET=0` 并等待 `FW_INIT_RESULT` bit8，随后才调用 `gen7_load_rsc_ucode()`、`gen7_load_pdc_ucode()`，`gen7_gmu_hfi_start()` 最后写 `HFI_CTRL_INIT=1`。因此，“PDC/RSC ucode 尚未装载”不是释放 CM3 前必须满足的条件；即使观察到未加载签名，也不能据此推断 CM3 release 必然失败或必然安全。stage24 的所有 match 都只是现场描述，`ready_for_cm3` 和 `ready_for_hfi` 永远为 0。

固定 33 项只读表为：

- PDC `0x0b290000+0x10000`：`SEQ_START=0x1148`、`ENABLE=0x1140`，字节偏移 `0x4520/0x4500`。
- GPU RSCC `0x03d50000+0x10000`：status0、PDC slave/start/match、三组 hidden TCS addr/data、override/seq busy、5 个 sequencer word 和 TCS0–9 status。RSC dword 直接乘 4；hidden TCS 的 addr/data 以 `RSC_CMD_OFFSET=2` 交替。
- 主 GMU KGSL region `0x03d68000+0x37000`：`RSCC_CONTROL_REQ/ACK=0x23b07/0x23b08`、`AO_SPARE_CNTL=0x23b16`。这里虽然名为 AO，仍使用主 GMU region bias `0x1a000`，字节偏移为 `0x26c1c/0x26c20/0x26c58`；独立 `gmu_ao_blk_dec0=0x03d40000+0x10000` 的全局 dword 范围是 `0x10000–0x13fff`，本轮不映射、不读取它。

`pdc_stock_match` 要求 `SEQ_START=0` 且 `ENABLE=0x80000001`；`rsc_config_match` 要求 status0 bit24、slave=1、hidden TCS 0/1 全零、TCS2 data=`0x80000000`、override=0、PDC start/match=`0x4520/0x4510/0x4514`；`rsc_ucode_match` 要求五个固定 sequencer word 完全相等。任一组成项读取失败或值不符，对应 match 即清零；其余条目仍继续读取并记录 valid/failed mask。`direct_aop_mailbox_accessed=0` 仅指本审计没有直接 AOP mailbox 调用，**不排除既有 common CX/RSC power-up 路径的下游 AOP/RPMh 行为**；`icc_voted=0` 仅指本阶段没有新增 ICC 投票。

验证：新增主机测试逐项锁定全部 33 个名称、窗口和偏移、三个物理基址/窗口大小，并对 PDC 2 项、RSC config 12 项、ucode 5 项共 19 个组成项分别注入读取失败和值错误，确认三类 match 均失败关闭。完整 host ASan/UBSan、clock Python 29/29、clock-sequence 9、FDT 5（1 skipped）、preflight 7、yudi-log 3、AArch64 freestanding 编译和归档构建通过；独立只读审查核对 33/33 地址，未发现 blocker/major。`JOBS=16 scripts/dev/build-all.sh all` 已完成且 kernel 错误行 0，唯一参数为 `yudi-gpuclk=24`，kernel=`ff159bc36fe811bb4e519cc4c3cf5d00a1cd149f2ef29a2c662792f4fbf53693`、payload=`842bc2f8fb83dc4b3093a70a1e02f47f4511ca4f5d79777bebc4cb680819d719`、vendor_boot=`ab99fe41ae526c866fef856aa942028d6af0c90cee21340734cb9eb1c8bb5025`、实际链接归档=`149b1111edb2d802521e0fc9ee31be4a50d19f7f964a44c5f128c4c52cf4b4a6`。FAT 提取 kernel 与 kernel.macho 一致，vendor_boot v4 `0x1000` 处 64 MiB ramdisk 与 payload 逐字节一致，stage24 反汇编未调用 prepare/load/start/HFI；构建后已恢复 board 哈希 `6ca36428…` 和 `.config` 哈希 `02f41f75…`。候选与 seal 位于 `build/yudi-gpu-clock-probe/candidate-route24/`。2026-12-11 13:23 在用户明确授权后完成一次 route24 `vendor_boot_b` 刷写和一次 `fastboot boot`；随后单独授权只读日志流程，stock B 启动 recovery 并成功读取 session `35EADCCF-F0C1-4899-AAF8-0C836B01F6C1` / sequence 172。唯一 boot-args 为 `yudi-gpuclk=24`，无检测到的流丢失/overflow，panic=none。clock screen rc=0/missing=0，三个窗口均映射成功，**33/33 读取有效、failures=0、summary/stage/probe rc=0**，未发生本路径可见的读取挂死。实际值：PDC seq=0、enable=`00000101`；RSC start/match=`4520/4510/4514`、slave=1，hidden cmd0/1/2 addr/data 分别为 `82204514/0`、`82204510/0`、`82204520/0`，status0/override/busy 均为 0，五个 seq word 全 0，TCS0–9 status 均为 1；GMU req/ack/spare 均为 0。三个 stock match 均为 0，但 ready 标志保持 0。上述只证明此精确路径的 XNU 启动与 CPU/MMIO 可读，不证明这些值是必需状态、PDC/RSC 全局未配置，或 CM3/HFI/ICC/AOP/SMMU/DMA 已就绪。日志读完后未重启、未恢复；设备停在 recovery，B 最后写入的是 stock `fce671b5…`，route24 和 known-good 均未恢复。

### 4.7.34 CM3 release 的 DDR/新鲜状态门控（2026-12-11，离线）

route24 之后没有直接生成上机 release 候选。stock 固定提交的首启顺序是先建立最小 DDR 带宽，再释放 CM3、等待 FW_INIT，之后才装载 PDC/RSC uCode 并启动 HFI。yudi FDT 的 `initial_pwrlevel=11`、该档 `bus_min=1`，DDR 表下标 1 为 `781250` KB/s；FDT 测试现已显式锁定这条推导以及 GPU 的四个 interconnect 单元格 `<0x49 0x15 0x46 0x200>`。这些只是 Linux ICC 路径的输入和请求值，**不是已经发出的 RPMh/BCM 投票，也不是 DDR 实际带宽证明**。当前 XNU 树没有可复用的 ICC/RPMh provider，不能用 command-db 解析、PDC/RSC MMIO 可读或一个布尔 `icc_ready=1` 代替真实 commit。

`yudi_gmu_start()` 的离线接口因此改为必须显式传入 `ddr_ib_kbps`，并在唯一 `CM3_SYSRESET=0` 写之前完成三项 fresh-read：`SYSRESET=1`、`FW_INIT_RESULT=0`、`HFI_CTRL_INIT=0`。随后调用新增的 `ddr_commit` ops；只有平台同步返回 0 才能释放。预读或 commit 失败不写 CM3，release/barrier/poll 失败按既有策略 poison 并保留资源，不额外把 CM3 写回 reset。轮询上限固定为 1000 次、每次 100 µs，对齐 stock 100 ms 超时；函数仍不写 `HFI_CTRL_INIT`，也不负责 PDC/RSC uCode、AOP、ICC 清票或 HFI 命令。`prepare` 不要求 DDR 回调，route23b 的已验证 prepare 路径不变。

测试先以缺少新接口的编译失败进入 RED，再覆盖零/超大 poll、NULL `ddr_commit`、commit 错误、三种非零 fresh 状态、三种预读 I/O 故障的准确寄存器归因、release 写失败、barrier 失败、1000 次超时、100 µs 间隔、非默认带宽透传，以及成功路径仅一次 release 且 HFI INIT 保持 0。全部 22 组主机 ASan/UBSan、生产对象 AArch64 交叉编译、clock Python 29/29、FDT 5（1 skipped）通过；独立审查未发现 blocker/major，指出的预读归因和测试缺口已修复并复测。

**当时没有把该接口接入 `YudiGpuClockProbe.cpp`，也没有声称 `ddr_commit` 已有真机实现。** §4.7.35 随后加入了独立的只读 ICC stage25，但仍未接入真实 `ddr_commit` 或允许 CM3 release。下一步必须先单独设计并验证共享 voter 聚合、同步完成证据及 HFI 后的清票责任；在此之前不得绕过该门控释放 CM3。设备于 2026-12-11 14:38 按用户要求回到 fastboot，B 最后写入 stock `fce671b5…`，route24 与 known-good `40d176a7…` 均未恢复。

### 4.7.35 stage25：ICC path/BCM/provider/RSC 只读探针与批量 AMC 原语（2026-12-11，离线）

按用户要求把 ICC 层加入探针。FDT 四格 `<0x49 21 0x46 512>` 是一条 `gpu_icc_path`：`gem_noc` 的 `MASTER_GFX3D=21` 到 `mc_virt` 的 `SLAVE_EBI1=512`，不是两条 path。waipio 固定拓扑中，`qnm_gpu=2×32` 链接 `qns_llcc`/CNOC，但 `qnm_gpu` 本身不关联本阶段三个 BCM；`qns_llcc=4×16` 关联 SH0，`ebi=4×4` 关联 MC0/ACV。`mc_virt` 在 stock FDT 中是无 `reg` 的虚拟 provider，因此没有虚构 MMIO 基址。

stage25 使用独立 `yudi-gpuclk=25`，在共同 CX vote/enable 之前直接分发，不运行 stage21–24。它只读映射 command-db `0x80860000+0x20000`、apps RSC DRV2 `0x17a20000+0x10000`、gem_noc `0x19100000+0xbb800` 以及 GPUCC/GCC；复用七项只读 clock screen，只有 `missing=0` 才读 GPU QoS MAINCTL `0x20008/0x60008`。RSC TCS0–2 仅作为候选 ACTIVE 槽，记录 control/status/enabled/wait/IRQ 和最多 16 组 MSGID/ADDR/DATA/STATUS；未解析完整 `qcom,tcs-config`，残留命令一律标为 stale/active unknown，不当作当前共享 vote。

根据保存的真机 command-db aux，GPU 默认 `AB=0 / IB=781250 KB/s` 的单客户端贡献为 **SH0 Y=744、MC0 Y=976、ACV Y=8**。计算沿用 Linux 的 `bcm_div`、节点 geometry、`vote_scale=1000`、unit/width 归一化和 ACV `enable_mask=8`。这些值不是最终共享 BCM 聚合，也不是硬件当前 vote。命令编码支持 commit/valid、14 位字段和 **clamp 到 `0x3fff`**；全零但 commit 的命令仍保留 COMMIT 位。

同时实现 `yudi_icc_send_batch()`：调用方必须提供已聚合的完整命令列表，函数检查 TCS idle，按命令下标写 MSGID/ADDR/DATA 和 wait/enable 位图，只触发一次，要求每个命令 COMPLETE 且 TCS STATUS 非零，超时为 stock RPMh 的 100000×100 µs（10 s）。失败保留现场、不重试/清理；成功才清本 TCS 的 enable/wait/IRQ/control。**该函数没有被 stage25 或 `ddr_commit` 调用，也不是 ICC provider。** 当前没有其他 HLOS 客户端的 sum/max_peak、keepalive 和共享 voter 状态，直接提交 GPU 贡献的绝对值可能覆盖显示等请求，因此 `absolute_commit_allowed=0`、真实 `ddr_commit` 仍未实现，CM3 release 门控保持关闭。

验证：24 组主机 ASan/UBSan、clock Python 30/30、FDT 5（1 skipped）、clock-sequence 9、yudi-log 3、preflight 7 及 arm64 编译通过；独立审查未发现只读 stage25 的 blocker/major，指出的 vote 截断、idle 清场和超时断言问题已修复并复测。完整 `build-all.sh all` rc=0、kernel errors=0；kernel=`5a3b1de277bffb3ce4ab12754a72bbbff80c9e02ffbb0d5525aa85aa5650c8c0`、payload=`35d3e9fd68e161769c5b27c18c523d58a4019a8a397436039bca33793e708235`、vendor_boot=`23324f74909a5f5d311593a841d478ca3575215f75d5381e14e0497ccba2c1bd`、实际链接归档=`d73aa715a7f537057ae4d986722f95d888e300c46ce21b6b327f6bf273444a2f`。payload 内 kernel 与 kernel.macho 一致，vendor ramdisk 与 64 MiB payload 一致，唯一实际 kernel args 为 `yudi-gpuclk=25`；构建后 board/config 已恢复。候选和 seal 位于 `build/yudi-gpu-clock-probe/candidate-route25/`，封存时 `hardware_tested=false`，随后真机结果见下一小节。

#### route25 真机结果（2026-12-11 19:20–19:31，单独授权刷写/引导与读日志）

route25 完成一次 B 槽刷写和一次 `fastboot boot`，随后在单独授权下刷 stock B、启动 rooted recovery 并读取新 session `F9E6287A-867F-4CE8-942A-2B96DA306796` / sequence 158。唯一 boot-arg 为 `yudi-gpuclk=25`，主流 CRC OK，ring_overruns/dropped/overflow=0，panic=none；early snapshot 另有 CRC mismatch，引用以主流和原始证据为准。设备继续启动到用户态，未发现由本探针导致的 panic。

实际结果是**部分成功、审计失败**：`cmd_db/rsc/gem_noc/gcc/gpucc` 五个映射均为 1，`db_rc=0`；`clock screen rc=0 missing=00000047`，因此 `qos_readable=0`，没有读取 QoS。SH0 是首个绑定项，`bind=-1` 后循环立即停止，MC0/ACV 尚未尝试，`vote=-1`。日志随后打印的 `unit=0 width=0 vcd=0` 和全零 contribution 来自未绑定的初始化结构，**不是真机 command-db 值**，不能据此修改 unit/width 或推断 BCM 未配置。apps TCS0–2 均为 control=0/status=1/enabled=0/wait=0/irq_status=0，没有已使能命令或 CMD 记录输出；这只描述快照，不证明其他 DRV/TCS 或共享 voter 空闲。最终 `probe rc=0x5`，没有 RPMh 写、DDR commit、CM3 release 或 HFI INIT。

历史 session `88C492BC` 已在同一 command-db 基址成功查到 slave5 的 SH0/MC0/ACV，地址分别为 `0x50004/0x50000/0x50058`，并读出本文使用的 8 字节 aux。因此本次失败不能简单归因于固定地址错误或资源历来不存在；究竟是 lookup 返回、名称/地址/aux 校验还是 unit 检查失败，需要 route25b 逐项记录精确 rc 和原始 entry。下一轮应只增强只读诊断并修正“未绑定零值看似观测”的日志，不提交 BCM、不打开 QoS 写、不释放 CM3。日志读取后设备留在 recovery，B 最后写入 stock `fce671b5…`；route25、route24 和 known-good 均未恢复，任何恢复需明确目标和授权。

#### route25b：lookup 名称回填修复与逐项诊断（2026-12-11，离线）

独立审查定位到 route25 `bind=-1` 的软件根因：`yudi_cmd_db_lookup()` 成功时只回填 slave/address/version/aux，**没有回填 `entry.name`**；`yudi_icc_bind_entry()` 却先比较名称，因此真实 lookup 成功后会读取未初始化名称并失败。该问题已由 `test_yudi_cmd_db.c` 的名称断言复现 RED，并在 lookup 成功路径按 resource 枚举相同方式拷贝最多 8 字节名称、NUL 终止后转绿。新增合成 command-db 的 lookup→bind→vote 端到端测试，避免只验证手工 entry。

同时，route25b 对 SH0/MC0/ACV 全部执行 `yudi_icc_bind_one()`，分别记录 lookup/bind rc、slave、实际地址、aux 长度、名称原始四字节和匹配位；`valid=0` 时清空并不再打印 unit/width/vcd/vote/data，失败 rebind 也会清除旧有效值。`path_init` 初始化 `valid=0`，db_init 失败显式记录未执行绑定。QoS 仍受 `missing=0x47` 门控，不打开 CX；没有 RPMh/BCM 写、共享 vote 提交、DDR commit、CM3 release 或 HFI 动作。

24 组主机测试、clock Python 30/30、FDT 5（1 skipped）、clock-sequence 9 和完整构建通过。route25b：kernel=`24242e8d2869b134901fd106f0a89d9aff324d81f25722ee0c587fac08cefe17`、payload=`d95fe6150231a085c063a5847d8cbd744dd1f4b0c8b77d06805ed5cd68ebfe66`、vendor_boot=`6f0d52b62bf9b644be12685185aaa18e4741263ec9c60e1036c5fd21034a986c`、实际链接归档=`dfd60c06718435c6a27890806bf0856eb9f3b4a68dbaf4eba499f0da4d6c7463`。候选位于 `build/yudi-gpu-clock-probe/candidate-route25b/`，封存时 `hardware_tested=false`；真机结果见下一小节。

#### route25b 真机验证：3/3 BCM 绑定与贡献计算通过（2026-12-11 20:05–20:13）

route25b 经明确授权完成一次 B 刷写和一次 `fastboot boot`，随后单独授权读取日志：stock B 刷写、recovery 启动和 root ADB 均成功。新 session `4D2E76E7-21A7-42DC-B405-858438A806F3` / sequence 91，唯一 `yudi-gpuclk=25`，主流与 early snapshot CRC 均 OK，ring_overruns/dropped/overflow=0，panic=none。

`db_rc=0`，SH0/MC0/ACV 三项均 `lookup_rc=0 bind_rc=0`，slave=5，名称/地址/aux 匹配、`valid=1`；`bound=3/3 vote=0`、`probe rc=0`。实测 aux 与历史保存值一致，计算结果为 SH0 `unit4200000/width64/vcd1/Y744`、MC0 `3200000/16/0/Y976`、ACV `1/1/11/enable_mask8/Y8`。日志中的 `data=600002e8/600003d0/60000008` 仅为带演示 COMMIT 位的编码，**没有写入 TCS/RPMh**。

QoS 仍因 `missing=0x47` 未读取；TCS0–2 为 control0/status1/enabled0/wait0/irq0。没有 RPMh 写、DDR commit、CM3 release 或 HFI INIT。该结果证明 command-db 查找/名称修复、三项拓扑/aux 解码和 GPU 单客户端贡献计算在此启动路径上有效，**不证明共享 voter 聚合、真实 BCM 提交/完成、QoS 状态、DDR 带宽、SMMU/DMA、CM3 或 HFI**。

设备读完后留在 recovery，B 最后写入 stock `fce671b5…`；未恢复 route25b、route24 或 known-good。证据位于 `logs/yudi-log-4D2E76E7/`，route25b seal 已更新为仅上述范围的 `hardware_tested=true`。

#### route26：共享 voter 聚合前置与全 TCS 历史审计（2026-12-11，离线）

route25b 只验证 GPU 单客户端贡献，不等于共享聚合或真实提交。Linux 的完整聚合还依赖所有 HLOS/display 客户端的 AB sum、IB max、节点 geometry、boot initial floor、keepalive 和 ACV enable mask；command-db 本身不提供这些运行时状态，因此 XNU 目前不能重建“最终应写的绝对值”。

apps RSC 的 `qcom,tcs-config=<2 3,0 2,1 2,3 0,4 1>` 按 stock 源码的 `(type,count)` 和 DT 顺序分配：**ACTIVE3 at0–2、SLEEP2 at3–4、WAKE2 at5–6、CONTROL0、FAST_PATH1 at7**。此前把 TCS0–2 称为 SLEEP 是错误的，route25 的 idle 观测本身不变。DRV2 的 `DRV_PRNT_CHLD_CONFIG@0x0c` 提供 max_tcs/NCPT，route26 会先解析并校验，失败则不读 TCS。

新增独立 `yudi-gpuclk=26`，只读映射 `0x17a20000+0x10000`，枚举最多 8 个 TCS、每 TCS 16 个命令槽，记录 control/status/enabled/wait/IRQ、msgid/addr/data/status 和 BCM COMMIT/valid/X/Y。所有残留均标记 `history_unknown=1`，`aggregate_from_history=0`、`echo_eligible=0`；不调用 send_batch、不触发/清理/IRQ-clear，也不访问 CM3/HFI。聚合主机测试覆盖非零 AB 求和、IB 最大、keepalive、ACV、VCD 末条 COMMIT、TCS 配置和 TCS7/cmd15 边界。

25 组主机测试、clock Python 31/31、arm64 归档和完整构建通过；独立审查发现的缺失 RSC 常量与测试语义问题已修复。route26：kernel=`22f5ae76827c23b4dd432e34312a726c9aadeb393ba6e8be8b161260947a1855`、payload=`08db43cf4557930e2e737df5fd5cf44998f29f70fc0195728f5e26ff69173b56`、vendor_boot=`7fddb2edf9919fa837fdb88d9516156d97018d3540ac66d73c360b7e8ca622f9`、实际链接归档=`390bcd01f6282e05ec491d4dcb10ee84c5731104c6056bf233fc952a103f1e1c`。候选在 `build/yudi-gpu-clock-probe/candidate-route26/`，`hardware_tested=false`，未刷写/引导。

**真实 echo/提交仍未获准或实现。** XNU GPU 与键盘模块都会使用同一 apps RSC，当前没有统一锁、新鲜度/所有权证明、完整 VCD 批次或“回送不改变带宽”的证明。route26 上机读取历史后，只有找到可信完整 BCM 批次并解决这些前置，才另行设计最小 no-change echo 和请求单独写授权；不得把 GPU 贡献或残留单条命令直接当共享 vote 提交。

#### route26 真机结果：DRV 位移错误使 TCS 审计未执行（2026-12-11 21:26–21:48）

经逐次授权，设备从 recovery 回 fastboot，仅刷写一次 route26 `vendor_boot_b` 并单次 `fastboot boot`；用户手动复位回 fastboot 后，又授权执行日志回读。为读日志，stock `fce671b5…` 被写入 B，随后重启回 fastboot并启动 recovery `6ff06bbc…`；root ADB 与 `unixnu=sda36` 均确认。未恢复其他候选，未进行 `set_active`、data-reset、A 槽或其他分区写，设备留在 recovery。

新 session `F1B6B468-FD51-41FC-9C75-B7B33D173270` / sequence 119，唯一 `yudi-gpuclk=26`，主流及 early snapshot CRC 均 OK，`ring_overruns/dropped/overflow=0`，panic=none。stage26 实际运行，但只输出：

```text
rsc26 hw_config=800c8104 cfg_rc=-1 max_tcs=3 ncpt=16 total=0 active=3@0 ...
rsc26 summary records=0 bcm=0 failures=0 ...
probe rc=0x5
```

根因是 `yudi_icc_rsc_config_parse()` 将每 DRV 的 TCS 字段位移写成 `6 * drv_id + 6`；固定 stock `rpmh-rsc.c` 的 `DRV_NUM_TCS_SHIFT=6`，实际为 `6 * drv_id`。DRV2 应使用 `>>12`，所以 `0x800c8104` 的正确 `max_tcs=8`，而 route26 错用 `>>18` 得到 3，因 DT 总数 8 超过上限而返回 `-1`。`ncpt=(>>27)&0x1f=16` 正确。主机测试也把错误的 `>>18` 固化成期望值，因此离线测试未能发现该 stock 语义错误。

由于 `cfg_rc != 0` 时 `limit=0`，**本次没有读取任何 TCS/CMD 历史，`records=0` 不表示 8 个 TCS 为空，也不产生 aggregate/echo 可行性结论**。`failures=0` 仅表示没有尝试后的读取失败。没有 RPMh/BCM 写、trigger、cleanup、IRQ clear、DDR commit、CM3 release 或 HFI INIT。route26 镜像保留为“已上机但审计被门控中止”的失败尝试，不应把其 seal 的 `hardware_tested=true` 扩大解释为全 TCS 验证。证据：`logs/yudi-log-F1B6B468/` 与 `logs/device-20261211-stage26-route26/`。

#### route26b 离线修正与重新封存（2026-12-11 22:00–22:30）

stock FDT 进一步确认 `rsc@17a00000` 的 `reg-names="drv-0"..."drv-3"`、`qcom,drv-id=2`，且 `drv-2` 对应 `0x17a20000`，所以 route26 的 DRV 身份和窗口没有选错；错误仅是 max_tcs 字段索引多加了一项。新增 `0x800c8104 → max_tcs=8/total=8/ncpt=16` 的 DRV2 完整解析测试，以及独立合成 DRV0–3 字段 `{4,5,8,3}` 的位移矩阵。旧实现下真机值断言和四个 DRV 向量均按预期失败，修复为 `6 * drv_id` 后全部通过。

独立审查未发现 blocker/major，确认 TCS7/cmd15 在窗口内、`io.write` 未安装、cfg 失败不读，且 stage26 在 CX 上电前直接分发。其 minor 发现是失败汇总仍可能被误读为“零记录、零失败”；因此新增契约回归，并将汇总改为 `scan=skipped|partial|done tcs_read=N records=... failures=...`，不改变读取范围或门控。

完整主机 ASan/UBSan、arm64、clock 31/31、sequence 9/9、preflight 7/7、FDT、firmware、PLL、power、diag、SMMU、log 和双系统 17/17 等相关套件通过。`build-all.sh all` rc0、kernel errors=0。route26b：kernel=`4f9bc33b1abf79a3db3b5bdcf03cb83ad06dedf4d86e51b5b09b9279c2e059a0`、payload=`3be382335af1cb93401f61fa55a98b65886ed7c28d578f607521a8777f43012a`、vendor_boot=`e390a4828e5693b752a7ef9aac05fb486cbf8d0af3613bdba24e6edf1a949dee`、实际链接归档=`67f6626d86fc423177354e8dee17abf1600aae0212df0462296d23378ae380ca`。payload 中提取的 kernel 与构建产物一致，两个启动入口均只有一个 `yudi-gpuclk=26`，vendor ramdisk 与 payload 字节相同；board/config 已恢复 `6ca36428…`/`02f41f75…`。

候选位于 `build/yudi-gpu-clock-probe/candidate-route26b/`。封存后经单独授权，设备已于 22:35 从 recovery 回 fastboot，并在 22:36:08 完成一次 route26b `vendor_boot_b` 刷写（OKAY/rc0）；刷后 product=yudi、current-slot=b、unbootable=no、successful=no。

#### route26b 真机结果：全 TCS 只读审计成功（2026-12-11 22:39–22:49）

经单独授权，22:39:42 单次 `fastboot boot` 成功返回；观察 150 秒无 adb/fastboot 枚举，这不是 panic 证据。用户手动复位到 fastboot 后，为读日志仅将 stock `fce671b5…` 刷入 B，重启回 fastboot并启动 recovery `6ff06bbc…`；root ADB 与 `unixnu=sda36` 均确认。未恢复其他候选或执行 `set_active`、data-reset、A 槽/其他分区写，设备留在 recovery。

新 session `894B5342-16E0-4F18-AFE7-21AC89D6B114` / sequence 149，唯一 `yudi-gpuclk=26`，主流与 early CRC 均 OK，`ring_overruns/dropped/overflow=0`，panic=none。stage26 与 probe 均成功：

```text
hw_config=800c8104 cfg_rc=0 max_tcs=8 ncpt=16 total=8
scan=done tcs_read=8 records=16 bcm=16 failures=0
probe rc=0x0
```

TCS0–7 均为 control0/status1/enabled0/wait0/irq0。16 条非零 CMD 字全部位于 **TCS0 slot0–15**，TCS1–7 没有非零记录；所有记录 `CMD_STATUS=0`、`enabled=0`，其中 10 条 COMMIT、12 条 VALID。地址覆盖 MC0/SH0 及其他 BCM/资源槽，包括此前关注的 `0x50000`、`0x50004`、`0x50058`，但同时存在其他地址和重复项。

这些字只能作为**该次读取时的保留寄存器历史**：没有所有权、新鲜度时间戳或完成证据，也没有证明 slot0–15 属于同一次完整 VCD 提交，更不能把其中的 X/Y 当作 GPU 或全系统当前聚合 vote。因此 `aggregate_from_history=0`、`echo_eligible=0` 不变；没有 RPMh/BCM 写、trigger、cleanup、IRQ clear、DDR commit、CM3 release 或 HFI INIT。证据为 `logs/yudi-log-894B5342/` 与 `logs/device-20261211-stage26-route26b/`。

#### route27-offline：历史批次证据解码（2026-12-11，无镜像/设备操作）

按批准的 A 方案新增 `scripts/analyze-yudi-rsc-history.py` 与 `scripts/test-analyze-yudi-rsc-history.py`。工具只读取 route26b 文本、已保存的 command-db 目录和部分 aux JSON，不访问设备、不生成可发送命令。8 项测试覆盖正常 VCD 必要条件、VCD 末条 COMMIT、重复资源、COMMIT 响应位、缺 aux、未知地址、跨 TCS/空洞、解码矛盾与非新鲜度证明；实现前因文件不存在形成 RED，后续分类/断言问题已修正。

16 个地址全部由 `7EDD8F5B` 目录命名：TCS0 slot0–15 依次为 MC0、SH1、SH0、SN2、SN0、CN0、ACV、SN1、SN0、MM1、MM0、CN0、CE0、QUP2、QUP1、QUP0。已有 SH0/MC0/ACV/CN0 的 aux/VCD，缺其余 **CE0、MM0、MM1、QUP0/1/2、SH1、SN0/1/2** 共 10 项，因此完整 VCD 分组仍为 `unknown`。

固定 `202c7eaa` 的 `bcm-voter.c` 表明：单次 commit 只把本轮更新的 BCM 加入 `commit_list`，每个 BCM 至多一次，按 VCD 排序，在每个 VCD 末条生成 COMMIT；同一 bucket 的 VCD 末条共享 `tcs_wait` 选择。route26b 中 **SN0 与 CN0 各重复**，且 COMMIT 命令的 MSGID response-request 位同时存在 0/1，故可否定“这 16 个保留字构成同一个 apps HLOS voter 的单次 `commit_list`”这一严格假设。FDT 确认 apps RSC 只有 voter phandle `0xa8`；display voter `0xa9` 属于独立 `disp_rsc@af20000`，不在该窗口，结论不跨 voter/RSC。

跨 TCS 或槽位空洞不单独否定批次，因为 `rpmh_write_batch` 可拆分请求并跨 TCS；本数据只有 TCS0 连续 slot0–15，没有这些警告。即使未来 VCD 必要条件通过，也仍不能证明共同提交代次、owner、新鲜度或 no-change 聚合。独立只读复核未发现 blocker/major。

产物：`logs/yudi-rsc-history-route27/history-analysis.json` 与 `report.md`。若后续选择 B（只读补证），最小 aux 集合就是上述 10 项；时间序列只能观察复用/变化，仍不能单独提供 owner/代次。统一客户端请求账本、AB sum/IB max、boot floor/keepalive 与 RSC 锁属于 C，尚未实现，也不构成 echo 授权。

#### route28：10 项 aux 与 ACTIVE TCS 时间序列候选（2026-12-11，离线封存）

用户批准方案 B 后新增独立 `yudi-gpuclk=28`；27 保留为离线分析编号，显式拒绝上机。stage28 在 CX 上电和其他 stage 初始化之前，只映射 command-db 与 apps RSC DRV2：逐项 lookup/decode `CE0/MM0/MM1/QUP0/QUP1/QUP2/SH1/SN0/SN1/SN2`，打印 lookup/decode/slave/address/len/unit/width/vcd/reserved/raw。已有 SH0/MC0/ACV/CN0 不重复查询。`YudiIccBcmAux` 保留 `width=0` 原始语义，只有 GPU 路径绑定才归一化为 1。

TCS 部分固定只读 ACTIVE0–2，共 12 轮、间隔 100 ms、每轮 16 个 slot。首轮打印非零 CMD 和 TCS state，后续只打印变化的 CMD/state；`cmd_changes` 比较 MSGID/ADDR/DATA/STATUS/enabled 位，`control_changes` 比较 control/status/wait/irq，避免把“CMD 无变化”误写成整个 TCS 无变化。没有 write 回调、send/trigger/cleanup、IRQ clear、TCS 复用、CM3/HFI 或 CX 操作。

新增 aux 解码和变化检测测试先因 API 缺失 RED，随后通过；clock 32/32、route27 分析器 9/9、完整 ASan/UBSan+arm64、sequence/preflight/log/dual/FDT 等回归通过。独立审查无 blocker/major；其指出的 control 变化统计 minor 已补齐。`build-all.sh all` rc0、kernel errors=0。

route28：kernel=`edc5cfcb32a25074c4d5972f6dc316e65f7e9bffa8ba885f8df37c1bd72397d1`、payload=`96c4e907ddf5b9c01aba8f575e224484d7209455cab0bfc6e134b42fed367c32`、vendor_boot=`db13ca342314516b061679816411995bab6e87736eb7f6768d0522218dd18536`、实际链接归档=`6fcf9fab4f7467b6e3ca7bdbf509bde1821d6f96cf4332239595d3e9ccfa9a8d`。payload 内 kernel、两个唯一 `gpuclk=28` 参数和 vendor ramdisk 均核验一致；board/config 恢复 `6ca36428…`/`02f41f75…`。候选在 `build/yudi-gpu-clock-probe/candidate-route28/`，`hardware_tested=false`，未刷写/引导/读日志。

预期真机若 command-db/RSC 持续可读，则 aux `ok=10/10`、12 轮 `failures=0`。即使 `cmd_changes=0/control_changes=0`，也只表示这约 1.1 秒采样窗口内被比较字未变，不证明采样间静止、owner、新鲜度、完整 VCD、共享聚合或 no-change echo 安全。

#### route28 离线补证与共享 voter 模型（2026-12-12，无镜像重建/设备操作）

route27 分析器扩展为 16 项测试：支持 route28 `rsc28 aux[...]` 的同行及独立时间戳续行 raw hex、失败/截断行、raw 字段一致性、与 command-db 目录的名称/slave/address/length 交叉校验、冲突拒绝、来源记录及合并 `aux-values-merged.json`。`--route28-log` 同时汇总 12 轮 sample/state/change/read-failure；sample0 仅为非零 CMD 基线，后续只含变化，故 `complete_tcs_snapshots=false`，不把增量当完整 `commit_list`。会话 UUID 只能通过相邻 `cycle.json` 比较，缺失时为 `unknown`；命令-db 几何来源不等于同一会话的当前 vote 或代次。route26b 严格分类仍只接受 route26 历史记录，重新生成的结论保持 `rejected: duplicate_resource,mixed_commit_response`、`vcd_check=unknown`、缺同样 10 项 aux。

FDT 可证明 11 个 ICC provider 引用 BCM voter：8 个只引用 apps `0xa8`，`mc_virt`、`mmss_noc`、`gem_noc` 同时引用 apps `0xa8` 和 display `0xa9`；display voter 属于独立 `rsc@af20000`，不并入 apps 的客户端求和。GPU 仍为单 path `<gem_noc 21, mc_virt 512>`；`qns_llcc=4×16→SH0`、`ebi=4×4→MC0/ACV` 来自此前固定 `waipio.c` 拓扑核对，不是 DTS 直接给出的 geometry。键盘探针的 `0x17a20000` 流量是 LDO12/LDO13 RPMh regulator，不是 BCM AB/IB 客户端；因此目前不存在可声称的“GPU/键盘 BCM 共享锁”，未来仍需统一 RSC/voter 事务锁并协调 regulator TCS 使用。

新增纯离线 `scripts/yudi-gpu/yudi_voter_model.[ch]` 与 14 组主机测试。模型保存显式客户端/node 请求及 per-client generation，重复当前代次为替换、旧代次拒绝；每次从账本重建 AB sum、IB max、perf tag 和 init floor，再按 BCM 关联节点分别换算并取 max，保留 `bcm_div` 的小值非零、width0→1、unit/1000、ACV enable/perf mask、14-bit clamp 与 keepalive 语义。`touch_node` 对应 `qcom_icc_pre_aggregate()` 的本轮 commit_list；`ws_queued` 跨重算保留 WAKE/SLEEP 差异项，相等才移除。重算失败不发布半代 votes、清空本轮 touched；请求账本可更新，但已发布 votes 保留上一完整代次。模型私有 scratch 无文件级实例状态，分母使用 u64，FULL/overflow/stale/input 均有负例。GPU 测试向量仍为 SH0 Y744、MC0 Y976、ACV Y8，并按 VCD0/1/11 排序；它们只是已录入单客户端贡献，不是全系统 aggregate。

该模块没有 MMIO、RPMh transport、发送 API 或许可位，`YUDI_VM_SEND_ALLOWED=0`，最多 16 个模板项；当时未实现真实 `commit_idx` 的跨 payload 不拆同 VCD 算法、RSC 完成/超时清理、跨 voter 顺序或 DDR 完成。后续 §4.7.36 已补离线分段/状态机和静态 Waipio 拓扑，但仍不是完整运行时 ICC provider。不得把模板直接发送；init floor、全客户端运行时清单和真实同步 DDR commit 仍缺。

对 `.cache/firmware/yudi-stock/images/` 的本地 boot/recovery/vendor_boot/vendor_dlkm/uefi 等镜像进行了有界 command-db magic+结构扫描，未发现可通过 header/slave/entry/aux 边界校验的 DB；`logs/keyboard-stock/cmd-db.bin` 是 0 字节失败残留。因此 10 项缺失 aux 仍需 route28 真机读取或其他可验证的同版固件证据，不能从目录地址或随机固件字节反推。SMMU/prepare 既有只读审计和失败保留路径已有覆盖，本轮未发现需要修改的新离线 blocker，也未改变其资源保留/CX/CM3 门控。

验证：完整 C 主机 ASan/UBSan 组及 arm64 编译通过；相关 Python 共 8 套 83 项通过（history16、topology4、clock32、sequence9、FDT5 含1跳过、log3、preflight7、SMMU7）。route28 已封存镜像和哈希不变，本轮只新增主机工具/测试与记录，未重新构建或刷写。下一步必须人工授权 route28 的 B 槽刷写、单次 boot、日志回读及单独授权的 stock/recovery 恢复；之后才能闭合 10 项 aux 和采样结果。echo/BCM 写仍额外依赖完整拓扑与在线客户端、统一锁、owner/代次/新鲜度、no-change 证明、真实拆包/完成语义及独立写阶段审查，不能由本模型解锁。

#### route28b：独立审查修复与失败计数口径（2026-12-12，离线封存，无设备操作）

独立复审无 blocker，但提出两个 major：模型把 `vote_scale` 固定为 1000，以及历史分类只按名称信任 aux、不核对记录地址。现已新增 `yudi_vm_add_bcm_scaled()`，允许每个 BCM 显式传入 scale，0 按 stock 默认 1000；旧入口保持兼容。分类器现在要求 aux 的 `address` 出现在该名称的记录地址集合，并校验缺失/非法 `vcd/address/aux_hex` 与 raw unit/width/vcd；任何一项不满足都计入 `aux_unknown/aux_invalid`，`vcd_check=unknown`，不会因缺字段崩溃或误通过。`UINT32_MAX` 后回到 0 的 generation 已由回归证明会被拒绝；`run-host-tests.sh` 现在同时执行 clock 与 history Python 套件。复审确认上述修复无新增 blocker/major，其指出的非 16 字符 aux 跳过 raw 校验 minor 也已补测试修复。

最终逐行检查 stage28 时还发现：旧 route28 的 `read_failures` 只有累计变量自增，sample 字段却直接打印累计值，且没有本轮计数；因此该字段恒为 0（总计和返回码仍使用真实累计值）。route28b 改为每轮同时打印 `read_failures=<本轮新增>` 与 `cumulative_read_failures=<累计>`，summary 继续使用累计值。解析器对旧无后缀格式标记 `legacy_cumulative`，新格式标记 `delta_and_cumulative`，不会把旧累计值误读为每轮失败。该修改不增加任何 MMIO 写、发送、清理或设备行为。

route28b：kernel=`648772b595b0f6ea64ff50e5364bdf16586b915c340b565a25f7d645659583f3`、payload=`a3a8c2ef7c97ed718f4f480d3a864525158c3c32b3d743a61a8f7bd7b8c8685c`、vendor_boot=`2f7f37a2ecc37dbbb8c81dee74c161f6220392ac20709b44e666d6d712618ca9`、boot=`dce319bc…`、链接归档=`7a31d27ded8824588419c9bf2f343789da199bf6fb6df76df8b4953fb63eeaff`。payload 提取 kernel 与 kernel.macho 相同，两个启动入口均恰好一个 `yudi-gpuclk=28`，vendor ramdisk 与 payload 逐字节相同；board/config 恢复 `6ca36428…`/`02f41f75…`。候选位于 `build/yudi-gpu-clock-probe/candidate-route28b/`（此句为离线封存时状态；运行后已改为 `hardware_tested=true`，范围见下文）。完整 C/ASan/UBSan/arm64、history18、topology4、clock32、sequence9、FDT5(1 skipped)、log3、preflight7、SMMU7 通过；route27 真实日志重验仍为 `rejected: duplicate_resource,mixed_commit_response`、`vcd_check=unknown`、同样缺 10 项 aux。

**后续如获设备授权，应使用 route28b，不再使用旧 route28 镜像。** 旧候选及哈希原样保留，不刷写、不覆盖。除候选目录变化和计数口径外，人工门控不变：recovery→fastboot、仅一次 `vendor_boot_b` 刷写、单次 `fastboot boot`、至少 150 秒观察、用户手动回 fastboot，以及日志回读所需的 stock B/recovery 启动和任何恢复均需逐项单独授权；“完成离线任务”不构成这些授权。

route28b 设备操作进展：2026-12-12 01:25:06 经明确授权完成一次 `vendor_boot_b` 刷写，OKAY/rc0；01:28:55 经另行授权完成一次 `fastboot boot dce319bc…`，OKAY/rc0。随后 150 秒、每 15 秒一次观察均无 ADB/fastboot 枚举；当时不能据此判断 panic 或启动成功。用户手动回 fastboot 并授权读取本轮日志后，01:34:04 单次刷入 stock B `fce671b5…`、重启 bootloader，01:34:13 单次引导 recovery `6ff06bbc…`；ADB 确认 root、`unixnu=sda36`，01:34:48 完成读取。设备留在 recovery，未恢复 28b、未切槽或写其他分区。

**route28b 硬件只读验证成功（范围受限）**：新 session `B51AF82A-8CE4-472F-8186-8BF9CD2BA343`，sequence 37，唯一 `yudi-gpuclk=28`，stage28/probe rc0。主流未检测到丢失/溢出（overruns/dropped/overflow=0），early snapshot CRC OK；主流是镜像更新、无整环 CRC，header/report 未记录 panic。10/10 aux `lookup/decode_rc=0`：CE0=`7935×8,vcd6,0x5003c`，MM0/MM1=`2350000×64,vcd4`，QUP0/1/2=`20×4,vcd8`，SH1=`4200000×64,vcd1`，SN0/1/2=`530000×16,vcd3`。12 轮 TCS0–2 完成，`nonzero_word_observations=192`，每轮及累计 `read_failures=0`，`cmd_changes/control_changes=0`；`rpmh_writes=0`、`ownership/generation=unknown`。这证明该次启动中的 command-db/RSC MMIO 读取，不证明采样间静止、owner、代次、完整提交、共享 aggregate、RPMh 完成、DDR commit、SMMU/DMA、CM3 或 HFI。

合并此前 SH0/MC0/ACV/CN0 后，14 项 aux 全部通过名称/地址/raw 校验。对 **route26b 旧 16 条保留历史** 的严格单批次检查由 unknown 变为 `fail`：新增 `vcd_order`（slot7）与 `vcd_noncontiguous`（slot7、11），连同 `duplicate_resource`、`mixed_commit_response`，结论仍为 `rejected`。这不是 route28b 发出非法提交，也不确定旧历史的实际 owner、提交次数或代次；本次 aux 来自不同 session，`same_session_aux=false`。输出在 `logs/yudi-rsc-history-route28b/`。分析器现有 19 项测试，报告不再把已完成的 aux 列为下一轮缺失项。echo/BCM 写门仍未解除。

#### 数据完整性更正与“未进入桌面”启动故障（2026-12-12 复核）

不能把上述结果概括为“离线设计所需数据都已取得”。已齐的是**route26 历史实际引用的 14 个 BCM 资源的 `unit/width/VCD/address/raw`**；合并 JSON 的 18 项还包含 `cx/gfx/mx/mxc.lvl` 四个 rail level。`cmd-db-directory.json` 虽枚举 129 个 command-db 条目，但并未保存全部 aux 载荷，且非 BCM 条目不能统一按 8 字节解析。完整 Waipio node→BCM 关联、所有 channels/buswidth/init floor/keepalive/vote_scale 表、运行时全客户端 AB/IB 请求和真实共享 aggregate 仍缺；owner/代次/新鲜度、真实 `commit_idx` 拆包、RSC 完成/超时、跨 voter 顺序、DDR commit、统一 RSC/regulator 锁也都没有由本次日志解决。因此模型仍不是完整拓扑，历史零变化仍不是发送依据。

用户指出本次未进入系统桌面，这个问题必须与探针成功分开记录。当前 session 的 stream 有 **13 次 SpringBoard、8 次 contextstored 退出**，首次 SpringBoard 在 355.620 s，均为 `ns=2 code=0x5 sig=5`；这只是 SIGTRAP 退出，不是异常根因。更靠前的显示路径为：

```text
[280.552058] yudi-display: surface load=0 found=0
```

此后没有 `yudi-display: registered`，当前 session 也没有 `IOMobileFramebufferUserClient` 打开记录。route26b 对照为 262.420 s `found=1`、262.760 s `registered(1)`，随后有 10 次 user-client 记录且无 SpringBoard 退出。历史 222 份含 surface 结果的 early 日志中，`found=0` 仅本次一例。

直接用户态崩溃原因已经从 Data overlay 中提取的真实 `.ips` 确认：FrontBoardServices UUID `81ef9aac-02b7-30f1-8181-bb60a5115835` 与本地反汇编镜像一致。最早 PID 27（launch 14:04:17，uptime 350）及后续 PID 166/219/227/231/234/236/239/242/244/248/249 均在 `-[FBSDisplayMonitor _initWithBookendObserver:transformer:]` 的 image offset `123628` / `0x1e2ec` 触发 `EXC_BREAKPOINT/SIGTRAP`；静态地址 `0x19f3df2ec` 前的断言字符串为 `failed to find the main CADisplay`。contextstored 也在同一 FrontBoardServices 地址退出。因此这不是此前的 `MainScreenScale=0` 断言，也不是后期连续崩溃才产生的次生地址；但“为什么没有 main CADisplay”的完整用户态前置链仍未全部闭环。

显示侧最强线索仍是 surface 就绪晚于固定等待：275.495932 s 的 `yudi-gpuclk: thread start` 后进入 late display 路径，280.552058 s 打印 `found=0`，相隔约 5.06 s，符合一次 5 秒 `waitForMatchingService`；`IOSurfaceRoot::installMemoryRegions()` 到 283.114287 s 才出现，晚约 2.56 s。54 个同时含 class/install/found 时间的成功历史会话中，install 通常紧邻 `found=1`，route26b 的 install 到 `found=1` 也仅约 0.11 s。由此形成“本次 surface 发布/内存区域安装晚于等待窗口，导致显示 provider 未注册，进而缺少 main CADisplay”的优先假设；时间相关和 XNU 等待实现支持该假设，但尚未直接观测到 matching 返回原因或服务注册时刻，不能写成已经真机证实的唯一根因。route26b 也有 KaleidoscopePoster/AegirPoster 崩溃及一次 `No Default FB Surface found`，所以这些并非本届独有。没有内核 panic 记录，也不能凭 stage28 的时间先后排除或确认 GPU 探针影响。

2026-12-12 已实施最小源码修复（当时尚未打包/上机）：`YudiDisplayStartup.h` 将 surface 等待设为默认 15,000 ms、上限 60,000 ms，按 1 秒切片调用同一 matching dictionary，保留最终失败后的 release/清理路径；可用 `yudi-surface-wait-ms` 覆盖，默认不向 board 命令行追加参数。crash exporter 的 once 启动移到 `pendingDisplay` 和 surface 门控之前，并先启动持久日志，使 `found=0` 时也能导出后续报告；线程创建失败不置 one-shot 状态，成功后不重复启动。新增 `test-yudi-display-startup.py` 覆盖超时切片、后续 attempt 成功、总次数/零等待、volatile one-shot 和构建依赖；测试先失败后通过，相关 37 项主机测试及完整 `scripts/yudi-gpu/run-host-tests.sh` 通过，修改后的 `YudiDisplayProbe.cpp` 已用真实 XNU compile record 编译为 arm64 目标文件。完整 display archive 命令因当前源码树缺少既有相邻 `kernel_target.py`/prelink 输入而未在该入口完成，不能宣称整镜像构建或真机桌面已验证。route28b 原候选及哈希保持不变；任何新候选刷写、引导和日志回读仍需逐项单独授权。

**route28c 候选已离线构建（2026-12-12 11:21–11:25 +08:00，`hardware_tested=false`）**：目录 `build/yudi-gpu-clock-probe/candidate-route28c/`。沿用 route28b 的唯一 `yudi-gpuclk=28`，不添加 `yudi-surface-wait-ms`，因此使用编译默认 15 秒；`yudi-crash-log=1` 保留。`build-all.sh all` rc0、kernel error lines 0。kernel `cf87adea…`、payload `3689fbef…`、vendor_boot `0ab59fefba36cc12ec6e1c54fb0df2c735c530bed23d1f8259b88a8543e09ec8`、空 ramdisk boot 仍为 `dce319bc…`；GPU clock archive 与 route28b 字节一致（`7a31d27d…`），display archive 为 `5e9a17b6…`。FAT 提取内核、两个启动条目、947 字节参数、vendor ramdisk、staged source/archive 和 ADT random-seed 差异均已核验；board/.config 已恢复。显示 3 项、clock 32 项、preflight 7 项、dual-system 17 项及完整 GPU host suite 通过。原 route28b vendor_boot `2f7f37a2…` 未覆盖。**当时尚未刷写或引导；后续真机日志结果见下。**

**route28c 真机回读：旧 surface/SpringBoard 故障链已解除到可观测显示层（2026-12-12，session `E9C6BD6E-BB90-45E6-BB02-C75442155F66`，sequence 121）**：经授权单次 B 槽刷写和 boot 后，又按日志回读流程单次刷 stock B、启动 recovery 并读取新 session。主流 291,410 B，无检测丢失/overflow，panic none；stage28 仍为 aux 10/10、read failures 0、probe rc0、无 RPMh 写。`IOSurfaceRoot::installMemoryRegions` 在 88.611218 s，64 ms 后 `surface found=1 wait_ms=15000 attempts=7`；88.935632 s `registered(1)`，89.105101 s `probe=1 attach=1 start=1`。随后 6 条 MFB user-client、8 条增量 frame 和 6 次 perf 记录，最后 381.079 s 为 `frames=66 presented=66 retired=66`。截至最后时间戳，SpringBoard/contextstored/backboardd 退出均为 0，`failed to find the main CADisplay` 为 0。这直接支持“surface 晚于原 5 秒窗口”的假设，并证明新等待与 crash 导出路径按预期执行；随后用户明确确认**这轮可以进入桌面**；Setup 是否全部完成未单独确认。仍有 12 次 `iconservicesagent` SIGSEGV 和 1 次 `No Default FB Surface found`，它们是独立未解决问题，不能宣称所有用户态/显示异常均已修复。crash exporter 成功启动，但只导出了 Data 上旧的 route28b SpringBoard 报告。设备留在 rooted recovery，B 最后为 stock；route28c 与 known-good 均未自动恢复。详细数据见 `logs/yudi-log-E9C6BD6E/` 及其中的 `route28c-analysis.json`。

**iconservicesagent 诊断现状（2026-12-12 源码收尾，未打包/未上机）**：28 份旧报告均保存 `x0=0`、`x1=2929=0xb71`、`x8=0`，与 `GLContext::init` 第一条 GL 查询的空 context、空回调一致；`currentContext=nil` 仍是静态控制流推断，不是直接 Objective-C 返回值。CoreImage 对 OpenGLES.framework 是非 weak 必需链接，且 `.ips usedImages` 不是完整 dyld 列表，因此“框架缺失”没有证据。`YudiCrashLog.cpp` 已改为依次尝试 SpringBoard/自定义前缀、iconservicesagent 和最新其他报告，三类路径+大小独立去重，并导出真实 `"triggered":true` 线程的寄存器/队列/前部帧及 `usedImages`；不再查询不存在的 `"x0"` 等 JSON 键。新增只读 `YudiGraphicsRegistry.h` 与 IOService 平面枚举，在 early、长延迟后和结束时记录 GPU/AGX/accelerator/EAGL/OpenGLES/Metal 命中及遍历完整性。最终桌面离线套件 35 项、28 份真实 IPS 定位和完整 GPU host suite 通过；`YudiCrashLog.cpp`/`YudiDisplayProbe.cpp` 真实 XNU 编译分别为 112,808/320,752 B。尚无新 archive、整内核链接或 route28d seal，也未进行任何设备读取/刷写。要回答上游原因，仍需当届 `.ips` 或下一次启动的注册表证据；这些探针不证明 EAGL 创建失败原因，也不证明 GPU 能提交命令。

**当前 Data 全量只读核验：没有新增或变化的 iconservicesagent 报告（2026-12-12，用户选择“执行1”）**：在既有 rooted recovery 中仅读取 `/dev/block/sda36`，按正确相对布局（store 块 `5,626,335`，header＋800 个 bitmap 块）取得 generation 2 位图，并从 DBR seed 与全部 **351,463** 个有效页重建 100 GiB 稀疏镜像；不是只读取新增的 10 页。header SHA-256 为 `6287cd05…`、bitmap 为 `b12dab9b…`、DBR 为 `61f8e1b4…`，seed identity 与 header 一致。56 个原始连续段切成 125 次独立 `adb exec-out dd` 读取，每次均核对 adb 返回码和精确字节数，偏移 32 的 `NXSB` 存在。初次 `exec-out sh` 在该 recovery 上退化为交互式 PTY 并停在 `n_tty_read`，已停止且确认无残留 `dd`，随后改为单段命令；没有把截断流用于重建。未执行 fsck、修复、data-reset、可写挂载或任何设备写操作。

当前镜像与 **02:21 已生成、早于 route28c 日志回读（11:46）** 的 B51AF82A 完整镜像均以 `apfs-fuse -o ro,vol=0` 挂载并逐文件计算 SHA-256。主 `root/mobile/Library/Logs/CrashReporter` 递归文件数为 **265→266**：264 份内容相同、无缺失；唯一新增是隐藏的 `.ExcUserFault_siriactionsd-2026-11-28-140458.ips`（PID 165，captureTime `14:04:58.6936 -0800`，mtime `22:04:58Z`，不是 iconservicesagent，且没有证据把它归属 route28c）；另一个变化是纯文本 `OTAUpdate-2026-11-28-14-04-31.ips` 日志，15,972→5,796 B，并非 JSON 崩溃报告。`root/containers/Shared/SystemGroup/systemgroup.com.apple.osanalytics/DiagnosticReports` 的 **174/174** 份全部逐字节相同，其中包括 29 份 iconservicesagent 报告；主目录 28 份也全部未变并与旧提取一致。两处均无新增、删除或内容变化的 iconservicesagent 文件。

对当前可见 Data 卷全盘遍历 5,472 个文件，`.ips/.panic/.spin/.crash/.tailspin` 及 iconservicesagent 名称命中共 **440** 个、读取错误 0，恰好对应主 CrashReporter 266 个与 OSA 174 个，未发现其他目录中的诊断后缀报告。由此可记录：**当前持久 Data 的可见文件中没有 route28c 当届 iconservicesagent `.ips`，相对 route28c 之前的完整 Data 镜像也没有新增或修改的同类报告。** 但这不能证明 ReportCrash 未曾生成临时或随后删除的报告，也未恢复未分配空间、APFS 快照或检查其他卷；不能仅凭相同的 2026-11-28 墙钟日期或重合 PID 判届。route28c 内核仍直接记录 12 次 SIGSEGV 与 corpse allowed/released，因此“崩溃发生”与“未留下可见持久报告”必须分开表述；未落盘原因及 EAGL/CoreImage 上下文为何为空仍未闭合，也不能归因于 coresymbolicationd sandbox denial。机器可读证据为 `logs/data-forensics-current-20261212/final-findings.json`、`old-vs-current-reports.json` 和 `full-data-diagnostic-name-inventory.json`。两个主机挂载均已卸载，设备留在 recovery 且未挂载 Data；未构建、刷写或引导 route28d。

### 4.7.36 ICC 离线事务分段与 Waipio 静态拓扑（2026-12-12，无设备操作）

iconservicesagent 调查按用户决定搁置，不阻塞 GPU 核心路径。本轮选择先推进 CM3 启动前的 ICC/DDR 硬门控，仅做离线事务与拓扑，不发送 RPMh/BCM、不写 RSC、不释放 CM3/HFI。

固定 `yudi-t-oss` 提交 `202c7eaa479bdee197467e5e9c044a0d07234bf6` 的 `drivers/interconnect/qcom/bcm-voter.c` 已直接核对：`tcs_list_gen()` 按 VCD 排序，在每个 VCD 最后一条命令设置 COMMIT；当当前 payload 达到 `MAX_RPMH_PAYLOAD` 且该 VCD 尚未结束时，将整组移到下一 payload，因此同 VCD 不跨段。`rpmh_write_batch()` 按 `commit_idx` 逐段发送并等待完成。新增 [yudi_icc_txn.h](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/yudi_icc_txn.h)/[.c](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/yudi_icc_txn.c) 按此规则把最多 64 条离线命令规划为最多 4 个 payload，每段不超过 16 条；输出首命令/数量、commit/wait mask 和顺序。每条命令必须显式属于同一 `voter_index`，apps=0、display=1 不得混合；证据门要求拓扑完整、全客户端当前、账本已重算、generation 一致和所有权当前。上述标志是**调用方提供的准入条件**，不是模块自行证明了这些事实。

执行状态机只表达顺序契约：`READY→BUSY→下一段或COMPLETE`；transport 非零、`complete!=1`（包括 0、2/unknown）或 cleanup 非零都进入 `RETAINED`，禁止下一段。它不包含 MMIO、IRQ、超时轮询、资源释放或真实锁，不能当作已完成的平台 `ddr_commit`。自查发现并修复了第 5 个 payload 段在容量检查前写数组的越界风险；独立审查进一步指出 `complete=2` 曾被误接受，已改为仅 1 可推进并加入回归。容量测试使用 54 条/6 个九命令 VCD 组，能到达旧代码“关闭第 5 段”的越界分支；36 条/4 组验证正常上限。另补了选民不匹配、非法 data/顺序/地址、同 VCD 组过大和失败保留测试。独立审查结论为无 blocker、1 major＋1 minor，两项均已按上述方式修正；payload 边界、mask 和 HFI 通用 ACK 匹配未见其他已证实缺陷。

新增 [yudi_gpu_icc_topology.py](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi_gpu_icc_topology.py) 与 [waipio-icc-topology.json](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/data/yudi-gpu-waipio-icc-topology.json)，从固定 `waipio.c`（SHA-256 `b6e4c6af…`）提取 **150 个节点、24 个 BCM 定义**，其中 apps voter 18 个、display voter 6 个；保留节点 channels/buswidth、`num_links/links`、BCM nodes、voter、scale、mask 和 keepalive。`qnm_gpu=2×32` 不直接关联 BCM，且有 `SLAVE_GEM_NOC_CNOC` 与 `SLAVE_LLCC` 两个 links；选定的聚合关联视图为 `qnm_gpu→qns_llcc→MASTER_LLCC(llcc_mc)→SLAVE_EBI1(ebi)`，其中 `qns_llcc=4×16→SH0(voter0)`，`ebi=4×4→ACV/MC0(voter0)`。display 的 `qns_llcc_disp`/`ebi_disp` 与同名 SH0/MC0/ACV 属于 voter1，不能按名称合并。`qns_ddrss_cfg` 在固定源中声明 `num_links=1` 但未初始化 links，JSON 保留 `uninitialized_link_slots=1`，不猜测目标。该清单是**选定 node/BCM 关联事实，不是完整路由图证明**。解析器校验 BCM `num_nodes`、引用及 links 不超过声明数，测试覆盖显式 false keepalive、计数/缺失引用错误和完整源码归档一致性。GPL 源文件只用于提取硬件事实，没有复制进 XNU。

**四项证据缺口的后续收敛（2026-12-12，无设备操作）**：

1. **CO0/SN3/SN4/SN7 aux**：command-db 目录已给出地址 `0x50050/0x5001c/0x50020/0x5002c`、slave5、len8，但所有现有日志和 0 字节 `logs/keyboard-stock/cmd-db.bin` 均不含其 aux 内容，不能推算。新增只读 `yudi-gpuclk=29` 探针，一次查询全部 18 个 apps BCM 并输出原始 8 字节；route28d 已在新 session `22743C62` 真机执行，18/18 aux 与 8 个 TCS 均成功读取，CO0/SN3/SN4/SN7 原始 payload 已归档并导入拓扑。
2. **init floor**：固定 `core.c`（SHA-256 `f037bc997ccce0b69537de5a3997404532bdfd99ed648bde2c943b72bc2f7e41`）证明 `icc_node_add()` 在 provider 无 `get_bw` 时使用 `INT_MAX`，有回调则读取；`aggregate_requests()` 在 sync 前将结果与 `init_avg/init_peak` 取 max，`icc_sync_state()` 清除非零 floor 并重算。此版本 `icc-rpmh.c`（SHA-256 `cff1ce8b832f83706f746e8f56d7338d16a4c483dfa340ff773fd8c37d0adb87`）的 `qcom_icc_get_bw_stub()` 明确写 `*avg=*peak=0`，并由 provider 注册为 `get_bw`。两份快照均已与固定 commit `202c7eaa` 的上游原文逐字节哈希核对。因此 **0 是 stock Linux qcom provider 的源码事实，不是“waipio.c 未赋值所以为 0”，也不是 XNU 运行时观察**。JSON 已保存该来源和 `xnu_runtime_observed=false`。
3. **全客户端请求**：Linux `icc_summary_show_one()`/debugfs 会逐节点列出启用请求的 `dev/tag/avg/peak`，可作为 stock 参考；但静态审计当前 XNU 除受控 CX 探针外没有真实 ICC provider、`icc_set_bw` 或 BCM 客户端提交调用。因此 XNU 的缺口不是漏读已有客户端表，而是尚未建立请求模型；不能用 Android bugreport 或共享 TCS data 反推每客户端 AB/IB。阶段29明确输出 `client_requests=not_available_in_xnu_provider_model`。
4. **RSC ownership/freshness/completion**：route28c 的 DRV2 TCS0–2 control/enabled/wait 全零、STATUS=1，只能称“采样时未使能、STATUS 非零”，不能证明 owner、最近 commit 代次或完整完成。新增 `yudi_rsc_evidence` 分类器强制 owner/generation unknown，重复读取稳定只记为 read-stable；`complete_mask` 只来自实际 cmd_status COMPLETE 位。阶段29按 FDT `qcom,tcs-config=<2 3,0 2,1 2,3 0,4 1>` 读取 DRV2 全部 8 个 TCS、hw_config、每槽 msgid/addr/data/status 和序号；它仍不能证明跨客户端统一锁、最新提交代次或 display voter1 的独立 TCS。

另纠正此前 display aux 表述：`qcom_icc_bcm_init()` 在 `voter_idx` 选择之前仅按 BCM **name** 调 `cmd_db_read_addr/aux_data`，所以 display 同名 SH0/SH1/MM0/MM1/MC0/ACV **复用相同 command-db 几何**，不是需要另一份 voter1 aux。独立的是 voter1 请求、TCS、锁、完成与提交顺序。JSON 的 `display_shared_aux=6` 已反映这一点。

**仍未闭合**：静态图不含运行时全部客户端 AB/IB、RSC owner/generation/freshness 或 display 跨 voter 顺序。`YudiVmModel` 已按完整图扩展到 **160 节点/24 BCM/每 BCM 55 节点**，150 节点、24 BCM 和 CN0 55-node fanout 的 ASan/UBSan 压力测试通过；这只是容量足够，不代表客户端枚举完整。节点 ID 已由固定 `qcom,waipio.h` 解析为 **150 个唯一数值**。固定 `waipio.c` 没有任何 `init_avg/init_peak` 赋值，因此节点自身的来源状态仍为 `not_assigned_in_waipio_c`；但固定 `core.c` 与 `icc-rpmh.c` 已证明 **stock Linux qcom provider 通过 `qcom_icc_get_bw_stub()` 将两个初值显式设为 0**，无 `get_bw` 回调时才是 `INT_MAX`。所以“stock qcom 初值为 0”是源码事实，“XNU 当前采用同一初始化路径或运行时也是 0”仍未观察；`explicit_zero` 仍只表示调用方显式选择的建模假设，不冒充 XNU 实测。阶段29已在新 session `22743C62-496D-4957-84F7-9F51A1D5B200` 运行，apps **18/18** 个 BCM 的保存 aux 均可进入离线建模，CO0/SN3/SN4/SN7 已补齐且 `bcms_blocked=0`；这不代表它们是当前投票。display 6 个同名 BCM 可复用 command-db 几何，但 voter1 的运行时请求/TCS/完成仍独立且未知。`model_import_plan` 对完整图给出 nodes=150、importable=18、blocked=0，且始终保持 `all_client_requests_complete=false`、`recomputed_aggregate_ready=false`、`send_allowed=false`。真实同步 `ddr_commit` 仍需建立 XNU 客户端请求模型、证明本代 XNU 的 floor 初始化、统一 apps RSC/voter 锁和平台完成/清理语义。模型实例约 **99 KiB**，未来不得直接作为 XNU 小栈局部变量，需静态/堆分配并由统一锁保护。阶段29此前的独立 arm64 archive 为 `1af415f74de2d2673ecef54390d0419d0e90fab652e85089da87ea92297f8afa`。**route28d 完整候选已于 2026-12-12 晚构建并离线封存**：实际参与链接的 staged GPU archive 为 `75a7a13a4681342ad2a2f04907da6f6a5ce61bcc4e833e9f2732a48eceb78ca1`（与此前独立 archive 的 33 个成员中仅 7 个对象字节相同、26 个不同，不能把差异单独归因于 HFI；镜像来源以实际 linked archive 报告为准），kernel `769ca102…`、payload `9fc3eae3…`、vendor_boot `c9a75d14…`；54/54 项本地产物与来源核验通过，board/.config 已恢复。**该构建阶段没有刷机、启动、设备读取或恢复；后续授权设备操作与运行时验证范围见以下两段**。route28c 的 kernel `cf87adea…`、vendor_boot `0ab59fef…` 不变。

**route28d 初次刷写/引导结果（2026-12-12 23:37–23:43；客户端未确认传输，后续已由新日志证明实际启动）**：用户明确授权 recovery 回 fastboot、一次 B 刷写和一次引导。`adb reboot bootloader` 在 23:38:47 因设备序列号已消失而未成功发送；23:39:15 重新发现设备已在 fastboot，不把切换原因归于该命令。刷写前确认 product=yudi、current-slot=b、unbootable=no、successful=no、retry=7。23:40:51–54 恰好一次 `vendor_boot_b` 刷写 `c9a75d14…`，Sending/Writing 均 OKAY、rc0，刷后槽位状态不变，无分区回读或 set_active。23:41:48 恰好一次 `fastboot boot dce319bc…` 停在 `< waiting for 5329c7f4>`，60 秒后 rc124，**当时没有 Sending/Booting OKAY，也未观察到镜像传输完成**；未自动重试或重刷。后续新 session 与 stage29 日志证明 XNU 实际启动并执行了探针，但不能补写为当时 fastboot 已返回 OKAY。23:43:24 adb/fastboot/USB 均无枚举且无残留 fastboot 进程，实际状态未知，不能把无 USB 当成 panic。未读日志、未刷 stock、未引导 recovery、未恢复或切槽。B 最后成功写入 route28d，current-slot=b 最后确认于 23:40:54。原始日志为 `logs/device-20261212-233756-stage28d/`，详细边界见候选 `seal.json` 的 `device_operation`。后续新的 boot/刷写、日志回读和恢复均需单独授权。

**route28d 日志回读与 stage29 验收（2026-12-12 23:54 至 2026-12-13 00:04）**：用户手动复位到 fastboot 后明确“读日志把”。预检 current-slot=b；恰好一次 stock `fce671b5…` 写入 B、一次 reboot-bootloader 和一次 root recovery `6ff06bbc…` 引导，均成功。adb 出现已知 no permissions 后仅重启 server 并使用 root adb，00:02:46 确认 `uid=0(root)`，未重新刷写或重启。`unixnu -> sda36` 可读且未挂载 Data。00:04:05 读出新 session **`22743C62-496D-4957-84F7-9F51A1D5B200` sequence 194**，不是 route28c 的 E9C6BD6E；唯一 `yudi-gpuclk=29`、主流 366859 B、ring overruns/dropped/overflow=0、early/header CRC OK、panic none。stage29：`aux_ok=18/18`、`db_rc=0`、`cfg_rc=0`、`tcs_limit=8`、`records=16`、`read_failures=0`、`probe rc=0`、`rpmh_writes=0`。新取得 CO0 `20cf290040000900`（0x50050），SN3/SN4/SN7 均为 `5016080010000300`（0x5001c/0x50020/0x5002c）。全部 8 个 TCS 的 control=0、status=1、enabled=0、wait=0、irq=0、complete_mask=0；TCS0 保留 16 条 status=0/enabled=0 命令记录，owner/generation 仍 unknown、freshness=read_snapshot_only，不能据此重建当前提交批次或证明安静/最新代次。原始证据保存在 `logs/yudi-log-22743C62/` 与 `logs/yudi-rsc-history-route28d/`。拓扑已重算为 apps **18/18、blocked=0**，并保留 `all_client_requests_complete=false`、`recomputed_aggregate_ready=false`、`send_allowed=false`。显示日志有 surface found=1、registered/probe/attach/start=1 和 frames=17/presented=17/retired=17，也有一次 No Default FB Surface；gfxreg 三次 hits=0，crash exporter 只打印 Data 上的旧报告并抑制重复，因此不据此确认桌面、Setup 或 GPU 加速。`hardware_tested=true` 仅限实际启动、只读 stage29 和上述日志路径。设备留在 rooted recovery，B 最后写入 stock，route28d 未自动恢复；恢复目标及任何新动作仍需单独授权。

独立审查无 blocker、两项 major：导入门曾不拒绝重复 ID/零 geometry，且扩容后的 `yudi_vm_batch` 仍限制 16 条。当前均已修复并经原审查代理确认 FIXED：导入拒绝重复 numeric ID、零 channels/buswidth 和重复 apps 名称；batch 可导出全部 24 条，再由事务 planner 按 16 条分段。另补 links 符号/重复校验、`aux_hex` 与 unit/width/vcd 一致性、160×16 请求槽满槽替换及 generation 回绕为 STALE 的测试。`explicit_values` 未提供真实输入通道，已移除该空接口，只保留显式零假设；归档测试在 `/tmp` 源快照不可用时仍校验已提交 JSON。最终拓扑/导入测试 **11/11**，完整 `bash scripts/yudi-gpu/run-host-tests.sh` 通过，含 25 个主机 C 测试组、clock 33、历史解析 19、拓扑 11 和 arm64 对象编译；`git diff --check` 通过。新增回归先失败后通过：`aux_coverage` 现在随 JSON 归档，`scope.command_db_aux` 按实际绑定数生成，避免无 `/tmp` 固定源码时归档分支读取不存在的字段，也避免将来补齐 CO0/SN3/SN4/SN7 后仍残留写死的 14/18。独立审查确认阶段29无 blocker/major，并指出 `yudi_rsc_evidence_sequence()` 在同一对象由“稳定”转为 `changed=1` 时未清除旧 `READ_STABLE_ONLY` 的 minor；该状态残留已通过先失败后通过的回归修复，现在有变化时明确回到 `FRESH_UNKNOWN`，无变化时才标记 `READ_STABLE_ONLY`。阶段29本身只调用 classify、不调用 sequence。审查中的两个 nit 保留边界：lookup/decode 失败可能打印零值字段，但负 rc 与 `raw=unavailable` 使其不会被计为有效 aux；`activity=IDLE` 仅表示 `enabled=0`，不代表 owner、安静或完成。另对 HFI 基础协议补充了 gen7 外层 ACK＋`ack[1]` 完整请求头匹配、result/GMU status 区分及三 dword `GET_VALUE` 编码；这仍不是 HFI 命令发送或 ACK 轮询实现。当前 ACK parser 只接受通用 12/16 B 结果消息；`GET_VALUE` 的可变长 reply 需要另建解析，不能直接复用该函数。

### 4.7.37 ICC 历史解码、完整模型差分与事务门补强（2026-12-13，纯离线）

在 route28d 证据基础上完成四项离线工作，**没有设备操作、MMIO 写、RPMh 提交或新内核镜像**：

1. **route29 历史分析**：`analyze-yudi-rsc-history.py` 支持 `rsc29 aux/cmd/state/summary`、完整 18 项 aux 合并和 `(tcs,slot)` 跨日志保留字比较。真实 session `22743C62` 的 16 条 CMD 全部映射，aux 无未知项；与 route26b 的 16 个槽位逐字相同，但这只说明两次快照的保留字相同，**不证明同代、静止、owner 或有效当前请求**。严格单一批次解释仍因 `duplicate_resource`、`mixed_commit_response`、`vcd_order`、`vcd_noncontiguous` 被拒绝。输出为 `logs/yudi-rsc-history-route28d/history-analysis.json`、合并 aux 和报告。历史测试 24/24。自查后 CLI 还拒绝在同一主日志中混合 stage26/29 或多个 route29 sequence，跨日志比较必须走 `--compare-log`，避免把多个快照误当单一输入。
2. **拓扑到 C 模型的确定性导入与差分**：`yudi_gpu_icc_topology.py:c_model_fixture()` 输出数值化 150 节点、apps 18/display 6 BCM、已验证 aux、scale/mask/keepalive 和节点关联；合法 numeric node ID 包括 0，width=0 按驱动语义归一为 1。`yudi_vm_oracle.py` 独立实现请求替换、AB 求和/IB max、显式零 floor 假设、bucket/tag/perf、换算和钳制，`test_yudi_vm_fixture.c` 调用真实 C 模型，`test-yudi-vm-diff.py` 比较节点与 BCM 输出。完整 150/18、4 个合成客户端和独立 display 实例通过；apps 与 display 同名 SH0 不共享请求。fixture：`scripts/data/yudi-waipio-apps-c-fixture.json`、`yudi-waipio-display-c-fixture.json`。这些客户端均为合成测试输入，不是运行时枚举。拓扑测试 12/12、差分 3/3。
3. **可复现 provider/client 清单**：`yudi_icc_client_audit.py` 扫描设备仓 110 个 C/C++/头文件，未发现 Linux `icc_set_bw`、icc get/put/path、provider registration 或 qcom provider 实现；route28d 最终符号有 `yudi_icc_send_batch`，但 GPU 探针没有调用它，voter/txn 纯模型也未进入该镜像。实际直接写共享 apps RSC 的现有路径是键盘 LDO12/LDO13 regulator 代码；它不是 ICC 聚合客户端，是否在该届运行执行须另查日志。清单将 GPU 诊断、键盘 regulator、纯模型、链接未调用原语分开，并保留 `all_runtime_clients_complete=false`。归档：`scripts/data/yudi-xnu-icc-client-audit.json`。
4. **双 voter FDT 与事务状态机**：保存的 stock runtime DTS（`logs/yudi-dram-20261203/runtime.dts`）确认 apps RSC `0x17a00000` DRV2 offset `0xd00`，`{type,count}` 为 ACTIVE3/SLEEP2/WAKE2/CONTROL0/FAST1，共 8 TCS，bcm_voter 无 `qcom,tcs-wait`，按固定 `bcm-voter.c` 缺省 ACTIVE_ONLY mask=3；display RSC `0xaf20000` DRV0 offset `0x1c00`，ACTIVE0/SLEEP1/WAKE1/CONTROL0/FAST0，共 **2** TCS，显式 wait mask=1（仅 AMC），phandle a9。这是 **stock FDT 事实，不是 XNU 运行时验证**；display 没有可照抄的 ACTIVE TCS0–2 路径。`yudi_icc_txn` 规划现在强制 `unified_lock_held` 与 `cross_voter_order_valid`，执行中或两段之间 generation 改变均 retained，transport/complete/cleanup 失败继续阻断后续段；no-change 要求精确命令基线、相同 baseline generation 和单独的 `rsc_freshness_confirmed=1`，否则不得跳过提交。fake transport 测试不代表真实 RPMh/DDR 完成。client/FDT 测试 4/4。

完整 `bash scripts/yudi-gpu/run-host-tests.sh` 通过：25 个主机 C 测试组、clock33、历史24、拓扑12、差分3、client/FDT4及 arm64 对象编译；dual17、preflight7、crash5、desktop/display 回归通过，`git diff --check` 通过。关键路径自查另修复：no-change 在比较前验证 current/baseline 的地址、voter、VCD 顺序和非 COMMIT 负载，防止非法/跨 voter 基线被当成相同请求；client 审计把测试文件中的 API 名称提及与非测试实现分离，并将字段限定为 `provider_model_found_in_device_sources`，不声称完成 XNU 运行时枚举。独立审查代理本轮未在限定时间内返回结论，已停止，因此**不声称独立审查通过**；上述修复均有回归并由完整主机套件覆盖。**没有新 build-all/route28e、刷机、启动、日志回读或恢复。** 下一实质步骤仍是实现真实 XNU provider/client 请求账本与 floor 初始化观察，以及能证明 owner/generation/freshness 的平台后端；在此之前 `all_client_requests_complete=false`、`recomputed_aggregate_ready=false`、`send_allowed=false`、`real_ddr_commit=false` 均保持不变。

### 4.7.38 Provider-neutral 请求账本与键盘写者时间线（2026-12-13，纯离线）

新增 `yudi_provider_ledger.[ch]` 及其主机测试，在既有 `YudiVmModel` 外增加 client/path 元数据、floor 来源、census 和同步代次边界；**没有注册 IOKit/Linux provider、没有接入 XNU 客户端，也没有 MMIO/RPMh 发送路径**。

- 请求记录保存 `client_id`、`dev_name`、tag、`src/dst/node` path、generation、AB/IB、active/synced。当前键为 `(client_id,node_id)`；同一 client 到同一 node 的多个独立 path 尚未支持，不能误称完整 Linux path 语义。本机实测 `sizeof(YudiProviderLedger)=198328` 字节（约 194 KiB），必须静态/堆分配，禁止放 XNU 小栈，并由未来统一锁保护。
- generation 是 **client 级 epoch**：同一 client 任一节点推进高水位后，其他节点也不能接受更小代次；同代可更新/新增多个节点，`UINT32_MAX→0` 回绕拒绝。`active=0` 以零 AB/IB 同代更新保留租约并从后续聚合移除贡献。Python oracle 使用同一规则。
- floor 区分 `UNKNOWN`、`EXPLICIT_ZERO`、`OBSERVED`、`RELEASED`。UNKNOWN 可随拓扑先导入，但在首次 sync 前收到独立的带序号观测前禁止重算；`OBSERVED` 不允许直接作为 `add_node()` 的初始来源。`explicit_zero` 的 `floor_runtime_observed=0`；`yudi_pl_set_observed_floor()` 只接受非零且严格递增的 read_sequence 作为调用方证据输入并保存实际 avg/peak，新读数到达时旧 runtime-observed 声明失效，必须另行显式确认。**该 API 不验证序号或声明是否真实来自 XNU，也不执行读取**。撤销观测会清除底层初值并回到 UNKNOWN，不能继续复用旧值。真实 floor 初始化仍需平台取证。
- 固定 stock `core.c` 的 `icc_sync_state()` 已核对：全局 `synced_state` 后不再应用 init floor，并对 init 非零节点清零、重聚合和 `p->set`。离线 `yudi_vm_sync_state()`/`yudi_pl_sync_state()` 只模拟初值释放：设置 `synced_state`、清除 init、把来源标为 `RELEASED`、作废旧候选/sync，之后重算不再要求 floor 观测且拒绝重新注入；**不执行 `p->set`、MMIO 或 RPMh**。真实 XNU 是否有等价全局同步、由谁触发及 apps/display 顺序仍未验证。
- 部分 census 可以计算离线候选，但 `current_shared_aggregate=0`；只有显式 `all_clients_current=1`、允许共享发布的 census 声明、`topology_complete=1` 且候选已重算，才允许把结果标为当前共享 aggregate。recompute generation 与 synced generation 分离，重算后旧 sync 不再对新代有效。
- `yudi_pl_observe_commit()` 要求 generation 匹配、census 完整、ownership/current、unified lock、cross-voter order、`FRESH_CURRENT` 和 `COMPLETE`；read-stable-only、retained、旧 generation 或部分 census 均不能推进 synced generation。`send_allowed` 永远为 0。
- 自查后进一步收紧候选状态：请求、客户端、floor 或图结构变化都会清除当前共享确认、RSC 代次和每请求 sync；新客户端使旧 census 失效，新 node/BCM 使旧 topology-complete 失效。snapshot 还要求 `candidate_dirty=0`、recompute/synced 代次相同且 RSC 代次有效非零；commit 证据显式校验 voter 与 `rsc_generation_valid`，重算代次到达 `UINT32_MAX` 后拒绝回绕。同一 `(client,node)` 不允许用新请求静默替换 src/dst path。BCM 增加显式 `vote_scale` 入口，完整 fixture 不再由 provider 层固定为 1000。
- 独立只读审查最初报告无 blocker、2 major、1 minor：跨节点旧 generation、事务可跳过 `exec_generation()` 完成旧计划、no-change baseline_count 未限幅。对应修复为 client 级高水位；`exec_next()`/`exec_done()` 必须携带当前 observed generation，缺失或不匹配即 RETAINED，不再依赖额外可选复核；baseline/current count 均限制为 1–64。三项均有先失败后通过的回归；原审查代理复核确认三项闭合、无 blocker/major。其指出的 VM STALE/FULL 被映射成 provider INPUT 的 minor 也已保留为 STALE/FULL。优化后的 arm64 账本曾因结构赋值产生 `_memcpy`，已改为逐字段复制，并在 `run-host-tests.sh` 增加未定义符号检查：只允许 `_yudi_vm_*` 外部依赖。
- 完整 apps/display fixture 已通过真实 provider API 加载：150/18 与 150/6，初始 recompute/synced 均为 0。provider 测试、完整 C-Python 差分、ASan/UBSan 和 arm64 freestanding 编译通过。

**键盘写者已在 route28d 同一会话实际执行**：约 207–209 秒的 stage29 快照显示 TCS0–2 idle；约 238.914 秒键盘路径向 TCS0 写入 `0x42e00/04/08`（LDO12 1800/mode/enable）和 `0x41500/04/08`（LDO13 2700/mode/enable），六条均打印 `status=00010101 ok`。因此早期 idle 不能外推为整个启动期间无写入，未来统一锁必须覆盖键盘的 TCS0–2 选择、trigger、poll、cleanup 及未来 ICC voter0 提交，并协调 display voter1。该 status 只证明键盘读取到其完成状态，不证明旧 BCM 保留字的 owner/代次、全局锁或 DDR commit。审计 JSON 的 `keyboard_runtime_route28d`/`lock_domain` 保存六个地址逐项证据。

完整 `run-host-tests.sh` 在本轮状态加固后实际返回 0：共 **29 个 C 测试二进制完成构建并运行**（含 provider ledger，主机测试均带 ASan/UBSan）、arm64 对象，以及 clock33、历史24、拓扑12、差分4、client/FDT4；dual-system17、preflight7、crash5、display3 和 desktop-offline 回归也通过。UNKNOWN-floor 接口、测试入口、审查错误码和 arm64 `_memcpy` 依赖清理后，完整脚本最终再次返回 0，provider 专项及完整 C/Python 差分也通过；`llvm-nm` 确认 provider 未定义符号仅为 `_yudi_vm_*`。没有新镜像、设备操作或发送门变化。`YudiBootLog.cpp` 已引用 `bootsessionuuid_string` 并写入日志会话，但它只标识本届启动，不能认证 MMIO 读取时刻、ownership、RSC 代次或 freshness。下一最小步骤是设计 thin XNU adapter 与真实 floor/ownership/freshness 取证格式，而不是把该纯账本直接称为已注册 provider。

### 4.7.39 Thin evidence adapter：会话与读取序号绑定（2026-12-13，纯离线）

新增 `yudi_icc_evidence.[ch]` 和主机测试，把启动 UUID、boot 内全局单调 evidence sequence、floor 读取结果与 RSC commit 证据绑定到 provider 账本。UUID 只接受规范 8-4-4-4-12 十六进制文本且拒绝全零；会话首次绑定后不可更换。floor 成功读数必须使用新序号，`confirmed=1` 只是调用方对“运行时观测”的显式声明，并非 API 已认证 XNU 来源；新读数会清除上一次 runtime-observed 确认并作废旧 RSC sync。读取失败会把该节点 floor 置为 UNKNOWN、清除底层初值并撤销旧 snapshot 所依赖的 synced/RSC 证据。非法节点在消耗序号前被拒绝；`UINT32_MAX` 后拒绝继续推进，避免回绕重放。

`yudi_pl_observe_commit()` 本身也校验已绑定会话、非零且递增的 read sequence，并在评估新证据前撤销旧 sync，因此绕过 adapter 直接调用底层 API 也不能重放旧完成。已绑定会话的账本还保守要求首次 sync 前每个节点均为 `OBSERVED + runtime_observed + 非零读取序号`，否则只能计算候选，`current_shared_aggregate=0` 且不能 commit；未绑定的合成 fixture 保留原离线计算语义。stock Linux `icc_node_add()` 对每个 node 调用 `get_bw`，缺失回调时使用 `INT_MAX`；这不是 XNU 已逐节点读取的证据。未来若以“已验证的等价零回调/初始化路径”替代逐节点 MMIO 观测，必须新增带来源和会话绑定的证据类型，不能把当前 `explicit_zero` 标签直接升级成运行时事实。`send_allowed` 仍恒为 0。`yudi_pl_sync_state()` 只能在调用方已有“真实全局 sync/release 已发生”的证据后调用；它本身不是该证据，只离线模拟 floor 释放，不执行 `p->set`，也不会直接发布 snapshot。未绑定 session 或 voter 的账本均不能提交 RSC 完成。

该模块**不读取 `bootsessionuuid_string`、不执行 MMIO、不枚举客户端、不验证 ownership/RSC generation/freshness 的来源，也不调用真实 `icc_sync_state`**。route29 的每快照 `seq=1` 和持久日志 sequence 194 都不能直接充当这里的 MMIO evidence sequence。arm64 优化构建产生的 `___stack_chk_fail/guard` 已在 route28d 内核符号表确认存在；白名单仅另允许 `_yudi_pl_*`，其他未定义符号仍拒绝。真实只读 RSC 采样 adapter 已在 §4.7.40 实现，但 floor/client-census/ownership/freshness 认证、统一锁和跨 voter 顺序仍未实现。

独立初审未发现 blocker，但发现 1 个 major：空 client 账本在 census/topology/floor 均满足时，未绑定 voter 仍可能接受 `voter_index=UINT32_MAX` 的完成证据并发布 snapshot。现已要求 commit 前账本已绑定非零 session 且账本/证据 voter 均为 0/1，并分别加入未绑定 session、未绑定 voter 的拒绝回归；原审查代理复核该 major 为 FIXED，未见新增 blocker/major/minor（复核仅静态）。未使用且缺少 `UINT32_MAX` 防护的 `yudi_pl_note_evidence_attempt()` 函数体已删除，统一由 floor/revoke/commit 入口推进序号。当前布局实测 `sizeof(YudiProviderLedger)=198328` 字节。最终完整 `run-host-tests.sh` 返回 0：30 个唯一 C 测试二进制构建并执行（27 条 `PASS:` 输出，不代表只有 27 个测试二进制），arm64 符号门通过；额外 `test-yudi-vm-diff.py` 4/4、client audit 4/4、RSC history 24/24、ICC topology 12/12 通过，`git diff --check` 和 TOML 解析通过。上述验证仅为主机离线测试，不是 XNU、MMIO 或硬件认证。

### 4.7.40 Stage30 只读 RSC 采样后端（2026-12-13，离线实现、构建与 apps 真机验证）

按已批准设计和实施计划新增轻量 `yudi_session_id`、纯 C `yudi_icc_sampler` 与薄 XNU `yudi_icc_sampler_xnu` 适配。stage30 在 CX 和旧 stage29 之前直接分发，默认仅 apps；`yudi-icc-display=1` 才加入 display，非法值拒绝。每个 DRV 使用独立 `kIOMapReadOnly` 映射，不安装写回调、不调用发送、不清 IRQ、不触发 TCS。两轮之间请求 100 ms 延迟（实际采样时间见下文真机限制，不能等同于每 TCS 间隔），记录真实 boot UUID、后端域序号、DRV 级 IRQ、每个 TCS 的 control/status/enabled/wait、完整 16 槽 MSGID/ADDR/DATA/STATUS 及逐字段读取状态。实例约 17872 字节，静态分配，不实例化 198328 字节 provider 账本。

sequence 仅属于 `yudi-icc-sampler-v1` 后端域：每个 DRV 轮次和每个 TCS 观测各分配一个递增序号，command 复用所属 TCS 序号；它不是键盘/全系统写者共享序号，也不能直接作为 provider commit sequence。读取失败保留独立 ERROR 状态，解析时失败值为 `null` 而非硬件零；任一 TCS/命令读取不完整时 freshness 为 INCOMPLETE，只有两个完整连续快照一致才为 READ_STABLE_ONLY。`ownership/generation=unknown`、`lock_unified=0`、`commit_eligible/send_allowed=0` 固定输出。

主机新增严格 JSONL 解析器，校验 UUID、voter 几何、预期 TCS/槽、DRV/TCS 顺序与序号、summary 计数、读取错误和 freshness，summary 必须是最后一条标记记录。审查发现解析器曾把 `hw_config` 全字误固定为测试值；route28d 实测 apps 为 `0x800c8104`，现改为验证 DRV 对应位解码出的 `max_tcs` 与记录一致，允许 NCPT/其他字段不同。另一个 summary 乱序 minor 已按 RED/GREEN 修复。独立复核无 blocker/major；首个泛化审查代理的多项“未防护”结论与代码不符，未据此修改。

最终 host suite rc0：32 个唯一 C 测试二进制（29 条 `PASS:` 输出），arm64 符号门通过；clock 34、RSC history 24、topology 12、VM diff 4、client/FDT 4、sampler-log 36。额外 Python 回归、`git diff --check`、TOML 解析通过，provider 结构仍为 198328 字节。真实 XNU archive 已编译。首次完整构建使用活动默认 `.config`，其中未启用 clock archive，最终内核只有 weak `yudi_gpuclk_probe` 桩、没有 stage30 字符串；因此该镜像**不能**作为 stage30 入核证据。随后临时启用 clock archive 进行专门链接验证，完整构建 rc0、kernel errors=0。最终链接内核含 `_yudi_icc_sampling_run`、`_yudi_icc_sampler_round`、`_yudi_session_id_parse`，并含 `yudi-is`、`yudi-icc-display`、`commit_eligible`、`read_stable_only` 字符串。该次无 stage30 启动参数的链接验证镜像为：kernel `e5a088c7ab646545f477584a5ee61d6e2c726108f8e6143cfe4543ad420d97d5`、payload `70dad2ee88a3e2b923507167d855dc870412d8577d88a838b2a2df78b3454652`、vendor_boot `19daba6aa1d49a0ffca3dd1f5d6c8580e1fa82031ca72d83135f42d358d299ae`、空 ramdisk boot `dce319bc…`；它们不是下述带唯一 `gpuclk=30` 的最终 route30 刷机包。独立编译 archive 为 `a2f691305c4ff38b222310678a4f6ba7f66163809f38c349aeebd390687679d5`，实际 staged/linked archive 另记于 route30 seal。活动 `.config` 已通过 `--disable-link` 恢复并与备份逐字节一致（SHA-256 `02f41f757adfb6b67ea11993af1561fab3b46884ecd60d1766c53430cd873d35`）；恢复配置本身不重建镜像；之后直接默认构建会回到未启用 clock archive 的内核。上述哈希属于无 `gpuclk=30` 的链接验证轮次；route30 专用候选及真机结果见下。

**route30 候选与授权操作（2026-12-13 16:27–16:43）**：用户授权“按建议执行下一步，并授权真机刷写等”。按 apps-only 范围创建并封存 [candidate-route30](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/build/yudi-gpu-clock-probe/candidate-route30/seal.json)，临时加入唯一 `yudi-gpuclk=30` 并启用 clock archive。`check-yudi.py` 实测 **947/1000 B、53 B free**；`build-all.sh all` rc0、kernel errors=0，`board.toml` 和 `.config` 均恢复为 `6ca36428…`、`02f41f75…`。xnu/install 两个 payload 条目各只有一个 `gpuclk=30`、无 display 参数；FAT 内 kernel 与输出一致，vendor ramdisk 与 payload 逐字节相同；最终内核含三个 stage30 符号。最终刷机包：kernel `e5a088c7…`、payload `afb59a243e9dc78837ec45262eb4267e5c3974fa6fda90044927c961ef9b7300`、vendor_boot `109c06b8c7faff83b13c8965ed9695ddd624f7777e8f5b8fcc7a0f13861579f4`、空 ramdisk boot `dce319bc…`；实际 staged/linked archive `f722f47c27aee59e9d825c603425d9b325f1ccffb09870504e86d7ab48ce3fcd`，其源码、头文件和对象均与实际 build report 匹配。设备从 root recovery 正常回 fastboot，确认 product=yudi/current-slot=b/unbootable=no/successful=no；16:35:55–58 仅刷写一次 `vendor_boot_b=109c06b8…`，16:36:15–16 仅执行一次 `fastboot boot dce319bc…`，均 OKAY。16:41:47 查询时设备已在 fastboot；用户随后明确说明，本轮进入桌面后由其**手动复位进入 fastboot**，并非主机重启或原因不明的自行转换。16:42:10–13 为日志回读单次刷 stock B `fce671b5…` 并 `reboot-bootloader`，16:42:36–38 单次启动 recovery `6ff06bbc…`；ADB 立即就绪，`uid=0`、`unixnu=sda36`，未挂载 Data。16:42:57 只读导出完成，设备留 rooted recovery，B 最后为 stock；**未 set_active、未恢复 route30/route28d/其他候选、未在 recovery 挂载/写 Data 或 fsck，未主动刷写/擦除 A/GPT/UFS/userdata/unixnu/modem，也未启用 display。** 这里的“未写 unixnu”仅指 recovery 未对该分区执行写操作；route30 XNU 自身按 `log=1` 正常追加持久日志，并按既有启动流程访问 Data，不能声称整次启动 Data/unixnu 完全无写入。

**apps 真机结果：完整且读取成功，但稳定范围仅限比较字段（新 session `1992AA1E-C1EF-4238-88CD-CE14EDEE03B5`，持久记录 sequence 113/reason early）**。启动参数含唯一 `yudi-gpuclk=30`，stage30 线程执行，最终 `yudi-gpuclk: probe rc=0x0`。`hw_config=0x800c8104`、`hw_read_status=0`、`cfg_rc=0`、`max_tcs=8/total_tcs=8`，controller `0x17a00000`、DRV window `0x17a20000`、DRV2 offset `0xd00`、wait mask 3 与封存几何一致。summary：`rc=0 rounds_completed=2 drv_records=2 tcs_records=16 cmd_records=256 read_errors=0 sequence=18`。直接对 [kmsg.txt](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/logs/yudi-log-1992AA1E/kmsg.txt) 运行严格解析器，**未使用 `--allow-read-errors` 即 rc0、`complete=true`**；报告见 [report.json](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/logs/yudi-icc-sampler-route30/report.json)。第一轮 8 个 TCS 全为 BASELINE，第二轮 8 个全为 STABLE，CHANGED/INCOMPLETE 均 0。两轮所有 TCS 均为 control0/status1/enabled0/wait0/complete_mask0/`cmd_status_ok_mask=0xffff`；只有 TCS0 的 16 个 command 槽含非零 MSGID/ADDR/DATA，TCS1–7 全零但读取状态成功。DRV IRQ 两轮均为 enable `0x20700`、status `0x4010100`，但 IRQ 不参与 TCS 比较，相等只是额外观测。

**时序和证据完整性限制**：名义 `IODelay(100000)` 不是实际每 TCS 采样间隔。DRV 轮次起点相隔 **24.7456 s**，同一 TCS 两次起点相隔 **24.6188–41.7608 s**；第 0/1 轮自身跨度分别约 **21.0052/38.0204 s**；具体耗时未逐项剖析，大量同步 IOLog/UART/printk 和并发系统活动可能有贡献。因此不能声称“100 ms 内静止”或全启动周期静止。STABLE 仅表示两次完整读取间，TCS control/status/enabled/wait_mask 与每槽 msgid/addr/data/cmd_status 原值一致；不比较时间戳、DRV IRQ，也不证明 owner、RSC generation、最新提交、统一锁、所有客户端、floor、AXI 静止、RPMh 完成或 DDR。主流 410888 B，含全部 277 条标记记录（run/geometry 各 1、DRV2、TCS16、CMD256、summary1），header CRC OK，ring overruns/dropped/overflow=0 且未检测到丢失；但主写入状态仍是 `incomplete (mirrored ring)`，没有整环 CRC，early snapshot CRC 为 **mismatch**，不能沿用 route28d 的“early CRC OK”。header/panic 与报告均无 panic。display surface found1、registered/probe/attach/start1，并有性能帧记录；**用户事后明确确认本轮已经进入桌面**，这是直接人工观察，不是脚本或截图自动判定。Setup 是否全部完成仍未单独确认；后续 iconservicesagent 退出及系统活动不用于推断本次 RSC 读取根因，也不据此宣称 GPU 加速、Metal 提交或显示围栏已验证。

下一步不是提交投票或启用 display，而是真实 XNU client/floor census、可认证的 owner/generation/freshness、统一锁与跨 voter 顺序。`all_client_requests_complete`、`recomputed_aggregate_ready`、`send_allowed`、`absolute_commit_allowed`、`real_ddr_commit`、CM3/HFI 释放门继续关闭。display `0xaf20000` 首读仍需单独明确授权；任何最终恢复目标也需用户指定，不能自动选择 route24/25/28c/28d/known-good。

### 4.7.41 受门控的 ICC aggregate commit 编排与 ddr_commit 适配（2026-12-13，纯离线）

新增 [yudi_icc_commit.h](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/yudi_icc_commit.h)/[.c](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/yudi_icc_commit.c) 及主机测试，把既有 `YudiProviderLedger`、`yudi_icc_txn` 与平台 transport 串成一条受门控的提交路径；**没有 MMIO、RPMh、DDR 访问，没有新候选镜像，也没有设备操作**。

- `yudi_icc_commit_build()` 只从已重算且未变脏的账本生成一个 voter 的排序命令模板。AMC 选择沿用 stock `qcom_icc_pre_aggregate()` 语义：先把所有已占用请求的 node 标记为 touched，再由 `yudi_vm_batch()` 选出 BCM；容量要求至少 `YUDI_VM_MAX_BCMS`。
- `yudi_icc_commit_run()` 在发送前后都重新检查账本仍是同一已发布候选（generation、`candidate_dirty`、`current_shared_aggregate`、census、topology、session、voter 和 runtime floor）。只有 `topology_complete`、`all_clients_current`、`ledger_recomputed`、`ownership_current`、`unified_lock_held`、`cross_voter_order_valid` 全部为 1 时 `yudi_icc_txn_plan()` 才接受计划。
- 超时是显式边界：0 采用 1 s 默认值，超过 stock 10 s 上限直接拒绝，不截断、不无限等待。每段 transport 必须 `rc=0`、`complete=1`（`2/unknown` 不算成功）且 `cleanup_rc=0`；任一段失败、generation 变化或 cleanup 非零都进入 RETAINED，后续段不再发送。
- 全部段完成后再次核对账本，然后把平台提供的 `YudiPlPlatformEvidence`（boot session、read sequence、RSC generation、ownership/lock/order、freshness）交给 `yudi_pl_observe_commit()`；本模块只填 `completion`、ledger/observed generation 和 voter，**不伪造 RSC 代次、会话或完成证据**。账本拒绝时返回 `ERR_COMMIT` 并保持未同步。
- `yudi_icc_commit_ddr()` 保持 GMU 现有 `int (*)(void *, uint32_t ib_kbps)` 契约：账本中必须已有 `(client_id,node_id)` 的 active 请求且 `peak_kbps` 与传入 IB 完全一致，否则在调用 transport 前拒绝。GMU 释放不接受 no-change 跳过，只有真实发送、全部段完成且 `observe_commit` 成功才返回 0。为与 S1 的释放门对齐，transport 超时返回 `YUDI_GMU_DDR_TIMEOUT`、已提交但完成未证实（含 no-change 跳过）返回 `YUDI_GMU_DDR_PENDING`；其他失败仍返回细粒度负值 `YUDI_ICC_COMMIT_ERR_*`，原始错误、transport rc、cleanup rc 和分类同时保存在 binding 的 `last_*` 字段供日志归因。S1 的枚举语义和函数签名未改。该适配器**尚未接入任何真实 XNU transport**，因此当前不会执行 RPMh/DDR 写。
- no-change 仅当精确命令基线、相同 baseline generation 与单独确认的 RSC freshness 同时成立时跳过；跳过不产生新 RSC 代次，也不把账本标为已同步。

主机测试 [test_yudi_icc_commit.c](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/test_yudi_icc_commit.c) 覆盖：成功提交与代次发布、证据关闭时不调用 transport、超时越界、`complete=2`/cleanup/transport 失败保留、发送期间 generation 变化、发送后请求变化拒绝发布、no-change 的基线/新鲜度条件、`ddr_commit` 的 IB 绑定、inactive 请求拒绝、容量与未发布账本拒绝；新增 transport `YUDI_GMU_DDR_TIMEOUT`/`PENDING` 分类、`ddr_commit` 透传 1/2 且保留细粒度负值，并用真实 `yudi_gmu_start()` + 假 MMIO 验证 ICC 超时被 GMU 识别为 `YUDI_GMU_TIMEOUT`、session 被 poison、CM3_SYSRESET 保持 1、HFI_CTRL_INIT 保持 0 且不写释放；另用 `YudiGmuOps.ddr_commit` 赋值做函数指针契约编译检查。

完整 `bash scripts/yudi-gpu/run-host-tests.sh` 返回 0：**33 条 `PASS:` C 测试输出**（含 ICC commit 与接入的隔离 GMU/HFI 套件；原 30 条唯一标签无回退），clock/RSC history/topology/VM diff/client audit/sampler-log Python 套件全部通过；`yudi_icc_commit.c`、`yudi_gmu.c`、`yudi_hfi.c` arm64 freestanding 编译成功，符号门仅允许 `_yudi_pl_*`、`_yudi_vm_*`、`_yudi_icc_txn_*`、`_AdrenoFirmwarePlanGmu` 和 stack guard；`git diff --check` 通过。该模块尚未加入 `build-yudi-gpu-clock-probe.py` 的 kernel archive，`send_allowed`、`absolute_commit_allowed`、`real_ddr_commit` 和 CM3/HFI 释放门继续关闭。下一步仍是实现平台 transport 与真实 client census/owner/generation/freshness 取证，而不是用合成 fixture 放行提交。

### 4.7.42 EXEC 真实 BO/SMMU 接入审计与 stage33+ 离线门控设计（2026-12-13，纯离线，hardware_tested=false）

**阶段编号裁决：stage31 仅 CM3 release/FW_INIT，不写 HFI INIT；stage32 为 HFI INIT + 匹配 ACK；EXEC/CP/ring/fence 及其 BO/SMMU 提交路径均为 stage33+。** 本节完整保留 S2 EXEC 线的 A–H 设计，仅把原草案的 stage31、`yudi-gpuclk=31`、`yudi-exec31-v1` 和 `yudi_exec31_*` 顺序重编号为 stage33、`yudi-gpuclk=33`、`yudi-exec33-v1` 和 `yudi_exec33_*`；外部尚未改名的历史合同文件名仍按原名引用，其中 EXEC 字段必须按 stage33+ 解释。

早期 S4 输入 [stage31-line-contract.draft.json](file:///home/gaojie/work/UniXNU-Yudi/s4-verify/contracts/stage31-line-contract.draft.json) 与 [03-stage31-acceptance.md](file:///home/gaojie/work/UniXNU-Yudi/s4-verify/reports/03-stage31-acceptance.md) 使用旧编号：前者的 EXEC 正则/字段待 owner 批准且不能用于正式验收；后者截至 2026-12-13 19:55 没有 stage31+ 真机日志，stage30 的 `yudi-icc-sampler-v1` 解析器不得直接复用于后续阶段，必须显式声明新 domain/schema。该报告中对 stage31 未验收的结论只适用于重新界定后的 CM3/FW_INIT；HFI 与 EXEC 同样没有真机成功证据。

本节由 S2 EXEC 线归档，供 S0 集成。审计基线为 `591a95bc`，只覆盖现有 `YudiGpuMemOps`、ring/fence/CP、GMU memory planner、stage20/21/22 与其 XNU/IOKit backing。**没有新增 XNU 平台后端、没有 stage33 探针实现、没有 MMIO/SMMU/CP 写入、没有新候选镜像或设备操作。** 通用 BO 的 `2^48` 对齐/地址防御上限不是 yudi 可映射 48 位 IOVA 的证据；stage19b 实测 SMMU `UBS=48/OAS=36/IAS=32`，真实 CP IOVA 窗口仍必须来自 CP 域配置和硬件证据。

#### A. 真实平台能力逐项矩阵

| `YudiGpuMemOps` / 接入项 | 现有可复用实现与证据 | fake/离线部分 | 缺口与下一项证据 |
| --- | --- | --- | --- |
| 连续物理页 alloc/free | [yudi_smmu_memory_io.cpp](file:///home/gaojie/work/UniXNU-Yudi/worktrees/gpu-exec/scripts/yudi-gpu/yudi_smmu_memory_io.cpp) 用 `IOBufferMemoryDescriptor::inTaskWithPhysicalMask` + `kIOMemoryPhysicallyContiguous` 分配固定 96 页（384 KiB），`prepare/getPhysicalSegment` 取 PA；release 为 `complete/release`。stage20 按 `output_bits=36` 调用，stage21 按实测 OAS。 | fake arena 支持 4 KiB 到 `2^48` 的 2 次幂对齐、溢出和失败注入。 | 现有 XNU 实现是**固定尺寸、单池、GMU 表/backing 专用**，不是通用 allocator；无任意 `bytes/align`、分散页、引用计数或空闲复用。需泛化或另建薄适配，但不得与 `YudiGmuMemory` 竞争。 |
| IOVA 分配、PA/device address、地址宽度 | GMU planner 只接受调用方给定的 GMU VA（HFI `0x60100000`、log `0x60104000` 及固件预分配 VA），生成 stage-1 表；`YudiGmuMemoryBlock` 同时保存 u32 IOVA 与 u64 PA。stage21 固定 `input_bits=32`、`output_bits=geometry.output_bits`。 | fake 返回 `device_address=physical`，map 只记录调用方 IOVA；BO 层只有通用 `<2^48` 防御检查。 | **没有通用 IOVA allocator**，没有 CP 域窗口/空洞管理，也没有 ring/fence/IB/SQE/power-up 的已验证 IOVA。需 CP SMMU CB/ASID、IAS/UBS/OAS、窗口、TTBR 和 reserve 证据；不得把 GMU VA 或 fake PA 当 CP IOVA。 |
| cache clean/invalidate、CPU/device ordering | `yudi_smmu_memory_publish_range()` 读 `CTR_EL0`，对每行 `dc cvac` 后 `dsb sy`；`publish_tables/backing` 复用。`read_descriptor` 仅 `dsb ld`。stage22 `YudiGmuLoadIo.clean` 逐段调用同一函数。 | fake 记录 CLEAN/INVALIDATE/CLEAN_INVALIDATE 次数和范围，不执行真实缓存操作。 | **只有 clean**，没有 device→CPU 的 `dc ivac/civac` 适配；fence 轮询所需 invalidate、ring 发布顺序和 fence acquire barrier 未在真实 XNU 后端实现。还需确认 SMMU coherent-walk 与各 BO 的 outer-shareable/cache 属性；clean 成功不等于 DMA 或页表 walk 已完成。 |
| SMMU SID/CB/ASID、权限、fault 归属 | `yudi_smmu_context` 已实现一次性 GMU **bank2/SID5/mask0x400/slot0/ASID5** review、ACTLR、TLB invalidate、enable 和 attach；`yudi_smmu_audit` 可读取 FSR/FAR、route 与所有权。stage21 context 使用 `coherent_walk=1`、`stall_on_fault=0`、`continue_after_fault=1`，映射属性为 RW+PRIV、非 cache。 | 主机测试覆盖选择、ASID 冲突、quiesce 和失败保留。 | 这些常量与状态机是 **GMU SID5 专用**，不能直接指定 CP 的 SID/CB/ASID。CP 域的 stream mask、bank、ASID、权限（是否 PRIV）、fault 记录归属和中断号均待取证；需证明 CP master 静默后才能改 route。 |
| ring/fence/IB/SQE/power-up 映射属性 | GMU planner 只描述 firmware TCM/cache/noncached、HFI/log 和页表；其属性是 GMU kernel RW+PRIV、无 `IOMMU_CACHE`。 | BO 现有 READ/WRITE/UNCACHED/CONTIGUOUS；ring/fence/CP 只要求已 mapped 的 BO，不区分角色，也没有 PRIV/COHERENT 请求位。 | 没有任何 CP BO 的真实映射证据。ring/WPTR、RPTR-shadow/fence 页、IB、SQE 指令和 power-up 表的 cache/shareability/privilege/32 位地址限制必须分别由 yudi gen7 与 SMMU 配置确认；不能统一套用 GMU noncached 属性。建议最小增补 `YUDI_GPU_BO_PRIV`/`COHERENT` 请求位，由真实后端验证，不允许 fake 自动视为平台已接受。 |
| 失败后禁止 unmap/free 的资源保留责任 | stage21 一旦尝试 context 写，失败即 `poisoned/retain_resources/keep_cx`；活动 context 或失败路径把 descriptor 指针清空并**故意保留到本次 boot**。stage22 session 接管同一 memory。 | BO 原有 poisoned 拒绝 release；但没有显式 retain 回调、原因或幂等隔离记录。 | XNU 层尚无“按 BO/映射记录保留原因并供后续显式 teardown”的统一台账；CP ring/fault 后还必须保留页表、CB、CX 和 SMMU route，不能只保留 descriptor。建议最小增补可选 `YudiGpuMemOps.retain(reason)` 与 `yudi_gpu_bo_retain()`，只记录/转发隔离，不执行 unmap/free/reset；自动 teardown 仍不在范围内。 |

**适配结论：** 现有代码足以复用连续物理池的分配/取 PA 和 clean 发布原语，但不足以构成完整的真实 `YudiGpuMemOps`。本轮**不新增平台适配代码、不修改 BO 接口实现**，只提交上述缺口和两项最小接口建议（PRIV/COHERENT 属性、retain 隔离），避免在缺少 XNU API/SMMU 证据时制造已可用的假象。下一步应由 S0/平台线提供 CP 域与 IOVA 证据后，在 `yudi_smmu_memory_io` 或同类薄适配层实现 `alloc/free/map/unmap/cache_sync/retain`，并直接把 `YudiGpuMemOps` 交给 BO；不允许让 ring/CP 直接调用 IOKit 或绕过 BO。

#### B. stage33 目标与硬门

stage33 仅是未来的**最小 gated CP/IB 探针设计**，当前 `hardware_tested=false`，且**不建议现在生成真机 CP/IB 候选**。实现前必须同时满足：

1. 默认不进入内核 archive、不分发；只有显式构建开关和唯一 `yudi-gpuclk=33` 才允许运行，重复参数/重复分发拒绝。
2. S1 已证明 CM3/HFI ready；stage22 仅装载、stage23 仅 prepare 都不算 HFI/CP ready。GMU/HFI 故障或 poison 时拒绝。
3. CP 对应 SMMU 域的 SID/SMR mask、CB、ASID、IOVA 窗口、RW/PRIV/cache 属性、fault/IRQ 归属已经由 yudi 运行时证据确认；stage21 的 GMU SID5 不得复用为 CP 结论。
4. GX/GPUCC/reset 状态与 CP idle/quiesce 可证明，且没有其他 GPU 客户端或显示提交正在使用 CP。
5. 真实 BO 后端满足地址宽度、对齐、连续/非连续、cache 与保留契约；ring/fence/IB/SQE/power-up 的 IOVA 均在各自已核实窗口。
6. yudi 自己的 `gen7_reg.h`/PM4 已核实 CP_RB_*、CP_SQE_*、`CP_THREAD_CONTROL`、`CP_ME_INIT`、INDIRECT_BUFFER 与 fence event 的偏移/opcode/ payload。当前 `YUDI_A730_CP_REF_*` 和 A740 对比值只能作主机配置，不得作为硬件事实。
7. 最终链接 archive 与候选 hash、boot session、日志持久化和符号门证据齐全；缺少任一项只能离线 dry-run。

#### C. 允许的 BO 与 MMIO/命令写入集合

- 仅允许本次探针新建并登记的 ring、独立 fence 页、一个 IB 页、已验证 SQE 缓冲区、已确认的 A730 power-up 表及其页表/保留记录。
- 仅允许对上述自有 BO 的 CPU 映射做初始化、clean 和 fence acquire 所需 invalidate。
- MMIO 白名单仅限已核实的 `CP_RB_BASE/CNTL/RPTR_ADDR/RPTR/WPTR`、可选 `CP_SCRATCH`、`CP_SQE_INSTR_BASE` 与可选 `CP_SQE_CNTL`；所有写均经过平台 window/offset 白名单和单次阶段 flush。
- 命令包仅限 `CP_THREAD_CONTROL`、`CP_ME_INIT`、一个 `CP_INDIRECT_BUFFER`、一个已知 `CP_NOP`，以及已核实的 fence event。
- 禁止写 GMU/ICC/RPMh/GPUCC/GX/BCR/reset、BV/preemption、CP_APRIV/protect、任意 IRQ clear、任意 SMMU route 或扫描物理地址；禁止 ZAP/shader/绘制/显示提交，禁止第二次 IB。

#### D. 顺序与停止点

1. 打印 gate、build/archive hash、session 和全部前置检查；任一缺失在任何 CP/SMMU 写之前退出。
2. 分配并映射 BO，记录角色、IOVA、PA、字节数、对齐和属性；拒绝 ring/fence 同 BO、同 IOVA 或区间重叠。
3. 清零 fence 页与 ring，clean；验证 SQE/power-up 内容和 cache 发布。
4. 编程 RB_BASE/CNTL/RPTR_ADDR/WPTR（及可选 scratch），读取并校验初始 RPTR；异常立即停止。
5. 编程或回读校验 SQE base；若已安装但不匹配，停止，不覆盖未知固件。
6. 首次 CP init 使用 **unfenced + 有界 idle**，避免 ME_INIT 前依赖 event write；只有该路径已被真实证据支持时才允许 fenced。
7. 提交一个只含已知 NOP/固定 payload 的 IB；记录 IB IOVA、dwords、ring 索引、WPTR 和 fence。
8. 有界等待 fence/ idle；一旦完成立即停止，不提交第二帧、不清 IRQ、不销毁资源。

#### E. 失败、quiesce 与人工重试

- 任一 MMIO 失败、RPTR 非法、idle/fence 超时、cache 失败、SMMU FSR/FAR 异常或未知 DMA 活动，都进入 `RETAINED`。
- **禁止 unmap/free 相关 BO，禁止撤销页表/SMMU route/CB，禁止清空 RPTR/WPTR、重建 ring 或重新提交 CP init。** 页表池、descriptor、ASID/CB/SID 租约和 CX/GX 投票同样保留到本 boot 之后的显式 teardown。
- 保留 `YudiGpuRing.next/rptr_shadow/last_fence/submissions/programmed/poisoned`、`YudiA730Cp.done/poisoned/writes/fence/me_init_mask`、每个 BO 的 `poisoned/retained/retain_status/iova/mapped_bytes`、失败阶段、原始寄存器和 FSR/FAR。
- quiesce 只允许只读检查 CM3/CP reset、RPTR 变化、FSR/FAR 和必要的静默等待；不得用循环写 WPTR 代替恢复。
- 默认自动重试次数为 **0**。人工重试必须先导出本次结构化证据，由 S0/硬件负责人确认 CP 已静默、无剩余 DMA、fault 已读取，并完成经批准的 reset/新域建立；随后使用全新 BO/ring/fence 周期，不能复用旧 in-flight 序号或映射。

#### F. `yudi-exec33-v1` 结构化日志字段

每行带统一前缀 `yudi-exec33-v1`，至少覆盖：

```text
gate stage=33 enabled=... build=... archive_sha256=... session=...
prereq gmu=... hfi=... smmu_cp=... gx=... cp_reset=... sqe=... pm4=... iova_window=...
bo role=ring|fence|ib|sqe|pwrup iova=... pa=... bytes=... align=... flags=... cache_rc=...
rb base=... cntl=... rptr_addr=... initial_rptr=... wptr=... rc=...
sqe op=program|check lo=... hi=... expected=... rc=...
submit phase=cp_init|ib words=... next=... wptr=... fence=... ib_iova=... ib_dwords=... rc=...
poll phase=idle|fence rptr=... next=... wptr=... value=... target=... elapsed_us=... rc=...
smmu fsr=... far=... cb=... sid=... asid=... fault_owner=...
retain phase=... ring_poisoned=... cp_poisoned=... bo_poison=... retained=... unmap=denied free=denied
summary rc=... phase=... submissions=... fences=... timeouts=... cache_errors=...
```

`rc=0` 只在 gate、所有写入/回读、IB 提交和目标 fence 均按合同完成时成立；超时和保留必须使用非零阶段码，不得只打印 `probe rc=0`。

#### G. 必测负例

gate 关闭/重复参数、GMU/HFI 未 ready、CP SMMU 域缺失、GX/reset 未知、SQE/PM4 未核实、BO 地址或属性越界、ring/fence 别名、SQE readback 不符、各阶段 MMIO 写失败、RPTR 越界/非法、idle/fence 超时、cache clean/invalidate 失败、SMMU fault、重复分发、越权 GMU/ICC/GPUCC/BV/APRIV/IRQ 写尝试，以及失败后任何 unmap/free/撤销页表/清 RPTR/WPTR 路径。

#### H. S4 符号与日志合同边界

当前 `candidate-591a95bc` 的 gmu-clock-link-only 内核**不应被要求包含 exec 符号**。只有未来显式链接 exec 探针的候选才使用强符号门：`_yudi_gpu_bo_*`、`_yudi_fence_*`、`_yudi_gpu_ring_*`、`_yudi_a730_cp_*`，以及实际 platform adapter 的 `_yudi_exec33_*`（若实现）。`yudi_gpu_pm4_type7` 必须强定义；允许的跨对象依赖仅限 `_yudi_gpu_bo_*`、`_yudi_fence_*`、`_yudi_gpu_ring_*`、`_yudi_gpu_pm4_type7` 和 compiler stack guard。禁止 undefined 的 IOKit/libc 分配、未审计 MMIO、设备 reset 或 ICC/GMU 发送新依赖。

日志验收必须显式提供 stage33 schema/line contract；现有验收器对 31+ 无内置映射。必要正则至少包括唯一 `yudi-gpuclk=33`、`yudi-exec33-v1 gate`、`prereq ... ready=1`、`summary rc=0 phase=done` 和对应 `bo/rb/sqe/submit/poll` 行；禁止 `unmap=allowed`、`free=allowed`、`retry>0`、`send_allowed=1`、`cm3_release=1`、`hfi_init=1`、`bv_ring=programmed`、`apriv_write=1` 及越权 window 写入。缺行、错误 schema、重复 session、流损失或非零 probe rc 均失败；负例必须验证禁用 gate、缺失前置和故障保留不会被误判为成功。

给 S4 的未来日志 `--expect` 正则草案（仅用于真正的 stage33 候选，当前不得执行或据此放行）：

```text
\byudi-gpuclk=33\b
yudi-exec33-v1 gate .*stage=33 .*enabled=1
yudi-exec33-v1 prereq .*gmu=ready .*hfi=ready .*smmu_cp=ready .*gx=ready .*cp_reset=quiescent .*sqe=verified .*pm4=verified
yudi-exec33-v1 bo role=ring .*cache_rc=0
yudi-exec33-v1 bo role=fence .*cache_rc=0
yudi-exec33-v1 bo role=ib .*cache_rc=0
yudi-exec33-v1 rb .*initial_rptr=[0-9]+ .*rc=0
yudi-exec33-v1 sqe .*rc=0
yudi-exec33-v1 submit phase=cp_init .*rc=0
yudi-exec33-v1 submit phase=ib .*rc=0
yudi-exec33-v1 poll phase=fence .*rc=0
yudi-exec33-v1 summary rc=0 phase=done
```

禁止正则（通过 line-contract negative cases，而不是放宽成功匹配）：

```text
unmap=(allowed|done|ok)
free=(allowed|done|ok)
retry=[1-9][0-9]*
send_allowed=1
cm3_release=1
hfi_init=1
bv_ring=programmed
apriv_write=1
(icc|rpmh|gpucc|gx_reset).*write=(allowed|done)
```

给 S4 的未来内核符号合同使用 `kernel_symbol_gate.py --require` 的**精确符号名**；该工具没有正则 `--require`。只有显式链接 exec archive 的候选才要求下列符号全部 defined/external/non-weak，当前 `candidate-591a95bc` 不要求：

```text
_yudi_gpu_bo_alloc
_yudi_gpu_bo_map
_yudi_gpu_bo_unmap
_yudi_gpu_bo_cache_sync
_yudi_gpu_bo_release
_yudi_gpu_bo_range_valid
_yudi_fence_init
_yudi_fence_arm
_yudi_fence_value
_yudi_fence_wait
_yudi_fence_observe
_yudi_gpu_ring_program
_yudi_gpu_ring_submit_words
_yudi_gpu_ring_submit_words_unfenced
_yudi_gpu_ring_submit_ib
_yudi_gpu_ring_read_rptr
_yudi_gpu_ring_write_wptr
_yudi_gpu_ring_idle
_yudi_gpu_ring_irq_wait
_yudi_gpu_pm4_type7
_yudi_a730_cp_config_init
_yudi_a730_cp_init
_yudi_a730_a740_diff
```

未来实现 `yudi_exec33_*` platform/probe 后，再增加其入口与状态符号；当前不虚构名称。独立 arm64 BO/fence/ring/CP 对象仍禁止出现 IOKit/libc 分配等未解析外部符号；最终 XNU adapter 可以引用由内核解析的 IOKit/XNU 符号，但最终内核不得留下 unexpected undefined，也不得新增 ICC/GMU 发送、设备 reset 或未审计 MMIO 依赖。符号存在只证明链接，不证明 stage33 在硬件上执行。

### 4.7.43 ICC commit 三态提交证据与 GMU 安全拒绝（2026-12-13，主机侧）

核心 `yudi_icc_commit.[ch]` 已移除 `yudi_gmu.h` 依赖，改用中立的 `YUDI_ICC_XFER_OK/PENDING/TIMEOUT/REJECTED` 和 `YUDI_ICC_SUBMISSION_UNKNOWN/NOT_SUBMITTED/SUBMITTED`；GMU 绑定拆到 `yudi_icc_commit_gmu.[ch]`，只在适配层映射 `YUDI_GMU_DDR_*`。arm64 核心对象没有 GMU 未定义符号。

每次 transport 调用必须显式填写 submission；零初始化是 UNKNOWN，表示“可能已写出”，不再默认未提交。`YudiIccCommitResult` 分别记录 `transport_calls`、`submitted_segments`、`succeeded_segments`、`segments_done`、`active/last_segment`、`last_complete`、`partial_send`、`generation_changed_after_send`、`protocol_error`，并独立区分 `retained`、`hardware_retained` 与 `ledger_unsynced`。`sent` 只表示至少一段已提交或状态不明。

no-change 在 `yudi_icc_commit_run()` 仍为 `OK + no_change=1 + sent=0`，GMU 适配转为 `YUDI_GMU_DDR_REJECTED=3`；只有零 transport 调用的证据/计划拒绝，或唯一一次调用被明确证明 NOT_SUBMITTED、`REJECTED`、complete=0、cleanup=0 且无 generation 变化，才允许返回 3。任何前段成功、UNKNOWN/SUBMITTED、partial、generation 变化、cleanup 失败或协议矛盾都 retained，GMU 按 TIMEOUT/PENDING/硬失败 poison，不能整批重试。账本未同步不等于 TCS 硬件仍需保留；全部 payload 完成后的 ledger publication 失败单独标记。

R3 复审的四个 OPEN 已在主机侧闭合：`partial_send` 与 `safe_reject` 统一由“是否已有成功段、SUBMITTED/UNKNOWN 段或调用前内部异常”判定，adapter 不再另算一套计数。首次且唯一一次明确 `NOT_SUBMITTED + REJECTED + complete=0`、零成功/提交/sent、cleanup=0 且 generation 不变时，核心为 `partial_send=0/retained=0/hardware_retained=0/safe_reject=1`，adapter 返回 DDR 3；多段中前段已成功或可能写出后，后段即使明确 NOT_SUBMITTED 也不得返回整批可重试 3。缺 ledger/transport/ib_kbps 及 inactive/mismatch 请求统一保留具体 `INPUT/EVIDENCE` 错误，并记录 `last_status=REJECTED`、`safe_reject=1`、`ledger_unsynced=1`；空 binding 无法记录，是唯一例外。`exec_next/exec_done` 异常标记 `PROTOCOL/protocol_error=1`，由同一失败收尾强制 `safe_reject=0` 并 retained；即使 `exec_next` 在零 transport 调用时异常，也不允许 `retained=1` 与 `safe_reject=1` 并存。

新增回归覆盖 no-change→3→GMU PREREQUISITE/不 poison/CM3 不释放及同 session 去 freshness 后重试成功、**首段 NOT_SUBMITTED+REJECTED→ddr=3→真实 `yudi_gmu_start()` 返回 PREREQUISITE/不 poison/CM3 不释放→修正 transport 后同 session 重试成功**、预检字段归因、分别注册的 REJECTED+SUBMITTED 与 REJECTED+UNKNOWN 协议矛盾、两段计划的第二段 REJECTED/TIMEOUT/PENDING/cleanup 失败、段间和第二段后 generation 变化，以及 commit 层 `exec_next/exec_done` 异常注入（真实 txn 实现 + 调用点故障注入）。两项有效性变异均被测试捕获：把 `sent=1` 提前到 transport 调用前导致 GMU 重试回归断言失败；删除 `exec_done` 异常 retained 导致 fault 测试断言失败；变异后源码已恢复并核对哈希。完整共享套件 rc=0；这些仍是主机假 transport 证据，真实 XNU transport/client census/owner/freshness 未闭合。

### 4.7.44 Runtime census/lock/floor 离线证据模型（2026-12-14，纯离线）

新增 [yudi_icc_census.h](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/yudi_icc_census.h)/[.c](file:///home/gaojie/work/UniXNU-Yudi/UniXNU-yudi/scripts/yudi-gpu/yudi_icc_census.c) 和主机测试，只做 known-writer、证据身份、写阶段、generation/freshness、cleanup 与 floor 来源的结构化分类。**没有 MMIO/RPMh/DDR 发送、没有接入 `YudiGpuClockProbe.cpp` 或 stage30 sampler、没有安装 XNU transport、没有连接 CM3/HFI 释放。** `send_allowed=0`、`real_ddr_commit=0`、`absolute_commit_allowed=0` 是模型硬限制，不是运行时测量结果。

**已知 RSC 写者盘点（静态源码 + 已归档证据，不是全系统枚举）**：

| 条目 | 当前证据边界 |
| --- | --- |
| 键盘 LDO12/LDO13 regulator | `YudiKeyboardProbe.cpp` 直接在 apps RSC 上选择空闲 TCS0–2，写 WAIT/MSGID/ADDR/DATA/ENABLE、trigger，轮询 CMD STATUS COMPLETE，随后清 ENABLE/WAIT/IRQ/CONTROL。route28d 新 session 中六次 LDO 写有 `status=00010101 ok`；这证明该次键盘写执行，不证明统一锁、全局 owner、RSC generation 或 DDR commit。 |
| display voter1 / 独立 display RSC | stock FDT 给出 `0xaf20000`、DRV0、2 个 TCS、wait mask=1；XNU display 的实际 RPMh/ICC 写者、锁、TCS 与完成序列未完整枚举，不能复用 apps DRV2 结论。 |
| GPU/ICC 诊断 | stage25/28/29/30 是 command-db、RSC 历史和只读 sampler；`yudi_icc_send_batch()` 是已有受控发送原语，但没有证据表明 stage30 调用它。ICC commit 六对象已可进入 archive 做链接验证，真实 `YudiIccCommitTransport.send_segment` 尚未安装。 |
| 未来 `ddr_commit` | 只有核心/GMU binding 和假 transport 测试；不得把对象入 archive 或链接锚点解释为已发起 ICC/RPMh/DDR 提交。 |

注册表只预置上述四个静态已知条目，`all_system_writers_complete` 与 `unknown_writers` 缺省均为 **UNKNOWN**。摘要统一保留三态：**0=UNKNOWN、1=NO_UNKNOWN_WRITERS、2=UNKNOWN_WRITERS_PRESENT**；registry 与 lock 都不得把 UNKNOWN 压成“确认缺席”。只有 `NO_UNKNOWN_WRITERS` 且 `all_writers_current=OBSERVED` 时，`all_writers_current` 才为真。任何其他 regulator、DCVS、display、AOP 协处理器或扫描根之外的写者都不能被“清单中没有”推断为不存在。

**统一锁与写阶段证据**：`YudiIccCensusWrite` 分开记录 TCS selection、MSGID、ADDR、DATA、CMD ENABLE、WAIT、trigger、completion 和 cleanup，并保留 writer/domain/voter/tcs、expected/complete/cleaned commands、polls、TCS STATUS、transport rc/calls、cleanup rc、ledger/observed/RSC generation 和 freshness。`YudiIccCensusLock` 分开记录 ownership、RSC generation、统一锁、跨 voter 顺序、全部已知写者当前性和未知写者缺席；任一缺省 UNKNOWN 都不会被转成 0、idle 或 complete。锁必须覆盖键盘直接写、未来 apps ICC request/recompute/select/write/trigger/poll/cleanup，以及 display voter1 的跨域顺序；当前没有证据证明这些路径共享同一把锁。

**身份与重放**：census ledger 绑定 16 字节非零 boot session 和单调 read sequence；ledger/evidence 任一会话全零、双方不匹配、sequence=0、重复或回退均拒绝。**只有身份验证失败不推进 `last_sequence`；身份有效后的 cleanup/protocol/stale-generation 等业务观测仍推进高水位，以防同一记录被重放。** 完整 commit 资格要求 ledger 已绑定且 `current_generation` 非零，并与 ledger/observed generation 精确一致；0 不再是通配符。旧 generation、非当前 RSC generation、非 `FRESH_CURRENT`（包括 `READ_STABLE_ONLY`）均阻止 commit 资格。payload 完成与事务 cleanup 分开：所有命令 COMPLETE 且 TCS STATUS 非零只构成 `payload_complete`；cleanup 阶段和逐命令清理计数也成功才构成 `complete`。部分 cleanup、旧 generation/freshness、协议矛盾或未知写出均 retained，不能作为整批安全重试。`ledger=NULL` 的 isolated 模式只用于 transport 分类，标记 `bound=0`，commit 资格恒为 0。

**send_batch/transport 三态映射**：预检参数/busy 失败且明确零 MSGID/ADDR/DATA/ENABLE/WAIT/trigger 时可 NOT_SUBMITTED；`-3` 可能发生在部分命令字写出之后，保持 UNKNOWN；`-5` 在 trigger/轮询之后，若无显式 SUBMITTED 或完整 COMPLETE 证据也保持 UNKNOWN。只有 transport 明确 SUBMITTED 或完整 payload 证据才可 SUBMITTED。`REJECTED+SUBMITTED/UNKNOWN` 是协议矛盾；显式 NOT_SUBMITTED+REJECTED 仍须满足唯一一次调用、零命令字/trigger、cleanup 成功和 generation 当前，才可 safe reject。timeout、cleanup、generation、freshness 字段独立保留。

**Floor 快照、来源与 lock 绑定**：节点 `YudiIccCensusFloor` 只保存 node/domain/provenance/runtime/stock 证据；一次快照的 boot session、read sequence、ledger/observed/RSC generation 和 `rsc_generation_valid` 统一放在 `YudiIccCensusFloorSnapshot`，节点不再用自己的 sequence 代替快照身份。同一快照的节点 domain 必须一致。`classify_floors(ledger, snapshot, ...)` 拒绝未绑定/零 session、跨 session、sequence=0/重复/回退和 generation 不匹配；身份失败不推进高水位。每个身份有效的新快照都会替换 ledger 中最近一次 floor 状态，**包括 unresolved、generation 过期或非 current 快照**，从而立即作废旧 ready。`classify_lock()` 不再相信 `l->floor_ready=OBSERVED`，而要求 lock sequence 高于最新 floor sequence，且 domain/voter、ledger/observed/RSC generation 与该快照及 ledger 当前代次全部一致。`ledger=NULL` 的 isolated floor 只做来源分类，`floor_bound=0/floor_source_ready=0`，不能授权 lock。

`explicit_zero` 永远不是运行时事实；真实逐节点观测必须属于上述已绑定快照并带 runtime-observed 声明。等价的 stock 零初始化路径必须有固定源码/版本、当前 XNU 适用证据和独立验证，不能只因 Linux `get_bw` stub 返回 0 就把当前 XNU 节点标为已证实。混合来源分别统计 runtime/stock-equivalent/unresolved 节点；只要仍有 unresolved，`floor_source_ready=0`，且 floor 分类本身永不开放 commit。

**输出域与阶段门**：stage40 使用独立的 **`yudi-icc-census-v1`** 记录/summary schema；`yudi-icc-sampler-v1` 的严格记录、字段顺序和 summary 不被扩展或污染。阶段编号固定为：**stage31=仅 CM3 release/FW_INIT；stage32=HFI INIT + 匹配 ACK；stage33+=EXEC/CP/ring/fence；stage40=独立 census 只读快照**。stage40 不复用 stage30 两轮采样输出，也不访问 display。本模型不改变任何阶段的真机验收状态。

**stage40 第一片（2026-12-14，离线/归档验证，未上机）**：新增 `yudi_icc_census_probe.[ch]`、`yudi_icc_census_xnu.[h/cpp]` 和 `scripts/yudi_icc_census_log.py`。启动参数仅接受唯一 `yudi-gpuclk=40`，分发在 stage30/29 之前独立返回，不进入 CX/clock 写序列。实际访问范围仅为既有 stock-FDT apps RSC `0x17a20000` 的只读映射、DRV2 `0xd00` TCS 几何、`HW_CONFIG` 和 8 个 TCS 的 control/status/enabled/wait 及每 TCS 16 个 CMD 的 MSGID/ADDR/DATA/STATUS；不读取 display `0xaf20000`，不写 TCS/CMD/ENABLE/WAIT/CONTROL，不 trigger、不清 IRQ、不做 cleanup 写，也不调用 `yudi_icc_send_batch`、`yudi_icc_commit_run` 或安装 RPMh/DDR transport。读失败保留 status=2 且数值输出 null，不编码成硬件零；TCS/CMD 序号严格递增，summary 的 records/read_errors 必须与实际记录一致。

输出包含四个 static-known writer，但它们的 `runtime_observed=0`，所有写阶段为 `NOT_ATTEMPTED`；本轮没有给键盘或 display 写者伪造 selection/trigger/completion/cleanup 证据。ownership、RSC generation、unified lock、cross-voter order、all-writers-current、unknown-writers-absent 保持 UNKNOWN；floor 为 `NOT_ATTEMPTED`、`floor_bound=0/floor_source_ready=0`，不生成 150 节点，也不把 explicit-zero/get_bw=0 升级为 STOCK_ZERO_PATH。summary 固定 `commit_eligible=0`、`send_allowed=0`、`real_ddr_commit=0`、`absolute_commit_allowed=0`。严格解析器校验 session/连续 sequence/字段枚举/计数/唯一且最后的 summary、null 读值和权限字段；真实 stage30 `1992AA1E` 日志不能作为 census 成功，census 记录也不能被 stage30 解析器接受。上述仅为主机测试与 arm64/archive 编译事实，**没有 stage40 真机日志，也不证明任何真实写者、锁、owner、generation、floor 或 DDR 状态**。

**R9 修复（2026-12-14，主机回归）**：run/writer/lock/floor/geometry/TCS/CMD/summary 的唯一序号事实源是 `probe.next_sequence`；adapter 不再维护第二套 `sequence`，也不再用旧高水位回写。每次取号在 `UINT32_MAX` 处返回 0 并置 `seq_overflow`，调用方立即停止，不输出 seq=0，也不伪造可通过的 summary；截断日志只能被验收器拒绝。成功 stock-apps 固定为 **145 条、seq=1..145、summary seq=145**。失败 profile 按实际阶段校验：session 解析失败只允许显式零 UUID、`session_parse_rc!=0/bound=0/summary.rc=-80` 且无 geometry/TCS/CMD 的 **8 条 early-unbound**；voter config/window 等 geometry 前失败为 **8 条、summary seq=8、非零真实 rc**；已尝试 HW_CONFIG 后的失败为 **9 条、summary seq=9**。HW_CONFIG 读失败输出 `hw_config=null/hw_read_status=2/cfg_attempted=0/cfg_rc=-82`，且绝不把初始化 0 传入 config parse；其他 config parse 失败保留 `cfg_attempted=1` 和真实负 `cfg_rc`。采集中途失败允许部分 TCS/CMD，但 summary 计数和实际记录一致。

成功运行必须是 bound、`cfg_attempted=1/cfg_rc=0`、stock voter0 几何（controller/window/drv/tcs_offset/wait mask 固定）、`total_tcs=8`、`max_tcs` 为 HW_CONFIG 合法 6-bit 值且成功范围 `8..16`、8 个不同 TCS 和每 TCS 16 个不同 CMD；不支持的 0/7-TCS 或 `max_tcs<total_tcs` 只能作为明确失败 profile，不能通过协同修改 summary 冒充成功。writer ID 1..4 与 voter/kind/name 固定映射，run 的 stage/voter/domain/geometry source/runtime enumeration/display/read-only 字段、writer/TCS/CMD generation/freshness、lock/floor 三态及 `summary.unknown_writers=0(UNKNOWN)` 均逐项校验。读状态 **0=OK、1=NOT_READ、2=ERROR**；非 OK 值必须为 null，并计入未完成/非 OK 读取统计，`rc=0` 不得共存。`masks_valid=1` 要求该 TCS 四个状态和全部 16 个 CMD_STATUS 均 OK；否则两个 mask 必须为 0。parser 从实际 CMD_STATUS 重算 complete/ok mask，拒绝不一致、部分 mask 或失败后仍声称 valid。JSON 内部行号通过旁路数组传递，`_line` 及其他额外字段、bool/string/array/null/超范围整数和 session/bound/rc 矛盾统一作为 `ParseError`/明确 CLI 拒绝；stage30 隔离规则未改。新增仓库内 IOKit host stub 直接编译真实 XNU adapter，覆盖成功、零 session、window 失败、HW_CONFIG 失败、CMD_STATUS 中途失败、sequence 重复/回退/gap/回绕及 summary 后追加，不依赖 s4-verify 目录，也不构成真机或 MMIO 证据。

**B49C2E5D 真实 stage40 快照离线解码（2026-12-14，无新增设备/构建操作）**：新增 `scripts/yudi_icc_census_decode.py` 与聚焦测试，复用既有 `analyze-yudi-rsc-history.py` 的 cmd-db loader/BCM 常量及 `scripts/data/yudi-gpu-waipio-icc-topology.json`，固定 Linux 来源仍为 `202c7eaa479bdee197467e5e9c044a0d07234bf6` 的 `include/soc/qcom/tcs.h`、`drivers/soc/qcom/rpmh-rsc.c`、`drivers/interconnect/qcom/bcm-voter.c` 与 `drivers/interconnect/qcom/waipio.c`。一次采集的 stream/early 两个视图规范化后 145 条记录完全一致，只计一次；输入 SHA-256 分别为 `f06166f7…fc46e` 与 `6b0b7b53…2caf`。TCS0 slot0–15 共 16 个非空 CMD，TCS1–7 均为 0；16 个地址均可映射为 MC0、SH1、SH0、SN2、SN0、CN0、ACV、SN1、SN0、MM1、MM0、CN0、CE0、QUP2、QUP1、QUP0，VCD/payload 按静态定义解码；其中 **QUP1/QUP2 为零 payload，QUP0=`0x60004001`、COMMIT=1/VALID=1/X=Y=1**，不能统称为“QUP 系列全部零 payload”。**16 项全部为 `HISTORY_OR_STALE_UNKNOWN`、`DECODED_CURRENT=0`，UNKNOWN 地址/资源=0**；这只表示静态映射成功，不表示当前写者、当前 voter 聚合或 generation。

**键盘 writer-v1 有界观测（2026-12-14，主机验证，未上机）**：`YudiKeyboardProbe.cpp` 新增独立启动参数 **`yudi-kb-rpmh-trace=1`，默认关闭**；不使用 `yudi-gpuclk=40`，不混入 `yudi-icc-census-v1`。开启后使用 `yudi-icc-writer-v1` JSON 域、真实 boot session 和从 1 连续递增的 seq；session 解析失败只输出显式零 UUID 的 unbound run。六次既有 LDO 写分别记录 `op/tcs/ldo/offset/address/data/msgid`、WAIT/MSGID/ADDR/DATA/ENABLE/TRIGGER 写入值、既有轮询的首次/最终 CMD_STATUS、polls、complete/issued 位，以及成功时的 DISABLE/WAIT_CLEAR/IRQ_CLEAR/CONTROL_RESTORE 清理写入；超时保留真实 rc，不伪造 cleanup 完成。写入值不是 readback；除原有轮询与超时路径外没有新增 MMIO 读，也没有改变写序、delay、retry、cleanup 或 IRQ 操作。主机会编译真实键盘 C++ 并逐次比较 trace off/on 的完整 MMIO 读写序列：成功六写与单次 5000-poll 超时均一致，关闭时无 writer-v1 记录。IOLog 会增加墙钟开销，**trace 与原实现耗时不保证相同，不能用于超时时间认证**；原有显式 delay 与控制流保持不变。独立 `scripts/yudi_icc_writer_log.py` 校验六次 op、phase 顺序、固定 offset/value/write_kind、seq/session、poll↔summary 和 cleanup 绑定、成功/失败与有限计数；COMPLETE 和 cleanup 仍不证明全局 RSC/DDR completion、统一锁或跨 voter 顺序，owner/generation/freshness 保持 UNKNOWN。

**R13/R14 writer 修复（2026-12-15，主机回归与旧真实日志离线验证）**：DE17044B 真实 stream 的 writer-v1 应为 **run1 + 6×14=85 条、seq=1..85**，实际 85 个 marker 中只有 **79 条完整 JSON**；seq **17、31、32、36、54、60** 的共同前缀在 `session_parse_rc` 后被并发 CoreAnalyticsHub 文本截断，另有六条无 marker 的 JSON 续片。旧 parser 在第一条坏行（stream 行 753）拒绝，新 parser 对原日志及 `--allow-partial --allow-failure` 仍必须 **rc=1 / invalid JSON**，不得恢复拼接、忽略坏行或把六个旧格式 `ok` 行当作 writer-v1。六个 summary 虽为 rc=0/polls=1/status=`0x00010101`/cleanup=1，也不能把这次结构化日志称为完整成功；early 仅有 run seq=1 是快照时间边界，writer 验收以连续 stream 为主。旧格式六行 `yudi-keyboard: rpmh ... ok` 保留为独立的后续键盘上下文，不删除、不替代结构化记录。

生产实现现在由 `writerEmit()` 在 **768 字节栈缓冲区**内用 `snprintf` 写公共前缀、`vsnprintf` 追加各记录正文，检查负值、截断和结尾 `}\n`，随后只调用 **一次 `IOLog("%s", line)`**；不再先打印前缀、再分多次 IOLog 拼 JSON。格式化失败或缓冲不足只关闭后续软件 trace，不输出半条 JSON。`gWriterSeq` 到达 `UINT32_MAX` 后同样只关闭 trace，**不改变任何 MMIO、轮询、delay、retry、cleanup 或硬件控制流**，不输出 seq=0、重复 seq 或伪造 summary；因此缺失/截断的尾部记录会被严格 parser 拒绝。host 桩逐条检查 writer 调用必须是完整单行 JSON，并可在每次调用前注入并发 Analytics 文本；另以 `UINT32_MAX-2` 初始序号验证耗尽时 MMIO/delay 与 trace-off 基线一致。

parser 的 **`ok=true` 只表示结构和字段校验通过**；新增显式 **`success`**，仅当六 op 全部 rc=0、COMPLETE、poll/cleanup/summary 完整一致、85 条且 seq=1..85 时为 true。默认严格模式在任一 op 失败、超时、缺记录、多余 phase、summary 后追加或数量不符时以非零 rc 退出；`--allow-failure` 只允许结构完整但业务失败的 profile 返回 rc=0 且 `success=false`，`--allow-partial` 只用于检查末尾整 op 未开始的截断，已开始 op 缺 poll/cleanup/summary 仍拒绝。输出保留 `successes/timeouts/failed_ops/missing_ops/incomplete_ops`。固定表按 op/tcs/slot 重算 WAIT/MSGID/ADDR/DATA/ENABLE/TRIGGER/DISABLE/WAIT_CLEAR/IRQ_CLEAR/CONTROL_RESTORE 的 offset 和 value，并校验六次 LDO address/data/register_kind；成功 op 为 10 phase，超时只允许前 6 phase 且必须耗尽 5000 次无 COMPLETE 轮询。poll 的 first/final/polls/complete/issued 与 summary 交叉校验，cleanup 四标志和 summary cleanup 必须与 rc 一致。IOLog 的墙钟开销仍会改变真实耗时，**不能用于 40 ms/轮询截止时间或实时性认证**；原有显式 delay 与控制流不变。

census decoder 的 current evidence 不再只凭同 session+tcs/slot 提升：`operation_id` 必须为 0..5 且与 locator、LDO address/data 一致，phase/register/offset/value/tcs/slot/timestamp 必须匹配固定 writer 表及 census 中对应 CMD 的 ADDR/DATA/MSGID。提供 `--writer-log <stream>` 时，还会严格解析原始 writer 日志并逐项核对 seq、phase、value 和 kmsg timestamp；损坏/不完整日志返回空 evidence 或直接拒绝，不能提升 `DECODED_CURRENT`。没有原始 writer 流时，手工 `direct-phase-register` 观察仍须通过固定字段和 census 命令字绑定，但不能声称已完成 raw-seq 复核；`writer-v1` 来源则始终要求提供原始 seq，并在 `--writer-log` 中逐项匹配。真实 DE17044B 的损坏 writer 不产生 current evidence；B49C TCS0 的 16 条命令继续保持 `HISTORY_OR_STALE_UNKNOWN`、current=0。该绑定仍不证明 owner、RSC generation、freshness、统一锁、跨 voter 顺序或全局/DDR completion。

快照中没有键盘 LDO12/LDO13 的 `0x42e00/0x41500` 命令字；display voter1 有 6 个同名同地址 BCM 静态候选（MC0/SH1/SH0/ACV/MM1/MM0），但实际窗口是 apps DRV2 voter0，且未访问 display RSC `0xaf20000`，因此不能归给 display。同一日志在 census 之后另有 6 条键盘 RPMh 写应答（约 226.892s，晚于 census 最后记录约 196.877s），只能作为后续键盘活动上下文，不能回推此前 TCS0 保留字的 owner、selection 或 generation。owner、RSC generation、freshness、unified lock、cross-voter order、cleanup、completion、floor 与 DDR complete 仍为 UNKNOWN；`commit_eligible=0` 和三个 allowed=0 不变。R11 的硬件结论仍仅限 stage40 实际执行、apps DRV2 只读采集、持久日志保存与 recovery 读取；主数据区独立 CRC32=`0x21afd427` 与报告计算值一致，但主日志头存储 CRC=0，且没有刷后 vendor_boot_b 回读哈希或运行时内核 digest。

### 4.7.45 EXEC stage33 负例硬化与 platform adapter 边界（2026-12-16，host-only，hardware_tested=false）

本节是 §4.7.42 的实现盘点和增量，不替代 S0 对该节的集成编辑，也不表示已进入 CP/EXEC 硬件 stage。基线 `06e1eca5`；本轮只强化平台无关 BO/ring/fence 状态机与主机 fake。

#### A. 已有资产、测试覆盖与未核实语义

| 层 | 已有骨架/主机测试 | 仍未核实或不能声称的内容 |
| --- | --- | --- |
| BO | alloc/map/unmap/cache_sync/release、参数与大对齐、后端失败、poisoned 禁止释放、ring/fence IOVA/PA/CPU alias | 真实连续物理池之外的通用分配、CP IOVA 窗口、RW/PRIV/cache/shareability、invalidate 指令与 ordering；真实 fault/quiesce 证据 |
| fence | arm/wait/observe、32 位回绕、普通/零超时/NULL clock、cache 失败 poison、超时计数 | 真实 EOP event 编码/IRQ、fence 页是否即 scratch/memstore、device 写入顺序；COMPLETE 不等于 CP/全局 idle 或可安全释放 |
| ring | RB 配置、PM4 type7、words/IB/fenced/unfenced 提交、wrap/capacity、寄存器或 shadow RPTR、idle/IRQ 适配、WPTR/RPTR 越界、写失败、alias、已知 NOP IB | 真实 RB scratch ABI、CP 取指/写回顺序、RPTR 语义、WPTR fenced-write 要求、RBBM/CX idle、故障恢复与多 ring/preemption |
| CP | SQE base 配置/回读、可选 CNTL、THREAD_CONTROL+ME_INIT、DMS mask、fenced/unfenced init、A730/A740 差异表 | 真实 SQE IOVA、SQE_HALT 清除、power-up list 的 lock/triplet 结构、ZAP/secure 前置、CP protect/BV/APRIV、寄存器权限和完整初始化顺序 |
| SMMU/GMU | stage20/21 连续池、GMU SID5 attach/FSR/FAR 审计与失败保留；stage22/23 固件/HFI 资产 | 这些是 **GMU 域**，不是 CP 域；没有 CP SID/CB/ASID、IOVA allocator、通用 map/unmap/invalidate 或 fault 路由 |

本轮新增的主机不变量：

- BO 新增 `dma_active` 与 `yudi_gpu_bo_set_dma_active()`。RB 首次 MMIO 写、ring words clean 后及 WPTR 写尝试都会保留相关 BO；ring 已提交后的 fence/idle 超时同样保留。active 时 `unmap/release` 返回 `STATE` 且不调用后端。只有显式 quiesce/reset 所有者可清除 active；poisoned BO 不允许借清除 active 绕过保留。独立 fence 轮询不自行标记 DMA，也不解除 ring/platform 已设置的保留。
- `yudi_gpu_ring_init()` 只接受真正未使用的对象；已 initialized/programmed/poisoned/inflight/timeout/fault 或有提交历史的实例返回 `STATE` 且不清零。`program()` 同样拒绝这些状态以及 `dma_active/poisoned` 的 ring/fence BO，避免换一个 ring 对象重用仍被设备持有的映射。只有显式 quiesce/reset-owner 的新对象路径可以开始新生命周期；普通 init/program 不能解除故障。`fault_count` 饱和于 `UINT32_MAX`，首个 fault status 保持 sticky。
- `idle()` 超时锁存 `timeout_latched/inflight`，禁止后续 submit/WPTR rewrite/reprogram；fence 等待超时由探针显式调用 `yudi_gpu_ring_note_timeout()` 转发同一锁存（fence 没有 ring 反向指针）。后续只读 idle 若证明 `RPTR==next`，可清除该锁存，但不会自动清除各 BO 的 `dma_active`。
- 新增 `yudi_gpu_ring_note_fault()` 作为平台 SMMU/CP fault 证据入口：保存首个 fault status、累计 count，并 poison/latch/inflight；不执行 MMIO、unmap、撤页表或 reset。
- 回归覆盖：fence 超时保留、RPTR 越界、WPTR 越界、BO/IOVA alias、active DMA 禁止释放、WPTR 失败后重复提交/重复 program 冻结、idle 超时禁止重试提交、SMMU fault 后保留且零新增 MMIO/unmap/free。

这些状态仍是**软件保留合同**，不能替代硬件证明。尤其是“RPTR==next”只证明 CP 报告消费到该位置，不证明所有 DMA、fence 写、SMMU translation 或全局 idle 已结束。

#### B. stage33 不可被链接符号或 stage21/22 替代的前置

1. **GMU/HFI ready**：需要当前 boot/session 的 HFI INIT/ACK 与 GMU 心跳/电源状态；stage22 仅装载、stage23 仅 prepare、archive 中存在 `_yudi_hfi_*` 或符号 defined 都不算 ready。
2. **CP SMMU domain**：必须有独立于 GMU SID5 的 SID/SMR、CB、ASID、TTBR/输入输出宽度、IOVA 窗口、RW/PRIV/cache 属性、fault/IRQ 归属和保留策略；stage21 attach 成功不能外推到 CP。
3. **GX/GPUCC/reset**：需要当前 session 的 GX 电源、GPUCC 时钟、CP reset 释放与 CX/GX vote 证据；链接 `yudi_cx_*` 或 read-only clock 表不等于这些条件成立。
4. **ZAP/secure mode**：必须确认 yudi 是否要求 ZAP 认证/secure CP 上下文、由谁加载与验证、失败如何保留；未确认前不得以非 secure ME_INIT 替代或跳过。
5. **BO 地址/cache coherent**：真实后端必须证明 ring/fence/IB/SQE/power-up 的 IOVA、长度、对齐、32/64 位可达性、RW 权限、CPU clean/invalidate 与 device ordering；`dma-coherent` FDT 属性和通用 `2^48` API 上界都不是完整证据。
6. **SQE/PM4/CP 事实**：SQE 固件大小/跳过 4 B header/哈希已核实，但真实加载 IOVA、SQE_HALT 清除、power-up list 布局、CP 寄存器窗口和 opcode/事件字段必须在当前平台可用且经白名单核对。
7. **fence 证据**：必须确认实际 event、timestamp 地址、32 位回绕、写可见性和 IRQ/轮询路径；fake 中“设备代写”不能作为真机 completion。

#### C. 下一块最小 platform/adapter 边界（尚未实现）

只实现 `YudiGpuMemOps` 的真实薄适配与只读平台证据，不实现 `yudi_exec33_probe`、不提交 IB、不写 CP/reset：

1. 复用 stage20/21 的连续物理池与 descriptor 生命周期，提供 `alloc/free`；若只能支持固定池，就在能力位中明确“fixed contiguous only”，不得伪装成通用 allocator。
2. 在 CP domain 证据闭合前，`map/unmap` 应返回 `YUDI_GPU_BO_STATE`/未支持错误并记录 `smmu_cp=blocked`，**不得借用 GMU ops**。证据闭合后，由 cookie 绑定唯一 CP domain/IOVA allocator，并校验窗口和权限。
3. `cache_sync` 先实现可审计的 CPU clean 与 device→CPU invalidate；若 XNU 没有安全 API，则明确 UNKNOWN 并阻止 fence/RPTR-shadow 轮询，而不是空操作返回成功。
4. 增加只读 `platform_status` 采集：GMU/HFI、GX/reset、CP SMMU、ZAP、SQE、fault 与 quiesce；任何一项 missing/unknown 都使 adapter 保持 disabled。
5. 资源保留由平台层持有 descriptor、mapping、页表/CB 和 fault 记录；BO/ring 只负责拒绝释放与提交，不自动调用 unmap/free。

建议的结构化字段（仍使用 `yudi-exec33-v1`，本阶段只允许 `phase=adapter-audit`）：

```text
yudi-exec33-v1 gate stage=33 phase=adapter_audit enabled=0 reason=<missing>
yudi-exec33-v1 prereq gmu=<state> hfi=<state> smmu_cp=<state> gx=<state> reset=<state> zap=<state> coherent=<state> sqe=<state> pm4=<state>
yudi-exec33-v1 mem backend=<fixed-contiguous|iommu|fake> domain=<id> iova_window=<lo-hi> alloc_rc=... map_rc=... cache_clean=... cache_invalidate=...
yudi-exec33-v1 retain bo=<role> iova=... bytes=... dma_active=... poisoned=... mappings=retained reason=...
yudi-exec33-v1 fault domain=cp fsr=... far=... sid=... cb=... asid=... first_status=... count=... action=read_only_retain
yudi-exec33-v1 summary rc=<nonzero> phase=adapter_audit eligible=0 submissions=0 mmio_writes=0
```

在上述 adapter 的 host fake 测试、真实只读证据和 S0 门控审查完成前，**下一步不是生成 CP/IB 候选**，而是提交“能力矩阵 + 固定池/cache 适配 + CP domain blocked 日志”的最小补丁。

未来 stage33 强符号集合在 §4.7.42.H 基础上还应包含 `_yudi_gpu_bo_set_dma_active`、`_yudi_gpu_ring_init`、`_yudi_gpu_ring_note_timeout` 和 `_yudi_gpu_ring_note_fault`；当前 gmu-clock-link-only 候选同样不要求这些符号。

### 4.8 模块日志开关与降噪（2026-12-08）

D1D23DE3 的 19,088 行 stream 中，`yudi-vflush` 为 17,188 行（约 90%），SPI 报告/扫描细节次之。为避免下一阶段日志被覆盖，新增统一运行期开关：

```text
yudi-log=<0..3>                 # 所有模块级别
yudi-log=<0..3>:<hex mask>      # 仅 mask 选中模块使用该级别，其余模块为 1
```

模块位：SPI `0x01`、触摸 `0x02`、显示 `0x04`、vflush/iocount `0x08`、GPU `0x10`、存储 `0x20`、输入 `0x40`、其他 `0x80`。缺省为 `1:0`：保留关键阶段、错误和低频摘要，关闭 SPI mcap/live/wide 额外读取、逐帧 hex/高频报告和触摸 30 秒状态查询。`yudi-log=0` 可将已接入模块进一步静默；`yudi-log=3:0x08` 恢复逐 vnode/iocount 跟踪，旧 `yudi-iocount-trace=1` 仍兼容。

本轮只接入 SPI、触摸 guard 和 XNU vflush/iocount，没有批量改写其他 400 余处日志。触摸点帧解析、HID 发布、固件下载与恢复行为不变；SPI 的额外诊断读取默认不再执行，正常点帧轮询仍保留。board 默认移除 `yudi-iocount-trace=1`，参数从 953 B 降至 932 B。实现为 `scripts/YudiLogConfig.h` 的可主机测试解析器、`YudiBootLog.cpp` 的 `yudi_log_enabled(module, level)` 和对应调用点；`test-yudi-log.py` 覆盖级别、掩码、非法输入和默认关闭，`test-dual-system-config.py` 保持卸载/iocount 证据结构不丢失。

### 4.9 基线中的无关失败

此前 `scripts/test-yudi-preflight.py` 因真实 `kernel_args` 只剩 47 B（低于当时建议的 50 B 余量；该门槛现为常设 ≥40 B，2026-12-20 调整）而有 1 项既有失败。日志降噪已移除默认 `yudi-iocount-trace=1`，当前命令行已变为 957 B、余量 43 B；这是恢复诊断预算，不改变 GPU 默认关闭状态，也不等于可以无节制追加参数。

## 5. 后续实施阶段门

> 以下是候选实施顺序，不表示本轮已经执行。任何刷写、`fastboot boot`、槽位切换、recovery 启动或 data-reset 都需要未来单独明确授权；当前 fastboot 下不做这些动作。

### M0：冻结可回退基线

**进入条件**：准备开始 GPU 代码接入。

- 记录 `git status`、各组件 HEAD、当前 `board.toml`、defconfig、patch series、`unixnu.lock`。
- 保存当前可启动 `boot.img`、`vendor_boot.img`、kernel.macho、ADT、payload 清单及 SHA-256；不得覆盖唯一已知良好产物。
- 确认当前 A/B 槽和 Android/UniXNU 启动方式；不假设 A 一定是 stock、B 一定是候选。
- 解决启动参数预算：优先复用一个 `gpu=...` 总开关和阶段子参数，避免新增多个长参数。
- 主机验证：`test-firmware-inventory.py`、`test-yudi-gpu-fdt.py`、`test-yudi-gpu-firmware.py`、`test-yudi-preflight.py`；当前 preflight 已通过（957/1000 B，43 B free，54 switches；余量门槛为常设 ≥40 B）。

**停止/回退**：工作树版本无法追踪、当前良好镜像哈希不明、Data/分区布局不明时，不进入构建接入。回退仅恢复候选配置/镜像，不触碰 GPT、userdata 或 unixnu 根分区。

### M1：yudi profile 与 SoC 资源修正

**改动范围**：设备 `scripts/yudi-gpu/`、未来独立 SoC fork 的 DTSI；暂不启用节点。

- 把 `gpu-hardware-profile-20261208.json` 转成有测试的 C profile：窗口、IRQ、chip id、GMEM、功耗档、固件哈希。
- 已离线解释 stock 与简化 DTSI 的包含关系、AO 缺失及 RSCC 所属节点，见 §4.7.1；官方 yudi `gen7_gmu_reg_probe` 只把 `gmu` 和独立的 `gmu_ao_blk_dec0` 加入 regmap，RSCC 由 GPU device 的 `rscc` 资源映射。最终修正 SoC DTSI 时仍需按 XNU 实际资源索引实现，不能直接启用重叠宽窗口。
- 已从 stock FDT 提取 clock/reset/interconnect/regulator/mailbox 原始单元格；仍需实现或确认 XNU 中对应 provider 与所有权，特别是 RPMh ARC/command-db、AOSS QMP、GDSC/BCR 和 ICC。共享值将来放 SoC 层，板级策略放设备仓。
- 在 provider 尚未存在时保持 `disabled`，不打开 `CONFIG_XNU_NATIVE_ADRENO`。

**主机通过**：profile 测试、FDT 交叉校验、DTC 编译、ADT 转换检查；错误 chip/PDC/窗口长度负例失败。RPMh/reset 的实际写序列与 XNU 所有权不属于已完成项。

**上机验证**：仅在候选诊断镜像启动后读取资源和 clock 回读；不允许通过枚举时钟/电压或盲写 RSC 试错。

### M2：SMMU 与内存所有权

**进入条件**：M1 的资源解释已完成；XNU provider、实际窗口可访问性和电源/reset 序列仍未闭合，因此 M2 只能先做离线设计与 fixture，不能据此直接启用实时 context。

- 已确认 `(0x221, sid, 0x400)` 中 `0x221` 是 phandle，后两格是 SMR ID/mask；0/1/2/5 对应用户、LPAC、secure、GMU。它们不是 ASID/bank。下一步需为 `ArmSmmu4K` 设计 masked SMR、复用与冲突检查，不能把 `0x400` 当普通标志或强制改成 exact route。
- 对照 `ArmSmmu4K` 与 yudi QSMMU V500：4 KiB leaf、ACTLR `0x32b`、context bank、stream matching、coherent、TLB invalidation 和 fault status。现有 `test-yudi-smmu.py` 仅是 QUP0/UFS bypass 规划器测试，不能作为这些 GPU context 的验证。
- 为 GMU、GPU 主 CP、LPAC（首版可禁用）、ZAP/secure 建独立所有权；首版不启用双 ring/抢占。
- 明确 ZAP 保留区、固件 cache/TCM 后备、ring/fence、BO 和显示导入的 IOVA 窗口；核对 DRAM 高地址与 SMMU 地址宽度。
- 复用 A740 BO/VM 的系统内存、write-combined、prepare/wire、批量映射和释放路径前，先用主机 fixture 验证 yudi profile。

**真机通过**：映射/解除映射计数与 SMMU 无 fault；这只证明 DMA 准备，不证明 GPU 执行。

**停止条件**：出现 SMMU context fault、未知 stream、页表越界、安全 context 误访问或释放时仍有用户映射，立即停止 CP 提交并保留现场。先 quiesce，再释放不确定 DMA。

### M3：电源、GMU 固件与 HFI

**进入条件**：M2 资源映射方案通过主机检查；电源/SCM 输入有官方源码依据。

- 按 yudi 官方 `gen7_gmu`/`a6xx_gmu` 顺序实现 RSC/PDC、GX/CX、clock/reset 和 FW 加载；A740 的 `ShengGmuVotes`、command-db 常量和 ACD 开关不得直接复用。
- 解析 `gmu_gen70000.bin` 的真实块，按 yudi VMA 分配 ITCM/DTCM/cache；校验长度和覆盖范围。
- 有界等待 `CM3_FW_INIT_RESULT`、`HFI_CTRL_STATUS`，保存最后阶段、寄存器、poll 次数和错误值。
- HFI 只发送当前阶段所需消息，ACK 必须匹配 header/sequence；不能把“写了启动寄存器”当 HFI 成功。
- 失败后 poison，保留 ring/DMA 与日志；超时先停止新请求并确认硬件静止。

**真机通过**：电源域/clock 实际就绪，FW 初始化结果和 HFI CTRL 状态达到预期，至少一条确定性 HFI 请求收到匹配 ACK。

**回退**：`gpu=0` 或不加载候选归档，恢复 GOP 镜像；不通过反复断电、盲试 OPP 或绕过 SCM 来“碰成功”。

### M4：ZAP 与安全认证

- 小米官方 yudi `drivers/gpu/msm/kgsl_util.c` 已确认 `GPU_PASID=13`，调用顺序为 `qcom_mdt_load(..., 13, mem_region, mem_phys, mem_size, NULL)` 后 `qcom_scm_pas_auth_and_reset(13)`；仍需核对 XNU 的 SCM 调用约定、保留区映射和实际返回。
- 使用 yudi 自己的 `a730_zap.*`，不能使用 pong/sheng 签名镜像。对 `a730_zap.mdt` 的 ELF32 program header 离线解析得到最大相对结束地址 `0x18bc`，小于保留区 `0x2000`；这只排除尺寸不足，不代表签名或 SCM 认证通过。
- 认证失败时不得降级为“跳过 ZAP 继续跑安全/内容保护路径”；首版可明确不支持安全 context，但普通 CP 是否必须 ZAP 由 yudi 启动路径证据决定。

**通过**：SCM 返回、ZAP 加载和后续 GPU 非安全启动分别记录。不能把 SCM 调用成功等同于 CP 渲染成功。

### M5：CP、ring、单 fence 与已知图像

- 依据 `gen7_4_0` 生成/核对 CP init、HWCG、protect、power-up、IB1LIST 起止标记、DMS 和 IRQ mask；不使用 A740 生成表。
- 首版仅单 ring、单客户端、必要的 timestamp fence；关闭抢占、LPAC、复杂 DCVS/IFPC/ACD。
- 一次有界提交按“查询 ABI/能力 → BO → IOVA → 填命令 → 提交 → 等 fence”执行，错误保留 request type、handle、fence、IB 和阶段。
- CPU 读取结果前做缓存同步；超时时先停队列/确认 DMA 停止，再释放 BO。
- 先跑清屏/固定颜色/已知 pattern，再跑三角形或简单纹理；保存 GPU 完成状态和 CPU 读回哈希。

**通过**：CP 初始化 fence 推进；连续多次提交 fence 与 CP RPTR/WPTR 一致；已知图像像素正确；客户端退出后映射和 BO 计数回到基线。

**停止条件**：IB opcode fault、CP 不动、fence 与实际 CP timestamp 不一致、SMMU fault、超时后 DMA 仍活动、pmap assert 或释放后用户映射存活。不得进入 Metal/桌面阶段。

### M6：21H461 Metal/IOSurface ABI 与 Turnip

**离线先行**：

1. 找回或重新生成 `native-owner-renderbox-presentation-candidate.macho/.json`、`native-owner-metal-shared-events-candidate.json` 和两份类构造 gdb 证据。
2. 按 `audit-target-accelerator-base.py → provider → userclient → start → client-contract` 生成报告；保留 `metadata_only` 限制。
3. 若只能静态恢复，必须新增独立的 `static-source` 证据模式并标注未做运行时类验证，不能伪造 `gdb-stop.json`。
4. 固定 metal2vulkan、Mesa/Turnip、AIR 输入及构建标识；保持 yudi chip id，不能让 Turnip 误选 generic A730/A740 profile。

**真机通过**：Metal 设备发现、客户端连接、pipeline 创建、简单 drawable 渲染分别成功；`[gpu client text]` 的首个问题被保留。单一 Vulkan device/query 成功不算完成。

### M7：GOP 呈现与生命周期

- 先保留 CPU 呈现作为对照，再启用 GPU→GOP 复制；不直接启用实验性 DPU 直扫。
- 用 `NGPSwap.sequence` 关联源 IOSurface、GPU fence、复制完成和 `NGPComplete`；交换结束前保留源和 surface 引用。
- 失败/超时走显式完成或恢复路径，避免面板扫描仍在写的 buffer。
- 分别记录“GPU 渲染完成”“复制完成”“显示 flip/latch”，不能用桌面可见代替 fence 正确。

### M8：稳定性、性能与 shader 缓存

- 记录固件、驱动、Turnip、metal2vulkan、插件、OS build 和 kernel candidate 哈希。
- 采集 `[vm map]`、`[vm unmap]`、`[vm kinds]`、`[bo memory]`、提交各阶段、CP timestamp、fence 和显示 sequence。
- 同一场景比较静止桌面、锁屏切换和滚动；冷启动与第二次启动分别测 pipeline 编译和缓存命中。
- 跑客户端反复创建/退出、内存压力、fence 失败和睡眠/唤醒（若当前显示/电源基础支持）。
- 不以平均 fps 掩盖 GPU loss、设备丢失、内存泄漏或首帧长尾。

### M9：记录与交付

- 更新 `porting.toml` 的 GPU 区域：组件、路径、输入、配置、步骤、发现、限制、下一步和证据；状态按 `planned → host-verified → device-verified` 晋升。
- 主机证据需完整 40 位 revision、命令和可访问日志；设备证据需设备、OS、镜像哈希、session/START 和命令。
- 将来提交 PR 前同步 LLM-Docs；未通过真机自测保持 Draft。

## 6. iPadOS 17 / OS 18 决策门

默认继续 21H461。只有出现以下任一**已证实**阻塞，才启动 OS 18 迁移评估：

- 原始 21H461 私有类/selector/结构无法从可用 kernelcache 合法恢复，或恢复后缺少必需的 provider/client 契约；
- `IOAccelerator`、`IOSurface`、Metal 或 sandbox 的差异要求大范围改写前端，且无法用独立适配层隔离；
- Turnip/metal2vulkan 固定版本只支持 OS 18+，或 21H461 所需 patch 破坏现有显示/根卷启动；
- 为支持 21H461 必须改动已验证的 prelink/root/trust 主链，风险高于迁移。

评估表：

| 维度 | 继续 17.7.11 / 21H461 | 评估 OS 18/22H374 等 |
| --- | --- | --- |
| 内核/prelink | 现有 yudi 构建树和补丁可复用 | 需要 Darwin24/对应 prelink、kernelcache、新补丁序列 |
| GPU ABI | 基础 IOGPU text 已固定，深层报告缺失 | 社区 A730 记录较多，但仍须按具体 build 重审 |
| Metal/IOSurface | 必须逐项核对 | 22H374/22G100 也不能跨 build 直接复用 |
| 根卷/SystemOS | 保留当前 21H461 根、Data 身份 | 需新 IPSW、cryptex、trust cache、owner policy；可能需重建系统卷 |
| Data/分区 | 不改变独立 unixnu 分区和持久 Data | 必须先证明迁移可保留 Data，禁止 data-reset 作为默认手段 |
| UEFI/显示/触摸 | 保持现有基线 | 验证启动链与所有既有外设回归 |
| 回退 | 恢复 17 候选镜像和配置 | 保留独立 17 根/启动产物及原 Data 备份策略 |

最终切换 OS 前必须形成工作量、产物、磁盘空间、Data 保留和回退成本清单，并获得用户明确批准。

## 7. 设备命令与授权边界

> 状态声明：§7.1–§7.4 是 2026-12-10 快照。当前授权以 `AGENTS.md` 为准；两者冲突时以 `AGENTS.md` 为准，本节仅作历史记录。

### 7.1 2026-12-10 的 fastboot 状态：当时只允许只读查询

以下命令由用户在**普通终端**执行；助手所在沙箱曾出现 fastboot `no permissions`，因此没有继续重试，也没有执行任何写操作。

```sh
cd /home/gaojie/work/UniXNU-Yudi/UniXNU-yudi
fastboot devices
timeout 20 fastboot getvar product
timeout 20 fastboot getvar current-slot
timeout 20 fastboot getvar unlocked
```

不要执行 `fastboot boot`、`flash`、`set_active`、`reboot`、`erase`、`format` 或任何 UFS/GPT 写入，除非用户对该次动作单独授权。

### 7.2 需要已启动原厂 Android 的补充证据（仅在用户自行正常启动后）

只有 M3/M4 仍缺少运行时电源、command-db 或 SCM 证据时才需要；优先复用既有日志，不重复采集：

```sh
adb devices
adb shell getprop ro.build.fingerprint
adb shell su -c 'cat /proc/iomem' > logs/gpu-stock-iomem.txt
adb shell su -c 'dmesg' > logs/gpu-stock-dmesg.txt
adb shell su -c 'cat /sys/firmware/fdt' > logs/gpu-stock-runtime.fdt
```

不要读取或写入陌生 debugfs 属性，不要执行 `/dev/mem` 写操作，不要为取 GPU 日志重启进 recovery；现有 FDT、模块和固件已足够完成当前离线阶段。

### 7.3 未来候选镜像上机记录模板

每次获授权的刷写/启动单独记录：

```text
AUTH: 用户明确批准的具体动作与镜像
SLOT: 操作前 / 目标 / 操作后
IMAGE: 路径、bytes、sha256
START: YYYY-MM-DD HH:MM:SS
BOOT-ISSUED: 时间
SESSION: 日志中的新 session，而非旧记录
LAST-STAGE: 最后 GMU/HFI/ZAP/CP/fence 检查点
PANIC/FAULT: 原文与寄存器现场
DATA/GPT: 未改动确认
RESTORE: 恢复镜像、时间、结果
```

现有 `scripts/dev/yudi-debug.sh` 可用于 `check`、经批准的 `flash-vb`、`boot`、`read-log`、`restore-vb`。其 `read-log` 也会刷 stock/恢复 vendor_boot，**不是只读操作**。当时不运行；现按 `AGENTS.md` 脚本注意事项执行，必须显式 `SLOT=b`、`OUR_VB=本次批准镜像`、`FB_TIMEOUT=10`，且每次读写单独授权。

### 7.4 GPUCC 一次性候选的未来执行单（本轮未执行）

以下命令只是交接，**不是已获授权的设备操作**。执行前必须由用户明确批准具体动作、镜像和槽位，并再确认当前 fastboot 序号/槽位；若用户选择只做 `fastboot boot`，不要顺带 `flash`、`set_active` 或 `erase`。

```sh
cd /home/gaojie/work/UniXNU-Yudi/UniXNU-yudi
C=$PWD/build/yudi-gpu-diag/candidate-psci
B=$PWD/build/yudi-gpu-diag/baseline
S=5329c7f4

sha256sum "$C/vendor_boot.img" "$B/boot.img"
# 预期：0fd2cb14…931144 与 dce319bc…5959b2a

fastboot -s "$S" devices
timeout 20 fastboot -s "$S" getvar current-slot
timeout 20 fastboot -s "$S" getvar unlocked
```

槽位历史必须沿用 C175 记录：**`vendor_boot_a` 约定为 stock Android，`vendor_boot_b` 为 UniXNU 调试槽；`boot_b` 仍是 Android boot，不是完整双系统引导。** UniXNU 每次都要额外 `fastboot boot` 自有的空 ramdisk boot，且不能用 `fastboot reboot` 代替。2026-12-08 只读查询确认设备当时为 `current-slot=b`，但每次执行前仍须重新确认，不能把“当前槽”直接等同于目标或回退状态。

**备份限制**：2026-12-08 12:49:25 在本机执行 `fastboot fetch vendor_boot_b` 返回 `Unable to get max-fetch-size. Device does not support fetch command`，生成 0 B 文件，未刷写、未启动。因此没有取得设备当前 B 槽的新备份。`out/.../vendor_boot/vendor_boot.img` 与 `candidates/vendor_boot-psci-reset-v11.img` 同为 `0bb43a50…`，只是最近本地 v11 产物，**不能据此断言它就是当前 B 槽内容或已知良好回退镜像**。覆盖 B 前必须由用户明确接受这一回退风险，或先在不覆盖 B 的前提下经 root recovery `dd` 备份。

当前交付通过 **vendor_boot 携带 payload**。如果已经确认目标槽的 `vendor_boot` 可临时刷写，才在单独批准后执行（示例槽位必须按上述 `current-slot` 改为目标，不默认假设是 a 或 b）：

```sh
# 仅在用户明确批准“刷写目标槽 vendor_boot”后执行；不要刷 boot/userdata/unixnu。
fastboot -s "$S" flash vendor_boot_<SLOT> "$C/vendor_boot.img"

# 空 ramdisk boot 只负责既有 UEFI/FD；fastboot boot 本身是启动动作，也需单独批准。
fastboot -s "$S" boot "$B/boot.img"
```

若用户选择不刷 vendor_boot，则不能假定 `fastboot boot boot.img` 会使用候选 payload；必须先确定该设备/UEFI 是否支持从其他已验证介质加载，不能用旧 vendor_boot 启动后误判候选。启动后在 UniXNU 菜单选择普通 **UniXNU**，不要选 **Install and boot**；后者只有确认重置才追加 `data-reset=1`，但本诊断不需要它。

验收日志的最小序列应为：

```text
yudi-gmu: thread start=0x0 stage=1
yudi-gmu: session stage=1 GPUCC base=0x3d90000 mapped; read-only
yudi-gmu: cc+0x9108 cx_gdscr=...
...
yudi-gmu: cc+0x9014 xo_rcg_cfg=...
yudi-gmu: stage=1 complete; GMU/SMMU untouched, no reset/firmware access
yudi-gmu: probe rc=0x0
```

`thread start` 的返回值按 Mach `KERN_SUCCESS=0` 判断；`probe rc=0x0` 才是探针成功。以本次 21H461 的 `mach/kern_return.h` 为准：不支持的非零阶段在映射前返回 `KERN_INVALID_ARGUMENT=4`（日志 `0x4`）；若未链接强实现，弱桩返回 `KERN_NOT_SUPPORTED=46`（日志 `0x2e`）。如果只看到 `thread start` 而没有 `session ... mapped`，先查线程调度/映射失败；如果停在某个 `cc+0x....` 之前，保留最后一条已确认输出，**不要继续访问 GMU 窗口**。

读取日志仍需用户单独批准 recovery boot 及可能的 stock vendor_boot 临时刷写。`scripts/dev/yudi-debug.sh read-log` 会改变 vendor_boot，不是只读命令；结束后按当次记录恢复原槽镜像。回退使用当次操作前确认的 vendor_boot 备份；本目录 `baseline/vendor_boot.img` 的 `0bb43a50…` 只是改动前本地产物，是否为用户设备上当前/良好版本必须在执行前另行核对，不能直接当作通用 stock 或已知良好镜像刷回。

## 8. 分层验收

| 层级 | 通过证据 | 不能替代它的现象 |
| --- | --- | --- |
| 固件 | 8 个 GPU 文件哈希匹配；归档可重建 | 文件存在、strings 有版本名 |
| 硬件 profile | FDT 测试、错误芯片/PDC 负例 | 从 SM8550 复制的地址表 |
| SMMU/BO | 映射所有权、TLB/fault 计数、释放回归 | IOMMU 节点 probe 成功 |
| 电源/GMU | 实际 clock/power 状态、FW init、匹配 HFI ACK | 写启动寄存器、内核未 panic |
| ZAP | 本板签名镜像、SCM/PAS 返回和保留区正确 | 跳过 ZAP 或使用别板镜像 |
| CP/fence | 多次提交、CP 指针与 fence 一致、超时恢复安全 | 只读到旧 fence 快照 |
| 已知图像 | CPU 读回像素/哈希正确 | 清屏命令提交但无完成证据 |
| Metal | 设备、client、pipeline、drawable 分层成功 | Vulkan query 或插件已编译 |
| 呈现 | GPU 完成→复制→sequence→flip/latch 闭环 | CPU 桌面可见或截图 |
| 稳定性/性能 | 反复创建退出、内存回收、冷/热缓存、帧时间与 GPU loss 记录 | 单次 fps、单次桌面截图 |

## 9. 阻塞交接

当前已越过“第一次 GPUCC 候选真机读取”这一窄门，但仍停在 **M1/M2：电源、资源所有权与 SMMU**，而不是 GMU/HFI 或 Metal 完成阶段。恢复时按以下顺序：

1. 先离线解读 `D1D23DE3` 的 GPUCC 原始值，完成 stock/简化 DTSI 窗口、clock/reset、RPMh 与 SMMU 所有权核对；不要从 GPUCC 可读推断 GMU 可访问。
2. 把 GMU 主机状态机接入真实 XNU 平台后端前，先通过主机测试和目标链接检查；默认不选入启动配置，保留 PSCI 补丁与显示基线。
3. 下一次设备实验由用户单独授权具体镜像、槽位、写入/启动和日志恢复动作；启动前确认回退路径，不追加超出 1000 B 的参数。
4. 只有取得 GMU/AO/RSCC 访问与电源/reset 证据后，才读取新 session 的 GMU/HFI 阶段日志；不要直接进入 CP/Metal。
5. 若 21H461 ABI 证据仍缺失，再评估是否值得恢复 QEMU 类元数据取证或转向 OS 18 决策门。

在此之前，不声称“GPU 移植已完成”“Metal 可用”或“硬件已验证”。
