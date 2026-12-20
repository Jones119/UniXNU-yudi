# stage31 CLOCK owner ready 生产者（只读上报，不打开时钟）

基线：`main @ 29f5d3d8afbd955f574bad867ab4292b5c086110`（tree
`1fcae1fbc4a866603d51e7c4e2808dd04889bca5`）。工作分支 `s2/stage31-clock-ready`。
本文件说明设备侧只会新增一组只读日志行：**没有时钟使能、没有新 MMIO 窗口、没有新
boot-arg、没有刷写、没有上机**。

## 1. 边界

| 项 | 本模块 |
| --- | --- |
| 接口 | 只有 window 相对的 `read32` 回调；没有 write 也没有 delay 回调，所以"需要等待"的序列无法表达 |
| 窗口 | 只有已解析的板级 GMU 窗口 `0x03d68000+0x37000`；不新增 GCC 或其他窗口 |
| 映射 | glue 用 `kIOMapReadOnly`；核心无可写全局状态 |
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
| 1 | `gpll0-parent` | GCC `0x0` MODE、`0x10` L、`0x14` ALPHA、`0x62018` vote、`0x62000` bit15 | MODE bit31 locked、L/ALPHA 非零、vote bit0 置位、解码父频点属 600 MHz 名义链 | — | `no-gcc-window` |
| 2 | `gcc-gpll0-div` | GCC `0x62000` | bit16（GPLL0_OUT_MAIN_DIV 请求）置位，且 bit15 与 AXI/MEMNOC/SNOC 请求未被破坏 | — | `no-gcc-window` |
| 3 | `gmu-rcg` | `win+0x31318` CMD、`+0x3131c` CFG | `CMD.UPDATE==0`、`CMD.ROOT_OFF==0`、`CFG[0x10371f]==0x100602`（src_sel 6、pre_div_raw 2、HW_CLK_CTRL） | `mismatch` | `read-failed` / `not-run` |
| 4 | `hub-rcg` | `win+0x313ec`、`+0x313f0`、`+0x31430` | 同 #3 且 `CFG[0x10371f]==0x100603`（pre_div_raw 3），并且只读 divider `0x31430 != 0` | `mismatch` | `read-failed` / `not-run` |
| 5 | `branches` | `win+0x3111c`、`+0x3113c`、`+0x31144`、`+0x31148`（GPUCC `0x911c/0x913c/0x9144/0x9148`） | 四个 in-bulk CBCR 的 `CLK_OFF`(bit31) 全部清零 | `mismatch` | `read-failed` / `not-run` |
| 6 | `measured-tap` | 无（需要写 debug mux/计数器） | 实测频点等于目标 | — | `write-required` |

条件 1、2、6 在本板上**结构性不可判定**：1、2 的寄存器在 GCC，本模块只有一个窗口；
6 的观测手段本身是写。因此它们恒为 `UNKNOWN`，且日志里带原因，不会用 `0` 冒充。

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
- **当前预期：`ready=0`。** 条件 1、2、6 恒为 `UNKNOWN`，所以本板不会上报；生产者存在的
  意义是把"缺什么"写进日志，并把上报门做成可测试的代码而不是口头约定。
- 若将来 GCC 窗口与测量都闭合、六条全真，注册表会多一位。stage5 的 `ready_missing` 与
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
boot-arg，预算不变。窗口沿用解析结果，不做第二次树遍历。

## 5. 日志格式

```text
yudi-gmu31: clk-ready: window=0x03d68000+0x00037000
yudi-gmu31: clk-ready: cond=1 name=gpll0-parent state=unknown reason=no-gcc-window reg=gcc+... value=UNREAD
yudi-gmu31: clk-ready: cond=3 name=gmu-rcg state=false reason=mismatch reg=win+0x00031318/0x0003131c value=0x00000000,0x00000000
...
yudi-gmu31: clk-ready: cond=6 name=measured-tap state=unknown reason=write-required reg=none value=UNREAD
yudi-gmu31: clk-ready: ready=0 report=0 true=0x00 false=0x04 unknown=0x3b
```

未读到的值恒为 `UNREAD`。窗口不是板级 GMU 窗口时只打一行
`window=... rejected expected=0x03d68000+0x00037000` 再加汇总行，零读、零映射。

## 6. 验证（host/离线）

| 项 | 命令 | 结果 |
| --- | --- | --- |
| 核心用例（19 个，含九个偏移用字面值钉死与 `0x28000+0x913c==0x3113c` 换算断言） | `CC="python3 -m ziglang cc" bash scripts/yudi-gpu/run-clock-ready-tests.sh` | **rc=0**，`UBSan` |
| glue 场景（12 个：门禁关闭、无窗口、null ctx、reject、一次性、不上报） | 同上脚本内（`test_yudi_gmu31_clock_ready_boot_host.cpp`） | **rc=0** |
| mutation | 同上脚本内 | **rc=0**，`mutations killed 15/15` |
| 反伪造门（新增 `clock-ready-write`，并把 `ready-mask-write` 改成"只有登记 owner 能报自己的位"） | `python3 scripts/yudi-gpu/check-stage31-no-forgery.py`、`test-stage31-no-forgery.py` | **rc=0**，9 规则 / 172 文件；33 用例 OK |
| arm64 | 同上脚本内 | **PASS**（arm64 Mach-O、无可写段、8 个只读导出、0 个 import） |
| stage31 wiring + 最小链接 | `CC=... CXX=... bash scripts/yudi-gpu/run-stage31-wiring-tests.sh` | **rc=0**，archive 已列新模块与头哈希 |
| board archive | `bash scripts/yudi-gpu/run-board-archive-tests.sh` | **rc=0** |
| CX 只读/使能套件 | `bash scripts/yudi-gpu/run-cx-read-tests.sh` | **rc=0**（回归） |
| 证据一致性 | `python3 scripts/yudi-gpu/check-evidence-consistency.py` | **rc=0** |
| boot-arg 预算 | `python3 scripts/check-yudi.py` | 932/1000 B，余 68 B，53 项（未增） |
| 真实内核构建 / 刷写 / 上机 | — | **NOT_RUN**：本轮未构建镜像、未接触设备 |

mutation 覆盖任务要求的三类：`M01`（只要有一条真就上报）、`M04`（HUB 少判 divider）、
`M02`（UNKNOWN 当 TRUE）、`M03`/`M05`/`M06`（掩码丢 bit20、用 bit0 代替 bit31、忽略
ROOT_OFF），另有读失败、重复尝试、非板级窗口、越界、上报门本身、reject 未消耗尝试、
开关取值过宽、切片不做边界检查，共 15 条。

## 7. 未闭合风险

1. **本板不会上报**：条件 1、2、6 结构性 `UNKNOWN`。要闭合需要 GCC 窗口（1、2）与一次
   经授权的测量写（6）；两者都不在本任务范围。
2. 本模块只在 `yudi-gmu31-cx-read=1|2` 的实验路径里读 GMU 窗口，因此不改变默认 boot 的
   MMIO 行为；但在这条实验路径上，"CX 关闭时 GPUCC 是否可读"仍未证实：读失败会落成
   `UNKNOWN/read-failed` 且不上报，总线级挂死无法在本层处理。日志里看到 `read-failed`
   应视为"可读性未确认"，不是"时钟不工作"。
3. `CLK_OFF==0` 只证明"该时钟没被关掉"，不代表频率正确；实现里没有任何一处把解码值当成
   实测频点。
4. `0x31430` 只读 divider 非零是"有效"的必要条件，不是充分条件（stage12 曾看到 150 MHz
   行已编程而 tap 仍在 CXO）。
5. 被拒的窗口会消耗每 boot 唯一一次尝试（用例已断言），所以一次错误的窗口解析不会在同一次
   启动里被后续调用"重试修正"。
6. 本文件不改 `porting.toml`：没有新的真机证据、没有状态/完成度变化。
