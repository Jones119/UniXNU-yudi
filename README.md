# UniXNU-yudi

**English** | [简体中文](README.zh-CN.md)

UniXNU-yudi is the device repository for running
[UniXNU](https://unixnu.com/porting/) on **yudi** (Xiaomi Pad 6 Max 14, Qualcomm
SM8475). It owns the board DTS and configuration, GPU/display/touch/power board
packages, XNU patches, build and offline test scripts, and the `porting.toml`
verification record. The port uses the schema 2 device-repository layout with
`example = false`.

## Device status

On the unit, the firmware, payload and boot image reach iPadOS 17.7.11 (21H461)
Setup and the lock screen. Eight-core SMP, the independent `unixnu` GPT partition
(`29627904–61731583`, 4096-byte sectors), the UFS root and persistent Data have
been observed. GOP framebuffer and IOMobileFramebuffer presentation work; a
native DPU/dual-DSI driver and full brightness control are unfinished. NT36532
touch and the nanosic keyboard cover are in bring-up. DRAM handoff still uses
only the verified 5 GiB high run at `0x840000000`; Wi-Fi, Bluetooth, audio and
power management are planned.

**GPU acceleration is not complete.** No XNU GPU driver path is enabled by
default; GOP/CPU presentation remains the working display path. Details and
hashes are in `porting.toml`.

## GPU bring-up progress (stages 0–10; GPU milestones, not boot-chain stages)

The stage numbers 0–10 are GPU bring-up milestones defined for this README. Four
numbering schemes appear in this repository; the table below maps them so the
same work is not confused across documents:

| This README | `porting.toml` boot chain (S1/S2, Stage 2/3/4/7) | Internal probe (`stage5`…`stage40`) | `docs/gpu-acceleration-plan.md` (M0–M9) |
| --- | --- | --- | --- |
| 0 Baseline | S1/S2 | — | M0 |
| 1 Contract objects | — | — | M1 |
| 2 Production wiring | — | — | M1 |
| 3 ICC authority | — | stage25/26/28/29/30/40, read-only | M3 |
| 4 RPMh/DDR | — | stage24 | M3 |
| 5 GMU/HFI prerequisites | — | stage17/22/23 | M3 |
| 6 stage31 | — | stage31 | M3 |
| 7 stage32 | — | stage32 | M3 |
| 8 SMMU/CP/ZAP | — | stage18/19/20/21 and the stage8 contracts | M2/M4/M5 |
| 9 Metal/presentation | — | — | M6/M7 |
| 10 Wrap-up | — | — | M9 |

The mapping only disambiguates references; it changes no recorded stage, result
or hash. A `—` cell has no documented counterpart, and a cell is filled only when
the repository documents that counterpart by name or by an explicit section; the
internal probe numbers are not a total order over these rows. The table still
needs maintainer confirmation, and where it disagrees with code or a document,
that source wins.

Status reflects what is present in this repository at this revision. Baseline:
`main @ 8437fa2e29d1a98e496f57f27a597742ae9ef791` (tree
`6d04a6742b9284f9f8be78225595af42d62175eb`); device evidence tiers are R = 9,
W = 2 and E = 0. Host and offline PASS results, kernel link checks and symbol
gates are not device results.

| Stage | Scope | Status | Current evidence |
| --- | --- | --- | --- |
| 0 | Baseline | Complete | Board inputs, stock FDT/firmware inventory and GPU stage gates are recorded in `porting.toml`, `docs/gpu-acceleration-plan.md` and `scripts/data/yudi-gpu-*.json`. |
| 1 | Contract objects into the kernel | Complete (build/link only) | Phase B/C contracts are compiled into `libYudiGpuClockProbe.a` with a production symbol gate: required production symbols present, test seams absent, kernel links with 0 errors. No GPU-stage XNU call point or GPU boot argument is added, and no device result is claimed. |
| 2 | Production wiring | In progress | The GMU31 board archive resolves a weak `yudi_gmu31_xnu_platform_backend` provider. A missing provider returns `ERR_UNSUPPORTED`; a present provider without the `yudi-gmu31-xnu=1` opt-in returns `ERR_DISABLED`; `platform_prepared = 0` returns `ERR_NOT_PREPARED`. The XNU platform skeleton does not fake success, and there is no production call site yet. The ICC release provider and RPMh XNU backend are kernel-linked offline, but the command plan is unconfigured and no adapter call site exists. |
| 3 | ICC authority | Host/offline only; production blocked | Release-source handles, seals, lease and TCS quarantine have host negative tests. Production `yudi_il_runtime_acquire()` still rejects the ICC purpose (`-147`); there is no real RPMh transport and no authorization path. Eligibility remains 0. |
| 4 | RPMh/DDR | Offline implementation only | RPMh transport/adapter, the real command plan built from `YudiVmModel`, and the ADT-bound XNU backend exist in the archive. Binding performs no register access. No real write/commit, no DDR commit; `release_ready = 0`. |
| 5 | GMU/HFI prerequisites | Offline only | GMU windows, firmware loading, HFI queue contracts and evidence binding are host-tested and fail-closed. CM3 release and HFI INIT have not run. |
| 6 | stage31 | Executed on device; fail-closed | The CX enable and the clock-ready read-only producer are in the kernel archive. On 2026-12-20 session `A532DE72-…` the clock-ready snapshot ran read-only at 84.677489 s, `stage31` returned `rc=-3` (`ERR_NOT_PREPARED`) and printed `ready=0 report=0`; the clock tree was unconfigured (both RCG `cfg` registers 0, three branch CBCRs bit31=1), and the CX collapse framing comes from the later pre-write `gdscr_before=0x0022f001`, not from a same-line read. This is not clock-ready, and no eligibility changes. |
| 7 | stage32 | NOT_RUN | The HFI INIT + matching ACK contract exists only as host-tested code; it has not run against GMU hardware. |
| 8 | SMMU/CP/ZAP | Offline only | BO/fence/ring/`a730_cp`/adapter/bring-up/GX/ZAP objects are compiled into the archive with a symbol gate. The real `a730_zap.mdt` layout was parsed read-only (required span `0x2000`); SCM authentication has not run. `s2_runtime_installed = false`. |
| 9 | Metal/presentation | Host ABI baseline only | 21H461 IOGPU/Metal ABI reports, a fake transport and an arm64 header compile exist in `metal/`. IOGPU provider/user-client start, Metal submission and presentation have not been executed; GOP/CPU presentation remains the default. |
| 10 | Wrap-up | Pending | Requires closed device evidence, eligibility decisions, packaging verification and publication records. No build, flash or device-log claim is made here. |

### Evidence boundaries

- A host/offline PASS (unit tests, mutation, sanitizers, arm64 object or symbol
  gates) is not hardware evidence.
- Full builds, flashing, booting and device log reads are run by the maintainer
  on the tablet under per-operation authorization. This repository records the
  commands, hashes and results; it does not claim them as done here.
- The three eligibility flags — `scoped_transfer_eligible`,
  `global_commit_eligible` and `stage31_release_eligible` — are set to 0
  unconditionally by `scripts/yudi-gpu/yudi_icc_lease.c`. They are code gates,
  not evidence status fields: more evidence never turns them into 1.
  `yudi_irs_release_ready()` is a separate code gate as well; evidence does not
  flip it either.
- Device evidence has three tiers. R: a read-only path was executed on the device
  — the 2026-12-18 stage40 census, session `6D0B910D-…`, `rc=0`, 145 records,
  `read_errors=0`. W: a write path was executed on the device and read back.
  E: end to end (commit, CM3 release, HFI INIT/ACK). R does not imply W, and W
  does not imply E. At this baseline there are 9 R entries, 2 W entries and 0 E
  entries. R exists, and so does W on the clock/power paths: the stage12
  and stage14 reruns programmed the HUB RCG row and the AHB tap moved from
  19,200,144 Hz to 150,000,460 Hz with the restore verified. `A74D8623` recorded
  `CX vote/enable/collapse rc=0`. The GPU data path (CM3 release, HFI INIT/ACK,
  DDR commit, GPU-side S2 stream attach) is still NOT_RUN, and E does not
  exist; the 2026-12-19 and 2026-12-20 stage31 runs executed but were rejected
  fail-closed. The only SMMU attach on record is stage21's masked SID5 route on
  bank2 (2026-12-11, `rc=0`, readback observed), and it counts as evidence preparation
  only: it proves register write/readback and route state, not a runtime
  S2 stream attach, page-table walks or DMA. The census proves only a
  read-only register snapshot.

## Repository layout

| Path | Contents |
| --- | --- |
| `board.toml` | Schema 2 board inputs: SoC/profile, components, memory and partition geometry, payload and kernel arguments. |
| `dts/yudi.dts` | Board device tree; includes `soc:dts/sm8475.dtsi`. |
| `configs/`, `feeds.toml`, `unixnu.lock` | Kernel defconfig, feed pins and the resolved lock file. |
| `patches/` | `armdt-platform/`, `shengu-ufs/`, `xnu/` and `xnu-ipados18/` patch series. |
| `scripts/` | Packaging, board components (UFS, touch, keyboard, backlight, boot log), validators and offline tests. |
| `scripts/yudi-gpu/` | GPU contracts, stage runners, mutation harnesses and test seams. |
| `docs/` | GPU stage design, evidence and bring-up gap records. |
| `metal/` | 21H461 IOGPU/Metal ABI reports, patches and host checks. |
| `porting.toml` | Per-area verification record rendered by the documentation site. |
| `proprietary-files.txt`, `firmware-sources.toml` | Firmware inputs and provenance. |
| `.github/workflows/` | Packaging and porting-record CI. |

## Offline checks

```sh
# Configuration and patch-series preflight; stops before building.
scripts/package.sh --check --os 17

# Focused host suites: C tests, mutations, arm64 objects and symbol gates.
scripts/yudi-gpu/run-host-tests.sh
scripts/yudi-gpu/run-stage40-census-tests.sh
scripts/yudi-gpu/run-stage40-board-tests.sh
scripts/yudi-gpu/run-board-archive-tests.sh
CC=clang scripts/yudi-gpu/run-icc-release-tests.sh
scripts/yudi-gpu/run-rpmh-adapter-tests.sh

# GPU device-tree and clock-contract checks.
python3 scripts/check-yudi-gpu-fdt.py
python3 scripts/test-yudi-gpu-clock.py
```

Host runners take their compiler from `CC` (default: the system `cc`). The
`run-icc-release-tests.sh` line is the only one that requires `CC=clang`,
because its sanitizer self-check expects clang; set it for that runner only.
Some runners need a local UniXNU checkout and the stock firmware cache, and the
FDT check reads `logs/yudi-dram-20261203/runtime.dts`, which is not part of a
fresh checkout. Each runner documents its own prerequisites. A PASS here is a
host/offline result.

## Build entry points

```sh
# Requires a UniXNU checkout next to this repository and the stock firmware
# cache; neither is stored here. UNIXNU_UNIQUE_CHIP_ID is this board's cpuid
# (read it with `fastboot getvar all`); scripts/dev/build-all.sh passes the board
# default and the variable overrides it. The seed is board-level and must not be
# copied to another device.
scripts/package.sh --os 17 --uefi ../uefi-yudi
python3 scripts/build-yudi-gpu-clock-probe.py --tree "$TREE" --enable-link
scripts/dev/build-all.sh
```

`scripts/dev/read-log.sh` and `scripts/dev/yudi-debug.sh` are device operations:
they flash the stock `vendor_boot` around a recovery log read and need
per-operation authorization. They are not offline checks.

## Reference documentation

- [Port a device](https://unixnu.com/porting/)
- [Building and booting](https://unixnu.com/building)
- [Device repositories](https://unixnu.com/devices/)
- [Porting reference](https://unixnu.com/reference/)
- [Device repository rules](https://unixnu.com/porting/device-repository)
- [Porting records](https://unixnu.com/porting/records)
- [GPU guide](https://unixnu.com/porting/gpu)
- [UniXNU/LLM-Docs](https://github.com/UniXNU/LLM-Docs)

## Verification record and contributions

Read [AGENTS.md](AGENTS.md) before changing the port. For GPU work, the current
evidence and ownership boundaries are in
[docs/gpu-acceleration-plan.md](docs/gpu-acceleration-plan.md),
[docs/gpu-stage31-honest-path.md](docs/gpu-stage31-honest-path.md),
[docs/gpu-stagec-stage40-census.md](docs/gpu-stagec-stage40-census.md),
[docs/gpu-stage40-board-registration.md](docs/gpu-stage40-board-registration.md),
[docs/gpu-icc-release-source.md](docs/gpu-icc-release-source.md) and
[docs/gpu-cp-smmu-bringup-gap.md](docs/gpu-cp-smmu-bringup-gap.md). Record every
new hardware finding, command and hash in `porting.toml`.

License: BSD-2-Clause-Patent (see [LICENSE](LICENSE)).
