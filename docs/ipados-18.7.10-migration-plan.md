# yudi 迁移到 iPadOS 18.7.10 (22H374) 计划与基线说明

日期：2026-12-25

## 1. 分支与输出隔离

| 维度 | iPadOS 17.7.11 (21H461) | iPadOS 18.7.10 (22H374) |
| --- | --- | --- |
| Git 分支 | `main`（封板于 `c7efa3a4`，已推送 `origin/main`） | `feat/ipados-18.7.10-22H374`（已推送 `origin`） |
| 独立输出目录 | `/home/gaojie/work/out/yudi/ipados-17.7.11-21H461/` | `/home/gaojie/work/out/yudi/ipados-18.7.10-22H374/` |
| IPSW 缓存目录 | `/home/gaojie/work/out/ipsw/21H461/` | `/home/gaojie/work/out/ipsw/22H374/` |
| XNU 版本 | `10063.141.1`（Darwin 23.6.0） | `11417.140.69`（Darwin 24.6.0，`43a90889846e00bfb5cf1d255cdc0a701a1e05a4`） |

## 2. 上游来源与许可边界

- OS profile 来源：`nagatoquin33/UniXNU-diting @ 8451e9de61c5eb6144bcb888609bff5a5efc34d6`，路径 `os-profiles/ipados-18.7.10-22H374/`。
- 目标 IPSW（Apple CDN 2026-12-25 实测 HTTP 200）：
  - URL：`https://updates.cdn-apple.com/2026WinterFCS/fullrestores/140-97955/A3F72236-89AD-47C5-8394-5E824079C175/iPad_10.2_18.7.10_22H374_Restore.ipsw`
  - 产品：`iPad7,11` / `j171ap` / `chip_id=0x8010` / `board_id=0x1c`
  - 大小：`7,891,396,130 B`（~7.35 GiB）
  - SHA-256：`c4996684f17db347040429b8e42fd81aaf5ed1293d98ac3a69af0a55b76f0a02`
- **不直接复制 `diting` 专有/GPL 文件**：`DitingAdrenoCpProfile.h`（`GPL-2.0-only`）严格隔离；所有板级参数（`2880x1800` 平板显示、SMMU、电源、时钟、触控、分区）保持 `yudi` 自身事实源。

## 3. 100% 保留的 GPU 底层实证（OS 无关）

已在 `main @ c7efa3a4` / session `8DC602CE-B724-44F6-BE7E-68747428861D` 封板，迁往 `22H374` 无需重做硬件摸索：

- `stage31` 6/6 owner + `HFI v2` 6/6 命令 + `OOB_GPU` + `GX PWR_ON` (`f8222800`)
- `a730_zap` (`PAS_ID=13`) 3/3 = `0x0`、`qcom_scm_set_gpu_smmu_aperture(0)` = `0x0`、`qcom_scm_set_remote_state(0,13)` = `0x0`
- `SMMU cb[0]`（`SID=0` + `LPAC SID=1`, `mask=0x400`, `ACTLR=0x32b`）、`GBIF_HALT=0` + `RBBM_GBIF_HALT=0`、`gen7_start` 20 个预置寄存器、`CP_BV_RB_RPTR_ADDR`
- 首条硬件 fence (`0x12345678`, 6/6)、非安全态切换 (`secvid 1→0`, 5/5) + `CP_MEM_WRITE` (`0x5a5aa5a5`, 5/5)、`CP_ALWAYS_ON_COUNTER` (`0x0980/1`, 3/3)、真实 `CP_INDIRECT_BUFFER` IB1 (`0xdeadbeef / 0xcafebabe`, 2/2)、常驻队列连续 4 次 IB1 (`vals=a0000001..a0000004`, 1/1 零 fault)

## 4. 迁移步骤与待处理差异

1. **安装 OS profile**：已复制至仓库 `os-profiles/ipados-18.7.10-22H374/` 及本机 `UniXNU/profiles/os/ipados-18.7.10-22H374/`（纯新增目录，不改动 `UniXNU` 现有未提交文件）。
2. **平板 ADT 属性覆写**：`diting` 的 `profile.toml` 默认设置了 `iPhone17,1` / `phone` / `artwork-scale-factor=3`；`yudi` 需在板级覆写为 `iPad` / `pad` / `display-scale=2`。
3. **拉取 `22H374` IPSW 成员**到 `/home/gaojie/work/out/ipsw/22H374/`（保留 `21H461` 缓存）。
4. **构建 Darwin 24 XNU (`11417.140.69`)** 与 `yudi` 内核 archive（`archive-16..27`），逐项核验编译兼容性。
5. **独立 `OUT_ROOT` 打包测试**：先验证 `22H374` 引导、UFS、显示、触控/按键与常驻 A730 `cp8 rt4`，**切勿在未获当次授权前刷写或改动 `unixnu` 分区**。
6. **对接上层 GPU 栈**：按 `UniXNU-diting` 路线推进 `IOUserClient`、多进程 SMMU、3D 渲染、`IOSurface` 零拷贝 scanout 和 iPadOS 18.7.10 Metal 插件。
