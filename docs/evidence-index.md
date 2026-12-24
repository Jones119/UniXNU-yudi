# Device evidence index (stage 10)

This index lists every `kind = "device"` entry in
[porting.toml](../porting.toml). It is a read-only index: it does not change a
conclusion, a hash, a status, an eligibility or `release_ready()`.

Check it with:

```sh
python3 scripts/yudi-gpu/check-evidence-consistency.py
python3 scripts/yudi-gpu/check-evidence-consistency.py --porting porting.toml
python3 scripts/yudi-gpu/test-check-evidence-consistency.py
```

The checker validates the `artifact_*` / `image_*` field format, the
`pending`/`UNKNOWN` semantics, device-reference uniqueness, and that the three
eligibilities and `release_ready()` are never assigned any non-zero spelling
(`1`, `1u`, `2`, `0x1`, `true`, ...). The `test-...` script injects those
spellings and requires rc=1.

## Tiers

Definitions follow [README.md](../README.md#evidence-boundaries): R means the
evidence conclusion comes from a read-only path executed on the device; W means
a write path was executed on the device **and read back**; E means end to end
(commit, CM3 release, HFI INIT/ACK).

| Tier | Meaning | Count |
| --- | --- | --- |
| R | Read-only observation. A separate candidate flash/restore may have happened, but no readback verification is recorded; the row says so explicitly and is not promoted to W | 9 |
| W | Write path executed and read back. `C6DB899E` records a hash-verified restore and a slot readback; `50663525` is a single register write with its own readback; `4E0F82A5` is the full stage31 clock-write sequence with same-register readbacks; `7BE05680` is the first live `POWER` (`0x8`) + `CLOCK` (`0x4`) owner report (`ready=0xc`, `missing=0x3300`); `96143AE2` adds live `RPMH` (`0x2`) DRV2 execute (`ready=0xe`, `missing=0x3100`) | 5 |
| E | Eligibility proof: a successful stage31/stage32 path. None exists | 0 |

Every entry below carries `artifact_committed = false`: the `reference` is a
maintainer-local, gitignored `logs/` path, not a committed artifact and not a
clickable evidence link. Where the artifact hash exists it is copied verbatim
from `porting.toml`; `4E0F82A5` records no artifact hash at all, so it keeps
`artifact_pending = true` with `artifact_sha256 = "UNKNOWN"` instead of a
substituted or invented value. None of the hashes is re-hashed in this
repository.

## R — read-only observation

| Session | Date | rc | Decisive log line / result | Readback | artifact_sha256 | image_sha256 | image_pending |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `D1D23DE3-C93A-422C-8428-AF1C4C8A69AF` | 2026-12-08 | 0 | `all eight GPUCC registers read; stage=1 complete; probe rc=0` | not applicable (read-only) | `b063bdbf6d045e94da62645048da5fccb72272534107507e372dcb5940ec9c73` | `UNKNOWN` | true |
| `C98C1744-1A5E-437F-84F3-B59898D9F263` | 2026-12-08 | 0 | `all 19 GPUCC registers read; probe rc=0; no panic or stream loss` | 写入已发生（candidate restore）、回读未验证 | `59884d7edfa0730fcff10dff42c16cb629f2b090164bf981f15d6ca08ce2a245` | `UNKNOWN` | true |
| `A74D8623-88B0-4605-8B7E-A551F2CB0F2C` | 2026-12-08 | 0 | `16 post-CX clock/RCG reads; CX vote/enable/collapse rc=0; no clock writes` | not applicable (read-only) | `2a8688ad5f9073943458eb02713ed8f6896ad620bba2f1e74be56fa96c538112` | `UNKNOWN` | true |
| `2EA920E3-4CB8-4BFB-B316-E6ED14506A47` | 2026-12-08 | 0 | `stage2 candidate 7e80a929… booted after authorized vendor_boot_b flash`; `SMMU HLOS1 bit0/halt poll passed`; `AHB readback remained 0` | 写入已发生（vendor_boot_b flash/restore）、回读未验证 | `da47fe449a7ed9a7c865f2fcfdc7562cbf2f697c5008a29cc21875d9259482b1` | `UNKNOWN` | true |
| `55EC11C7-A0A9-4A50-BFF3-7770CB35D913` | 2026-12-09 | 0 | `GPLL0 600 MHz locked/voted; 0x62000 bits15/16=0`; `GPUCC AHB=0` | 写入已发生（B slot restore）、回读未验证 | `1b0ce18cf1efa6a76348e72072059f57a18cc6c95e847f6cf835e214f8696342` | `UNKNOWN` | true |
| `6D0B910D-BA66-4062-8184-560AE6FFC6A5` | 2026-12-18 | 0 | `yudi-stage40: census rc=0 read_only=1 stage31_eligible=0`; `commit_eligible=0 send_allowed=0 real_ddr_commit=0` | not applicable (read-only census) | `edabfcc8e6ae81c814d56bb89a3a1a0db90f13753a535708246d2dd069b328b6` | `UNKNOWN` | true |
| `3C99CBED-3626-474B-BAC6-3EECA8E17578` | 2026-12-19 | -3 | `yudi-gmu31: platform core core=gmu-node-missing missing=0x0 ready=0x0 prepared=0`; `yudi-gmu31: stage31 rc=-3 retained=1 stage32=unwired` | not applicable (read-only log) | `d21d19e6408b5918b85310bc3e973594ebbf201833ed7ca461ddf45947ae64ed` | `UNKNOWN` | true |
| `73EB5288-F241-4D7C-887D-A8E3E2A72E28` | 2026-12-20 | -3 | `yudi-gmu31: platform owner-not-ready core=ok missing=0x3f00 ready=0x0 prepared=0`; `stage31 rc=-3 retained=1 stage32=unwired` | not applicable (read-only log) | `b6316d1665fed1272f3f4099ad4ff3e20332315bb8e2305a90be12afc5261ac6` | `05762e6a68cee0bb97b3346e621f32628981fcb11632fe34049634269d10cbd1` | true |
| `A532DE72-05D0-4A5E-A172-4DC630777F28` | 2026-12-20 | -3 | `yudi-gmu31: clk-ready: ready=0 report=0 true=0x01 false=0x1e unknown=0x20`; `13 offsets read, no stall, 0.650677 s before the same boot's cx-enable store`; `stage31 rc=-3 retained=1 stage32=unwired` | not applicable (read-only snapshot) | `0cb3b0f5843ee1fbf50965502814965ad8cc1e559b4fe7fdb29c084da5aeff72` | `18f92cd30de800a9fcd0b4f6e9c62a7c4ef9aeee4e98b6855ebb7e499031f4fa` | true |

`6D0B910D` is the read-only census, `3C99CBED` is the fail-closed
`gmu-node-missing` session, `73EB5288` is the fail-closed
`owner-not-ready` session, and `A532DE72` is the read-only stage31 clock-ready
snapshot. `C98C1744`, `2EA920E3` and `55EC11C7` record a
candidate flash or restore, but not a readback that verifies the written path;
they stay R with the explicit note above.

`A532DE72` reports `ready=0 report=0` with six condition bits
(`true=0x01 false=0x1e unknown=0x20`), so the producer's all-six-true report was
never called. Its snapshot ran 0.650677 s before the same boot's `cx-enable`
store and prints no collapse or power bit itself: the framing that CX was in
collapse comes from that later pre-write `gdscr_before=0x0022f001` (bit0
`SW_COLLAPSE`=1), not from a same-line field. The row makes no readback claim, so
it stays R even though the same session also logged the write that the W table
covers, and it proves readability and the register values only - no clock rate, no
clock-ready bit, no CM3 release and no HFI.

The last two rows' image hashes are the `vendor_boot` values declared by the
maintainer or by the package manifest, not hashes recomputed here; `A532DE72`
records no kernel hash at all (its package carries none), so that entry keeps
`image_kernel_sha256 = "UNKNOWN"`. That is why `image_pending` stays true in both.
None of the R rows proves GMU/HFI/ZAP/CP/fence/Metal.

## W — write path executed and read back

| Session | Date | rc | Decisive log line / result | Readback | artifact_sha256 | image_sha256 | image_pending |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `C6DB899E-EB68-4813-97E1-851AC2F14F26` | 2026-12-09 | 0 | `seven HALT/ACK samples all 8/3`; `CX collapse/probe rc=0`; `no GBIF write` | restore of `40d176a7…` hash-verified at 20:16:08; `fastboot/current-slot=b` confirmed at 20:16:11 | `1434c77d10ed8d13f15a1018e7ff9d6ef100265a28f9256421c3416ea1781b49` | `UNKNOWN` | true |
| `50663525-2FD9-42C8-A1BC-6A428DCA002A` | 2026-12-20 | -3 | `yudi-gmu31: cx-enable: window=0x03d68000 gdscr_before=0x0022f001 write=0x00228000 readback=0xf8228000 hw_ctrl_final=0x80001fe0 polls=1 enabled`; `stage31 rc=-3 retained=1 stage32=unwired` | W 支柱：设备回读写入的 GDSCR=`0xf8228000`（bit0 1→0）；写后 `+0x3153c` bit31=1 且 `polls=1`，写前值未打印、未证明跃迁；本轮无刷写/无槽位回读 | `6dbe698237bfda00f8f81b2b172a69734b2466dec9a02f7873220506a8da9280` | `c6b1cba124668c58f1074c59bc3caf31defb9531967d370ad40c234c9eeea3a2` | true |
| `4E0F82A5-7B9B-4624-952B-88CC59E7760C` | 2026-12-21 | -3（`retained=1`、`stage32=unwired`；rc 由 `platform_prepared()` 与 240.068 的 `prepared=0` 同一判定决定；打印该行的回调在 240.808743，晚于 clock-write 块 240.697，但 rc 不随本次存储改变，故不是本次写入的结果） | `yudi-gmu31: clock-write: … reads=43 writes=10 delays_us=22 done`（`keep_cx=0`，无 `stopped` 行、无第二次尝试）；S1 `0x62000` `0x00e0257f→0x00e1257f` 同寄存器回读逐位相等；S2/S3 CFG `0x00100602`/`0x00100603` 回读等于行值 | W 支柱：S1 同寄存器回读 + S2/S3 CFG 回读；`0x911c` 写入值未打印、S5 清理后两值未打印；无刷写/无槽位回读 | `UNKNOWN`（artifact_pending = true） | `9418b0a47209bbcba4050cf8a0e6e9a4aa5962a9fa71115817999c14f4c74913` | true |
| `7BE05680-C7CF-404B-A02C-83CB1AC4606C` | 2026-12-24 | -3（`missing=0x3300 ready=0xc prepared=0`，`CLOCK`+`POWER` 已真机点亮，余 `ICC_RELEASE`/`RPMH`/`SMMU`/`GMU_PREPARE`） | `yudi-gmu31: power-ready: rc=0 fail=0x00 report=1`；`yudi-gmu31: clk-ready: phase=post-write ready=1 report=1 true=0x1f false=0x00 unknown=0x20`；`platform owner-not-ready core=ok missing=0x3300 ready=0xc prepared=0` | `0x9108=0xf8228000`、`0x953c=0x80001fe0`、`0x9430=0x0`（观测）、`0x911c` 写后 `0x0`（延迟采样）；`0x9108` bit11=`0`、GCC bit15/`0x9534`/PLL0-1/`0x9004`/`0x93e8`/`0x7000` 待后续 GMU CM3 前补齐 | `UNKNOWN`（artifact_pending = true） | `0b5c140a220b3935251932db5b5b4c30fb61ea471f3335cadf070db915bedc5d` | false |
| `96143AE2-BB92-4649-969D-AD7FA9FBECAF` | 2026-12-24 | -3（`missing=0x3100 ready=0xe prepared=0`，`RPMH`+`CLOCK`+`POWER` 三位真机点亮，余 `ICC_RELEASE`/`SMMU`/`GMU_PREPARE`） | `yudi-gmu31: rpmh: bind rc=0 tcs=0xd00`；`yudi-gmu31: rpmh: exec rc=0 complete=0x1 irq=0x1 idle=1 cleanup=1 retained=0`；`platform owner-not-ready core=ok missing=0x3100 ready=0xe prepared=0` | DRV2 `cx.lvl` ARC 事务真实完成且 `cleanup=1 retained=0`；`ready_mask=14` | `UNKNOWN`（artifact_pending = true） | `fe21b0689fab4279305f4b0981a77673c25b30498419c87cbe614b01f192948d` | false |
| `8652E60A-9BC8-4536-909D-24BFF83CC83F` | 2026-12-24 | -3（`missing=0x3100 ready=0xe prepared=0`，R 证据：`cmd-db` 4/4 BCM 实时地址解析成功） | `yudi-gmu31: icc: cmd_db=1 len=131072 bcm_mask=0xf sh0=0x50004 mc0=0x50000 acv=0x50058 cn0=0x50038`；`yudi-gmu31: icc-ready: rc=0 fail=0x0c report=0` | `cmd-db` 131072 B 完整读回且 `bcm_mask=0xf`；fail-closed 保持 `report=0` | `UNKNOWN`（artifact_pending = true） | `2e0cc24861330e083258b8b4e4669675578852afcd364f51f082f657493224f1` | false |
| `735393C9-535A-4203-8329-F38FAF76FD85` | 2026-12-24 | -3（`missing=0x3000 ready=0xf prepared=0`，4/6 owner 真机点亮：`ICC_RELEASE`+`RPMH`+`POWER`+`CLOCK`，余 `SMMU`/`GMU_PREPARE`） | `yudi-gmu31: rpmh: exec rc=0 count=5 issued=0x1f complete=0x1f irq=0x1 polls=2 idle=1 cleanup=1 retained=0`；`yudi-gmu31: icc-ready: rc=0 fail=0x00 report=1`；`yudi-gmu31: power-ready: rc=0 fail=0x00 report=1`；`yudi-gmu31: clk-ready: phase=post-write ready=1 report=1 true=0x1f false=0x00 unknown=0x20`；`platform owner-not-ready core=ok missing=0x3000 ready=0xf prepared=0` | 单次 5 命令 DRV2 TCS0 批量执行（`cx.lvl` + `SH0/MC0/ACV/CN0`）真实完成且 `cleanup=1 retained=0`；修复中间会话 `026B8D84` 的 `-212 REENTRY`；`ready_mask=15` | `UNKNOWN`（artifact_pending = true） | `a017733479be5ed8cc5e51c22e007dffb5a05cdfed6af531eaee56ff7f264af1` | false |
| `2113507F-7E6B-4156-B863-F33C8197EEFB` | 2026-12-24 | -3（`missing=0x2300 ready=0x1c prepared=0`，**`SMMU` 真机点亮**！本轮 `POWER`+`CLOCK`+`SMMU`；合并 `735393C9` 已累计 5/6 owner，仅余 `GMU_PREPARE`） | `yudi-gpuclk: smmu21 rc=0 phase=9 bank=2 slot=0 asid=5 actlr=00000003/0000032b/0000032b enabled=1 attached=1 poisoned=0 retain=1 keep_cx=1 writes=14 polls=1 tlb=1 fsr=00000400`；`yudi-gmu31: smmu-ready: kr=0 ready=1 keep_cx=1 pa=84c452000 rc=0 fail=0x00 report=1`；`platform owner-not-ready core=ok missing=0x2300 ready=0x1c prepared=0` | 本轮 5 命令 DRV2 TCS0 偶发 `rc=-208`（`issued=0x1 complete=0x0 polls=1 idle=0`）导致 `icc-ready fail=0x1c report=0`；`ready_mask=28` | `UNKNOWN`（artifact_pending = true） | `4c4d2a83bd8c05b0c47daed66bd05bbb48f6f81a6368093bcae7f160ac2dd889` | false |
| `E65CC012-465A-4F3D-8B62-BEAAE735E9E1` | 2026-12-24 | -3（`missing=0x2000 ready=0x1f prepared=0`，**5/6 owner 同轮真机全亮！** `ICC_RELEASE`+`RPMH`+`POWER`+`CLOCK`+`SMMU`，仅余 `GMU_PREPARE`） | `yudi-gmu31: rpmh: exec rc=0 count=5 issued=0x1f complete=0x1f irq=0x1 polls=2 idle=1 cleanup=1 retained=0`；`yudi-gmu31: icc-ready: rc=0 fail=0x00 report=1`；`yudi-gmu31: power-ready: rc=0 fail=0x00 report=1`；`yudi-gmu31: clk-ready: phase=post-write ready=1 report=1 true=0x1f false=0x00 unknown=0x20`；`yudi-gmu31: smmu-ready: kr=0 ready=1 keep_cx=1 pa=84c453000 rc=0 fail=0x00 report=1`；`platform owner-not-ready core=ok missing=0x2000 ready=0x1f prepared=0` | `ready_mask=31`、`node_missing=0x0`、`attr_missing=0x0`；`d751f875` `polls>=8` 修复后 5/6 同轮一次点亮 | `UNKNOWN`（artifact_pending = true） | `82aacc9e5fbed121d77f9096581c1c4c0ebed261ff1ce5b89d96de17b3449012` | false |
| `3114A302-8E3C-4DED-A7E5-49B7ADF69B61` | 2026-12-24 | -3（`missing=0x2000 ready=0x1f prepared=0`，**6a 阶段全过**：`load22` 固件+`prepare23` 16 写 18 回读全绿，如实 `prepare-ready fail=0x18`） | `yudi-gpuclk: load22 status=0 stage=3 fw_loaded=1 payload=4 bytes=57032`；`yudi-gpuclk: load22 io failure=0 dram_bytes=56492 tcm_writes=135 readbacks=135`；`yudi-gpuclk: prepare23 status=0 prepared=1 readbacks=18`；`yudi-gmu31: prepare-ready: prereq=0x1f fw=1 hfi_tbl=1 cm3=0 hfi_start=0 rc=0 fail=0x18 report=0` | 仅余 `CM3_SYSRESET=0`（`0x08`）与 `HFI_CTRL_INIT=1`（`0x10`）待独立授权的 6b 阶段执行 | `UNKNOWN`（artifact_pending = true） | `ff189b1f548049a2b5e44119ff10783302869d4e747fc4380b3054d6ea465152` | false |
| `5BCC24B8-D8D6-4189-B8EE-5A14EAF74104` | 2026-12-24 | -3（`missing=0x2000 ready=0x1f prepared=0`，**6b 首次释放 CM3**，无崩溃稳定运行 >2209s；`fw_init=0x00000000` 超时） | `yudi-gmu31: stage6b release CM3_SYSRESET=0`；`yudi-gmu31: stage6b cm3=0 fw_init=00000000 polls=1000 reset_after=00000000`；`yudi-gmu31: prepare-ready: prereq=0x1f fw=1 hfi_tbl=1 cm3=0 hfi_start=0 rc=0 fail=0x38 report=0` | `CM3_SYSRESET` 已锁存 `1→0` 且 `HFI_CTRL_INIT` 未写；需补读释放后 SMMU CB2 `FSR/FAR`+`SGFSR` 及 CM3/clock/power 现场以区分取指 fault 与时钟/门控缺失 | `UNKNOWN`（artifact_pending = true） | `925daf1979839c424a6904879d80f2a6e562b0097f9dae175d9398be68ce864e` | false |
| `A5F6B39F-5C8E-42FB-B8F6-E17396931E8F` | 2026-12-24 | -3（`missing=0x2000 ready=0x1f prepared=0`，**重大突破：CM3 已真实运行取指！** 精准定位 `0x4000` 缺 `ArmSmmu4KExecute`） | `yudi-gmu31: stage6b diag smmu sgfsr=00000000 synr0=00000000 synr1=00000000 smr0=84000005 s2cr0=00000002 cb2_sctlr=00000167 cb2_fsr=80000408 cb2_far=0000000000004000` | `cb2_fsr=0x80000408`（MULTI + Permission Fault）@ `0x4000`（`YUDI_GMU_REGION_CACHE`）；根因为 `yudi_gmu_memory.c` 漏设 `ArmSmmu4KExecute`（`PXN=UXN=1`） | `UNKNOWN`（artifact_pending = true） | `c803941622392d9331b1478127ff27715ae228534754ca9662823231f47e45da` | false |
| `B9914A8C-9D03-47BE-AE96-3ED7396CDF21` | 2026-12-24 | -9（**`missing=0x0 ready=0x3f prepared=1`!! 6/6 owner 全亮**，已通过 `ERR_NOT_PREPARED`，进入未接线的 `stage31_request()`） | `yudi-gmu31: stage6b cm3=1 fw_init=00000100 polls=1 reset_after=00000000`；`yudi-gmu31: stage6b hfi=1 hfi_st=00000001 polls=1 hfi_init_after=00000001`；`yudi-gmu31: prepare-ready: prereq=0x1f fw=1 hfi_tbl=1 cm3=1 hfi_start=1 rc=0 fail=0x00 report=1`；`yudi-gmu31: platform ok core=ok missing=0x0 ready=0x3f prepared=1` | Adreno 730 GMU CM3 与 HFI 均在 `polls=1` 真实就绪（`FW_INIT=0x100`、`HFI_ST=0x1`）；`ready_mask=63`、`node_missing=0x0`、`attr_missing=0x0` | `UNKNOWN`（artifact_pending = true） | `133600fd1f62eaebe9a270fa09380ed2e835b42e2025cc277dc21c57c01e8d92` | false |
| `CB9C8A74-CBD1-4BA1-8148-4343A1AA4E99` | 2026-12-24 | -9（**`ready=0x3f prepared=1` + 首次 HFI v2 双向 CMD/ACK 握手成功！**） | `yudi-gmu31: hfi fw_ver core=40000007 hfi=20010000`；`yudi-gmu31: hfi tx hdr=0010040b wrc=0 q0_rd=0 q0_wr=4 doorbell=0x16650`；`yudi-gmu31: hfi rx rrc=0 parse=-5 polls=1 dw=3 ack=0001030b,0010040b,00000000,00000000 result=0 gmu_st=00000000 q0_rd=4 q1_rd=4 q1_wr=4` | `polls=1` 收到真实 ACK（`result=0`、`ack[1]=0x0010040b`）；捕获真实固件差异：`gmu_gen70000.bin` 外层 `ack[0].seq=0`，导致 `yudi_hfi_gen7_ack_parse` 严检报 `-5` | `UNKNOWN`（artifact_pending = true） | `5bb9432a9d06a1b6708e4c8b33c2861f9d0c9dd13f3467960fee391d39dfe03e` | false |
| `679ECC3E-D839-46EE-9DC1-DFC09067B2B0` | 2026-12-24 | -9（**`ready=0x3f prepared=1` + `FEATURE_CTRL` 与 `PERF_TBL` 均 `polls=1` `result=0`！**） | `yudi-gmu31: hfi rx feature-ifpc rrc=0 parse=0 polls=1 dw=3 ack=0001030b,0010040b,00000000,00000000 result=0`；`yudi-gmu31: hfi tables drc=0 len=131072 trc=0 gpu_idx=2 bus_idx=1`；`yudi-gmu31: hfi rx perf-tbl rrc=0 parse=-5 polls=1 dw=3 ack=00110304,00203b04,00000000,00000000 result=0` | 实测确认 `ack[0].seq` 为 GMU 自身 F2H 计数器（`0, 1, ...`），事务唯一绑定 `ack[1]==request`；已修正 `yudi_hfi_gen7_ack_parse` | `UNKNOWN`（artifact_pending = true） | `b4686c6a71127f03d74c2a472d5d1dcea83b8fe695f962798b53f2bc4b99d1c9` | false |
| `B654C46C-B36F-4F3F-AC5C-E921122F67E6` | 2026-12-24 | -9（**5/5 HFI 启动握手全部 `parse=0 polls=1 result=0`！** `hfi boot-seq rc=0`、`ready=0x3f prepared=1`） | `feature-ifpc`/`perf-tbl`/`bw-tbl`/`core-fw-start`/`gx-vote` 全过：`ack=0001030b,00110304,00210303,0031030e,0041031e`；`yudi-gmu31: hfi boot-seq rc=0 trc=0`；`yudi-gmu31: platform ok core=ok missing=0x0 ready=0x3f prepared=1` | GMU F2H 计数器 `0..4` 完全连续，无崩溃运行 >588s；下一步 `OOB_GPU` + `HFI_MSG_START` → GX 上电 | `UNKNOWN`（artifact_pending = true） | `42c21afdef7ef02abc9c481191470c2ddc009278faa0700d7203946110adb403` | false |
| `CC365C92-755D-4C0F-A498-D419DBE441D7` | 2026-12-24 | -9（**首次真机 `OOB_GPU` + `HFI_MSG_START` + GX `GDSCR PWR_ON` 一次通过！** `gx_before=0022f001 → gx_after=f8222800`） | `yudi-gmu31: oob-gpu ok=1 info=80000001 polls=2`；`yudi-gmu31: hfi rx hfi-start rrc=0 parse=0 polls=1 dw=3 ack=0051030a,0060010a,00000000,00000000 result=0 gmu_st=00000000 q0_rd=236 q1=24/24`；`yudi-gmu31: gx-power start_rc=0 gx_before=0022f001 gx_after=f8222800` | bit31 `PWR_ON` 0→1、bit0 `SW_COLLAPSE` 1→0，`ready=0x3f prepared=1`，无崩溃运行 >583s；下一步 Adreno 730 CP/ZAP bring-up（`yudi-gmu31-smmu=7`） | `UNKNOWN`（artifact_pending = true） | `0a0c8742e3027c77c3d952f6b4e7fc84018da1bdc9509c4031e2e053f23a69d4` | false |
| `772CFD87-A396-441C-9D43-C2C19F0ED62B` | 2026-12-24 | -9（**2/2 可复现 GX `PWR_ON` + 首次真机只读 GPU MMIO/RBBM/CP 快照！** `RBBM_STATUS=0x00000001`） | `yudi-gmu31: cp-diag sqe_bytes=74676 sqe_hdr=00000000`；`yudi-gmu31: cp-diag rbbm int0=00000000 st=00000001 st3=00000000`；`yudi-gmu31: cp-diag rb base=00000000:00000000 cntl=00000000 rptr_addr=00000000:00000000 rptr=00000000 wptr=00000000`；`yudi-gmu31: cp-diag sqe cntl=00000000 fault=00000000 base=00000000:00000000 bv_rptr=00000000` | `0x03d00000+0x40000` 读取零总线错误，CP 处于干净复位态；`a730_sqe.fw` 已链接 (74676 B)；下一步 GPU SMMU 上下文 + SQE 加载 + CP 启动 | `UNKNOWN`（artifact_pending = true） | `8e2d91995d1f058d5124ab14923427e2326de601cd4b0745aad25766c761c2c6` | false |
| `C1A15627-FE73-413B-90C8-6CAB4DEA2CCB` | 2026-12-24 | reset（`reason=cp8-cb0-attached`：**首次 GPU `cb[0]/ASID1/SID0` attach 成功**，随后 CP/RB 写入阶段复位） | `yudi-gmu31: cp8 alloc pa=84c4b3000 tables=4 pt=0 pb=0`；`yudi-gmu31: cp8 cb0 attached sctlr=00000167 fsr=00000400 smr1=80000000 s2cr1=00000000` | `cp8-cb0-attached` 后、`cp8-done` 前发生 SoC 复位；下一步逐寄存器 `flushStep()` 定位精确写点 | `UNKNOWN`（artifact_pending = true） | `b8ed9c811fd078e840514e993618aa3b136df1657fcf2479caed011632416800` | false |
| `33765E75-E56F-4054-82B2-DB19C4A010FF` | 2026-12-24 | reset（`reason=cp8-sqe-base`：**真机抓获 `CP_RB_RPTR_ADDR` 偏移错 1 位！** `0x803` 读回 `0x00010000`） | `yudi-gmu31: cp8 rb_base=00000000:00200000`；`yudi-gmu31: cp8 rb_cntl=0000020c`；`yudi-gmu31: cp8 rptr_addr=00000000:00010000`；`yudi-gmu31: cp8 wptr0=00000000`；`yudi-gmu31: cp8 sqe_base=00000000:00100000` | 写 `0x803` 被掩掉 bit21，确认 `CP_RB_RPTR_ADDR_LO/HI` 为 `0x804/0x805`；复位发生在紧随其后的 `CP_SQE_CNTL=1`（`0x808`） | `UNKNOWN`（artifact_pending = true） | `49e3a56a8bcff5d9bd0f7843b2fac81f88ae42cd3de841621e9a2a104ac0421e` | false |
| `B2556AA6-C066-46C3-9FF4-A168F502D9CB` | 2026-12-24 | reset（`reason=cp8-sqe-base`：**`0x804/0x805` 读回精确 `00210000`**，复位确认来自 `CP_SQE_CNTL=1`） | `yudi-gmu31: cp8 rptr_addr=00000000:00210000`；`yudi-gmu31: cp8 sqe_base=00000000:00100000` | 下一步在 `CP_SQE_CNTL=1` 前只读转储 `RBBM_SECVID_TRUST_CNTL (0xf400)`、`GBIF_HALT (0x3c45)`、`RBBM_INT_0_MASK (0x202)` 与 SMMU 全局/cb0 状态 | `UNKNOWN`（artifact_pending = true） | `8ba51eb8167a9d947f0f463b5ea0fbbf37ede01b80d9d58b696c2f815c24539d` | false |
| `7AFFEA66-E0B9-4798-98EA-19678F26E31E` | 2026-12-24 | reset（`reason=cp8-sqe-base`：**铁证 `secvid=00000001`！** `SMMU`/`GBIF`/`RBBM` 全干净） | `yudi-gmu31: cp8 pre-sqe secvid=00000001 int0_mask=00000000 gbif_halt=00000000 rbbm_st=00000001 rbbm_st3=00000000`；`yudi-gmu31: cp8 pre-sqe smmu scr0=002f0406 gfsr=00000000 synr0=00000000 synr1=00000000 cb0_cbar=0001f300 cb0_cba2r=00000001 cb0_fsr=00000400` | `RBBM_SECVID_TRUST_CNTL=1`（Trust/安全模式未退出）；下一步通过 TZ SCM `PAS_ID=13` 加载并认证 `a730_zap.mbn` | `UNKNOWN`（artifact_pending = true） | `f0d4bbdc527a9e3cf301507901f17fda284e60fe8d5e9aad5d7ab67e8eed9ae2` | false |
| `E141087B-8D58-44EE-A40D-40F64EBC189D` | 2026-12-24 | -9（**EL1 `smc #0` 首次直通 Qualcomm TZ！** `x0=0` 无异常无复位） | `yudi-gmu31: zap9 pre secvid=00000001 fn=42000207`；`yudi-gmu31: zap9 smc64 x0=0000000000000000 x1=0000000000000000 x2=0000000000000000 x3=0000000000000000` | `0x42000207` 返回 `x0=0, x1=0`；无崩溃运行 >276s；下一步构建期注入 `a730_zap.mdt/b01` 并执行 `PAS_INIT_IMAGE`/`MEM_SETUP`/`AUTH_AND_RESET` | `UNKNOWN`（artifact_pending = true） | `86b2d8d499581f1d0d7a9f3a9b212e0da1993c091ca9792cf32545361690c53f` | false |
| `38BAC80F-4D11-4F27-A400-8D6767A4793B` | 2026-12-24 | -9（`zap9 alloc 2MiB failed`：物理掩码误写为 32 位 `0xFFFFF000`） | `yudi-gmu31: zap9 alloc 2MiB failed` | 本机 DRAM 位于 4 GiB 以上（如 `0x84c532000`）；修复为 36 位掩码 `0xFFFFFFFFF000ULL` 后重测 PAS 13 | `UNKNOWN`（artifact_pending = true） | `1ff3ed1dd11456d45d3b7de8d5c4a255af1b048c3a0e7ac83b7520e182f112ce` | false |
| `252B1671-E256-4497-9531-92E58534C423` | 2026-12-24 | -9（**`PAS_INIT_IMAGE(13)` 返回 `x0=1` (`QCOM_SCM_INTERRUPTED`)！** 1 MiB 对齐成功） | `yudi-gmu31: zap9 pre secvid=00000001 zap_pa=84c600000 meta_pa=84c602000 mdt=3564 b01=2236`；`yudi-gmu31: zap9 init x0=0000000000000001 x1=0000000000000082 x2=000000000000000d` | TZ 已受理 `PAS_INIT_IMAGE`，需按 `qcom_scm-smc.c` 携带 `x6` `session_id` 重试至 `x0!=1` | `UNKNOWN`（artifact_pending = true） | `5d90c94b492afdc05006cf71921dba0f10652ed2693532d868c047fab33dab86` | false |
| `0E7E7EDE-1626-417C-83AF-709407B08389` | 2026-12-24 | -9（`yudi-gmu31` 线程停在 1000 次 `SCM` 重试循环内，其余子系统正常运行至 `t=115s`） | `yudi-gmu31: zap9 pre secvid=00000001 zap_pa=84c600000 meta_pa=84c602000 mdt=3564 b01=2236` | 收窄重试上限至 16 次并逐次打印+落盘 `x0/x1/x6` 查明 `session_id` 与返回码 | `UNKNOWN`（artifact_pending = true） | `e2ffef1514ace7f686db55db09d29f6ccde88747e4a9111dbbc7137d95bf108e` | false |
| `676A8737-1EAD-48A2-A4D1-3EF23EB4F681` | 2026-12-24 | -9（**铁证！`r=0` 返回 `x0=1, x6=0x61900045`，`r=1` 误传 `x0=fn` 导致 TZ 挂起**） | `yudi-gmu31: scm fn=42000201 r=0 x0=0000000000000001 x1=0000000000000082 x6=0000000061900045` | 对齐上游 `qcom_scm-smc.c`：`x0==1` 时下一次 `smc #0` 必须传 `x0=1`（而非 `fn`）并携带 `x6` | `UNKNOWN`（artifact_pending = true） | `b0f8029f2a821a671c04774f6d2fd6b2bf3d2c24245f72e62f12b561948d8e44` | false |
| `CE044232-E3CF-4194-8E2A-AE6F11ABCA36` | 2026-12-24 | -9（**首次真机 `PAS_INIT_IMAGE=0` + `PAS_MEM_SETUP=0` 全通！** `AUTH=0xffcfffb9`） | `yudi-gmu31: zap9 init x0=0000000000000000`；`yudi-gmu31: zap9 mem x0=0000000000000000`；`yudi-gmu31: zap9 auth x0=00000000ffcfffb9` | `b01` 误放 `zap_pa+0x1000`；按 Linux `mdt_loader.c`（`p_paddr - min_paddr = 0`）移至 `zap_pa+0x0` 并传 `0x1000` 重测 | `UNKNOWN`（artifact_pending = true） | `7bc23cd6e6d4f63263b83dbc94aafe2076f1b8e8dda9b3b4276c1de3c09ad0fa` | false |
| `B71ADF9D-1480-4ECA-A36F-A2A4355C5A64` | 2026-12-24 | -9（**3/3 `a730_zap` PAS 13 全部返回 `0x0`！** 无崩溃运行 >399s） | `yudi-gmu31: zap9 init x0=0000000000000000`；`yudi-gmu31: zap9 mem x0=0000000000000000`；`yudi-gmu31: zap9 auth x0=0000000000000000`；`yudi-gmu31: zap9 done secvid_before=00000001 secvid_after=00000001` | 真实 SM8475 TZ 已完成 `a730_zap` 认证并解除复位；下一步清 `RBBM_SECVID_TRUST_CNTL (0xf400)=0`，读回 0 后立即触发 `cp8` 首条 fence | `UNKNOWN`（artifact_pending = true） | `a7f31dfd9406929e2eca4ab28a205073f61068c2e5c27eaa6e0923bb59e1fcbc` | false |
| `F964C0E0-5CC1-4D9A-BB56-6881B888ED85` | 2026-12-24 | -9（**2/2 可复现 PAS 13 3/3=`0`**；**HLOS 写 `0xf400=0` 导致线程挂死**） | `yudi-gmu31: zap9 init/mem/auth` 全 `0`；`zap9 done` 未打印 | 实证本机 `0xf400` 不可由 HLOS 直写；移除写操作，认证成功后直入 `run_gpu_cp_smoke_test()` | `UNKNOWN`（artifact_pending = true） | `74694c51ece419ad8643c5fbaca61261f21ffa3709362fd4bdf8962295d4f9c3` | false |
| `5D8907ED-617B-4C6C-9D18-CE96825AF206` | 2026-12-24 | -9（**3/3 可复现 PAS 13 3/3=`0`**；跳过 `0xf400` 写后直达 `cp8-sqe-base`；**`CP_SQE_CNTL=1` 仍立即复位**） | `zap9 done secvid_before=00000001 secvid_after=00000001`；`cp8 pre-sqe secvid=00000001 int0_mask=00000000 gbif_halt=00000000 rbbm_st=00000001`；`smmu gfsr=0 cb0_fsr=00000400` | 排查 `CP_SQE_CNTL=1` 前缺失的 gen7 hw_init 寄存器/安全模式步骤 | `UNKNOWN`（artifact_pending = true） | `0a9e9b0094f9ed949b261dd4847ed07b625eb91cb89c6b8bcdb609fab946b32d` | false |
| `FB2CC956-5AB6-47BB-A1CE-7C2E5F826F10` | 2026-12-24 | -9（**4/4 可复现 PAS 13 3/3=`0`**；**20 个 `gen7_start` 预置寄存器全写入并精确读回**；`CP_SQE_CNTL=1` 仍立即复位） | `cp8 hwinit uche/cp done apriv=0000006f prot=0000000b ahb=00000001`；`cp8 tsb cntl=00000000 base=00000000:f0000000 size=10000000` | 排查 `msm_kgsl.ko` 导入的 `qcom_scm_kgsl_set_smmu_aperture` / `qcom_scm_set_remote_state` | `UNKNOWN`（artifact_pending = true） | `d9d7abb750a2ecae1ae27e6abcc9307f7626b1db25a7d6e6fcf09ba9ec1d822f` | false |
| `F0523EDD-FFCC-48EC-A657-BB1EAE452AF8` | 2026-12-24 | -9（**5/5 可复现 PAS 13 3/3=`0`**；**`set_gpu_smmu_aperture(0)`=`0` + `set_remote_state(0,13)`=`0`**；`CP_SQE_CNTL=1` 仍立即复位） | `cp8 scm aperture x0=0000000000000000`；`cp8 scm rstate x0=0000000000000000`；`smr1=84000000` | 排查 `CP_SQE_CNTL` 写入后的 SMMU `cb[0]` 翻译/页表属性、`a730_sqe.fw` 与 `CP_SQE_CNTL=0/3` 对比 | `UNKNOWN`（artifact_pending = true） | `11a8c7fc602ee263252789cf991926b83232d9c4b408c68b55d95d2c463f78c3` | false |
| `2429F10C-40C9-47F5-BC32-C6FF3C9A0B8B` | 2026-12-24 | -9（**`cb[0]` 全寄存器核验精确**、`a730_sqe.fw` 头合法；**写 `CP_SQE_CNTL=3` 仍立即复位**） | `cb0regs ttbr0=00010008:4c739000 tcr=80803520 tcr2=00038071 mair0=0000ff44 actlr=0000032b sctlr=00000167`；`sqe_w=01730158,010048ec` | 补齐 `gen7_start` 剩余 `GBIF` (`0x3c01/0x3c02`)、`0x1f842`、`NC_MODE_CNTL` 并测 `CP_SQE_CNTL=0` | `UNKNOWN`（artifact_pending = true） | `7d8f002b1b87a68794d18d6ac5ef7b0fa0e1b843ce61927d3a3e3304722afc7b` | false |
| `B81AAC6A-EAE8-4862-9D98-39753E257F11` | 2026-12-24 | -9（**铁证二分！写 `CP_SQE_CNTL=0` 和 `=2` 均无异常零 fault**；**仅 `bit0=1` 启动 SQE 立即复位**） | `cp8 sqe_zero=00000000 int0_st=0 cp_fault=0 gfsr=0 cb0_fsr=0x400`；`cp8 sqe_two=00000000 int0_st=0 cp_fault=0 gfsr=0 cb0_fsr=0x400` | 100% 锁定复位发生在 SQE 启动执行后（非 `0x808` MMIO 写本身） | `UNKNOWN`（artifact_pending = true） | `d395516169f4e49ef6f43991ff9811979c91bdd9d104e3d6770dfbda0d3d931a` | false |
| `F9C3DB7D-B957-4CEF-9222-328DB29811AC` | 2026-12-24 | -9（**历史性里程碑！首个真机 Adreno 730 CP/SQE 硬件 fence 通过！** 存活 >447s，`frames=38`） | `cp8 sqe_cntl=00000001`；`cp8 result ok=1 polls=1 fence=12345678 rptr=16 shadow_rptr=16 wptr=16`；`rbbm_int0=0 cp_fault=0 cb0 fsr=00000400` | 补齐 LPAC `SMR[2]`、`RBBM_GBIF_HALT=0`、`CP_BV_RB_RPTR_ADDR` 后一次跑通！下一步：提交 `CP_SET_SECURE_MODE(0x66, 0)` 切非安全态并验证读回 `secvid=0`，再推进 GPU 命令/渲染/Metal | `UNKNOWN`（artifact_pending = true） | `772ec89f2c9415c252d427cee4b8777384317697c46e59b40c9ca954894dd477` | false |
| `7F3B4C68-0838-468B-8474-FDEC438BE518` | 2026-12-24 | -9（**历史性里程碑！`secvid 1→0` 非安全态切换 + `CP_MEM_WRITE` 实写 DRAM 全通！** 存活 >402s） | `cp8 ns result ok=1 polls=2 secvid=00000001->00000000 scratch=5a5aa5a5 fence2=87654321 rptr=32 shadow_rptr=32 wptr=32`；`int0=0 cp_fault=0 gfsr=0 cb0_fsr=00000400` | Adreno 730 全硬件冷启动链路彻底打通！下一步：接入 GPU IRQ/timer 与 `UniXNU-diting` 对应的 IOKit/scanout/Metal 栈 | `UNKNOWN`（artifact_pending = true） | `e15e73daf17e97a0075828ab46a1b6d46d04c353850c442ec8edcc213946e0ce` | false |
| `653ACB05-0FEB-4E90-8BB2-041052E172D7` | 2026-12-24 | -9（**3/3 首条 fence + 2/2 非安全态 `CP_MEM_WRITE` 复现！** 存活 >1190s；`0x1f889*4` 越界停在 `cp8-ns-done`） | `cp8 result ok=1 polls=1 fence=12345678`；`cp8 ns result ok=1 secvid=00000001->00000000 scratch=5a5aa5a5 fence2=87654321`；`yudi-keyboard: status ... key=21 touch=75` | 移除越界的 `0x1f888/9`（属 GMU 窗口），仅保留 `CP_ALWAYS_ON_COUNTER (0x0980/1)` 后重测 IB1 | `UNKNOWN`（artifact_pending = true） | `8d02b6db20161f7ad23778813128676b3194b8123d420b2032592f6b66cc552a` | false |
| `19651CCF-0D65-46CB-A868-57E1B90A449F` | 2026-12-24 | -9（**`CP_ALWAYS_ON_COUNTER` 正常走字！** `4/4 fence1` + `3/3 ns`；进桌面 `frames=17`；IB1 命中 `cb0_fsr=0x408 PF`） | `cp8 timer cpao_delta=36445 cpao=12dc54dd`；`cp8 ib1 result ok=0 rptr=36 wptr=48`；`cb0_fsr=00000408` | `ranges[2]` 去掉 `ArmSmmu4KPrivileged` 放开 IB1 非特权取指并打印 `far/fsynr0` | `UNKNOWN`（artifact_pending = true） | `93cd778529b148f29471a8fc9358cb6efcfa72c0bc08819f051c7efd5b921a16` | false |
| `85B123F7-329B-4E96-9657-C04B1A140930` | 2026-12-24 | -9（**历史性里程碑！真实 `CP_INDIRECT_BUFFER` (IB1) 零 fault 跑通！** `5/5 fence1` + `4/4 ns` + `2/2 timer`） | `cp8 timer cpao_delta=1570126 cpao=16f91b93`；`cp8 ib1 result ok=1 polls=2 ib_val=deadbeef fence3=cafebabe rptr=48 shadow_rptr=48 wptr=48`；`int0=0 cp_int=0 cp_fault=0 gfsr=0 cb0_fsr=0x400` | Adreno 730 命令提交原语（RB/IB1/非安全态/SMMU/DMA/Fence/Timer）全数实证打通！下一步收口为常驻内核 GPU 服务与 `IOKit/Metal` 用户态接口 | `UNKNOWN`（artifact_pending = true） | `659ad6c8ac16cadb3aa46e785ce9eeac9a97f0d29828305e98b381b5945107eb` | false |
| `8DC602CE-B724-44F6-BE7E-68747428861D` | 2026-12-25 | -9（**Phase 1 封板里程碑！常驻 A730 运行态 + 连续 4 次 IB1 零 fault 全通！** `frames=15`） | `cp8 rt4 ok=1 poisoned=0 seq=4 polls=8 vals=a0000001,a0000002,a0000003,a0000004 rptr=112 wptr=112 fsr=00000400 fault=00000000` | 17.7.11 基线 GPU Phase 1 彻底封板！可作为完美回退基线，下一步在独立分支/OUT_ROOT 评估切往 iPadOS 18.7.10 (22H374) 以 1:1 对齐 `UniXNU-diting` 上层 ABI | `UNKNOWN`（artifact_pending = true） | `22e7b1e6f24545fcdfa0f2c7dd5ec94e9d8e088957822a5182b50e4b9c14afb7` | false |

`C6DB899E` is W because its vendor_boot restore is hash-verified and the slot was
read back. `50663525` is W because the CX enable executed exactly one 32-bit
GDSCR write on the device and read that register back in the same session: the
readback `0xf8228000` shows bit0 going 1->0, and that readback is the W pillar.
The post-write `+0x3153c` reads bit31=1 with `polls=1`, but the pre-write value is
not printed, so no bit transition is proven and it is not an acknowledgement
record. The `rc` column carries the unchanged `stage31 rc=-3`, because the
`cx-enable` line itself prints no return code. Its `image_sha256` is the
`vendor_boot_b` value declared by the maintainer
for that run - the package contains no image and nothing was re-hashed here - so
`image_pending` stays true and this row records no flash or slot readback. Neither
of those two rows is a GPU DDR commit, CM3 release, HFI INIT or stage31/32 success.

`4E0F82A5` is W because the stage31 clock-write sequence executed its stores on
the device and three of those stores were read back in the same session, as two
kinds of readback: S1 reads `0x62000`
as `0x00e0257f`, writes `0x00e1257f` and reads the same register back equal bit
for bit (bit15 preserved at 0), and S2/S3 write CFG `0x00100602`/`0x00100603` and
read back the row value. Its ten stores are fully determined (S1 1, S2 3, S3 3,
S4 1, S5 2). Two values are deliberately not claimed: the store to `0x911c`
(the `s4` line prints the pre-write words, `states=2,2,2,1`) and the two post-clean
CMD values (the `s5` line prints the pre-clean snapshots `root_en gmu=0x2
hub=0x2`), so S5 is a passed predicate and not a value-level readback.
`0x913c/0x9144/0x9148` already read bit0=1 before S4, so this row does not say
the candidate enabled them. Its `rc` column reads `-3` because the same log
carries `[  240.808743]: yudi-gmu31: stage31 rc=-3 retained=1 stage32=unwired`:
the code is decided by `platform_prepared()` in the same determination that
printed `prepared=0` at 240.068 - not at 240.808743, which is only where the
callback printed it, after the clock-write block at 240.697. Since no store in
this run changes `ready_mask` or `prepared`, the `-3` is not a result of the
writes and must not be read as "the writes did not take effect". The clock-write
block itself prints `outcome=done` and no return code, so the two facts stand side
by side instead of one explaining the other. Its artifact hash is not transferred,
so the hash column is `UNKNOWN` with `artifact_pending = true` rather than a
substituted value; `image_sha256` is the maintainer-declared `vendor_boot` value
and nothing was re-hashed here. No frequency, clock-ready bit, CM3 release, HFI
INIT/ACK, `prepared` change or eligibility change is recorded.

## E — eligibility proof

None. No device entry records a successful stage31/stage32 path, CM3 release or
HFI INIT. The three eligibilities and `release_ready()` remain 0.
