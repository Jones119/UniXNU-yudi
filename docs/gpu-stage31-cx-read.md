# stage31 CX 只读回读候选（yudi-gmu31-cx-read）

本文件记录一个**只读**候选：在 GPU CX 已上电时，通过已解析的 GMU 窗口读一次
GPUCC 的 CX/GMU/HUB/XO 时钟寄存器，回答两个问题：

1. 这些寄存器在 CX 上电时是否**可读**（总线是否响应、是否返回稳定值）；
2. 读到的**原始值**是否与平台已经声明/记录的名义行一致（便于人工判读）。

它不回答“时钟是否已按目标频率工作”，也不构成任何 ready 证据。本轮全部为
host/离线验证，真机尚未执行（见第 8 节 NOT_RUN）。

## 1. 范围与红线

| 项 | 本候选 |
| --- | --- |
| 读/写 | 仅 `read32`；无写回调、无写调用、无 store |
| 映射 | `kIOMapAnywhere \| kIOMapInhibitCache \| kIOMapReadOnly` |
| 次数 | 每 boot 至多一次；失败/成功都消费掉这一次，不重试 |
| 开关 | boot-arg `yudi-gmu31-cx-read=1`，严格等于 1，**默认关闭**；取值 `2` 属于独立的可写使能候选 [gpu-stage31-cx-enable.md](gpu-stage31-cx-enable.md)，本文件只描述取值 `1` 的只读路径 |
| 窗口 | 只使用平台解析得到的 GMU 窗口，并要求它等于 `yudi_gmu_platform.h` 的板级窗口 `0x03d68000 + 0x37000`；不新增板级常量 |
| 不改 | `prepared`、`ready_mask`、三个 eligibility、`release_ready`、`platform_prepared()` |
| 不做 | CX vote、GDSCR 写、时钟使能、CM3 释放、HFI、SMMU、RSC/TCS、DDR、AOP |
| 日志通道 | 既有 `yudi-gmu31:` 前缀；失败静默，不改变任何返回码 |

代码位置：

- 只读核心：[yudi_gmu31_cx_read.h](../scripts/yudi-gpu/yudi_gmu31_cx_read.h)、
  [yudi_gmu31_cx_read.c](../scripts/yudi-gpu/yudi_gmu31_cx_read.c)
- XNU glue：[yudi_gmu31_cx_read_xnu.cpp](../scripts/yudi-gpu/yudi_gmu31_cx_read_xnu.cpp)
- 调用点：`yudi_gmu31_platform_xnu.cpp` 的 `resolve_status()`（既有平台解析点，
  与 `diag` 行同一处；不新增入口、不改 `platform_prepared()`）
- 可写使能候选（boot-arg 取值 `2`，另一个模块，本文件的只读红线不变）：
  [gpu-stage31-cx-enable.md](gpu-stage31-cx-enable.md)

## 2. 必须先说明的偏移差异（0x9108 vs 0x31108）

任务文本写“GDSCR 用 GMU 窗口相对偏移 `0x9108`”，同时又把 `0x31108` 列为第 10 项。
这两个不是同一个地址：

- `0x9108` 是 **GPUCC 相对**偏移（[gpu-acceleration-plan.md](gpu-acceleration-plan.md)
  写的是 `cc+0x9108`，[gpu-stage31-owner-readonly.md](gpu-stage31-owner-readonly.md) §6.3
  写的是 GMU 窗口 `+0x31108`）；
- GMU 窗口 `0x03d68000 + 0x9108 = 0x03d71108`，仓库内没有任何证据命名这个地址；
- GMU 窗口 `0x03d68000 + 0x31108 = 0x03d99108 = GPUCC + 0x9108`，才是 CX GDSCR。

因此本候选的**闸门读与第 10 项都使用 `+0x31108`**，不读 `0x03d71108`。
差异已写入头文件注释，等待用户确认；若确认任务本意是 `0x9108`（即另一个寄存器），
必须另有地址证据后再改，不得直接按字面读取。

## 3. 寄存器表

全部为 GMU 窗口相对偏移，顺序即日志顺序；第 10 项与闸门读是同一寄存器，
故意重复一次以便对比“闸门读”和“快照读”是否一致。

| # | 偏移 | 名称 | 用途 | 平台已记录的名义值/期望（仅作判读参考，不是本候选的断言） |
| --- | --- | --- | --- | --- |
| 闸门 | `+0x31108` | `cx_gdscr` | CX GDSC 状态；bit31 作为“已上电”闸门 | 活跃期历史读数 `f822f000`（bit31=1）；collapse 后 `0022f001`（bit31=0） |
| 1 | `+0x31318` | `gmu_rcg_cmd` | GMU RCG 命令字（`cmd_rcgr`） | 空闲 `0`；stage16 编 200 MHz 行后非 0 |
| 2 | `+0x3131c` | `gmu_rcg_cfg` | GMU RCG 配置字（src_sel/div） | 空闲 `0`；200 MHz 行 `pre_div_raw=2`、`src=6` |
| 3 | `+0x313ec` | `hub_rcg_cmd` | HUB RCG 命令字 | 空闲 `0`；150 MHz 行后 `00100603`（文档写法） |
| 4 | `+0x313f0` | `hub_rcg_cfg` | HUB RCG 配置字 | 空闲 `0`；150 MHz 行 `pre_div_raw=3`、`src=6` |
| 5 | `+0x31010` | `xo_rcg_cmd` | XO RCG 命令字 | 空闲 `0` |
| 6 | `+0x31014` | `xo_rcg_cfg` | XO RCG 配置字 | 空闲 `0`；XO-only 行 `raw 1, src 0` |
| 7 | `+0x3111c` | `ahb_cbcr` | `gpu_cc_ahb_clk` 分支控制 | 空闲 `0`；写 bit0 被拒后仍 0，`CLK_OFF(bit31)=0` |
| 8 | `+0x31150` | `memnoc_gfx_cbcr` | `gpu_cc_memnoc_gfx` 分支 | stage13 记录 `00004220`（bit31=0） |
| 9 | `+0x31430` | `hub_ahb_div` | HUB AHB 只读分频器 | 恒 `0`（只读/bypass） |
| 10 | `+0x31108` | `cx_gdscr` | 与闸门读同一个寄存器 | 应与闸门读完全相同 |

命名以 [check-yudi-gpu-clock-sequence.py](../scripts/check-yudi-gpu-clock-sequence.py)
的 RCG 表（`cmd` 在低偏移、`cfg` 在高偏移）和
[YudiGpuClockProbe.cpp](../scripts/YudiGpuClockProbe.cpp) 的快照表为准。

**已知文档不一致**：stage16 摘要把 GMU 行写成 `0x9318/0x931c=2/00100602`，
按上面的命名顺序这是“cmd=2、cfg=00100602”，与 cfg 承载 div 的布局相反。
本候选只记录原始值，不据此解码分频；这个顺序矛盾留待单独核对，不能用它推断频率。

## 4. GDSCR bit31 是工作假设

`powered` 只解码 `GDSCR bit31`。依据是 vendor GDSC 编码（`gdsc.c`：
`PWR_ON=BIT(31)`、`SW_COLLAPSE=BIT(0)`、`HW_CONTROL=BIT(1)`），**不是 yudi 已证明的事实**：

- yudi 自己的 `0x9108` 语义尚未由独立实验确认，真机日志正是用来验证它的；
- stock CX GDSC 节点带有独立 `hw-ctrl-addr`（`0x3d9953c`），Linux 在该属性存在时从
  另一个 regmap 读供电状态，所以 **bit31 不能单独作为 CX 最终断电结论**；
- 本次快照**不读** `+0x953c`，因此它不能证明 CX 真的断电或真的上电。

结论：`powered=0` 只表示“按工作假设判为未上电、于是不读 GPUCC”；
`powered=1` 只表示“按工作假设判为已上电、于是读了一次 GPUCC”。
两者都不是电源结论，更不是 ready。

## 5. 行为契约

1. boot-arg 缺失、`0`、`2`、`-1`、非数字：完全不执行，不建映射、不打印。
2. 平台解析未给出 GMU 窗口（`window_valid=0`）或窗口大小为 0：不执行、不打印。
3. 窗口必须整段可表示（32 位不溢出、按 4 字节对齐）且包含全部固定偏移；
   否则 `ERR_WINDOW`，**一次读都不发**，也不消费唯一一次尝试。
4. 窗口必须等于板级 GMU 窗口 `0x03d68000 + 0x37000`（`window_matches_board`，
   常量来自 `yudi_gmu_platform.h` 的板级证据）。不等时打印**一行**
   `window=…+… rejected expected=…+…`（含解析到的 base/size），不建映射、
   一次读都不发，并消费唯一一次尝试：fail-closed、不重试。该判断在核心内完成
   （glue 先查一次以避免无谓映射），因此可被 host 测试覆盖。
5. 先读 `+0x31108`：
   - `bit31==0` → 打印一行 `... powered=0 skip` 并结束，**不读 GPUCC 其余寄存器**；
   - `bit31==1` → 依次读第 1–10 项，逐项打印 `name=0x…`。
6. 任一次读失败：`ERR_READ`，不打印任何行，本次尝试被消费，不重试。
7. 第二次调用：`ERR_REPEAT`，不建映射、不发读。
8. 格式化必须完整：`skipped` 不得带条目、`read` 必须十项齐全、两者都必须带板级
   窗口，否则拒格式化。

固定错误码：`OK=0`、`ERR_INPUT=-1`、`ERR_WINDOW=-2`、`ERR_REPEAT=-3`、
`ERR_READ=-4`、`ERR_SPACE=-5`。

## 6. 日志样例

未上电（只一行）：

```text
yudi-gmu31: cx-read: window=0x03d68000 gdscr=0x0022f001 powered=0 skip
```

窗口不符（只一行，fail-closed）：

```text
yudi-gmu31: cx-read: window=0x03d70000+0x00037000 rejected expected=0x03d68000+0x00037000
```

已上电（1 + 10 行，值为示意）：

```text
yudi-gmu31: cx-read: window=0x03d68000 gdscr=0xf822f000 powered=1
yudi-gmu31: cx-read: gmu_rcg_cmd=0x00000000
yudi-gmu31: cx-read: gmu_rcg_cfg=0x00000000
yudi-gmu31: cx-read: hub_rcg_cmd=0x00000000
yudi-gmu31: cx-read: hub_rcg_cfg=0x00000000
yudi-gmu31: cx-read: xo_rcg_cmd=0x00000000
yudi-gmu31: cx-read: xo_rcg_cfg=0x00000000
yudi-gmu31: cx-read: ahb_cbcr=0x00000000
yudi-gmu31: cx-read: memnoc_gfx_cbcr=0x00004220
yudi-gmu31: cx-read: hub_ahb_div=0x00000000
yudi-gmu31: cx-read: cx_gdscr=0xf822f000
```

## 7. 判读方法

按“这条日志能证明什么”分三层，不得跨层：

| 观察 | 能说明 | 不能说明 |
| --- | --- | --- |
| 出现 `powered=1` 且 10 项都有值 | 这些 GPUCC 寄存器在 CX 上电时**可读**，总线不挂死 | 时钟在跑、频率正确、GMU 已释放 |
| 第 10 项 `cx_gdscr` 与闸门读完全相等 | 两次读一致，窗口映射与偏移解释自洽 | 寄存器语义正确 |
| `hub_ahb_div=0`、RCG 全 0、`ahb_cbcr` bit31=0 | 与 stage13 空闲基线一致：没有遗留编程行 | 时钟已按目标频率工作 |
| `hub_ahb_div≠0` 或 RCG 非 0 | 存在 handoff 遗留编程，需要按第 3 节对照 | 是谁写的、何时写的 |
| `powered=0 skip` | 按 bit31 工作假设判为未上电，**因此没有读 GPUCC** | CX 一定断电（缺 `+0x953c`），也没证明 GPUCC 不可读 |
| `window=… rejected expected=…` | 解析出的窗口不是板级窗口，已 fail-closed 拒读，没有发任何读 | 硬件状态；需要先查 DTS/解析侧为什么给出别的窗口 |
| 完全没有 `cx-read:` 行（boot-arg 已开、窗口正确） | 映射失败或读失败（静默） | 具体原因；此时只有同轮 `yudi-gmu31: platform …` 行可参考 |
| 值全 `0xffffffff` / 全 `0x00000000`（含 GDSCR） | 读数可疑（未响应或映射错误），按失败处理 | 某个时钟的真实状态 |

另外：`readback is not ready`。这些值不进入 `ready_mask`，不改变 `prepared`，
不提升任何 eligibility；`release_ready` 保持 0。

## 8. 本轮验证状态

| 项 | 命令 | 结果 |
| --- | --- | --- |
| 只读核心 host 用例 | `CC=... bash scripts/yudi-gpu/run-cx-read-tests.sh` | **rc=0**，9 用例 PASS（UBSan 探测为启用） |
| glue host 场景 | 同上（13 场景） | **rc=0**，缺省/0/2/-1 不映射；窗口不符只一行且不映射；失败静默；`on` 11 行；`twice` 仍 1 次映射 |
| 零写证据（三条） | 同上 | 核心只有 read32 入口；假 MMIO 写计数 0；映射带 `kIOMapReadOnly`。窗口字节逐字节不变只作回归检查（同值写回也会不变），不作为零写证明 |
| mutation | 同上（`mutate-yudi-cx-read.py`） | **rc=0**，8/8 KILLED |
| 反伪造门 | `python3 scripts/yudi-gpu/check-stage31-no-forgery.py` | **rc=0**，6 规则 / 166 个生产文件 |
| 反伪造门 mutation | `python3 scripts/yudi-gpu/test-stage31-no-forgery.py` | **rc=0**，23 用例 OK（新增 8 条） |
| arm64 门 | 同上脚本内 | **PASS**：arm64 Mach-O、无可写数据段、**7 个核心导出**（archive 另含 glue 的 `boot`，共 8 个）、无 write/test 导入 |
| 真机只读回读 | — | **NOT_RUN**：本任务未接触设备 |
| ASan | — | **NOT_RUN**：本机编译器链接 ASan 但不强制（按既有约定不计为通过） |
| 真实内核构建 / `-force_load` 链接 | — | **NOT_RUN**：沙箱无交叉工具链与 UniXNU 检出 |

host/离线 PASS 不等于真机；`UNKNOWN`、`NOT_RUN`、`0`、idle、stable read、readback
是不同事实。

上表的用例数与规则/文件数是该轮**当时**的复核计数，不是当前门状态：反伪造门在
2026-12-21 的当前计数是 13 规则 / 178 个生产文件，`test-stage31-no-forgery.py` 43 用例。

## 9. 用户本地执行步骤（本任务未执行任何设备操作）

**预算约束（未放宽）**：命令行 < 1000 B、余量常设门槛 ≥ 40 B（2026-12-20 由 50 B 调整，当前
957/1000 B、43 B free）、switch 数不增。用
`python3 scripts/check-yudi.py` 的算法（`len(" ".join(kernel_args))`）实测：

| 组合 | 字节 | 余量 | switch |
| --- | --- | --- | --- |
| 仓库默认（本文撰写时） | 932 | 68 | 53 |
| 只加 `yudi-gmu31-xnu=1`（到达 `resolve_status()` 的前提） | 949 | 51 | 54 |
| 再加 `yudi-gmu31-cx-read=1`（朴素做法，**违反**） | 970 | 30 | 55 |
| 本方案 B：换掉两项诊断后加两者（**采用**） | **920** | **80** | **53** |

上表的绝对字节按撰写时的 932 B 默认测得。2026-12-20 起 board 默认含 `yudi-gmu31-clock-write=0`，
当前是 957/1000 B、43 B free、54 switches，因此套用前必须用当前默认重算，不能直接抄这一列的字节数。

选择方案 B（本地替换）而不是方案 A（把 cx-read 编进 `yudi-gmu31-xnu` 的取值）：
A 必须让 `yudi-gmu31-xnu` 接受 1 以外的值，等于改写“严格 `==1` 才启用”的既有契约；
B 不改任何生产代码与语义，只在本机构建时腾空间。

本地替换项（两项都是诊断，不是启动/挂载/输入链路的前提）：

- 移除 `offline-mobile-graphics-client=1`（32 B）：只运行家族的 userland 图形
  client 探针；显示 provider 由 `offline-mobile-graphics-load=1` 等其余参数提供。
- 移除 `yudi-ufs-bench=1`（16 B）：只读 UFS 基准，属于性能诊断。

操作（全部只在本机，不提交 `board.toml`）：

1. 在 `board.toml` 的 `payload.kernel_args` 中：删除上面两条，加入
   `"yudi-gmu31-xnu=1"` 与 `"yudi-gmu31-cx-read=1"`；跑
   `python3 scripts/check-yudi.py`，确认输出 `920/1000 B (80 B free)`、53 个 switch。
   若你要用别的诊断项替换，必须给出同等或更大的字节节省，并保持常设 ≥40 B 余量（2026-12-20 由
   50 B 调整，当前 957/1000 B、43 B free）。
2. **构建**：`scripts/dev/build-all.sh`，产物在 `OUT_ROOT`（
   `OUT_ROOT=/home/gaojie/work/out/yudi/ipados-17.7.11-21H461/yudi`）：
   `$OUT_ROOT/vendor_boot/vendor_boot.img`、`$OUT_ROOT/boot/boot.img`。核对
   `$OUT_ROOT/payload/payload.json` 含 `native-ufs-root-partition=unixnu`、
   `data-persist=2`、`log=1`、唯一一处 `yudi-gmu31-cx-read=1`，且**不含**
   `data-reset=1`。
3. **刷写**：只写 `vendor_boot_b`（先 `sha256sum` 记录、`getvar current-slot`），
   `set_active b`，再 `fastboot boot $OUT_ROOT/boot/boot.img`——每个写/切换/启动
   动作都要单独授权。
4. **看日志**：启动后从持久日志中过滤：

   ```sh
   grep -n 'yudi-gmu31:' logs/<本轮 kmsg-early.txt>
   ```

   关注 `yudi-gmu31: cx-read:` 这一段（1 行 skip / 1 行 rejected / 1+10 行），以及
   同轮的 `yudi-gmu31: platform …` 行（确认 `ready_mask`/`prepared` 未变）。
5. **回滚**：`git checkout -- board.toml` 恢复四项编辑并重建；如需读日志按既有流程
   切回 A 槽 + root recovery；不因本次只读失败而循环重刷。若一次读就导致挂死/复位：
   保留最后一次 durable 日志，**不重试、不改寄存器再试**，把 session 与最后一行记入
   `porting.toml` 证据文本。

判读结果按第 7 节分层记录，不提升任何 eligibility。

## 10. 未闭合与归属

- `0x9108` vs `0x31108`：任务文本与仓库证据冲突，本轮按证据使用 `+0x31108`，
  待用户确认（第 2 节）。
- GDSCR bit31 语义：工作假设，需真机日志验证；完整 CX 供电结论还需 `+0x953c`，
  不在本候选范围。
- RCG `cmd/cfg` 顺序在 stage16 摘要里存在矛盾（第 3 节），本候选不解码分频。
- glue 目前只在既有 `resolve_status()` 里被调用；真实内核构建/链接与 `-force_load`
  未验证（NOT_RUN）。
