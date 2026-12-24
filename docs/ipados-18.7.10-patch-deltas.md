# iPadOS 18.7.10 (22H374 / Darwin 24.6.0) XNU 补丁差异清单

日期：2026-12-25
基线分支：`feat/ipados-18.7.10-22H374`
目标内核：`xnu-11417.140.69`（`43a90889846e00bfb5cf1d255cdc0a701a1e05a4`）

## 1. 实测阻塞点

1. **UnixNU 通用构建脚本硬编码 `BCM2837`**
   - `/home/gaojie/work/UniXNU-Yudi/UniXNU/scripts/unixnu/kernel.py:263` 仍读取 `DEVELOPMENT_ARM64_BCM2837/osfmk/DEVELOPMENT/startup.o.json`。
   - `xnu-11417.140.69` 已移除 `pexpert/pexpert/arm64/BCM2837.h` 与 `config/MASTER.arm64.bcm2837`。
   - `nagatoquin33/UniXNU-diting @ 8451e9d` 使用独立的 `MACHINE_CONFIGS=DITING`（`config/MASTER.arm64.diting`）及 `patches/xnu-ipados18/` 聚合补丁。
2. **建议路线（Path A）**
   - 保留 `yudi` 已验证的驱动集合（`ArmDTPlatform` / `ArmCpu` / `SoftwareAES` / `RamBlock` / `YudiUfs` / `GopFramebuffer` / `YudiBootLog` / `YudiKeyStore` / `YudiBacklight` / `YudiTouch` / 常驻 A730 `cp8 rt4`）。
   - 不直接引入 `diting` 的 `diting_goodix.c` / `diting_buttons.c` / `iPhone17,1` 属性或 `DitingAdrenoCpProfile.h`（`GPL-2.0-only`）。
   - 在隔离的 `os-profiles/ipados-18.7.10-22H374/` 与 `scripts/dev/build-all-18.sh` 下推进 Darwin 24 补丁适配，保持 `UniXNU` 本地 `17.7.11` 补丁树不动。

## 2. `git apply --check` 实测结果（vs `xnu-11417.140.69`）

### A. `UniXNU` `arch:patches/xnu/series`：41 OK / 15 FAIL

| 补丁 | 失败位置 / 原因 |
| --- | --- |
| `architectural-timer-entry.patch` | `osfmk/arm64/start.s:697` |
| `disabled-deferred-reclaim.patch` | `osfmk/vm/vm_user.c:4503` |
| `kernel-sdk-root.patch` | `makedefs/MakeInc.def:667` |
| `native-4k-signature-hash-cache.patch` | `bsd/sys/ubc_internal.h:158` |
| `native-arm-pan.patch` | 缺少 `pexpert/pexpert/arm64/BCM2837.h` |
| `native-text-fixup.patch` | `osfmk/vm/vm_fault.c:100` |
| `native-trust-cache-runtime.patch` | `osfmk/kern/startup.c:751` |
| `non-apple-cache-monitor.patch` | `osfmk/arm64/caches_asm.s:276` |
| `non-apple-pmap-field.patch` | `osfmk/arm/pmap/pmap.h:473` |
| `offline-owner-systemos-mount.patch` | `bsd/kern/kern_exec.c:7148` |
| `published-freezer-condition.patch` | `bsd/kern/kern_memorystatus_freeze.c:133` |
| `source-machine-layer.patch` | 缺少 `config/MASTER.arm64.bcm2837` |
| `zzy-native-gpu-addon-mount.patch` | `bsd/kern/kern_exec.c:7193` |
| `zzy-staged-system-apps.patch` | `bsd/kern/kern_exec.c:7508` |
| `zzyb-native-cryptex-os-view.patch` | `bsd/kern/kern_exec.c:7483` |

### B. `UniXNU-yudi` `patches/xnu/series`：14 OK / 15 FAIL

| 补丁 | 失败位置 / 原因 |
| --- | --- |
| `yudi-virtual-timer-only.patch` | `osfmk/arm64/machine_routines.c:2390` |
| `yudi-console-no-double-putc.patch` | `osfmk/kern/printf.c:920` |
| `yudi-root-unverified.patch` | `bsd/kern/bsd_init.c:1096` |
| `yudi-exec-fail-trace.patch` | `bsd/kern/kern_exec.c:8702` |
| `yudi-smp-clusters.patch` | `pexpert/pexpert/arm64/board_config.h:135` |
| `yudi-boot-manifest.patch` | `iokit/bsddev/IOKitBSDInit.cpp:629` |
| `yudi-systemos-union.patch` | `bsd/kern/kern_exec.c:8188` |
| `yudi-persistent-log.patch` | `bsd/kern/kern_exec.c:8349` |
| `yudi-rwlock-panic-trace.patch` | `osfmk/kern/lock_rw.c:1382` |
| `yudi-trust-cache-early-init.patch` | `osfmk/kern/startup.c:758` |
| `yudi-data-volume.patch` | `bsd/kern/kern_exec.c:8315` |
| `yudi-setup-skip.patch` | `bsd/kern/kern_exec.c:8377` |
| `yudi-bb-sample.patch` | `osfmk/kern/task.c:10285` |
| `yudi-boot-progress-print.patch` | `bsd/kern/kern_exec.c:8381` |
| `yudi-setup-process-trace.patch` | `bsd/kern/kern_exit.c:1916` |

## 3. 下一步

1. 为 `22H374` 准备独立的 `patches/xnu-darwin24/`（引入 `0000-*.patch` Linux 工具链补丁，并基于 `UniXNU-diting` 的 `0001-diting-darwin24.patch` 参考逐项适配上述 15 + 15 个补丁及 `MACHINE_CONFIGS=YUDI`）。
2. 完成 `22H374` prelink + `OS`/`SystemOS` AEA 解密与 `unixnu` 分区布局规划（不触碰当前设备 `unixnu` 分区，未经授权不刷写）。
3. 首次在 B 槽验证 `22H374` 启动到桌面、UFS/显示/触控/键盘与常驻 A730 `cp8 rt4`。
