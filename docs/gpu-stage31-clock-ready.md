# stage31 CLOCK owner ready 生产者（只读上报，不打开时钟）

基线：`main @ 2c613c5a4a24890f03c8a643e6af5964da2c5b82`（tree
`da535e2a97f2d2a8cbf4220538625745252f5a21`）。模块实现历史上来自
`s2/stage31-clock-ready-minors`（在 `s2/stage31-clock-ready` 的成果之上只做 S5
复核 minor，均已合入 `main`）；本文档的 A532DE72 观测小节由 `s0/stage31-docs-refresh` 补齐，
只改文档，不改模块代码与证据结论；条件 2 收窄到 bit16 单条件后，本文档在
`docs/stage31-clock-sync-20261221` 上按该代码状态同步。
本文件说明设备侧只会新增一组只读日志行：**没有时钟使能、没有新 MMIO 窗口（GCC 窗口是
stock DTB 已声明的第二个只读窗口）、没有新 boot-arg；本模块不新增写路径、不刷写；§8
收录的是 A532DE72 的真机观测：该 session 条目已记入 `porting.toml`（`artifact_committed = false`、
`artifact_pending = false`、`artifact_sha256 = "0cb3b0f5843ee1fbf50965502814965ad8cc1e559b4fe7fdb29c084da5aeff72"`）。
该 artifact blob 只在维护者本地，原始 `logs/` 被 gitignore，仓内无法复核这个哈希对应的内容，
因此引用时按此口径，不把它当作仓内可逐字复核的附件**。

## 1. 边界

| 项 | 本模块 |
| --- | --- |
| 接口 | 只有 window 相对的 `read32` 回调；没有 write 也没有 delay 回调，所以"需要等待"的序列无法表达 |
| 窗口 | 两个且都是板级常量：已解析的 GMU 窗口 `0x03d68000+0x37000`，以及 GCC `0x00100000+0x1f4200`；不打开第三个窗口 |
| 映射 | 两个映射都用 `kIOMapReadOnly`；核心无可写全局状态 |
| 门禁 | 继承 `yudi-gmu31-xnu=1`，并且只有现有实验开关 `yudi-gmu31-cx-read` 取值 1 或 2 时才运行；默认 boot 不做这 9 次读 |
| 次数 | 每 boot 一次；失败保留，不重试；窗口被拒也算用过这一次（`ERR_REPEAT`） |
| 副作用 | 唯一副作用是 `yudi_gmu31_ready_report(YUDI_GMU31_READY_CLOCK)`，且只在六条全部为真时调用 |
| 未改动 | `yudi_gmu31_cx_read.*`、`yudi_gmu31_cx_enable.*`、`prepared`、`missing`、三个 eligibility、`release_ready()`、`board.toml`、`porting.toml` |

文件：[yudi_gmu31_clock_ready.h](../scripts/yudi-gpu/yudi_gmu31_clock_ready.h)、
[yudi_gmu31_clock_ready.c](../scripts/yudi-gpu/yudi_gmu31_clock_ready.c)、
[yudi_gmu31_clock_ready_xnu.cpp](../scripts/yudi-gpu/yudi_gmu31_clock_ready_xnu.cpp)。

## 2. 条件表

每条条件是 `TRUE` / `FALSE` / `UNKNOWN` 三态之一。`UNKNOWN` 表示"读不到或不能只读判定"，
与 `FALSE`（读到了但不是目标值）严格区分，也从不渲染成 `0`。

| # | 名称 | 来源寄存器 | 判定式 | FALSE | UNKNOWN 原因 |
| --- | --- | --- | --- | --- | --- |
| 1 | `gpll0-lock` | GCC `0x00100000` 窗口的 `+0x0`（GPLL0 MODE） | bit31 LOCK 置位 | `mismatch`（MODE 读到但 bit31=0） | `no-gcc-window` / `non-board-window` / `read-failed` |
| 2 | `gcc-gpll0-div` | GCC `+0x62000`（GPU GPLL0 分支），另只读记录 `+0x81004`、`+0x81010` | **只判 bit16 置位**（`gpll0_out_main_div` 请求在）；bit15（`gpll0_out_main` 请求）仍采样并打印，**只在条件 2 已判 TRUE/FALSE 且 bit15 为 0 时**于行末追加 `note=main-branch-not-requested`（`UNKNOWN`/`read-failed` 不追加），**不参与判定** | `mismatch` | 同 #1，另 `read-failed` |
| 3 | `gmu-rcg` | `win+0x31318` CMD、`+0x3131c` CFG | `CMD.UPDATE==0`、`CMD.ROOT_OFF==0`、`CFG[0x10371f]==0x100602`（src_sel 6、pre_div_raw 2、HW_CLK_CTRL） | `mismatch` | `read-failed` / `not-run` |
| 4 | `hub-rcg` | `win+0x313ec`、`+0x313f0`、`+0x31430` | 同 #3 且 `CFG[0x10371f]==0x100603`（pre_div_raw 3），并且只读 divider `0x31430 != 0` | `mismatch` | `read-failed` / `not-run` |
| 5 | `branches` | `win+0x3111c`、`+0x3113c`、`+0x31144`、`+0x31148`（GPUCC `0x911c/0x913c/0x9144/0x9148`） | 四个 in-bulk CBCR 的 `CLK_OFF`(bit31) 全部清零 | `mismatch` | `read-failed` / `not-run` |
| 6 | `measured-tap` | 无（需要写 debug mux/计数器） | 实测频点等于目标 | — | `write-required` |

条件 6 在本板上**结构性不可判定**：观测手段本身是写，所以恒为 `UNKNOWN(write-required)`，
不会用 `0` 冒充。条件 1、2 只在调用方提供 GCC 窗口时才读；窗口缺失或不是板级二元组时
保持 `UNKNOWN`，日志逐条带原因（`no-gcc-window` / `non-board-window`），此时 GCC 侧零读。

条件 1 的名称是 `gpll0-lock` 而不是 `gpll0-parent`：它**只判** GCC `+0x0` 的 MODE bit31（LOCK），
既不读 L（`+0x10`）、ALPHA（`+0x14`），也不读投票寄存器 `0x62018`。所以"锁定"只说明 PLL 已锁定，
既不等于"父源已就绪"，也不等于频点。

### 2.1 GCC 窗口与位含义的证据等级

| 事实 | 值 | 来源 | 等级 |
| --- | --- | --- | --- |
| GCC 窗口基址/大小 | `0x00100000` + `0x1f4200`（到 `0x002f4200`） | `scripts/YudiGpuClockProbe.cpp:97-98` 既有常量 `0x00100000`/`0x1f4200`（`kGccBase`/`kGccSize`），并在 session `AEAFB9F6`/`82B092FA` 的真机只读读数中实际使用；stock `single.dtb` 节点 `clock-controller@100000`（`compatible="qcom,cape-gcc","syscon"`，`reg=<0x100000 0x1f4200>`，`#clock-cells=1`）只作旁证；本仓无该 dtb 哈希，换固件需重新取证 | E1 代码常量 + E2 真机读数（dtb 旁证） |
| GPUCC 独立节点 | `0x3d90000` + `0xa000`，`compatible="qcom,cape-gpucc"` | 同上，节点 `clock-controller@3d90000`；说明 GMU 窗口不能顶替 GCC | E2 |
| `+0x0` bit31 = LOCK | GPLL0 MODE 锁定位 | 时钟矩阵 `gpll0_parent.lock_bit=31`（源自 pinned stock `clk-alpha-pll.c` 的锁定轮询） | E1 源码派生+真机读数 |
| `+0x62000` bit15 = `gpll0_out_main` 请求、bit16 = `gpll0_out_main_div` 请求 | 两个 GPU 父源分支 | 时钟矩阵 `gpll0_parent.gpu_main_branch{offset 0x62000, bit 15}`、`gpu_div_branch{bit 16}`；diting 在 `DitingAdrenoClocks.c` 用一次 RMW 同时置两位（行为参考，非 yudi 证据） | E1 + diting 参考 |
| `+0x62000` bit15 在真机上是否置位 | **至今未观测到置位** | 多次真机读数只出现两种取值：`00e0257f`（A532DE72）与 `00e1257f`（A1 置 bit16 之后），bit15 均为 0。按旧谓词（bit15∧bit16）条件 2 恒为 `mismatch`；现行谓词只判 bit16，A532DE72 的 bit16=0 仍是 `mismatch`，只有 A1 的 `00e1257f` 会是 `true`（也只证明请求）。bit15 自 2026-12-20 起退出谓词，只作诊断：条件 2 已判 TRUE/FALSE 且 bit15 为 0 时打 `note=main-branch-not-requested`（`UNKNOWN`/`read-failed` 不追加） | E2 真机读数（bit15 均为 0） |
| 置位后"一定在跑" | **不成立** | 矩阵 `branch_semantics`：`BRANCH_HALT_DELAY` 没有 ready 位，置位只是"请求" | 结论：条件 2 只证明请求 |
| `+0x81004` / `+0x81010` 的"开/关"位 | 未定 | 本板没有证实哪一位表示运行；diting 的 bit0/bit31 语义不能搬过来 | E0：**只记录数值，不参与判定** |
| GPLL0 实际频点 | 未知 | L=`+0x10`、ALPHA=`+0x14`、vote=`0x62018` 都不在四个只读目标内 | 未读：条件 1 只证明"锁定"，不证明速率 |

为什么 #5 不用 bit0：本仓真机证据表明 `0x911c`/`0x9150` 的软件 EN 位不粘滞
（`787BCB13` 七点采样全 0，同时该时钟被测到在跑；见
[yudi_gpu_branch_probe.h](../scripts/yudi-gpu/yudi_gpu_branch_probe.h) 与
[yudi_gpu_ahb_variant.h](../scripts/yudi-gpu/yudi_gpu_ahb_variant.h)）。`CLK_OFF` 是活状态，
是唯一可用的只读谓词；但它只说明"没有被关掉"，不等于"工作在目标频点"——这正是 #6 保持
`UNKNOWN` 的原因。

## 3. 判定与上报

- `report` 位 = 六条全 `TRUE`；`should_report()` 还会重算三张掩码、要求 `outcome` 是
  `PROBED`、`report==1` 且六个 verdict 全真，任何一项不符都返回 0。
- glue 只在 `should_report()==1` 时调一次 `yudi_gmu31_ready_report(YUDI_GMU31_READY_CLOCK)`。
- **当前预期：`ready=0`。** 条件 6 恒为 `UNKNOWN`；条件 1、2 即使读到真值也只证明"GPLL0
  锁定"和"div 父源分支（bit16）请求已发出"，不证明速率，所以本板不会上报。生产者存在的意义是把
  "缺什么"写进日志，并把上报门做成可测试的代码而不是口头约定。
- 若将来测量也闭合、六条全真，注册表会多一位。stage5 的 `ready_missing` 与
  `missing` 是从注册表派生的，会随之少一位（这是注册表的设计行为，本模块不写这两个字段）；
  `prepared` 仍为 0，因为还差其余五位 owner。三个 eligibility 与 `release_ready()` 不受影响。

## 4. 接线点

在 [yudi_gmu31_platform_xnu.cpp](../scripts/yudi-gpu/yudi_gmu31_platform_xnu.cpp) 的
`resolve_status()` 内：`resolve_records()` 之后、`yudi_gmu31_stage5_evaluate()`（消费
`ready_mask()` 的那一步）之前，调一次
`yudi_gmu31_clock_ready_boot(record.core.gmu_base, record.core.gmu_size, window_valid)`。

该调用本身无条件发生，但 glue 第一件事就是查现有实验开关：只有
`PE_parse_boot_argn("yudi-gmu31-cx-read")` 存在且取值 `1` 或 `2` 时才会往下走，其余
（缺失、`0`、`3`、负数）直接返回，不映射、不读、不打日志。所以它是"继承
`yudi-gmu31-xnu=1`，且需 cx-read 实验开关"的路径：默认 boot 的读次数不变，也没有新增
boot-arg，预算不变。GPUCC 窗口沿用解析结果，不做第二次树遍历；GCC 窗口用板级常量
（§2.1）单独映射一次 `kIOMapReadOnly`，映射被拒时条件 1/2 落成 `no-gcc-window`，不影响
GPUCC 九项。

## 5. 日志格式

```text
yudi-gmu31: clk-ready: window=0x03d68000+0x00037000
yudi-gmu31: clk-ready: cond=1 name=gpll0-lock state=true reason=none reg=gcc+0x00000000 value=0x80000000
yudi-gmu31: clk-ready: cond=2 name=gcc-gpll0-div state=true reason=none reg=gcc+0x00062000/0x00081004/0x00081010 value=0x00010000,0x00000001,0x00004220 note=main-branch-not-requested
yudi-gmu31: clk-ready: cond=3 name=gmu-rcg state=false reason=mismatch reg=win+0x00031318/0x0003131c value=0x00000000,0x00000000
...
yudi-gmu31: clk-ready: cond=6 name=measured-tap state=unknown reason=write-required reg=none value=UNREAD
yudi-gmu31: clk-ready: ready=0 report=0 true=0x03 false=0x04 unknown=0x38
```

条件 1/2 的 `reg=` 前缀是 `gcc+`（GCC 窗口相对），条件 3–6 是 `win+`（GMU 窗口相对）；
两者都不会被交叉喂给对方的回调。GCC 窗口没拿到时，条件 1/2 变成
`state=unknown reason=no-gcc-window value=UNREAD`，GCC 侧零读，GPUCC 九项照常。
未读到的值恒为 `UNREAD`。窗口不是板级 GMU 窗口时只打一行
`window=... rejected expected=0x03d68000+0x00037000` 再加汇总行，零读、零映射（GCC 也不映射）。

上面是**按格式拼出的示意行，不是任何一次真机输出**。特别是条件 2 的
`value=0x00010000`（只有 bit16，bit15=0）是示意值，非真机观测：按现行单条件它是 `state=true`，
并因 bit15 为 0 在行末带 `note=main-branch-not-requested`（该 note 只在条件 2 已判 TRUE/FALSE
时追加，`UNKNOWN`/`read-failed` 不追加）。多次真机读数的 `+0x62000` 只出现两种取值
`00e0257f`（A532DE72）/`00e1257f`（A1 写后）：前者 bit16=0 时是
`state=false reason=mismatch` 且同样带该 note，后者 bit16=1 时是 `state=true`（也只证明请求）；
两者 `value=` 首项都不会是 `0x00010000`；`cond=1` 的 `0x80000000` 同理只是示意。

## 6. 验证（host/离线）

| 项 | 命令 | 结果 |
| --- | --- | --- |
| 核心用例（25 个：六个条件、条件 2 的 bit16 单条件与 bit15 诊断、GCC 窗口 tuple 与四个偏移字面值、GCC 三态与读失败、切片边界） | `CC="python3 -m ziglang cc" bash scripts/yudi-gpu/run-clock-ready-tests.sh` | **rc=0**，`UBSan` |
| glue 场景（13 个：门禁关闭、无窗口、null ctx、reject、GCC 映射被拒、一次性、不上报、双只读映射） | 同上脚本内（`test_yudi_gmu31_clock_ready_boot_host.cpp`） | **rc=0** |
| mutation | 同上脚本内 | **rc=0**，`mutations killed 20/20` |
| 反伪造门（新增 `clock-ready-write`，并把 `ready-mask-write` 改成"只有登记 owner 能报自己的位"） | `python3 scripts/yudi-gpu/check-stage31-no-forgery.py`、`test-stage31-no-forgery.py` | **rc=0**，13 规则 / 178 文件；43 用例 OK（2026-12-21 复核计数） |
| arm64 | 同上脚本内 | **PASS**（arm64 Mach-O、无可写段、9 个只读导出、0 个 import） |
| stage31 wiring + 最小链接 | `CC=... CXX=... bash scripts/yudi-gpu/run-stage31-wiring-tests.sh` | **rc=0**，archive 已列新模块与头哈希 |
| board archive | `bash scripts/yudi-gpu/run-board-archive-tests.sh` | **rc=0** |
| CX 只读/使能套件 | `bash scripts/yudi-gpu/run-cx-read-tests.sh` | **rc=0**（回归） |
| 证据一致性 | `python3 scripts/yudi-gpu/check-evidence-consistency.py` | **rc=0** |
| boot-arg 预算 | `python3 scripts/check-yudi.py` | 957/1000 B，余 43 B，54 switches；余量门槛是常设 ≥40 B（2026-12-20 由 50 B 调整）。switch 数比此前 +1 来自同日记录的 `yudi-gmu31-clock-write=0` 一次性例外；本模块自身不新增参数 |
| 真实内核构建 / 刷写 / 上机 | — | **本分支 NOT_RUN**：本文件所在分支未构建镜像、未刷写、未上机；本板真机观测见 §8 的 session A532DE72，该会话已记入 `porting.toml` 的 A532DE72 条目（`artifact_committed = false`、`artifact_pending = false`、`artifact_sha256 = 0cb3b0f5…ff72`；artifact blob 在维护者本地，仓内无法复核），不由本分支产出 |

mutation 覆盖任务要求的三类：`M01`（只要有一条真就上报）、`M04`（HUB 少判 divider）、
`M02`（UNKNOWN 当 TRUE）、`M03`/`M05`/`M06`（掩码丢 bit20、用 bit0 代替 bit31、忽略
ROOT_OFF），另有读失败、重复尝试、非板级窗口、越界、上报门本身、reject 未消耗尝试、
开关取值过宽、切片不做边界检查，以及 `M16`（GCC 窗口缺失当已证实）、
`M17`（接受非板级 GCC 窗口）、`M18`（用 bit15 代替 bit16 判定），还有随条件 2 收窄新增的
`M19`（回退成 bit15∧bit16 双条件）、`M20`（接受任一 GPU GPLL0 分支请求），共 20 条。

## 7. 未闭合风险

1. **本板仍不会上报**：条件 6 结构性 `UNKNOWN`（需要一次经授权的测量写）。条件 1、2 现在
   有真实读数，但它们分别只证明"GPLL0 已锁定"和"div 父源分支（bit16）请求已发出"，不证明速率；
   `BRANCH_HALT_DELAY` 没有 ready 位，所以"请求置位"不等于"时钟在跑"。bit15 只作诊断，其
   `note=main-branch-not-requested` 不参与判定。
2. 本模块只在 `yudi-gmu31-cx-read=1|2` 的实验路径里读这两个窗口，因此不改变默认 boot 的
   MMIO 行为；但在这条实验路径上，"CX 关闭时 GPUCC/GCC 是否可读"仍未证实：读失败会落成
   `UNKNOWN/read-failed` 且不上报，总线级挂死无法在本层处理。日志里看到 `read-failed`
   应视为"可读性未确认"，不是"时钟不工作"。
3. GCC 窗口的基址/大小取自 `scripts/YudiGpuClockProbe.cpp:97-98` 的既有板级常量，并在
   session `AEAFB9F6`/`82B092FA` 的真机只读路径上实际使用；stock `single.dtb` 只是旁证。
   本仓没有该 dtb 的哈希或节点转储附件，若后续换机型或换固件，基址/大小必须重新取证。
   窗口二元组不符时本模块记 `non-board-window` 并零读，不会去猜另一个基址。
4. `0x81004` / `0x81010` 的"开/关"位含义在 yudi 上未证实，只打印数值；不要从这两个值反推
   AHB/MEMNOC 分支状态。
5. `CLK_OFF==0` 只证明"该时钟没被关掉"，不代表频率正确；实现里没有任何一处把解码值当成
   实测频点。
6. `0x31430` 只读 divider 非零是"有效"的必要条件，不是充分条件（stage12 曾看到 150 MHz
   行已编程而 tap 仍在 CXO）。
7. 被拒的窗口会消耗每 boot 唯一一次尝试（用例已断言），所以一次错误的窗口解析不会在同一次
   启动里被后续调用"重试修正"。
8. **`value=` 的语义**：它只列**已成功读取**的值，按读取顺序排列。多寄存器条件中途读失败时，
   列出的个数会少于该条件 `reg=` 里的偏移个数——缺失项看 `reason=read-failed`，不要按位置
   把 `value=` 的第 n 项对到 `reg=` 的第 n 个偏移上。`reg=` 是条件声明的完整偏移集，
   两者数量不必相等。
9. 本文件不改 `porting.toml` 的状态、完成度或证据等级；`porting.toml` 只补一条 findings，
   说明本模块已存在且恒不上报。

## 8. 真机观测 A532DE72

2026-12-20 的 session `A532DE72-05D0-4A5E-A172-4DC630777F28` 是只读 clock-ready
快照的第一次真机读取（`yudi-gmu31-cx-read=2`，`yudi-gmu31-xnu=1`）。本节只抄录
这次启动的 `kmsg-early.txt` 行，并把"读到了什么"和"不能推出什么"分开写。该条目的 artifact
未入库（见文首口径），本节只依赖 `porting.toml` 里的文本，不提供可点击的日志附件。

### 8.1 日志抄录（493–499、500/502/513 为逐字；492 行为行号占位）

本节抄录的严格程度分两类：`kmsg-early.txt` 行 493–499 的正文按 `porting.toml` 的
A532DE72 条目逐字抄录，500/502/513 保留了时间戳；行 492 是窗口行，条目只记录行号、
未逐字收录该行正文，所以下面的代码块对它只留占位，**492 行不是逐字抄录**，也不应
被当成与 493–499 同源的逐字文本。492 行是模块固定格式串，窗口值取自板级常量
0x03d68000+0x37000。492–499 行首的原始时间戳前缀同样未在条目中保存，因此不补造
时间。这次快照的读取时刻是 **84.677489 s**。

```text
492  （条目仅记录行号；窗口行正文未逐字收录）
493  yudi-gmu31: clk-ready: cond=1 name=gpll0-lock state=true reason=none reg=gcc+0x00000000 value=0xe0000005
494  yudi-gmu31: clk-ready: cond=2 name=gcc-gpll0-div state=false reason=mismatch reg=gcc+0x00062000/0x00081004/0x00081010 value=0x00e0257f,0x00000001,0x00000001
495  yudi-gmu31: clk-ready: cond=3 name=gmu-rcg state=false reason=mismatch reg=win+0x00031318/0x0003131c value=0x80000000,0x00000000
496  yudi-gmu31: clk-ready: cond=4 name=hub-rcg state=false reason=mismatch reg=win+0x000313ec/0x000313f0/0x00031430 value=0x00000000,0x00000000,0x00000000
497  yudi-gmu31: clk-ready: cond=5 name=branches state=false reason=mismatch reg=win+0x0003111c/0x0003113c/0x00031144/0x00031148 value=0x80002221,0x80000001,0x80000001,0x00000000
498  yudi-gmu31: clk-ready: cond=6 name=measured-tap state=unknown reason=write-required reg=none value=UNREAD
499  yudi-gmu31: clk-ready: ready=0 report=0 true=0x01 false=0x1e unknown=0x20
```

行 494 由条件 2 收窄**之前**的构建打印，因此没有 `note=main-branch-not-requested`。同一读数在
现行构建下只会在行 494 末尾多出该 note（条件 2 已判 `false` 且 bit15=0；该 note 只在 TRUE/FALSE
时追加，`UNKNOWN`/`read-failed` 不追加），`state`/`reason` 仍为 `false`/`mismatch`
（bit16=0）；这是日志格式差异，不是新的读数，也不改变本节任何结论。

同一 boot 的上下文行：

```text
500  [   85.115240]: yudi-gmu31: platform owner-not-ready core=ok missing=0x3f00 ready=0x0 prepared=0
502  [   85.328166]: yudi-gmu31: cx-enable: window=0x03d68000 gdscr_before=0x0022f001 write=0x00228000 readback=0xf8228000 hw_ctrl_final=0x80001fe0 polls=1 enabled
513  [   85.824226]: yudi-gmu31: stage31 rc=-3 retained=1 stage32=unwired
```

### 8.2 七行值表

| 行 | `cond` | `name` | `state` | `reason` | 关键值 | 判读 |
| --- | --- | --- | --- | --- | --- | --- |
| 493 | 1 | `gpll0-lock` | `true` | `none` | `gcc+0x0=0xe0000005` | bit31 LOCK=1；只证 GPLL0 已锁定，不是频点 |
| 494 | 2 | `gcc-gpll0-div` | `false` | `mismatch` | `0x00e0257f,0x00000001,0x00000001` | bit16=0 → div 父源请求不在，按现行单条件判 `false`；bit15 也只作诊断（条件 2 已判 FALSE 且 bit15=0，现行构建会在该行末追加 `note=main-branch-not-requested`） |
| 495 | 3 | `gmu-rcg` | `false` | `mismatch` | cmd=`0x80000000`、cfg=`0x00000000` | `CLK_OFF`(bit31)=1，cfg=0，RCG 未配置 |
| 496 | 4 | `hub-rcg` | `false` | `mismatch` | cmd/cfg/div=`0,0,0` | cfg=0，divider=0，HUB 行未配置 |
| 497 | 5 | `branches` | `false` | `mismatch` | `0x80002221,0x80000001,0x80000001,0x00000000` | 前三条分支 CBCR 的 bit31=1（仍 `CLK_OFF`），第四条为 0 |
| 498 | 6 | `measured-tap` | `unknown` | `write-required` | `UNREAD` | 结构性不可判定，观测手段本身是写 |
| 499 | — | 汇总 | — | — | `ready=0 report=0 true=0x01 false=0x1e unknown=0x20` | 只有条件 1 为真；六条未全真，`yudi_gmu31_ready_report()` 未被调用 |

由 495–497 可直接得出：**RCG cfg 均为 0、三条分支 bit31=1，时钟树未配置**。这里的
"未配置"是寄存器快照事实，不是"时钟不工作"的推断。

### 8.3 时间关系与 CX collapse 的来源

- 只读快照读取于 **84.677489 s**；同一 boot 的 cx-enable store 在 **85.328166 s**
  （行 502），两者间隔 **0.650677 s**。
- 行 502 的 `gdscr_before=0x0022f001` 是写前读到值：bit0 `SW_COLLAPSE`=1、bits[15:12]
  `CLK_DIS_WAIT`=0xf、bit31 `PWR_ON`=0。**"CX 处于 collapse"是由这个随后写前的
  `gdscr_before` 推得，不是 84.677489 s 的同一行直读**——492–499 这组行根本不打印
  collapse 或 power 位。
- 两行之间只打印 platform 与 diag 状态行，**期间无 GPUCC 写**；这次 boot 唯一的
  GPUCC 写路径是受 `yudi-gmu31-cx-read=2` 门控的 cx-enable 块，它只打印一次。这是
  "日志中没有写"的缺席证据，不是"硬件上不可能有写"的证明。

### 8.4 不能推出什么

这组行只证明这 13 个偏移在 84.677489 s 可读、且读到了上述值；它**不证频率、
不证 clock-ready、不证 CM3 释放、不证 FW_INIT_RESULT、不证 HFI INIT/ACK**，也不
涉及 SMMU、ICC/DDR、ZAP/CP、fence 或 Metal。`ready=0 report=0` 表示
"六条全真才上报"的门没有被调用，`prepared`/`ready_mask`/`missing` 与三个
eligibility、`release_ready()` 都保持原值（0）。`state=true` 只覆盖条件 1 的
LOCK 位，不能扩大成"时钟就绪"。
