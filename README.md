# UniXNU-yudi

Xiaomi Pad 6 Max 14 (`yudi`, Qualcomm SM8475) device repository for
[UniXNU](https://unixnu.com/porting/). Schema 2 layout, following the official
[device repository](https://unixnu.com/porting/device-repository) rules.

## Status: board data traced to the stock package, nothing is built or booted

`example = false`: the board inputs are filled. The memory node follows a bank
layout reported by a reference attempt (not reproduced here) and the userdata
end is derived from the mounted Data filesystem, so it is conservative until the
bootloader tree is read from our own boot. No build has been run and nothing has
been tested on hardware.

A reference attempt is kept on the local Gitea (`admin/Unixnu`, branches
`master` / `kernel` / `yudi`). Its content is not guaranteed correct: it is
consulted only when a problem blocks work here, and this repository stays
authoritative.

| Stage | State |
| --- | --- |
| Board data | Device tree, splash region, partition table, panel, touch, Wi-Fi, RAM and disk size of the unit |
| Firmware, payload, DarwinBoot, kernel entry | Next: build the yudi firmware platform from `uefi-liuqin` and boot it with `fastboot boot` |
| Storage, root, userland | Not started here: ShengUfs targets the SM8550 controller |
| Display | Not started: the first step is the UEFI GOP framebuffer |
| Touch, backlight, audio, Wi-Fi, power | Not started |

The unit this was measured on: `yudi` / `2307BRPDCC`, Android 15
(`AQ3A.250226.002`), active slot `_a`, panel 1800x2880 at 360 dpi, 8 GB RAM.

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

## Hardware, as read from the package

| Part | Value |
| --- | --- |
| Panel | `xiaomi m80 42 02 0a video mode dual dsi dphy panel`, 1440x1800 per DSI (2880x1800), 120 Hz, video mode |
| Backlight | KTZ8866, I2C 0x11, hwen gpio6, enp gpio66, enn gpio53, panel-id gpio75 |
| Touch | Novatek `NVT-ts-spi`, SPI chip select 0, irq gpio21, pen support, 60x40 channels |
| Wi-Fi | QCA6490 (`qcom,cnss-qca6490`) over PCIe and MHI |
| Audio | Four CS35L43 amplifiers on I2C |
| Storage | UFS host `0x1d84000`, v4 PHY `0x1d80000`, UFS IOC enabled |
| Splash | `0xb8000000` + `0x2b00000`, `cont_splash_region` / "Display Reserved" |
| UEFI | stock FD window `0xA7000000` + `0x400000`, FV region `0xA7AD9000` + `0x400000`, `uefi_a/b` 5 MiB (a reference moved the FD to `0xA5000000` + `0x00A00000`; not adopted) |
| RAM | 8 GB variant, MemTotal 7,717,964 kB; node declares the 5 GiB run at `0x840000000` (reference bank layout) |
| Disk | Data 233,271,276 KiB on `sda35`; userdata LBA `3413504`–`61731322` (conservative) |

## Remaining before stage 1

1. Create the yudi firmware platform from `uefi-liuqin` (`yudiPkg`, FD window
   above) and build the FD.
2. Add the payload and boot image steps, then `fastboot boot` it and record
   whether the UniXNU menu appears.
3. Read the unit's bootloader device tree on our own boot to confirm the DRAM
   banks, and the GPT entry to confirm the userdata end.
4. The download URL of the exact stock package, for `[firmware.image]` (the
   hashes are already there).

Then run the commands in `AGENTS.md`.

## Links

- [Port a device](https://unixnu.com/porting/)
- [Device repository](https://unixnu.com/porting/device-repository)
- [Records](https://unixnu.com/porting/records)
