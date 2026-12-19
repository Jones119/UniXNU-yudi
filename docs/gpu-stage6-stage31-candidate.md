# 阶段 6：stage31 候选（S2，离线）

- 分支：`s2/stage6-stage31-candidate`
- 父提交：`de7d7520a4a203fb3217ae142f09c2c4486d8322`（tree
  `dafa88a8f7588e1504788ff8db72dbc0bbbaf6fb`，已 `git fetch` 核对 origin/main）
- 本轮范围：离线实现 + host 验证。**没有**真实 XNU 编译、没有 ADT 解析、没有
  构建内核/镜像、没有刷机、没有启动、没有读取真机日志、没有写硬件。
- `stage31_release_eligible`、scoped/global eligibility 仍为 **0**；
  `release_ready()` 仍为 **0**。

## 1. 两条接线路径，本轮用哪条

| 路径 | 适用 | 内容 | 命令 |
| --- | --- | --- | --- |
| 补丁（干净树/参考） | 未修改的 pinned xnu 树 | stage31 **和** stage32 入口，依赖原始 hunk 上下文 | `git apply patches/xnu-ipados18/yudi-gmu31-stage31-32-wiring.patch` |
| 脚本（脏树/本候选） | 已带 `yudi_aks_run` 等本地改动的树 | **只**插 stage31 块；不声明/不调用 stage32 | `python3 scripts/yudi-gpu/apply-stage31-wiring.py --file <bsd_init.c>` |

本轮采用**脚本路径**，理由：

1. 本地 `bsd_init.c` 已含无关改动，补丁的 `@@ -1286,5 +1286,57 @@` 上下文不保证成立；
   脚本只依赖唯一锚点 `load_init_program(p);`。
2. 阶段 6 只验证 stage31。补丁会把 stage32 入口一并接上线，脚本路径下
   `yudi_gmu31_xnu_stage32` 既不声明也不调用，stage32 在链接和调用两侧都不可达。
3. 两条路径**禁止同时使用**；树里已有 stage32 接线时脚本会拒绝 apply（fail-closed）。

`patches/xnu-ipados18/series` 的注释已写明该选择；该文件的有效行仍只有两个补丁名。

## 2. 离线可证什么（本分支已跑）

### 2.1 插入块本身（`scripts/yudi-gpu/test_yudi_gmu31_stage31_wiring.c`）

测试不再复制一份块文本：runner 从 `apply-stage31-wiring.py` 的 `STAGE31_BLOCK`
导出 `stage31_block.inc`，C 测试把这段**将要插入的原文**放进函数体编译执行
（`-D__arm64__ -Dweak_import=weak`，host 目标）。场景与结果：

| 场景 | boot-arg | stage31 返回 | 观察 |
| --- | --- | --- | --- |
| `absent` | 缺失 | — | stage31 调用 0 次，无日志 |
| `zero` | `0` | — | 0 次，无日志 |
| `two` | `2` | — | 0 次，无日志（严格 `== 1`） |
| `negative` | `-1` | — | 0 次，无日志 |
| `once-ok` | `1` | `0` | 1 次；第二次调用打印 one-shot；`stage32_calls=0` |
| `once-fail` | `1` | `-23` | 1 次；打印 `retained=1 stage32=unwired`；第二次仍 1 次 |
| `entry-absent` | `1` | weak 符号缺失 | 0 次；打印 `stage31 entry absent; retained=1` |

即：默认关闭、严格 opt-in、单次尝试、失败 retained 不重试、stage32 从不被调用。

### 2.2 插入/回退脚本（`scripts/yudi-gpu/test-stage31-wiring-script.py`，14 例）

`--check`/apply/`--revert`，锚点唯一，重复 apply 拒绝，缺锚点/双锚点拒绝，
已有 marker（含“已接 stage32”的树）拒绝 apply 与 revert，残缺块拒绝 revert，
未 apply 时 revert 拒绝，CRLF 往返，`apply → revert` 与原始文件**逐字节一致**；
与 stage40 块按 LIFO 顺序共存（先 stage40 后 stage31，先 revert stage31 后
revert stage40），乱序 revert 被拒绝且文件不变。

### 2.3 archive / gate 侧（既有实现，未重复实现）

审计结论：单次启动尝试由 `yudi_gmu31_board_archive.c` 的阶段机与
`yudi_gmu31_gate.c::yudi_gmu31_start_checked()` 共同保证，不需要新增代码。

- `stage31_request()` 每次启动最多调用一次；`ticket_prepare/check/start_checked`
  也各最多一次，`start_checked` 即唯一一次 CM3 release → 等 `FW_INIT_RESULT`
  （`poll_count` 由 request 携带）。
- 任一非 0 结果 → phase 停在 `ARCHIVE_PHASE_STAGE31_RETAINED`，后续入口只返回
  `ERR_RETAINED(-4)`；boot-arg 不再重读，provider 回调不再触发。
- 本分支只**加强**了一个断言：start_checked 失败用例同时锁定
  `request_calls == 1`（`test_yudi_gmu31_board_archive.c`）。

### 2.4 生产 fail-closed（不变）

| 条件 | 返回 |
| --- | --- |
| 无 provider / 无 backend | `YUDI_GMU31_ARCHIVE_ERR_UNSUPPORTED(-2)` |
| boot-arg 不是严格 1 | `YUDI_GMU31_ARCHIVE_ERR_DISABLED(-1)` |
| `platform_prepared()!=1` | `YUDI_GMU31_ARCHIVE_ERR_NOT_PREPARED(-3)` |
| gate 第 4 步 `release_ready()!=1` | `ERR_GATE_ICC_NOT_READY(-23)` |

`yudi_gmu31_platform_xnu.cpp` 未改：`platform_prepared()` 依赖
`yudi_gmu31_stage5_evaluate()` 的 `prepared`，当前恒 0；`stage31_request()`
仍 fail-closed（不伪造 ICC expected/binding/runtime/writers 与 GMU 本地证据）。
因此真机预期是 `ERR_NOT_PREPARED`，**不会**有 CM3 写。stage40 只读语义未改。

## 3. 真机要验证什么（本轮全部 NOT_RUN）

1. 不带 `yudi-gmu31-xnu=1`：无 `yudi-gmu31:` 日志，系统其余行为不变。
2. 带 `yudi-gmu31-xnu=1` 且 provider 缺失：打印 `stage31 entry absent; retained=1`。
3. 带 `yudi-gmu31-xnu=1` 且 provider 链接：**恰好一行** stage31 结果，
   预期 `stage31 rc=-3 retained=1`（`ERR_NOT_PREPARED`），`stage32=unwired`。
4. 同一启动内不存在第二次 stage31 调用（无 `one-shot already` 之外的重复结果行）。
5. 无 CM3 reset 写、无 HFI INIT 写：`release_ready()==0` 时 gate 在
   `ICC_NOT_READY` 前返回，`cm3_release_attempted` 应为 0。
6. stage32 相关日志/行为完全不出现；三个 eligibility 与 `release_ready` 仍为 0。

若第 3 项出现 `rc=0`、或出现 CM3/HFI 写、或 eligibility 变化，则视为候选失败并
retain，不做重试，不进入 stage32。

## 4. 失败如何 retained

`yudi-gmu31` 块自身只做三件事：解析 boot-arg、置 `attempted`、调用一次
`yudi_gmu31_xnu_stage31()`。任何非 0 返回都置 `retained=1` 并打印固定前缀日志；
之后的调用只打印 `one-shot already`。archive 侧对应关系：

| 返回码 | 含义 | 之后的入口 |
| --- | --- | --- |
| `-1` | boot-arg 未按严格 1 解析 | `-1`（终态，不重读） |
| `-2` | 无 provider/backend | `-2` |
| `-3` | 平台未 prepared | `-4` |
| `-4` | 已 retained | `-4` |
| `-5` | 本次启动已成功完成 | `-5` |
| `-6` | stage32 先于 stage31 | `-6` |
| `-9` | backend/请求不可用 | `-4` |
| `-20…-27` | S0 gate 固定码映射 | `-4` |
| `-28` | stage32 HFI 失败（本路径不出现） | `-4` |

“retained” 只表示**本次启动不再尝试**，不是硬件成功，也不改变 eligibility。

## 5. 本地构建/刷写/取日志步骤（仅步骤，未执行）

以下命令均**未在本轮执行**；刷写、启动、切槽、读日志需当次明确授权。

```sh
# 1) 取本分支
git -C /path/to/UniXNU-yudi fetch origin s2/stage6-stage31-candidate
git -C /path/to/UniXNU-yudi switch s2/stage6-stage31-candidate

# 2) 在本地 xnu 工作树插入 stage31 块（先 --check）
python3 /path/to/UniXNU-yudi/scripts/yudi-gpu/apply-stage31-wiring.py \
  --file "$XNU/bsd/kern/bsd_init.c" --check
python3 /path/to/UniXNU-yudi/scripts/yudi-gpu/apply-stage31-wiring.py \
  --file "$XNU/bsd/kern/bsd_init.c"
# 回退：同脚本 --revert（逐字节恢复），或 git checkout -- bsd/kern/bsd_init.c

# 3) 重建 kernel / payload / vendor_boot（沿用本机既有流程与固定输入）
#    scripts/dev/build-all.sh，输出位于 OUT_ROOT（仓库外）
#    打包前核对 payload 参数：native-ufs-root-partition=unixnu、data-persist=2、
#    log=1，且不含 data-reset=1

# 4) 真机（每次单独授权；只写 vendor_boot_b）
fastboot -s 5329c7f4 getvar current-slot
fastboot -s 5329c7f4 flash vendor_boot_b "$OUT_ROOT/vendor_boot/vendor_boot.img"
fastboot -s 5329c7f4 set_active b
fastboot -s 5329c7f4 boot "$OUT_ROOT/boot/boot.img"

# 5) 取日志（切 A 槽 + 临时 root recovery，读 unixnu 分区）
python3 scripts/read-yudi-log.py --serial 5329c7f4 --partition unixnu --output logs
# 核对：新 boot_session、crc.status=ok、kmsg-early 内含 boot-arg 与
#       yudi-gmu31: stage31 rc=... 行
```

期望（**预测**，非实测）：`yudi-gmu31: stage31 rc=-3 retained=1 stage32=unwired`。

## 6. 测试结果（本分支，host）

| 套件 | rc | 说明 |
| --- | --- | --- |
| `run-stage31-wiring-tests.sh` | 0 | 14 个 Python 例 + 7 个 C 场景；UBSan |
| `run-board-archive-tests.sh` | 0 | UBSan；ASan NOT_RUN；arm64 freestanding PASS |
| `run-stage40-board-tests.sh` | 0 | 含 stage40 契约与补丁 dry-run |
| `mutate-yudi-gmu31-board-archive.py` | 0 | 21/21 killed |
| `mutate-yudi-gmu31-platform.py` | 0 | 11/11 killed |
| `mutate-yudi-gmu31-stage5.py` | 0 | 12/12 killed |
| `mutate-yudi-stage40-board-registration.py` | 0 | 34/34 killed |
| `run-s2-mutations.sh` | 0 | 17/17 killed |
| `run-icc-release-tests.sh` | 1 | gate/ICC host 用例全 PASS；末尾 `-target arm64-apple-ios17.0` 步骤因沙箱 zig 不支持该 target 而中止 |
| `run-gmu-tests.sh` | 1 | 本地 GMU/HFI 段 PASS；沙箱无 `UNIXNU` checkout，按脚本设计退出 |

## 7. 未验证项（NOT_RUN）

- 真实 XNU 编译、真实 `git apply`（仅 fixture dry-run）、ADT 属性解析；
- 内核/ payload / vendor_boot 构建，任何镜像哈希；
- 刷机、`set_active`、`fastboot boot`、真机启动、日志读取；
- CM3 release、`FW_INIT_RESULT` 等待、HFI INIT/ACK、SMMU/CP/ZAP；
- ASan（沙箱 zig 无 ASan runtime）、arm64 Mach-O 符号门（无 llvm-nm）、
  `run-gmu-tests.sh` 依赖 `UNIXNU`/`gmu_gen70000.bin` 的段落。

host/离线 PASS 不等于真机；`UNKNOWN`、`NOT_RUN`、`0`、idle 是不同事实。本分支
没有产生任何硬件证据，三个 eligibility 与 `release_ready` 保持 0。

## 8. 本地构建记录（2026-12-19，离线；未刷机）

- 合并 main `6dec4e9d` 后在本地 XNU 树应用 `apply-stage31-wiring.py`（与已有 stage40 块按 LIFO 共存，未接 stage32），首次 payload 构建暴露 DTS 问题：
  `yudi-gpu@3d00000: interrupt provider or specifier is invalid`（sm8475.dtsi 的
  GIC `#interrupt-cells = <4>`，新增 GPU/GMU 节点误写 3 cells）。
- 修复 `dts/yudi.dts` 中断为 4 cells（GPU `<0 300 4 0>`、GMU `<0 304 4 0>, <0 305 4 0>`）并同步
  `test-yudi-stage5-dts.py` 解析器；`test-yudi-stage5-dts.py` PASS、payload/dtb 构建通过。
- 为 fail-closed 上机验证临时在 `board.toml` 增加 `"yudi-gmu31-xnu=1"`，构建后已逐字节恢复
  `board.toml`（b3a8087b…）与 `.config`（02f41f75…）；`bsd_init.c` 的 stage31 块构建后已 `--revert`
  （stage40 块保留）。payload 内确认存在唯一 `yudi-gmu31-xnu=1`。
- 候选封存：`/home/gaojie/work/out/yudi-gpu-parallel/candidate-stage6-stage31-6149c36c/`
  - kernel.macho `6149c36c79fcdcd20f5cd7a4b385d9b5ab25bb5fe285324e6946b99891dd325b`
  - boot-empty-ramdisk.img `dce319bc642a8d28f0f62f5b61827b0a5938acca1d3e92e8fa2c9b7d55959b2a`
  - payload.img `9269df2c1ecc38148e372eb4b7bbff04f62abef982bee3af2b81752c4ec52536`
  - vendor_boot.img `31b5b6b54aae133cbe6b929f75f3b578d50d66022981cb292428d9631efcee9f`
  - hardware.dtb `f09be0a015b7609ef944f9c932711d5e8d00c557b09d281d6daf33b1f505aa1a`
- `strings kernel.macho` 确认 stage31 日志串与 `yudi-gmu31-xnu`；kernel 符号含
  `_yudi_gmu31_xnu_stage31/_stage32/_platform_backend`；`bsd_init.c` 中 stage32 调用次数 0。
- 真机刷写/启动/读日志仍 NOT_RUN，需用户单独执行并授权。
