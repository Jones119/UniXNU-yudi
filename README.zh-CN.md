# UniXNU-yudi

[English](README.md) | **简体中文**

UniXNU-yudi 是 **yudi**（小米平板 6 Max 14，高通 SM8475）运行
[UniXNU](https://unixnu.com/zh/porting/) 的设备仓库。它负责板级 DTS 与配置、
GPU/显示/触摸/电源板级包、XNU 补丁、构建与离线测试脚本，以及 `porting.toml`
验证记录。仓库使用 schema 2 设备仓布局，`example = false`。

## 设备现状

在真机上，firmware、payload 与 boot 镜像可以进入 iPadOS 17.7.11（21H461）的
Setup 和锁屏。已观察到八核 SMP、独立的 `unixnu` GPT 分区
（`29627904–61731583`，4096 B 逻辑块）、UFS 根文件系统与持久化 Data。GOP
framebuffer 与 IOMobileFramebuffer 呈现可用；原生 DPU/双 DSI 驱动和完整亮度
控制尚未完成。NT36532 触摸和 nanosic 键盘保护套仍在 bring-up。DRAM handoff
目前只交出已验证的 `0x840000000` 处 5 GiB 高段；Wi-Fi、蓝牙、音频与电源管理
仍在计划中。

**GPU 加速尚未完成。** 默认没有启用任何 XNU GPU 驱动路径；当前可用的显示路径
仍是 GOP/CPU 呈现。具体细节与哈希见 `porting.toml`。

## GPU bring-up 进度（阶段 0–10；GPU 里程碑编号，不是启动链 Stage）

这里的 0–10 是本文定义的 GPU bring-up 里程碑编号。仓库里同时存在四套编号，下表
只用于消歧，避免同一件工作在不同文档中被混称：

| 本文 | `porting.toml` 启动链（S1/S2、Stage 2/3/4/7） | 内部探针（`stage5`…`stage40`） | `docs/gpu-acceleration-plan.md`（M0–M9） |
| --- | --- | --- | --- |
| 0 基线 | S1/S2 | — | M0 |
| 1 契约入核 | — | — | M1 |
| 2 生产接线 | — | — | M1 |
| 3 ICC 权威 | — | stage25/26/28/29/30/40 只读 | M3 |
| 4 RPMh/DDR | — | stage24 | M3 |
| 5 GMU/HFI 前置 | — | stage17/22/23 | M3 |
| 6 stage31 | — | stage31 | M3 |
| 7 stage32 | — | stage32 | M3 |
| 8 SMMU/CP/ZAP | — | stage18/19/20/21 与 stage8 合同 | M2/M4/M5 |
| 9 Metal/呈现 | — | — | M6/M7 |
| 10 收尾 | — | — | M9 |

映射只用于消歧，不改变任何已记录的阶段、结果或哈希；`—` 表示没有对应记录。
只有仓库按名称或明确章节记录了对应项时才填格，内部探针编号不是这些行的全序。
本表仍需维护者确认，凡与代码或文档冲突处，以代码或文档为准。

下表只反映当前 revision 中仓库已有的事实。当前基线：
`main @ 8437fa2e29d1a98e496f57f27a597742ae9ef791`（tree
`6d04a6742b9284f9f8be78225595af42d62175eb`）；真机证据档位 R = 9、W = 2、
E = 0。host/离线 PASS、内核链接检查与符号门都不是真机结果。

| 阶段 | 范围 | 现状 | 当前证据 |
| --- | --- | --- | --- |
| 0 | 基线 | 已完成 | 板级输入、原厂 FDT/固件清单与 GPU 阶段门已记录在 `porting.toml`、`docs/gpu-acceleration-plan.md` 与 `scripts/data/yudi-gpu-*.json`。 |
| 1 | 契约入核 | 已完成（仅构建/链接） | Phase B/C 合同对象已编入 `libYudiGpuClockProbe.a`，并带生产符号门：必需生产符号存在、test seam 不存在、内核 0 error 链接。没有新增 GPU 阶段的 XNU 调用点或 GPU 启动参数，也不声称任何真机结果。 |
| 2 | 生产接线 | 进行中 | GMU31 board archive 会解析 weak `yudi_gmu31_xnu_platform_backend` provider。无 provider 时返回 `ERR_UNSUPPORTED`；provider 存在但未启用 `yudi-gmu31-xnu=1` 时返回 `ERR_DISABLED`；`platform_prepared = 0` 时返回 `ERR_NOT_PREPARED`。XNU 平台骨架不伪造成功，当前也没有生产调用点。ICC release provider 与 RPMh XNU 后端已离线入核链接，但命令计划尚未配置，adapter 也没有调用点。 |
| 3 | ICC 权威 | 仅 host/离线；生产路径阻塞 | release source 的 handle、seal、lease 与 TCS quarantine 已有 host 负例。生产 `yudi_il_runtime_acquire()` 仍拒绝 ICC purpose（`-147`）；没有真实 RPMh transport，也没有授权路径。eligibility 保持 0。 |
| 4 | RPMh/DDR | 仅离线实现 | RPMh transport/adapter、由 `YudiVmModel` 生成的真实命令计划、ADT 绑定的 XNU 后端已编入 archive。绑定本身不读写寄存器。没有真实写/commit，没有 DDR commit；`release_ready = 0`。 |
| 5 | GMU/HFI 前置 | 仅离线 | GMU 窗口、固件加载、HFI 队列合同与证据绑定已通过 host 测试，并保持 fail-closed。CM3 release 与 HFI INIT 尚未运行。 |
| 6 | stage31 | 已真机执行、fail-closed | CX 使能与 clock-ready 只读生产者已入核；A532DE72 记录时钟树未配置、ready=0、stage31 rc=-3（`ERR_NOT_PREPARED`）：clock-ready 快照在 84.677489 s 只读执行，两条 RCG `cfg` 均为 0、三条分支 CBCR bit31=1，CX collapse 由随后写前 `gdscr_before=0x0022f001` 推得而非同行直读。这不构成时钟就绪，也未改变任何 eligibility。 |
| 7 | stage32 | NOT_RUN | HFI INIT + 匹配 ACK 合同只有 host 测试代码，尚未对 GMU 硬件运行。 |
| 8 | SMMU/CP/ZAP | 仅离线 | BO/fence/ring/`a730_cp`/adapter/bring-up/GX/ZAP 对象已编入 archive 并带符号门。真实 `a730_zap.mdt` 只做了只读布局解析（required span `0x2000`）；SCM 认证尚未运行，`s2_runtime_installed = false`。 |
| 9 | Metal/呈现 | 仅 host ABI 基线 | `metal/` 中有 21H461 IOGPU/Metal ABI 报告、fake transport 与 arm64 头文件编译。IOGPU provider/user-client start、Metal 提交与呈现均未执行；默认仍是 GOP/CPU 呈现。 |
| 10 | 收尾 | 待做 | 需要闭合真机证据、eligibility 决策、打包验证与发布记录。本文不声称已完成构建、刷机或设备日志读取。 |

### 证据边界

- host/离线 PASS（单元测试、mutation、sanitizer、arm64 对象或符号门）不等于
  真机证据。
- 完整构建、刷写、启动与设备日志读取由维护者在平板上按每次单独授权执行。
  本仓库记录命令、哈希与结果，但不在 README 中声称这些操作已经完成。
- 三个 eligibility 标志——`scoped_transfer_eligible`、`global_commit_eligible`
  与 `stage31_release_eligible`——由 `scripts/yudi-gpu/yudi_icc_lease.c` 无条件
  置 0。它们是代码门，不是证据状态字段：证据再多也不会自动变成 1。
  `yudi_irs_release_ready()` 同样是独立代码门，也不由证据翻转。
- 真机证据分 R/W/E 三档。R：只读路径在真机执行——2026-12-18 stage40 census，
  session `6D0B910D-…`，`rc=0`、145 条记录、`read_errors=0`。W：写路径在真机
  执行并回读。E：端到端（commit、CM3 释放、HFI INIT/ACK）。R 不蕴含 W，W 不
  蕴含 E。当前基线有 9 条 R、2 条 W、0 条 E。R 已有；时钟/电源路径的 W 也已有：
  stage12/14 重编程 HUB RCG 行后
  AHB tap 从 19,200,144 Hz 移到 150,000,460 Hz，且恢复已校验；`A74D8623` 记录
  `CX vote/enable/collapse rc=0`。GPU 数据路径（CM3 释放、HFI INIT/ACK、DDR
  commit、GPU 侧 S2 stream attach）仍 NOT_RUN，E 不存在；2026-12-19 与
  2026-12-20 的 stage31 都是“已执行但被 fail-closed 拒绝”。已记录的 SMMU
  attach 只有 stage21 在 bank2 上的
  SID5 masked 路由（2026-12-11，`rc=0`、已 observe），且只属证据准备：它证明寄存器
  写入/回读与路由状态，不证明运行期 S2 stream attach、页表 walk 或 DMA。census 只
  证明一次只读寄存器快照。

## 仓库结构

| 路径 | 内容 |
| --- | --- |
| `board.toml` | schema 2 板级输入：SoC/profile、组件、内存与分区几何、payload 与内核参数。 |
| `dts/yudi.dts` | 板级设备树，包含 `soc:dts/sm8475.dtsi`。 |
| `configs/`、`feeds.toml`、`unixnu.lock` | 内核 defconfig、feed pin 与解析后的 lock。 |
| `patches/` | `armdt-platform/`、`shengu-ufs/`、`xnu/` 与 `xnu-ipados18/` 补丁系列。 |
| `scripts/` | 打包、板级组件（UFS、触摸、键盘、背光、启动日志）、校验器与离线测试。 |
| `scripts/yudi-gpu/` | GPU 合同、阶段 runner、mutation harness 与 test seam。 |
| `docs/` | GPU 阶段设计、证据与 bring-up gap 记录。 |
| `metal/` | 21H461 IOGPU/Metal ABI 报告、补丁与 host 检查。 |
| `porting.toml` | 按领域维护、由文档站渲染的验证记录。 |
| `proprietary-files.txt`、`firmware-sources.toml` | 固件输入与来源。 |
| `.github/workflows/` | 打包与 porting record CI。 |

## 离线检查

```sh
# 配置与补丁系列预检；在真正构建前停止。
scripts/package.sh --check --os 17

# 聚焦 host 套件：C 测试、mutation、arm64 对象与符号门。
scripts/yudi-gpu/run-host-tests.sh
scripts/yudi-gpu/run-stage40-census-tests.sh
scripts/yudi-gpu/run-stage40-board-tests.sh
scripts/yudi-gpu/run-board-archive-tests.sh
CC=clang scripts/yudi-gpu/run-icc-release-tests.sh
scripts/yudi-gpu/run-rpmh-adapter-tests.sh

# GPU 设备树与 clock 合同检查。
python3 scripts/check-yudi-gpu-fdt.py
python3 scripts/test-yudi-gpu-clock.py
```

部分 runner 需要本地 UniXNU 检出与 stock 固件缓存，FDT 检查还需要
`logs/yudi-dram-20261203/runtime.dts`，该文件不在新检出的仓库中。host runner
从 `CC` 取编译器（默认系统 `cc`）；只有 `run-icc-release-tests.sh` 需要
`CC=clang`，因为它的 sanitizer 自检要求 clang，请只对该 runner 设置。各
runner 的前置条件以脚本说明为准。这里的 PASS 都是 host/离线结果。

## 构建入口

```sh
# 需要与本仓库相邻的 UniXNU 检出和 stock 固件缓存；两者都不存放在本仓库。
# UNIXNU_UNIQUE_CHIP_ID 是本板 cpuid（可用 fastboot getvar all 读出），
# scripts/dev/build-all.sh 传入本板默认值，该变量可覆盖；它属板级，不得复制到
# 其他设备。
scripts/package.sh --os 17 --uefi ../uefi-yudi
python3 scripts/build-yudi-gpu-clock-probe.py --tree "$TREE" --enable-link
scripts/dev/build-all.sh
```

`scripts/dev/read-log.sh` 与 `scripts/dev/yudi-debug.sh` 属于设备操作：它们会在
读取 recovery 日志前后刷写 stock `vendor_boot`，需要每次单独授权，不是离线
检查。

## 参考文档

- [移植设备流程与教程](https://unixnu.com/zh/porting/)
- [构建与启动](https://unixnu.com/zh/building)
- [设备仓库列表](https://unixnu.com/zh/devices/)
- [移植技术参考](https://unixnu.com/zh/reference/)
- [设备仓库规则](https://unixnu.com/porting/device-repository)
- [Porting records](https://unixnu.com/porting/records)
- [GPU 指南](https://unixnu.com/zh/porting/gpu)
- [UniXNU/LLM-Docs](https://github.com/UniXNU/LLM-Docs)

## 验证记录与贡献

修改移植前先阅读 [AGENTS.md](AGENTS.md)。GPU 工作的当前证据与所有权边界见
[docs/gpu-acceleration-plan.md](docs/gpu-acceleration-plan.md)、
[docs/gpu-stage31-honest-path.md](docs/gpu-stage31-honest-path.md)、
[docs/gpu-stagec-stage40-census.md](docs/gpu-stagec-stage40-census.md)、
[docs/gpu-stage40-board-registration.md](docs/gpu-stage40-board-registration.md)、
[docs/gpu-icc-release-source.md](docs/gpu-icc-release-source.md) 与
[docs/gpu-cp-smmu-bringup-gap.md](docs/gpu-cp-smmu-bringup-gap.md)。任何新的
硬件发现、命令与哈希都应写入 `porting.toml`。

许可证：BSD-2-Clause-Patent，见 [LICENSE](LICENSE)。
