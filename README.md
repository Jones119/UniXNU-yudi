# UniXNU-yudi

Xiaomi Pad 6 Max 14 (`yudi`, Qualcomm SM8475) device repository for
[UniXNU](https://unixnu.com/porting/). Schema 2 layout, following the official
[device repository](https://unixnu.com/porting/device-repository) rules.

## Status: boot chain reaches SpringBoard; Stage 2, SMP, Data and the desktop remain

`example = false`; the board inputs are filled. On the unit the image reaches:

| Stage | State |
| --- | --- |
| Stage 1 | Passes on hardware: self-built firmware shows the menu, the FD is 3 MiB in the `0x300000` window, the boot header is v4/4096 and the payload volume is visible. Evidence is on-screen DIAG only. |
| Stage 2 | Passes on hardware: the Tools -> Advanced Logger export (2026-12-03) reports `UNIXNU 0.1.0`, 4 entries, 0 drivers/patches/ACPI/slices/kits, a 4-entry menu and a 2-entry Tools menu; the only image failure is `AcpiPlatform.efi: Aborted` (no ACPI tables). |
| Stage 3 | Passes: the payload report hashes match `kernel.macho` / `kernel.macho.adt` in the volume and the ADT sidecar sits next to the kernel. |
| Stage 4 | Conditionally passes: DarwinBoot bases, framebuffer geometry and the kernel console were observed; no `DARWINBOOT:` log was saved. |
| Stage 5 | Partial: the kernel prints its version, but not its boot arguments; the IONVRAM node exists while the controller is missing (`No _nvramController`, sync `e00002d8`). |
| Stage 6 | Partial: UFS root `disk5s1` (UUID `04769D26-2CA0-4825-B443-E2E5F88300F2`), OS/SystemOS published, launchd runs; there is no link-speed/command-queue log and Data is a RAM seed, so writes do not survive a reboot. |
| Stage 7 | Conditionally passes: session `A58724F0` keeps `SpringBoard[26]` alive, PosterBoard/CollectionsPoster present 201 frames and the unit shows the "press home to enter" lock screen with no main-CADisplay trap. The home screen is not unlocked, `boot-progress` left no checkpoint line and Data is still a RAM seed. |

SMP: `smp=1 cpus=8` (session `A58724F0`) registers cpu 0-7 and brings all seven
secondaries online (`arm_cpu_init(): cpu N online`) without a cluster assertion.

The memory bank layout was read on the unit on 2026-12-03 through the recovery
reader: `0x80000000 +0x6a000000`, `0xf1400000 +0x0ec00000`,
`0x800000000 +0x39700000`, `0x840000000 +0x140000000`,
`0x839d00000 +0x01e00000`, with `ddr_size = 8`. The 5 GiB high run declared by
`dts/yudi.dts` is confirmed; the other banks are recorded but not yet handed to
the ADT. The stock `vendor_boot.dtb` keeps a zero `/memory` placeholder and an
empty `ddr-regions`. The userdata end (`61731834`) is measured with
`native-ufs-probe=11`.

A reference attempt is kept on the local Gitea (`admin/Unixnu`, branches
`master` / `kernel` / `yudi`). Its content is not guaranteed correct: it is
consulted only when a problem blocks work here, and this repository stays
authoritative.

## What is here and where it comes from

- Stock package: `yudi_images_OS3.0.6.0.VMHCNXM_20260715.0000.00_15.0_cn`
  (8,189,430,909 B, sha256 `1851365849930cef…`, md5 `5401de251056d7f8…`).
  The inputs it yields are listed in `proprietary-files.txt` and kept under
  `.cache/firmware/`, which Git ignores.
- Board tree: `dtbo.img` holds 44 device trees; entry 34 is yudi — model
  `Yudi based on Qualcomm Technologies, Inc SM8475`, msm-id `0x213/0x21c/0x212`,
  board-id `0x10008 0`. Six other Xiaomi SM8475 boards report the same ids, so
  the model string is what identifies it.
- Memory map: `uefiplat.cfg`, carved from `uefi.elf` (8050 B, byte-identical to
  liuqin's), plus the stock GPT for the partition layout.
- SoC source: [a77710178a/UniXNU-sm8475-common](https://github.com/a77710178a/UniXNU-sm8475-common),
  a community repository; there is no official SM8475 repository. Its GIC, UFS
  and SMMU addresses were cross-checked against yudi's own stock trees and agree.
- Layout and conventions: [UniXNU/UniXNU-sheng](https://github.com/UniXNU/UniXNU-sheng)
  (Pad 6S Pro, SM8550). The untouched sheng tree this repository was cut from
  stays on branch `main`; its board package is SM8550-specific and none of it
  is selected here.
- Same-SoC reference: [hhyygg2009/UniXNU-liuqin](https://github.com/hhyygg2009/UniXNU-liuqin)
  and [hhyygg2009/uefi-liuqin](https://github.com/hhyygg2009/uefi-liuqin) (Pad 6
  Pro). liuqin uses the older inline format; read it as evidence, not as a
  schema 2 input.

`porting.toml` records what is verified, what is assumed and what is next for
each area.

## Hardware, as read from the package and the unit

| Part | Value |
| --- | --- |
| SoC | SM8475, 4× A510 + 3× A710 + 1× X2; PSCI 1.0 over SMC; timebase 19.2 MHz |
| Interrupts | GICv3 distributor `0x17100000`, redistributors `0x17180000`, stride `0x40000` |
| Panel | `xiaomi m80 42 02 0a video mode dual dsi dphy panel`, 1440×1800 per DSI (2880×1800), 120 Hz, video mode |
| Backlight | KTZ8866, I2C `0x11`, hwen gpio6, enp gpio66, enn gpio53, panel-id gpio75 |
| Touch | Novatek NT36532 (flashless), QUPv3 SE4 `spi@990000` (wrapper `0x9c0000`), gpio16–19 muxed to qup4, IRQ gpio21 active low; firmware `novatek_nt36532_m80_fw_csot.bin` (245760 B, sha256 `3a1e2942…`) |
| Wi-Fi | QCA6490 (`qcom,cnss-qca6490`) over PCIe and MHI; firmware path `/vendor/firmware_mnt/image/qca6490/` (not in the fastboot package) |
| Audio | Four CS35L43 amplifiers on I2C |
| Storage | UFS host `0x1d84000`, v4 PHY `0x1d80000`, UFS IOC enabled |
| Splash | `0xb8000000` + `0x2b00000`, `cont_splash_region` / "Display Reserved" |
| UEFI | stock FD window `0xA7000000` + `0x400000`, FV region `0xA7AD9000` + `0x400000`, `uefi_a/b` 5 MiB |
| RAM | 8 GB variant, MemTotal 7,717,964 kB; memory node declares the 5 GiB high run at `0x840000000` (reference bank layout; actual banks unknown) |
| Disk | Data 233,271,276 KiB on `sda35`; userdata LBA `3413504`–`61731834` (measured) |
| Firmware | `OS3.0.6.0.VMHCNXM_20260715.0000.00_15.0_cn`, 8,189,430,909 B, sha256 `1851365849930cef…`, md5 `5401de251056d7f8…` |

## Missing inputs (step 1)

| Input | Status | Source / next action |
| --- | --- | --- |
| DRAM bank layout | Missing | stock `vendor_boot.dtb` `/memory` is a zero placeholder; the recovery reader needs the stock `vendor_boot` flashed first and the payload image restored afterwards |
| QCA6490 firmware | Missing | lives in `/vendor/firmware_mnt/image/qca6490/`, not in the fastboot package; extract from the device firmware partition or a full ROM package and record files, versions and SHA-256 |
| NT36532 firmware registration | Done | three files in `.cache/firmware/yudi-stock/firmware/novatek/`, listed in `proprietary-files.txt` with SHA-256 |
| Interrupt controllers beyond GIC | Inventory done | stock Cape tree: GICv3 distributor `0x17100000`, redistributors `0x17180000`, ITS `0x17140000`, PDC `0xb220000`, no MPM interrupt controller; UFS SPI 265, touch IRQ gpio21 |
| Component firmware versions | Partial | base package version and touch firmware hashes recorded; ADSP and WLAN firmware versions still missing |
| Firmware log exporter | Done | AdvancedLogDxe + QrEncoderLib are in the DSC/FDF and FD `b07e335e`; `[payload] tools = true` adds Tools. The 2026-12-03 log is in `logs/yudi-fwlog-20190100-001522/` |

## Next steps

1. Stage 4: capture the `DARWINBOOT:` bases, geometry and EL1 values per boot.
2. Stage 5: log the boot arguments and settle the missing NVRAM controller.
3. Stage 6: log the UFS link speed and command queue, then replace the RAM Data
   seed with a persistent Data volume (5.5).
4. Stage 7: unlock the home screen and read the last `boot-progress` checkpoint.
5. Step 1 leftovers: extract the QCA6490 and ADSP/GPU/WLAN firmware, add the SE4
   touch node to the board DTS.
6. Step 6: backlight → real touch → GPU → Wi-Fi → Bluetooth → USB → audio/power.
7. Step 7: follow the official build order, add a reproducible userdata recipe
   and the automated log cycle.
8. Step 8: commit, publish, add the `unixnu` topic and record device evidence
   with full revisions.

## Links

- [Port a device](https://unixnu.com/porting/)
- [Device repository](https://unixnu.com/porting/device-repository)
- [Records](https://unixnu.com/porting/records)
