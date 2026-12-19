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

> 2026-12-19 已按本节上机一次，实测结果见 §9。本节保留当时的预测原文。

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

## 9. 2026-12-19 真机结果（stage31 候选，用户本地执行）

本节只记录**已经发生**的事。刷写、`set_active`、`fastboot boot`、recovery 读日志
均由用户在本机执行并单独授权；本分支的 Agent 没有执行其中任何一步。

修复后候选 `out/yudi-gpu-parallel/candidate-stage6-fix-887184b8/`：

| 产物 | SHA-256 |
| --- | --- |
| `kernel.macho` | `887184b80fd1e432376cc90f347c6ce0d7fe5019769d74a49383c5f9c86e6f41` |
| `payload.img` | `adade49908181c2e5d3de29bab1fed6666b7cd6b3dc3a8c53840ff7da74d6c47` |
| `vendor_boot.img` | `35e57e308efc6b292aba15c3cb90de2a463663fea2d05996c12c88f4b1aef9fe` |
| `boot-empty-ramdisk.img` | `dce319bc642a8d28f0f62f5b61827b0a5938acca1d3e92e8fa2c9b7d55959b2a` |
| `payload-kernel.macho.adt` | `11db5e2f3ed37a46a4f16e23b3edb7388d14bc78282c361d0e869e6f15ee0970` |

启动参数含 `log=1`、唯一 `yudi-gmu31-xnu=1`，长度 949/1000 B。

持久日志（`unixnu` 分区，`logs/yudi-log-3C99CBED/`）：

- 新 boot session `3C99CBED-3626-474B-BAC6-3EECA8E17578`（sequence 90，非旧 `6D0B910D`），
  snapshot CRC `ok`；stream `reason=early`，`ring_overruns=0 dropped=0 overflow=0`；
- 无 panic、无 data abort；
- `kmsg-early.txt` 第 492–493 行：

```text
[   47.157205]: yudi-gmu31: platform core core=gmu-node-missing missing=0x0 ready=0x0 prepared=0
[   47.202538]: yudi-gmu31: stage31 rc=-3 retained=1 stage32=unwired
```

- `stage31 rc=-3 retained=1 stage32=unwired` 恰好出现一次；无第二次 stage31 调用
  （无 `one-shot already`）；无 stage32 调用；
- 无 CM3 reset 写、无 HFI INIT 写：日志中没有任何 CM3/HFI 记录；provider 在
  `platform_prepared()!=1` 处以 `ERR_NOT_PREPARED(-3)` 返回，按代码路径未进入 archive
  gate，因此不产生 CM3/HFI 写。`cm3_release_attempted` 等 gate 内部字段本次日志未输出，
  属于未观测事实；
- 系统正常推进：`Data mount returned error=0`、`launchd started`、
  `yudi-perf: frames=77 ... presented=77 retired=77`。

结论边界：

- 阶段 6 的 fail-closed 目标达成：单次尝试、失败 retained、不重试、不进 stage32、
  不产生 CM3/HFI 写。
- 这**不是** CM3 释放成功，也不是 HFI INIT/ACK 成功；stage31 与 stage32 均未成功。
- 本次 `rc=-3` 的判定点是 v1 core 的 `gmu-node-missing`（§10 的 ADT 白名单缺口），
  **不是** stage5 完成真实窗口/IRQ/名称校验后因 owner 未上报返回 `prepared=0`。
- 三个 eligibility（`stage31_release_eligible`、scoped、global）与 `release_ready()`
  仍为 **0**。

## 10. 修复 A/B/C/D 与本分支入库内容

| 修复 | 位置 | 内容 |
| --- | --- | --- |
| A | UniXNU `scripts/unixnu/devicetree.py` | 为 `phandle`/`linux,phandle` 追加同值 `AAPL,phandle` 别名。补丁原文存 `patches/armdt-platform/0002-devicetree-aapl-phandle.patch`，**只应用到 UniXNU 检出**，本仓库不含该代码 |
| B | `scripts/yudi-gpu/yudi_gmu31_platform_xnu.cpp` | 按 `interrupt-names` 数量推导每条 specifier 宽度，统一支持 1/3/4-cell；4-cell 要求 `cell[0]==0`（SPI）且 `cell[3]==0`；无 names 时只接受单条 1/3/4-cell；名称之间出现空槽（例如 `hfi\0\0gmu\0`）整份列表被拒绝，不重新编号，仅允许末尾 NUL 填充 |
| C | `scripts/read-yudi-log.py` | `resolve_serial()`/`reader_environment()` 轮询等待 recovery adbd 出现且为 `uid=0(root)`；新增 `--wait-adb SECONDS`（默认 240，`0` 不等待） |
| D | `dts/yudi.dts`、`scripts/yudi-gpu/test-yudi-stage5-dts.py` | GPU/GMU 中断改 4-cell（已由 `00dfa26f` 入库） |

修复 A 解决的是内核 `InitIOKit` 阶段 `IODTGetICellCounts` 空指针：ADT 只导出 FDT
拼写的 `phandle` 时 `FindPHandle(1)` 返回 `NULL`，`IODTGetICellCounts(NULL)` 解引用
（`pc 0xFFFFFFF007965054`、`esr 0x96000005`、`far 0x0`）。详见
`patches/armdt-platform/README.md`。

### 10.1 白名单缺口与补丁 `0003`（已提供，未应用）

`hardware_properties()` 只导出 `STRINGS` 白名单属性。以下 4 个属性原先被静默忽略，
ADT 的 `gpu`/`gmu` 等节点里没有它们，stage5 glue 的 `collect_nodes()` 因此选不到节点：

- `unixnu,adt-name`（`dts/yudi.dts` 里 7 个导出节点全部依赖它）
- `firmware-name`
- `unixnu,clock-names`
- `unixnu,power-domain-names`

缺这 4 个属性时 `/arm-io` 下没有 `gpu`/`gmu`/`rsc-apps`/`cmd-db` 子节点，v1 core 直接
判 **`gmu-node-missing`**（真机 `core=gmu-node-missing missing=0x0 ready=0x0 prepared=0`，
`stage31 rc=-3`），stage5 的窗口/IRQ/名称前置条件一个都不会被校验。

补丁已提供：`patches/armdt-platform/0003-devicetree-adt-strings.patch`，只把上述 4 个名字
加入 UniXNU `scripts/unixnu/devicetree.py` 的 `STRINGS` 集合（均为合法 NUL 分隔字符串，
沿用已有的 `entry.strings()` 校验路径）。它**不应用到本仓库**，只在 UniXNU 检出里按
`0002` → `0003` 的顺序应用。`0002` 只对未应用它的检出来说需要 check/apply，已应用的检出
跳过，否则 `--check` 会因上下文已被改写而失败：

```sh
U=<UniXNU 检出>; P=<UniXNU-yudi>/patches/armdt-platform
if git -C "$U" apply --check --reverse "$P/0002-devicetree-aapl-phandle.patch" 2>/dev/null; then
  echo "0002 已在 $U 中，跳过"
else
  git -C "$U" apply --check "$P/0002-devicetree-aapl-phandle.patch" &&
    git -C "$U" apply       "$P/0002-devicetree-aapl-phandle.patch"
fi
git -C "$U" apply --check "$P/0003-devicetree-adt-strings.patch" &&
  git -C "$U" apply       "$P/0003-devicetree-adt-strings.patch"

python3 <UniXNU-yudi>/scripts/test-devicetree-adt-strings.py \
  --devicetree "$U/scripts/unixnu/devicetree.py"     # 期望 rc=0
python3 -m py_compile "$U/scripts/unixnu/devicetree.py"
```

`scripts/test-devicetree-adt-strings.py` 只做 AST 检查：`STRINGS` 必须含上述 4 个名字，
`phandle`/`linux,phandle` 必须被作为别名来源比较，`AAPL,phandle` 必须真的被
`append((...))` 成属性元组，并且该 append 前有 `any(... name == 'AAPL,phandle' ...)`
去重守卫；未给 `--devicetree` 或目标文件不存在时返回 `77`（NOT_RUN，目标属于 UniXNU
检出）。`scripts/yudi-gpu/run-host-tests.sh` 已接入该用例，`77` 在那里记为 SKIP 而不是
通过。

本轮离线结果（2026-12-19，本仓库 host，无 UniXNU 检出）：

| 输入 | rc | 说明 |
| --- | --- | --- |
| 补丁基线 `devicetree.py`（`0002` 已应用，git blob `25fabc37c6fb3a2c7242cebdea31b39ec93df1c6`，文件 sha256 `95967c03f58d2263c1f1ce869de2f79ae83fac78fc5613657f79d185a7416a48`） | 1 | 缺 4 个名字，符合预期 |
| `0002`→`0003` 应用后的副本 | 0 | `git apply --check`/`apply` + `py_compile` 均通过 |
| 变异：保留来源比较与去重，删掉 `AAPL,phandle` 的 append | 1 | 只查字符串存在抓不到，必须证明真的 append |
| 变异：保留 append，删掉 `any(...)` 去重守卫 | 1 | 去重要求在门内 |
| 变异：保留 append，删掉 `phandle`/`linux,phandle` 来源比较 | 1 | 别名来源必须在门内 |
| 变异：只缺 `unixnu,power-domain-names` | 1 | 逐名检查 |
| 无 `--devicetree` / 路径不存在 | 77 | NOT_RUN |

边界：`0003` 目前只到“补丁原文 + 离线应用/`py_compile`/AST 用例”。它没有被应用到任何
UniXNU 检出，未重建 ADT 或候选镜像，未上真机。补齐并重建后预期 `yudi-gmu31: platform ...`
能解析出真实窗口、GPU IRQ=300、HFI=304、GMU=305 及 clock/power 名称，`prepared` 仍为 0
但原因推进到 stage5 的 `owner-not-ready`，stage31 仍返回 `rc=-3`，三个 eligibility 仍为
**0**。在真机重跑前，stage5 的平台校验只验证到“节点缺失”，不能声称真实 ADT 节点值已
通过校验。

## 11. 本分支（`s2/stage6-hw-fixes`）host 结果

| 套件 | rc | 说明 |
| --- | --- | --- |
| `run-board-archive-tests.sh` | 0 | 新增 `test_yudi_gmu31_platform_xnu_irq_host.cpp` 11/11（1/3/4-cell、宽度推导、非 SPI 拒绝、名称索引错位、空名称槽拒绝）；UBSan；ASan NOT_RUN；arm64 freestanding PASS |
| `run-stage40-board-tests.sh` | 0 | stage40 契约与补丁 dry-run |
| `test_stage40_board_contract.py` | 0 | 契约 |
| `run-stage31-wiring-tests.sh` | 0 | 14 Python + 7 C 场景 |
| `test-read-yudi-log.py`（新增） | 0 | 10 例：`--help`、非法分区、`--wait-adb` 参数、等待/超时 0/多设备/分区缺失 |
| `test-yudi-stage5-dts.py` | 0 | 5 个描述节点与 stock FDT 值一致；dtc 编译 NOT_RUN |
| mutation 套件 | 0 | 见 §12，全部 killed |

真机读取、真实 XNU/ADT 解析、镜像构建与刷写在本分支全部 **NOT_RUN**；§9 的真机事实
来自用户执行，不是本轮 Agent 执行。

## 12. mutation 与新增用例的真实性

| 目标 | 结果 |
| --- | --- |
| `mutate-yudi-gmu31-board-archive.py` | 21/21 killed |
| `mutate-yudi-gmu31-platform.py` | 11/11 killed |
| `mutate-yudi-gmu31-stage5.py` | 12/12 killed |
| `mutate-yudi-stage40-board-registration.py` | 34/34 killed |
| `run-s2-mutations.sh` | 17/17 killed, 0 survived |

修复 B 的 11 个新用例不是只跑一遍就通过：把 `00dfa26f` 版本（未修复）的
`yudi_gmu31_platform_xnu.cpp` 换回来编译同一份测试，4-cell 相关 7 例失败
（`cells4-hfi-gmu`、`cells4-gmu-first`、`cells4-type-not-spi`、`cells4-flag-nonzero`、
`cells4-count-mismatch`、`cells4-no-names`、`cells4-empty-name-slot`），证明这些用例
确实锁定了 4-cell 解析、名称索引与空槽拒绝行为，而不是恒真断言。其中空名称槽用例
（`cells4-empty-name-slot`）锁定的是“拒绝而不是重新编号”的失败路径：`interrupt-names`
中两个名字之间出现空槽时整份列表被拒绝，只有末尾的 NUL 填充允许通过。

修复 C 同样可区分：把 `00dfa26f` 版本的 `read-yudi-log.py` 交给同一份测试，10 例
中出现 **7 个 error + 2 个 failure**。error 全部是
`AttributeError: module 'read_yudi_log' has no attribute 'time'`（旧模块没有
`import time`，等待相关用例在 `setUp` 里给 `read_log.time` 赋值时即失败），failure
来自 `--help` 缺少 `--wait-adb` 与 `reader_environment()` 不接受等待参数。

未运行的项：ASan（沙箱编译器无 ASan runtime）、arm64 cross-nm（无 nm 工具）、
真实 XNU 编译、真实 ADT 生成与解析、dtc 编译、任何镜像构建、刷写、启动、真机读取。
