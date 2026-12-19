# 阶段 5：GMU/HFI 平台前置（S0，2026-12-19，纯离线）

本轮只做**平台侧前置**：GPU/RSCC/GMU/PDC/AO 的 ADT 节点、`platform_prepared` 的真实
owner 链、GMU 固件名/窗口与 HFI 队列表的准备契约。**没有**改 stage40 只读语义
（boot-arg 默认关、`write32` BLOCKED、三个 eligibility 保持 0），**没有**触碰
`vendor_boot`、`board.toml`、`porting.toml` 证据值、组件 pin 或 `unixnu.lock`，
**没有**真机构建、刷机、启动或硬件验证。

## 1. 新增/修改文件

| 文件 | 作用 |
| --- | --- |
| `dts/yudi.dts` | 新增 5 个 `unixnu,adt-name` 描述节点：`gpu`、`gpu-rscc`、`gmu`、`gmu-pdc`、`gmu-ao` |
| `scripts/yudi-gpu/yudi_gmu31_ready.h/.c` | owner 就绪登记表：每次只接受一个 bit，未知/组合 bit 拒绝，生产环境恒 0 |
| `scripts/yudi-gpu/yudi_gmu31_stage5.h/.c` | stage5 校验：组合 v1 核心 + RSCC/PDC/AO 窗口 + HFI/GPU 中断 + clock/power 名列表 + owner mask |
| `scripts/yudi-gpu/yudi_gmu31_hfi_prep.h/.c` | stage32 HFI 队列准备契约：固件名、table IOVA/extent、S2 布局、空队列 |
| `scripts/yudi-gpu/yudi_gmu31_platform_xnu.cpp` | 重写为按 `unixnu,adt-name` 选择节点，导出 v1 与 stage5 两份只读状态 |
| `scripts/yudi-gpu/test_yudi_gmu31_stage5.c` | stage5 与 owner 登记表 host 负例（30 个 PASS 行） |
| `scripts/yudi-gpu/test_yudi_gmu31_hfi_prep.c` | HFI 准备 host 负例（20 个 PASS 行） |
| `scripts/yudi-gpu/test-yudi-stage5-dts.py` | DTS 结构检查并与 stock FDT profile 逐值比对；dtc 标 NOT_RUN |
| `scripts/yudi-gpu/mutate-yudi-gmu31-stage5.py` | 12 个单点 mutation，全部必须被 host 测试杀死 |
| `scripts/yudi-gpu/run-board-archive-tests.sh` | 新增上述测试 O0/O2、生产对象导出门、arm64 对象与导出门、DTS 检查 |
| `scripts/build-yudi-gpu-clock-probe.py` | 加入新源码、头文件 pin、必需符号与 stage5 报告字段 |

## 2. ADT 节点与证据等级

值与 `scripts/data/yudi-gpu-hardware-profile.json`（本机解码 stock FDT，source
`runtime.dts` sha256 `f8a1f2e8…`，明确标注“stock decoded FDT; not XNU runtime
verification”）一致：

| ADT 名 | reg | 中断 | 证据 |
| --- | --- | --- | --- |
| `gpu` | `0x03d00000+0x40000` | SPI 300（`kgsl_3d0_irq`） | stock FDT |
| `gpu-rscc` | `0x03d50000+0x10000` | — | stock FDT（`gpu.windows.rscc`） |
| `gmu` | `0x03d68000+0x37000` | HFI 304、GMU 305 | stock FDT |
| `gmu-pdc` | `0x0b290000+0x10000` | — | stock FDT（`gmu.windows.gmu_pdc`） |
| `gmu-ao` | `0x03d40000+0x10000` | — | stock FDT（`gmu_ao_blk_dec0`） |

- `firmware-name = "gmu_gen70000.bin"`：与 `proprietary-files.txt` 固定的同名固件
  以及 `docs/gpu-acceleration-plan.md` 的哈希记录一致。
- clock 名列表 7 项（`gmu_clk`…`apb_pclk`）、power 名列表 2 项（`vddcx`、`vdd`）
  来自同一 profile 的 `gmu.clocks` / `gmu.regulators` 键名。
- **候选性质**：这些是“descriptor 节点”，不是已绑定驱动；`compatible` 仅作说明，
  XNU glue 只按 `unixnu,adt-name` 选择。节点能否被真实 ADT 生成器导出、运行时 FDT
  是否给出同样的 cell 编码，尚未在真机验证。`sm8475.dtsi` 未改动。

## 3. `platform_prepared` 的真实 owner 链

`yudi_gmu31_ready_report(bits)` 只接受单个已知 bit：

| bit | owner | 生产现状 |
| --- | --- | --- |
| 0 ICC_RELEASE | ICC release authority | 未上报 |
| 1 RPMH | RPMh transport | 未上报 |
| 2 CLOCK | GPUCC/时钟 | 未上报 |
| 3 POWER | CX/GX 电源 | 未上报 |
| 4 SMMU | GPU SMMU | 未上报 |
| 5 GMU_PREPARE | GMU prepare | 未上报 |

`yudi_gmu31_stage5_evaluate()` 最后检查 `required & ~mask`：任何缺失都返回
`YUDI_GMU31_STAGE5_ERR_OWNER_NOT_READY`，`ready_missing` 记录缺失 bit，
`missing_mask` 把它们左移 8 位，`prepared` 保持 0。生产 glue 不调用任何
`yudi_gmu31_ready_report()`，因此 `platform_prepared()` 恒 0，archive 仍在任何
gate、CM3 写入或 HFI 调用之前以 `ERR_NOT_PREPARED` 失败关闭；`stage31_request()` /
`stage32_inputs()` 仍返回 -1。

stage5 错误码固定：`input/core/ambiguous-node/rscc-missing/pdc-missing/ao-missing/
window-mismatch/irq-missing/irq-mismatch/clock-names/power-names/owner-not-ready`。
v1 错误通过 `core_error` 原样携带，不重新编号。

## 4. GMU 窗口、固件与 HFI 队列准备

- GMU/GPU 窗口仍由 v1 校验器与记录值精确比对；stage5 额外把 GMU 中断钉到 305，
  并要求 HFI=304、GPU=300。
- `yudi_gmu31_hfi_prep()` 只接受 stage32，要求：
  - `firmware_len` 与 `gmu_gen70000.bin` 完全一致；
  - `yudi_gmu_platform_hfi_iova()` 通过（4 KiB 对齐、非零、覆盖 13136 B、32 位内）；
  - `extent >= 13136` 且 `iova + extent <= 4 GiB`；
  - `yudi_hfi_contract_table()`（S2 合同）通过；
  - 三个队列 `read_index == write_index`（空队列）。
- 输出只回显 table IOVA、extent、三个队列地址/索引与固件长度；**不建表、不写队列、
  不访问 MMIO**。S2 的 HFI 合同没有改动，平台侧只是它的前置门。

## 5. 验证结果

| 检查 | 结果 |
| --- | --- |
| `test_stage40_board_contract.py` | PASS（rc=0） |
| `run-stage40-board-tests.sh` | PASS（rc=0；ASan NOT_RUN；cross-nm NOT_RUN；xnu-stub PASS） |
| `run-board-archive-tests.sh` | PASS（rc=0；stage5 30 PASS 行、hfi 20 PASS 行、DTS PASS） |
| `mutate-yudi-gmu31-stage5.py` | 12/12 KILLED |
| `mutate-yudi-gmu31-platform.py` | 11/11 KILLED（v1 未改动，回归确认） |

NOT_RUN（本沙箱无法执行，未声称完成）：

- `dtc` 对 `dts/yudi.dts` 的真实编译（缺 `sm8475.dtsi` 与 dtc）；
- 真实 XNU 头文件编译（只用 `test-xnu-stubs` 假头）；
- ASan（zig 未强制执行 `-fsanitize=address`）；
- arm64 cross-nm（无 llvm-nm/aarch64 nm）；
- 真机构建、刷写、启动、日志读取与任何硬件验证。

## 6. 未关闭风险

- 运行时 ADT 是否导出 5 个节点、`interrupts` 是 1-cell 还是 GIC 3-cell，需真机 FDT
  日志确认；解析器两种都接受，但未在真机验证。
- `qcom,gpu-rscc`/`qcom,gmu-pdc`/`qcom,gmu-ao` 的 compatible 只是描述值，未与任何
  驱动匹配表核对。
- owner 链的实际上报点（ICC/RPMh/clock/power/SMMU/GMU prepare）尚未接入；在它们
  给出可复核的真机证据前，`prepared` 必须保持 0，三个 eligibility 保持 0。
