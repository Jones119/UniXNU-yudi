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

The stage numbers 0–10 are GPU bring-up milestones defined for this README.
They are not the boot-chain stages recorded in `porting.toml` (for example its
Stage 2 hardware pass), and they are not the internal stage10 clock-probe
number used by the GPUCC measurement work.

Status reflects what is present in this repository at this revision. Host and
offline PASS results, kernel link checks and symbol gates are not device
results.

| Stage | Scope | Status | Current evidence |
| --- | --- | --- | --- |
| 0 | Baseline | Complete | Board inputs, stock FDT/firmware inventory and GPU stage gates are recorded in `porting.toml`, `docs/gpu-acceleration-plan.md` and `scripts/data/yudi-gpu-*.json`. |
| 1 | Contract objects into the kernel | Complete (build/link only) | Phase B/C contracts are compiled into `libYudiGpuClockProbe.a` with a production symbol gate: required production symbols present, test seams absent, kernel links with 0 errors. No GPU-stage XNU call point or GPU boot argument is added, and no device result is claimed. |
| 2 | Production wiring | In progress | The GMU31 board archive resolves a weak `yudi_gmu31_xnu_platform_backend` provider. A missing provider returns `ERR_UNSUPPORTED`; a present provider without the `yudi-gmu31-xnu=1` opt-in returns `ERR_DISABLED`; `platform_prepared = 0` returns `ERR_NOT_PREPARED`. The XNU platform skeleton does not fake success, and there is no production call site yet. The ICC release provider and RPMh XNU backend are kernel-linked offline, but the command plan is unconfigured and no adapter call site exists. |
| 3 | ICC authority | Host/offline only; production blocked | Release-source handles, seals, lease and TCS quarantine have host negative tests. Production `yudi_il_runtime_acquire()` still rejects the ICC purpose (`-147`); there is no real RPMh transport and no authorization path. Eligibility remains 0. |
| 4 | RPMh/DDR | Offline implementation only | RPMh transport/adapter, the real command plan built from `YudiVmModel`, and the ADT-bound XNU backend exist in the archive. Binding performs no register access. No real write/commit, no DDR commit; `release_ready = 0`. |
| 5 | GMU/HFI prerequisites | Offline only | GMU windows, firmware loading, HFI queue contracts and evidence binding are host-tested and fail-closed. CM3 release and HFI INIT have not run. |
| 6 | stage31 | Not executed | CM3 release / `FW_INIT` gate and contracts exist, but the production entry is not runnable: without the opt-in it returns `ERR_DISABLED`, and `platform_prepared = 0` returns `ERR_NOT_PREPARED`; `stage31_release_eligible = 0`. |
| 7 | stage32 | Not executed | The HFI INIT + matching ACK contract exists only as host-tested code; it has not run against GMU hardware. |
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
  `global_commit_eligible` and `stage31_release_eligible` — remain 0 until the
  corresponding evidence is closed.
- The separate stage40 read-only ICC census (an internal probe number, not
  progress stage 4) recorded on 2026-12-18 reached `rc=0`, 145 records and
  `read_errors=0` in session `6D0B910D-…`. It proves only a read-only register
  snapshot; it does not prove writes, RSC ownership/generation, floor, DDR
  commit or GPU execution.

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
# Requires a UniXNU checkout next to this repository, the stock firmware cache
# and UNIXNU_UNIQUE_CHIP_ID; none of these are stored in this repository.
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
[docs/gpu-stagec-stage40-census.md](docs/gpu-stagec-stage40-census.md),
[docs/gpu-stage40-board-registration.md](docs/gpu-stage40-board-registration.md),
[docs/gpu-icc-release-source.md](docs/gpu-icc-release-source.md) and
[docs/gpu-cp-smmu-bringup-gap.md](docs/gpu-cp-smmu-bringup-gap.md). Record every
new hardware finding, command and hash in `porting.toml`.

License: BSD-2-Clause-Patent (see [LICENSE](LICENSE)).
