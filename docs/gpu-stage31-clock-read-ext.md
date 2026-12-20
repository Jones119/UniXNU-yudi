# stage31 时钟只读扩展观测（三次采样，不上报）

基线：`main @ 8437fa2e29d1a98e496f57f27a597742ae9ef791`。工作分支
`s2/stage31-clock-read-ext`。本文件只描述新增的只读观测模块；它**不改变**
[docs/gpu-stage31-clock-ready.md](gpu-stage31-clock-ready.md) 记录的任何判定、
偏移或单次读数，也不改动 `yudi_gmu31_cx_read.*` 与 `yudi_gmu31_cx_enable.*`。

## 1. 边界

| 项 | 本模块 |
| --- | --- |
| 接口 | 只有 window 相对的 `read32` 回调；没有 write、没有 delay，所以任何"写入 + 等待"序列都无法表达 |
| 窗口 | 两个且都是板级常量：已解析的 GMU 窗口 `0x03d68000+0x37000`，以及 GCC `0x00100000+0x1f4200`；不打开第三个窗口 |
| 映射 | 两个映射都用 `kIOMapReadOnly`；核心无可写全局状态 |
| 门禁 | 沿用现有实验开关 `yudi-gmu31-cx-read=1|2`；默认 boot 零映射、零读 |
| 次数 | 每 boot 一次；失败保留，不重试；窗口被拒也算用过这一次（`ERR_REPEAT`） |
| 上报 | **没有上报路径**：不调用 `yudi_gmu31_ready_report()`，不改 `ready_mask`、`prepared`、`missing`、三个 eligibility 或 `release_ready()` |
| boot-arg | 不新增；当前预算 957/1000 B、43 B free、54 switches（撰写时为 932/68/53；2026-12-20 起 board 默认含 `yudi-gmu31-clock-write=0`，余量门槛为常设 ≥40 B） |
| 未改动 | `yudi_gmu31_clock_ready.*`（13 个偏移仍各读一次）、`board.toml`、`unixnu.lock`、DTS |

文件：[yudi_gmu31_clk_read_ext.h](../scripts/yudi-gpu/yudi_gmu31_clk_read_ext.h)、
[yudi_gmu31_clk_read_ext.c](../scripts/yudi-gpu/yudi_gmu31_clk_read_ext.c)、
[yudi_gmu31_clk_read_ext_xnu.cpp](../scripts/yudi-gpu/yudi_gmu31_clk_read_ext_xnu.cpp)。

## 2. 观测项

每项连续读 3 次，日志按 `s0/s1/s2` 打印三个值。

| # | 名称 | 窗口相对偏移 | 绝对地址 | 说明 | 证据等级 |
| --- | --- | --- | --- | --- | --- |
| 1 | `gx-gdscr` | `win+0x0003105c` | `0x03d9905c` | GPUCC `0x905c`，GX 域 GDSCR。只读观测；GX 使能序列属于 GX owner，不在本模块 | E1 偏移换算（GPUCC + `0x28000`）+ 仓内既有矩阵记录 |
| 2 | `cx-hw-ctrl` | `win+0x0003153c` | `0x03d9953c` | GPUCC `0x953c`，CX 域 HW_CTRL。stock FDT 的 `hw-ctrl-addr` 记录为 `0x3d9953c`，与本行绝对地址一致。只读，从不写 | E1 偏移换算 + E2 已归档真机读数（session `21E2EAF3`/`50663525` 读过该寄存器） |
| 3 | `gcc-gpll0-branch` | `gcc+0x00062000` | `0x00162000` | GCC GPU GPLL0 两个父源分支请求字。只采样，不判位；请求置位不等于时钟在跑（`BRANCH_HALT_DELAY` 无 ready 位） | E1 既有板级常量 + 仓内时钟矩阵 |

三项都是**纯观测**：`gx-gdscr` 的数值不证明 GX 已上电，`cx-hw-ctrl` 的数值不证明
CX 已使能或频率正确，`gcc-gpll0-branch` 的数值不证明 GPLL0 正在输出。

## 3. 判定语义

每次采样后，每一项落成四种标记之一：

| 标记 | 条件 |
| --- | --- |
| `stable` | 三次读全部成功且三个值相等。**稳定 0（`0x00000000`）也是 `stable`**，不会被写成 `unread` 或读失败 |
| `changing` | 三次读全部成功但三个值不全相等 |
| `read-failed` | 任一次 `read32` 回调失败；该样本及其后的样本不读、打印 `UNREAD`，**绝不填 0** |
| `unread` | 该项完全没有采样：GCC 窗口缺失（`no-gcc-window`）或不是板级二元组（`non-board-window`）；窗口被整体拒绝时为 `window-rejected` |

`unread` 不是第四种"采样结果"，而是"没读到"的显式记录，刻意与 `stable 0` 区分。
单项读失败不阻断其它两项：三项是彼此独立的观测。

窗口层面：

- GMU 窗口不是 `0x03d68000+0x37000`：零读拒绝，只打一行 `window=... rejected expected=...`
  加汇总行，**零映射**（GCC 也不映射），并消耗本次 boot 的唯一尝试。
- GMU 窗口连偏移都容不下（未对齐或越界）：`ERR_WINDOW`，零读、零映射，且**不消耗**尝试。
- GCC 回调缺失或 tuple 不是板级二元组：只影响第 3 项（`unread` + 原因），GCC 侧零读，
  第 1、2 项照常采样。

## 4. 日志格式

```text
yudi-gmu31: clk-read-ext: window=0x03d68000+0x00037000 gcc=0x00100000+0x001f4200
yudi-gmu31: clk-read-ext: item=1 name=gx-gdscr reg=win+0x0003105c s0=0xdead0001 s1=0xdead0001 s2=0xdead0001 state=stable reason=none
yudi-gmu31: clk-read-ext: item=2 name=cx-hw-ctrl reg=win+0x0003153c s0=0xc0de0002 s1=0xc0de0002 s2=0xc0de0002 state=stable reason=none
yudi-gmu31: clk-read-ext: item=3 name=gcc-gpll0-branch reg=gcc+0x00062000 s0=0xf00d0003 s1=0xf00d0003 s2=0xf00d0003 state=stable reason=none
yudi-gmu31: clk-read-ext: items=3 reads=9 stable=0x7 changing=0x0 read-failed=0x0 unread=0x0
```

上面是**按格式拼出的示意行，不是任何一次真机输出**；三个采样值
`0xdead0001`/`0xc0de0002`/`0xf00d0003` 是刻意虚构的占位值，不对应任何真机读数，
也不复用本板已归档的真机值（已归档真机值不在此列出；与示意块同类的对照占位值
`0xdead0004`/`0xc0de0005`/`0xf00d0006` 同样不是真机观测）。`reads=9` 是
3 项 × 3 次；GCC 映射被拒时为 `reads=6`、`gcc=none`、第 3 项 `state=unread`。
窗口被拒时只有两行：

```text
yudi-gmu31: clk-read-ext: window=0x03d70000+0x00037000 rejected expected=0x03d68000+0x00037000
yudi-gmu31: clk-read-ext: items=3 reads=0 stable=0x0 changing=0x0 read-failed=0x0 unread=0x7
```

格式化器在打印前会按样本重新推导每个标记，并核对记录是否自洽（先逐项、再汇总）：
`stable` 必须恰好三次采样且三值相等，`changing` 必须三次采样且不全相等，
`read-failed` 必须少于三次采样、原因必须是 `read-failed`，`unread` 必须零次采样、
原因必须是三种"没读到"之一；任一项 `read_len` 不得超过 3；汇总的 `reads=` 必须等于
各项 `read_len` 之和；`outcome` 必须与掩码一致（`sampled` 不允许出现读失败，
`read-fail` 至少有一项读失败，`window-rejected` 要求零读且三项原因都是
`window-rejected`）；第 3 项 `unread` 时原因必须与 `gcc_present` 匹配。违反这些检查
（例如被改写成"变化当稳定"或"读失败当 0"的记录）会返回 `ERR_INPUT` 并把目标缓冲清零，
不会打出一份看起来合理的日志。

检查范围**仅限上述各项**：`reason` 除这些情形外不按项限定（它只被限定在已知取值内，
例如一个 `stable` 项带着 `no-gcc-window` 仍会原样打印），也没有"第 3 项被采样则
`gcc_present` 必为 1"这类跨项交叉约束。这类跨项组合在生产路径不会出现——
`probe_once` 总是用同一份采样结果同时写 `state`、`reason`、`read_len` 和 `gcc_present`——
所以格式化器不额外保证它们；本文按实现的现有范围描述，不为对齐文档去扩大校验。

## 5. 接线

在 [yudi_gmu31_platform_xnu.cpp](../scripts/yudi-gpu/yudi_gmu31_platform_xnu.cpp) 的
`resolve_status()` 内，紧跟 `yudi_gmu31_clock_ready_boot()` 之后调用
`yudi_gmu31_clk_read_ext_boot(record.core.gmu_base, record.core.gmu_size, window_valid)`。
glue 第一件事是查 `PE_parse_boot_argn("yudi-gmu31-cx-read")`：缺失、`0`、`3`、负数或
非数字都直接返回，不映射、不读、不打日志。因此默认 boot 的 MMIO 行为不变，也没有新增
boot-arg。GPUCC 窗口沿用解析结果，不做第二次树遍历；GCC 窗口用板级常量单独映射一次
`kIOMapReadOnly`，映射被拒时只影响第 3 项。

## 6. 验证（host/离线）

| 项 | 命令 | 结果 |
| --- | --- | --- |
| 新套件（15 core + 14 glue + mutation + 反伪造门 + arm64） | `CC="python3 -m ziglang cc" bash scripts/yudi-gpu/run-clk-read-ext-tests.sh` | **rc=0**，`UBSan`，`mutations killed 18/18`，arm64 **PASS**（无可写段、7 个只读导出、0 import） |
| core 用例 | 同上（`test_yudi_gmu31_clk_read_ext.c`） | 稳定 / 稳定 0 / 变化 / 首样本失败 / 后样本失败 / GCC 缺失 / GCC 非板级 / GCC 读失败 / 窗口拒绝 / 偏移越界 / 一次性 / 拒绝消耗尝试 / 格式化器守护 / 门禁 / 元数据与 9 个偏移字面值，共 **15** 个 |
| mutation | 同上（`mutate-yudi-clk-read-ext.py`） | **18/18 killed**，含任务要求的三类："变化当稳定"（M01）、"读失败当 0"（M02）、"越界仍读"（M03），以及窗口接受、重复尝试、门禁过宽、GCC 缺失当稳定、采样数不足、读计数、`UNREAD` 当 0、格式化器一致性等 |
| 反伪造门 | `python3 scripts/yudi-gpu/check-stage31-no-forgery.py`、`test-stage31-no-forgery.py` | **rc=0**，13 规则 / 178 文件；43 用例 OK（当时新增 2 例：扩展内 write 调用、扩展映射非 `kIOMapReadOnly`；2026-12-21 复核计数） |
| 时钟就绪回归 | `CC=... bash scripts/yudi-gpu/run-clock-ready-tests.sh` | **rc=0**（25 core / 13 glue / 20 mutations / arm64；2026-12-21 复核） |
| stage31 wiring + 最小链接 | `CC=... CXX=... bash scripts/yudi-gpu/run-stage31-wiring-tests.sh` | **rc=0**，diag/link 清单已含新模块 |
| board archive | `CC=... CXX=... bash scripts/yudi-gpu/run-board-archive-tests.sh` | **rc=0**（irq host 链接清单含新模块） |
| 证据一致性 | `python3 scripts/yudi-gpu/check-evidence-consistency.py` | **rc=0** |
| boot-arg 预算 | `python3 scripts/check-yudi.py` | 957/1000 B，余 43 B，54 switches（撰写时为 932/68/53；常设余量门槛 ≥40 B，2026-12-20 由 50 B 调整）。该脚本 rc=1 是 main 上同样存在的本地 stock/seed/DTB/trust 输入缺失，与本次改动无关（已用 `8437fa2` 工作树对照） |
| 真实内核构建 / 刷写 / 上机 | — | **NOT_RUN**：本轮未构建镜像、未接触设备 |

## 7. 未闭合风险

1. **没有任何真机值**：本文件与代码不包含真机读数，`stable`/`changing`/`read-failed`
   只是代码的判定语义，不是观测结果。
2. `read-failed` 表示"可读性未确认"，不是"时钟不工作"；总线级挂死无法在本层处理。
3. `stable` 只说明该地址在三次连续读之间没有变化，不说明它处于目标状态。`gx-gdscr`
   的稳定值不等于 GX 已上电，`cx-hw-ctrl` 的稳定值不等于 CX 已使能，GCC 分支字稳定
   也不等于 GPLL0 正在输出。
4. 两次读之间的间隔由调用路径决定，没有 delay 回调，也没有时间戳；`changing` 只能
   说明"三次读之间发生了变化"，不能给出变化速率或因果。
5. 被拒的窗口会消耗本次 boot 的唯一尝试（用例已断言），所以一次错误的窗口解析不会在
   同一次启动里被后续调用"重试修正"。
6. 本模块与 `docs/gpu-stage31-clock-ready.md` 的 13 个单次读数在同一 boot、同一条
   `yudi-gmu31-cx-read=1|2` 路径上先后运行；两者的读互不替代，日志前缀也不同
   （`clk-ready:` 与 `clk-read-ext:`），不要交叉比对数值。
7. GCC 窗口基址/大小沿用既有板级常量与真机只读路径的证据（见
   [docs/gpu-stage31-clock-ready.md](gpu-stage31-clock-ready.md) §2.1）；换机型或换固件
   必须重新取证。
8. 本模块不写 `porting.toml` 的状态、完成度或证据等级；该记录只补一条 `source`
   证据说明本模块已存在。
