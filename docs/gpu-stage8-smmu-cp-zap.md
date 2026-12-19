# 阶段 8：SMMU / CP / ZAP 离线合同与候选骨架

- 分支：`s3/stage8-smmu-cp-zap`，起点 `main` `cd83f8827869ba0b1e75e22d73ea1248d9f362a1`（tree `301d8ce1be6bb7459c9870ab271fffeb964e4b7f`）。
- 本轮性质：**纯离线**。只写合同、host 负例和 fail-closed 骨架；不刷机、不启动、不读真机日志、不写任何硬件寄存器。
- host 测试已在 `zig cc`（ziglang 0.16.0）下真实编译、链接并运行（`rc=0`）；真实 XNU 编译、真机 SMMU/CP/ZAP 调用、arm64 交叉编译仍为 **NOT_RUN**。
- sanitizer 现状：UBSan 生效（探测用例 `rc=134`）；ASan 在 zig 0.16 native target 未插桩、gnu target 缺 `libasan`，故 ASan 覆盖记为 **NOT_RUN**，不能据此声称内存安全已验证。
- 三个 eligibility 与 `release_ready` **保持 0**；stage31/32 语义未改变。

## 1. 现有实现审计与 gap（先看再补）

| 领域 | 已有实现 | 本轮结论 |
| --- | --- | --- |
| SMMU 只读审计 | `yudi_smmu_audit.c/.h`：ID 解码、SMR/S2CR 扫描、CB 状态、FSE | 保留；本轮只复用其寄存器偏移与几何上界 |
| SMMU 单流 context | `yudi_smmu_context.c/.h`：GMU bank2/SID5/ASID5 一次性 attach，依赖外部 `ArmSmmu4K*` | 保留；不能表达多流/域/页表/错误中断，且依赖 UniXNU kit |
| SMMU 证据状态机 | `yudi_gpu_bringup.c/.h`：SMMU→GBIF→CP→ZAP→SECURE→FENCE 的**证据**校验 | 保留；只有证据，没有流表/域/页表生命周期 |
| ZAP | `yudi_zap.c/.h`：ELF32 MDT 计划、metadata/reserved 布局、三段 SCM 回调、一次尝试 poison/retained | 保留；缺“段数据加载/校验/释放”和显式 NOT_RUN |
| CP | `yudi_a730_cp.c/.h`：SQE base/ME_INIT 提交、ring `cp_touched`、reset owner | 保留；缺 microcode 上传、SQE 队列描述、真实 fence 判定 |
| ring / BO / fence | `yudi_gpu_ring.c`、`yudi_gpu_bo.c`、`yudi_fence.c` | 保留；本轮只消费其生命周期，不重复实现 |
| 构建 | `scripts/build-yudi-gpu-clock-probe.py` 的 S2 host 合同归档 | 本轮把 3 个新源加入 archive、header pin 和生产符号门 |

据此新增（不重复实现已有部分）：

- `scripts/yudi-gpu/yudi_stage8_authority.h/.c`：写授权门。
- `scripts/yudi-gpu/yudi_smmu_streams.h/.c`：多流 SMMU 计划/域/页表/故障。
- `scripts/yudi-gpu/yudi_cp_microcode.h/.c`：CP 微码、SQE 队列、真实 fence。
- `yudi_zap.h/.c` 内新增 firmware 段：`yudi_zap_fw_*` 与 `yudi_zap_scm_state()`（不另建 ZAP 模块）。

## 2. 写授权门（默认 0）

- `YudiGpuStage8Gate` 由 `yudi_stage8_gate_init()` 创建后 **armed=0**；`yudi_stage8_gate_init()` 本身从不授权。
- 唯一授权入口 `yudi_stage8_gate_authorize()` 要求调用方提供 `magic/version/struct_size/write_enable==1/token` 且 `domains` 是 `YUDI_STAGE8_DOMAIN_{SMMU,ZAP,CP,FENCE}` 的非空子集；一次授权后再次调用返回 `STATE`，不能扩权。
- 全树没有任何 boot-arg、环境变量、默认授权或生产调用点；`test-stage8-contract.py` 会在 `scripts/` 内静态检查这些入口符号只出现在模块、测试、runner 和构建脚本里。
- 授权只是集成门，不是硬件证明；即使授权，调用方仍必须提供真实后端与已复核的板级几何。

## 3. 多流 SMMU（`yudi_smmu_streams`）

- **流表/上下文描述**：`yudi_smmu_stream_plan()` 由调用方给出的 `smr_count/cb_count/sid_bits/cb_base/page_shift/bank/asid/cbar/cba2r/tcr/ttbr*/streams[]` 生成 `SMR/S2CR` 值与 context-bank 页偏移；不内置任何板级地址。
- **SID/SSID 映射**：`smr = (sid | ssid<<sid_bits) | mask<<16`；`sid_bits` 是 SID 字段宽度，因此 `sid` 与 `mask` 都必须 `< 1<<sid_bits`（mask 的第 n 位只有在 n < sid_bits 时合法），并要求 `sid&mask==0`、slot 唯一、任意两条 route 的匹配集合不重叠（按 `~(mask_a|mask_b)` 比较，忽略位重叠也会被拒绝）。yudi FDT 只声明 SID 0/1/2/5 + mask `0x400`，因此 `sid_bits` 至少 11；`ssid_bits!=0` 只作为调用方输入接受，并逐条标记 `ssid_unverified`。
- **域与页表生命周期**：`PLANNED → TABLES → PROGRAMMED → ATTACHED → DETACHED`；`tables` 申请在授权后逐级 `alloc_table`，任一步失败即 poison+retained，**不释放**已申请页；只有 reset owner 用 `yudi_smmu_domain_destroy(generation)` 才能清对象，并在未 poison 时释放页表，否则通过 `retained_tables` 报告留给平台。
- **错误中断与 fault 记录**：`yudi_smmu_domain_fault()` 只读 `SGFSR/SGFSYNR0/1` 与绑定 bank 的 `FSR/FAR`；首条记录 sticky，`count` 递增；`sid_valid=0`（FSR 不能证明是哪个 SID），`candidates` 位图只表示“使用同一 bank 的候选流”。有 fault 即 poison+retained；poison 后的 `detach` 直接返回 `STATE` 且不写 S2CR，避免在原因未知时抹掉现场。
- **固定错误码**：`INPUT(-410) GEOMETRY(-411) ROUTE(-412) CAPACITY(-413) AUTHORITY(-414) STATE(-415) IO(-416) NO_FAULT(-417) FAULT(-418) RETAINED(-419) UNSUPPORTED(-420)`。缺几何信息返回 `GEOMETRY`，不回落默认值；非 4 KiB granule 返回 `UNSUPPORTED`。

## 4. ZAP（PAS13 / SCM / firmware）

- `YUDI_ZAP_PAS_GPU 13`：来自 stock `kgsl_util.c` 的 `GPU_PASID=13`（已记录在 `docs/gpu-acceleration-plan.md`），仍作为 caller 输入校验，不替代调用方复核。
- SCM 契约沿用已有三段回调 `init_image → set_reloc → auth_reset`；`yudi_zap_scm_state()` 在三段回调不齐时返回 `YUDI_ZAP_SCM_NOT_RUN`，明确“没有真实 SCM 调用”。
- 新增 firmware 段：`yudi_zap_fw_plan()` 计算 `reserved_phys + load_vaddr`、`filesz/memsz/tail`，要求不越出 `image_span/reserved` 且 phys 4 KiB 对齐；`yudi_zap_fw_verify()` 先校验 digest（失败 `VERIFY`，不写、不 poison），并把 digest 存入对象；`yudi_zap_fw_load()` 在 **ZAP 授权**后先对**本次要 copy 的缓冲区**重算 digest 并与 verify 存下的值比较（换 buffer 返回 `VERIFY`，不写、不消费令牌），再 copy + 清 tail，写后失败 `IO` 并 poison+retained；`yudi_zap_fw_release()` 只接受 reset owner 的 generation，对 retained 镜像返回 `RETAINED`，区域留给平台。
- `yudi_zap_fw_run_state()` 在 copy/zero/digest 任一后端缺失时返回 `YUDI_ZAP_FW_NOT_RUN`。

## 5. CP microcode / SQE / 真实 fence（`yudi_cp_microcode`）

- **微码加载**：`YudiCpMicrocodeImage` 描述文件、4 字节头偏移、IOVA 与期望 digest；`yudi_cp_microcode_verify()` 只算 digest 比对（不写设备）并把 digest/IOVA/长度存进门状态；`yudi_cp_microcode_upload()` 在 **CP 授权**后先重算缓冲 digest 并核对 `verified_iova/verified_payload`，只接受 verify 见过的那一份负载（换 buffer、换 IOVA 或改长度返回 `VERIFY`，不写、不消费令牌），失败 poison+retained，无重试。
- **队列/SQE 描述**：`YudiCpSqeQueue` 绑定 `CP_SQE_INSTR_BASE`、ring IOVA/dwords/block、rptr shadow、fence dword、scratch；`yudi_cp_microcode_plan()` 要求 `sqe_instr_base == image iova`、ring 为 2 的幂且在 8 KiB–1 MiB、block 32–2048 B、fence/scratch 4 字节对齐、`scratch_value != 0`（0 无法区分“CP 写过”与“未写”），并校验五段区域（image/ring/shadow/fence/scratch）：image、ring、fence、scratch 互不重叠，shadow 或独占一段、或位于 fence 页内（与 ring 模块默认布局一致），`plan.regions == 5` 表示描述到的段数，不表示五段两两分离。
- **ring/BO 生命周期复用**：`yudi_cp_queue_check()` 直接比对 `YudiGpuRing`/`YudiGpuBo` 的 `programmed/poisoned/initialized`、`ring_bytes/block_bytes/fence_word_offset`、BO `mapped/iova/mapped_bytes`，不重新实现 ring 或 BO。
- **真实 fence 契约**：`yudi_cp_fence_confirm()` 要求 target 非零且 `observed==target`、`scratch_expected==scratch_value` 且 `scratch_observed==scratch_expected`、fence/scratch 地址与偏移和队列一致、无 fault、`idle_only==0`；`idle_only` 或地址不符返回 `FENCE`，fault 返回 `FAULT`。fence 完成不等于提交生效，只有这些条件同时成立才算首个真实 fence。

## 6. 测试与结果

| 命令 | 结果 |
| --- | --- |
| `python3 scripts/yudi-gpu/test-stage8-contract.py` | PASS（离线静态合同 + `yudi_zap.c/.h` 括号、`patches/` 未被 stage8 触及、`cd "$HERE"`、mutation 接线） |
| `bash scripts/yudi-gpu/run-stage8-tests.sh`（zig cc，从仓库根调用） | **PASS，rc=0**：4 个 C 套件真实编译+链接+运行，共 **311** 条 `CHECK` 断言全部通过；UBSan 生效，ASan 未插桩 |
| `CC=cc python3 scripts/yudi-gpu/mutate-yudi-stage8-contract.py` | **PASS，rc=0**：13/13 mutant 被杀死（授权门 4、SMMU 3、CP 5、ZAP 1），0 survivor、0 NOT_APPLIED |
| `python3 scripts/yudi-gpu/test_stage40_board_contract.py` | PASS（stage40 语义未受影响） |
| `python3 scripts/yudi-gpu/test-stage31-wiring-script.py` | PASS（stage31 接线未受影响） |
| C host 负例（authority / smmu-streams / zap-fw / cp-microcode） | PASS：覆盖缺信息固定错误码、授权前零回调、部分分配/写失败 poison+retained、ACTLR/路由读回不一致、fault sticky/不可读、poison 后 detach 不写 S2CR、digest 不符不污染、verify→upload/load 换 buffer/错 IOVA 拒绝、idle-only fence、lifecycle/重入/revoke 后不可重授权 |
| 编译器缺失路径 | `env -u CC` → rc=0（默认 `cc`）；`CC=` → rc=77；`CC=/nonexistent-cc` → rc=77；mutation 同样 77 且无 traceback。**ASan 标志存在 ≠ 已插桩**：runner 会打印该提示，zig 0.16 只插桩 UBSan |
| arm64 交叉编译与 `nm -u` | **NOT_RUN**（需 `xcrun clang`/`llvm-nm`，`run-stage8-tests.sh` 中由 `YUDI_GPU_CROSS_COMPILE=1` 开启） |
| `build-yudi-gpu-clock-probe.py` | **NOT_RUN**（需 UniXNU checkout 与 xcrun；本轮只改了源列表/header pin/符号门/evidence 键） |
| 真实 XNU 编译、真机 SMMU/CP/ZAP/fence | **NOT_RUN**，未刷机、未启动、未读日志 |

## 7. 离线可证 / 需真机 / 需授权

**离线可证（本轮 host/静态已通过；不等于真机）**

- 缺几何、非法 SID/SSID/mask/slot（`sid_bits` 口径见 §3）、区域重叠、granule 不支持都返回固定错误码，且不触达回调。
- 默认 gate 为 0 时，SMMU program/attach/detach/tables、ZAP load、CP upload 全部在第一次回调前返回 `AUTHORITY`。
- 授权后：部分分配/写失败/digest 失败/读回不一致都进入 poison+retained，只有 reset owner 的 generation 能清理；poison 后 detach 不写 S2CR。
- fault 记录只读、首条 sticky、不伪造 SID。
- verify 的 digest/长度/IOVA 与目标负载绑定：换 buffer、换 IOVA、改长度都会被拒绝且不写设备。
- 13 个 stage8 mutant 全部被负例杀死，说明这些守卫都有测试可达。
- 新入口在全树没有生产调用点；stage40/stage31 合同测试仍通过。

上述结论全部来自 host fake 后端与静态检查；没有任何一条构成真机证据。

**需真机（未做）**

- 真实 SMMU 流表写入/读回、TLB 维护、context 使能与 DMA 事务。
- 真实 CP microcode 上传、ME_INIT、SQE 队列消费、首个真实 fence 与 scratch 写入。
- 真实 ZAP 保留区所有权、SCM/PAS13 认证返回值、GMU/HFI 前后的固件布局。
- 任何“GPU 可用 / Metal 可用”的结论。

**需授权（本轮全部未执行）**

- 刷写、启动、`fastboot boot`、`set_active`、日志读取、data-reset。
- 任何真实 SMMU/CP/ZAP/fence 写，即使代码具备授权门。

## 8. 依赖与未闭合项

- 依赖 S0：`platform_prepared`、ICC/RPMh 后端；未闭合时本模块保持 fail-closed。
- 依赖 S1：GMU/HFI 与 CM3 释放证据；未闭合前不进入 CP/ZAP 真机路径。
- 未闭合：`cb_base/page_shift/cbar/cba2r` 仍来自审计或调用方，缺少 yudi 自有 bank 分配演练；SSID 语义无 yudi 证据；`SGFSYNR` 到 SID 的归因未知；ZAP 段数据 digest 算法由调用方提供（本模块只比较调用方给的 32 字节）；CP SQE 的 scratch/fence 精确 ABI 仍需真机日志核对；`scratch_value` 的取值来源未定。
- 本轮没有修改组件 pin、DTS、`board.toml`、`unixnu.lock`、stage31/32 接线或任何 eligibility。
