# stage31 时钟树写入设计：条件 2 位义与 GMU/HUB/分支写入顺序

基线：`main @ 2c613c5a4a24890f03c8a643e6af5964da2c5b82`（tree `da535e2a97f2d2a8cbf4220538625745252f5a21`）。原工作分支
`s2/stage31-clock-write-design-decisions`（已合入 `main`）；条件 2 落码与写入序列合入后，本文档在
`docs/stage31-clock-sync-20261221` 上同步「已实现」状态。本文件是**纯分析 + 决策记录**（§4 是协调方按用户授权
记录的裁定）：文档本身不含生产代码、不改
`board.toml`、不改 [gpu-stage31-clock-ready.md](gpu-stage31-clock-ready.md)、不改 `porting.toml`、
不读设备、不刷写、不上机。

## 0. 一页结论

| 问题 | 结论 | 依据 |
| --- | --- | --- |
| `0x62000` bit15/bit16 是什么 | 两个**独立**的 GPU GPLL0 分支请求：bit15 = `gcc_gpu_gpll0_clk_src`（携 `gpll0_out_main`），bit16 = `gcc_gpu_gpll0_div_clk_src`（携 `gpll0_out_main_div`）。两者都是 `BRANCH_HALT_DELAY`，置位只是请求 | 时钟矩阵 `gpll0_parent.gpu_{main,div}_branch`；[gpu-acceleration-plan.md](gpu-acceleration-plan.md) §4.7.7 |
| 目标频点需要哪一位 | 只需 bit16。GMU 200 MHz 行与 HUB 150 MHz 行都选 `src_sel=6`（`gpll0_out_main_div`）；`src_sel=5`（main）只出现在 HUB 240/300 MHz 行，本板目标配置不用 | 矩阵 `gpucc_rcg.gmu/hub.freq_table`、`gpll0_parent.parent_selection.gpu_cc_parent_map_1`、`stock_binary_crosscheck.gmu_200m_row` |
| 「两位同时置位」是否过严 | **对当前 200/150 MHz 目标过严**：它把一条本板未使用的父源路径也当成必要条件，于是健康配置下条件 2 恒为 `false`。但它并不过分到「错」——若将来选 `src_sel=5` 行，bit15 就变成必需 | §2.2–§2.4 |
| A532DE72 的 `0x00e0257f` | **bit15=0 且 bit16=0**。任务输入记的「bit16=1」与数值不符（见 §1.2 勘误）；bit16 为 1 的读数只出现在 A1 会话置位之后（`0x00e1257f`） | `porting.toml:326` 的 cond=2 行、`porting.toml:278` 的 A1 结果 |
| 写入顺序 | 保留 bit15、按需置 bit16 → GMU RCG（`0x9318/0x931c`，`0x00100602`）→ HUB RCG（`0x93ec/0x93f0`，`0x00100603`）→ 分支 CBCR（`0x913c/0x9144/0x9148` 后 `0x911c`）→ 清 ROOT_EN。任一步失败即停，不重试 | §3 |
| 决策已记录并落码 | 条件 2 / 条件 6 / already-on 判据 / `0x911c` bit0 源头四项已由协调方按用户授权裁定并记入 §4（S5 可驳回）；条件 2 已按裁定落码为 **bit16 单条件**，写入序列已落码为默认关闭的候选（`yudi-gmu31-clock-write=0`）；`ready=0`、三个 eligibility 与任何证据等级都不变 | §4 |

## 1. 输入事实与勘误

### 1.1 A532DE72 的六条 `clk-ready` 观测

会话 `A532DE72-05D0-4A5E-A172-4DC630777F28`（2026-12-20，只读快照，`yudi-gmu31-cx-read=2`，
快照时刻 84.677489 s，比同一次启动的 cx-enable 写入早 0.650677 s）。逐条值来自
`porting.toml:326` 的 device 条目原文（该 session 的 `logs/` 是 gitignored，仓库内没有原始日志）：

| # | 条件 | 原始值 | 解码 | 判定 |
| --- | --- | --- | --- | --- |
| 1 | `gpll0-lock` | `gcc+0x0 = 0xe0000005` | bit31 LOCK=1；另 bit0/bit2=1、bit29/30=1（未在条件 1 的谓词内） | `true` |
| 2 | `gcc-gpll0-div` | `gcc+0x62000 = 0x00e0257f`；同条件另读 `gcc+0x81004 = 0x00000001`、`gcc+0x81010 = 0x00000001` | **bit15=0、bit16=0**；bit21/22/23=1。`0x81004/0x81010` 的 `=1` **仅作观测**，其「开/关」位义在本板未证，不参与判定 | `false`（mismatch） |
| 3 | `gmu-rcg` | `win+0x31318 = 0x80000000`、`+0x3131c = 0` | CMD：ROOT_OFF(bit31)=1、UPDATE(bit0)=0、ROOT_EN(bit1)=0；CFG=0 | `false` |
| 4 | `hub-rcg` | `win+0x313ec = 0`、`+0x313f0 = 0`、`+0x31430 = 0` | CMD：ROOT_OFF=0（根在开）、CFG=0、AHB divider raw=0 | `false` |
| 5 | `branches` | 按读顺序 `+0x3113c=0x80002221`、`+0x31144=0x80000001`、`+0x31148=0x80000001`、`+0x3111c=0x00000000` | 第一个 CLK_OFF(bit31)=1 且 EN(bit0)=1，另 bit5/9/13=1；第二、三个 CLK_OFF=1 且 EN=1；第四个全 0 | `false` |
| 6 | `measured-tap` | 无 | 观测手段本身是写 | `unknown(write-required)` |

汇总行 `ready=0 report=0 true=0x01 false=0x1e unknown=0x20`。

**其中两条是本文件必须点明的新事实**（此前文档没有按这两点解释过）：

1. 条件 5 的三个 CBCR（`0x913c/0x9144/0x9148`）是 `EN=1 且 CLK_OFF=1`。既有记录里 0x911c 的叙述是
   「bit0 置了也不保持」（[yudi_gpu_ahb_variant.h](../scripts/yudi-gpu/yudi_gpu_ahb_variant.h) 的
   stage16d 结论），而本快照里这三个 CBCR 读到的是 bit0 **本来就是 1**、同时 CLK_OFF 也是 1
   （`0x911c` 在本快照是全 0，见上表）。两者不矛盾但也不可互换：既有结论
   都来自 **CX 使能之后**的写-回读，本快照来自 **CX 仍折叠**的时刻（§3.6 的时序冲突）。
2. 条件 3 是 `ROOT_OFF=1`（GMU 根关），而条件 4 是 `ROOT_OFF=0`（HUB 根开）。两个 RCG 的根状态
   并不一致，任何「进入前两者都是关的」的硬编码前置都不成立。

### 1.2 勘误：`0x00e0257f` 的 bit16 是 0，不是 1

任务输入把条件 2 记成「`0x00e0257f`（bit15=0、bit16=1，false）」。按位解码：

```text
0x00e0257f = 0x00e00000 | 0x0000257f
             bits 21,22,23   bits 0..6, 8, 10, 13
bit15 = 0x00008000 -> 0
bit16 = 0x00010000 -> 0
```

三处已提交文本与上式一致，因此这不是解读差异：

| 来源 | 文本 | 说明 |
| --- | --- | --- |
| `porting.toml:326` | `cond=2 … value=0x00e0257f,…`，`state=false` | A532DE72 原始行 |
| `docs/evidence-index.md:47` | `55EC11C7`：`0x62000 bits15/16=0` | 同一数值的更早会话 |
| `porting.toml:278` | `GCC 0x62000 00e0257f→00e1257f (bit16 set)` | A1 写后才是 bit16=1；差值恰好 `0x10000` |

所以「当前只置 bit16」这一描述**只对 A1 会话（2026-12-09，D742F523）成立**；对 A532DE72
（2026-12-20）成立的是「两位都没置」。跨启动不保持是预期的，A1 那次也从未声称跨启动保持。
本文件 §2.3 因此分两种状态回答，不把两者混为一谈。

### 1.3 证据等级

沿用 [gpu-acceleration-plan.md](gpu-acceleration-plan.md) §2 的标记，并沿用
[gpu-stage31-clock-ready.md](gpu-stage31-clock-ready.md) §2.1 的等级粒度。本文件的等级只用到
**E0–E2**（E3 本仓未定义，即没有任何一条结论达到「端到端」）：`E2` = 本板真机读数或真机写-回读，
`E1` = 固定源码/原厂二进制派生，`E0` = 只有数值、没有位义。plan §2 里还有一个 `U`
（UniXNU 官方教程/组件），本文件没有任何结论依赖它，故省略不用。

| 标记 | 含义 |
| --- | --- |
| `Y` | yudi 自有 FDT/固件/模块/寄存器读数/已跑主机测试 |
| `O` | 小米官方 `yudi-t-oss`（`202c7eaa`）源码事实；不等于 XNU 行为 |
| `R` | 其他 SM8475 移植参考（本文件只用到 diting `8451e9de`），只作行为线索 |
| `?` | 未闭合，禁止用猜测或枚举替代 |
| E2 / E1 / E0 | 真机观测 / 固定源码或二进制派生 / 未证实（只有数值，无位义） |

## 2. 条件 2 位义分析

### 2.1 两位在同一条 CBCR 字里的两个不同 mask

`gcc+0x62000` 是一个 32 位 CBCR 字，bit15 与 bit16 是两个**不同分支时钟**的 enable mask，
不是同一个分支的两个状态位：

| 位 | 分支 | 携带的父源 | 类型 | 证据 |
| --- | --- | --- | --- | --- |
| bit15 | `gcc_gpu_gpll0_clk_src` | `gpll0_out_main`（GPLL0 原始输出，A1 会话解码为 600 MHz） | `BRANCH_HALT_DELAY` | `O`+`Y`：矩阵 `gpll0_parent.gpu_main_branch{offset 401408, bit 15}` |
| bit16 | `gcc_gpu_gpll0_div_clk_src` | `gpll0_out_main_div`（`gcc_gpll0_out_even` 后 /2，A1 会话解码为 300 MHz） | `BRANCH_HALT_DELAY` | `O`+`Y`：矩阵 `gpll0_parent.gpu_div_branch{offset 401408, bit 16}` |
| 其余 bit（本快照 21/22/23） | 未命名 | — | — | E0：只记录数值，不参与任何判定 |

`BRANCH_HALT_DELAY` 没有可轮询的 ready 位（矩阵 `gpll0_parent.branch_semantics`：
「setting bit15/16 is only a request」），所以**两位的任何组合都不能证明时钟在跑**，只能证明
「该父源分支被请求过」。这一点对三个选项（§2.7）都成立，不因取舍而改变。

### 2.2 谁需要哪一位：由父源选择矩阵决定

GPUCC 的 `gpu_cc_parent_map_1` 把两个 GPLL0 输出映射成两个 `src_sel`：

| `src_sel` | 父源名 | 对应 GCC 分支 | 本板哪些行使用 |
| --- | --- | --- | --- |
| 5 | `gpll0_out_main` | bit15 | 仅 HUB 的 240 MHz（raw 4）与 300 MHz（raw 3）行 |
| 6 | `gpll0_out_main_div` | bit16 | **GMU 200 MHz 行（raw 2）与 HUB 150 MHz 行（raw 3）** |

依据：矩阵 `gpll0_parent.parent_selection.gpu_cc_parent_map_1`、
`gpucc_rcg.gmu.chosen_cfg=1050114`（= `0x00100602`，src_sel 6）、
`gpucc_rcg.hub.chosen_cfg=1050115`（= `0x00100603`，src_sel 6）、
`stock_binary_crosscheck.gmu_200m_row.src_index=2 → src_sel 6`（原厂 `gpucc-waipio.ko`
二进制交叉核对，SHA-256 `8d09cab2…`）。另：XO RCG 用 `src_sel=0`（`P_BI_TCXO`），与两位无关。

结论：**在本板 stage31 的目标频点（GMU 200 / HUB 150）上，只有 bit16 是链路上的必需请求；
bit15 是这条链路之外的旁路**。这不等于 bit15 无害或可省——它只是当前配置不消费。

### 2.3 「当前只置 bit16」是否正常

必须分状态回答，因为两次真机的基线不同：

| 状态 | bit15/bit16 | 是否正常 | 证据 |
| --- | --- | --- | --- |
| A1 会话写后（D742F523，2026-12-09） | 0 / 1（`0x00e1257f`） | **正常**：bit16 恰好是 GMU/HUB 目标行需要的父源；A1 的门本身就规定「bit16 为 0 才置 1，bit15 不动」（[yudi_gpu_a1.c:199-204](../scripts/yudi-gpu/yudi_gpu_a1.c)） | `porting.toml:278`、矩阵 `a1_gate` 第 4 条 |
| A532DE72 快照（2026-12-20） | 0 / 0（`0x00e0257f`） | **不是「只置 bit16」**：两位都未请求。这是新的启动、新的 vendor_boot（`18f92cd3…`），没有任何代码在本轮请求过它们 | `porting.toml:326` |
| 55EC11C7 基线（2026-12-09） | 0 / 0 | 同上，A1 之前的状态 | `docs/evidence-index.md:47` |

因此：把条件 2 的 false 归因于「只置了 bit16」是**归因错误**。A532DE72 的 false 是「一位都没置」，
它与 bit15 该不该要求无关；真正让条件 2 在**健康**配置下也无法为真的是另一件事：即使 GMU/HUB
全部按 200/150 跑起来，bit15 仍会是 0，条件 2 仍是 false（除非有人额外请求 main 分支）。

### 2.4 「两位同时置位」是否过严

分三层回答，避免把「严」和「错」混在一起：

| 层面 | 判断 | 理由 |
| --- | --- | --- |
| 作为**链路必要性** | **过严** | 目标行只用 `src_sel=6`；bit15 不被消费（§2.2）。要求它等于要求一条与本链路无关的旁路 |
| 作为**可满足性** | **过严** | 本板没有任何已记录路径会请求 bit15（A1 明确不动 bit15；原厂 ABL/固件留下的也是 0）。所以在现有启动链上条件 2 结构性不可满足 |
| 作为**证据强度** | **本来就弱** | `BRANCH_HALT_DELAY` 无 ready 位：两位都置也只证明「两个请求都在」，仍不证明频率。放宽它不会削弱任何现有结论，保留它也不会加强任何结论 |

同时要保留一条反向约束：**放宽不等于可以删除对父源的检查**。若把 bit15 从谓词里去掉，
条件 2 就只剩「bit16 被请求」这一条弱事实；它不能替代 §3 的父源频率门（`L/ALPHA` 解码与
`parent_rate_not_nominal`）。也就是说，放宽条件 2 的前提是把「父源是否正确」搬到别处判定，
而不是不再判定。

### 2.5 stock FDT `clk-dis-wait-val` 能证明什么、不能证明什么

`qcom,clk-dis-wait-val=<8>` 出现在 stock 的 CX GDSC 节点上
（[yudi_gmu31_cx_enable.h:51-52](../scripts/yudi-gpu/yudi_gmu31_cx_enable.h) 记录该来源）。
它是一个 **GDSCR 关断等待字段**，不是 GPLL0 分支的描述：

| 用途 | 是否成立 | 说明 |
| --- | --- | --- |
| 说明 `CLK_DIS_WAIT[15:12]` **字段存在且可写、可回读** | 成立（`Y`/E2，session `0805B1C1` 写 8 并回读 8） | 只到「字段可写」这一层，与 §3 的「分支写后能否立即判定」无关 |
| 说明「CX 域在关时钟前有一段可配置等待」这一**功能** | **不成立（未证）** | 字段可写不等于知道它控制什么、单位是什么、何时生效；把它读成「关时钟前的等待」是把 diting 的行为与 stock 属性拼成的假设 |
| 说明 `0x62000` bit15/bit16 的位义、或「两位必须同时置位」 | **不成立** | 该属性不涉及 GCC GPLL0 分支；把它当条件 2 的证据是范畴错误 |
| 说明 `CLK_DIS_WAIT=8` 的**取值语义** | **不成立** | 仓库只证明了「字段可写、可保持、可恢复」，取值含义仍是 diting/stock-FDT 派生假设（[gpu-stage31-cx-enable.md](gpu-stage31-cx-enable.md) §2、§10） |
| 说明「1000 µs 是 yudi 标定值」 | **不成立** | 1000 µs 是 diting/参考值，非本板标定（同上 §4） |

它与本文件的真实关联只有一条：本板实测 `CLK_DIS_WAIT=0xf` 而 stock 声明 8，
说明「stock 期望值 ≠ 当前状态」在本板是既存现象；这不能推出任何分支位义，
只提醒我们**不要用 stock 属性反推寄存器语义**。

### 2.6 diting `8451e9de` 的 branch/source 逻辑（只作行为参考）

只读抓取 `nagatoquin33/UniXNU-diting` 提交 `8451e9de61c5eb6144bcb888609bff5a5efc34d6` 的
`drivers/DitingAdreno/DitingAdrenoClocks.c`（文件头 `BSD-2-Clause-Patent`）。它面向
iPadOS 18/22H374、另一块 SM8475 板，**不是 yudi 硬件证据**；记录在这里只为对照语义。它做的事：

| 环节 | diting 行为 | 与 yudi 的关系 |
| --- | --- | --- |
| GPLL0 分支 | 对 GCC `0x62000` 用一次 32 位 RMW，mask = bit15\|bit16，value = bit15\|bit16，随后固定 10 µs | 与 yudi 的「两位是请求」一致；但 diting **从不回读 `0x62000`**，也从不把它当成功条件 |
| 写抑制 | 其 `update()` 在 `(current & ~mask) \| (value & mask) == current` 时**直接返回、不写** | 这是 already-on 判据的现成先例：按**位**判断，不按「整字是否相等」 |
| RCG `source()` | 先读 CMD，`bit0 UPDATE=1` → 返回 busy；再 RMW 置 `ROOT_EN(bit1)`；轮询 `ROOT_OFF(bit31)=0`（500 µs）；写 CFG（mask `0x10371f`）；RMW 置 `UPDATE(bit0)`；轮询 `UPDATE=0`（500 µs） | 与 yudi 的 [yudi_gpu_rcg.c:38-116](../scripts/yudi-gpu/yudi_gpu_rcg.c) 字段布局一致 |
| RCG 目标值 | `0x9318←0x00100602`、`0x93ec←0x00100603`、`0x9010←0x00100001`（src 0、raw 1、`HW_CLK_CTRL`） | 前两个与 yudi 矩阵的 GMU/HUB 行**逐位相同**；XO 行 yudi 默认不重写 |
| 分支 | `0x911c` 用 delayed 语义（只等 10 µs、不读状态）；其余（`0x9004/0x9144/0x93e8/0x913c/0x9148/0x7000`）轮询 `CLK_OFF` 清零或 NOC FSM ON（200 µs） | `0x911c` 的分类由 yudi 固定；`0x9004` 在 yudi 有名称与类型记录（`cxo_aon`、`BRANCH_HALT_VOTED`，plan §4.7.19），但不在 yudi 的 GMU bulk 列表内，是否需要**未证**；`0x7000` 在 yudi 无任何证据 |
| 根的顺序 | 三个 source 的 `ROOT_EN` 一直保持，**先写完全部分支**，最后统一清 `ROOT_EN`（mask bit1） | 与 §3 的顺序设计一致 |
| 额外前置 | 先 `cape_pll(0)`、再 `cape_pll(0x1000)`（PLL0/PLL1），**之后**才写 `0x9534=0`，最后才到三个 source；并置 GDSCR `RETAIN_FF_ENABLE(bit11)` | yudi 记录已把这些明确排除在首轮之外（[gpu-acceleration-plan.md](gpu-acceleration-plan.md) §4.7.9、§4.7.10） |

从 diting 只能得到两条可迁移的**结构性**结论：分支「先请求、后按 halt 类型判定」，
以及「位未变则不写」。任何寄存器值、槽位、PLL 参数都不能迁移。

### 2.7 条件 2 的三个选项与各自所需证据

不替用户选择；下表只写每个选项要求的证据，以及不选时的现状。

| 选项 | 具体改法 | 需要的证据 | 代价/风险 |
| --- | --- | --- | --- |
| **A 保留**（裁定前实现） | 仍要求 bit15 与 bit16 同时为 1 | 需要一条 yudi 证据说明「GPUCC main 分支是 GMU/HUB 链路的必需请求」。目前**没有任何这样的证据**；原厂 ABL/固件在本板留下的就是 bit15=0（`0x00e0257f`） | 条件 2 结构性 false，CLOCK owner 永远差一位；`ready=0` 与实况无关 |
| **B 放宽** | 谓词改为「bit16 为 1」，bit15 只打印 | 无需新证据即可改，但必须同时把「父源是否正确」写进别处的门（`L/ALPHA` 解码 = 600 MHz 名义值、或 `parent_rate_not_nominal`），否则等于降低证据强度而不设替代 | 若将来选 `src_sel=5` 行（HUB 240/300），条件 2 会在真正缺 bit15 时错误地为 true |
| **C 替换** | 不再看 `0x62000`，改判「父源解码 + 该 RCG 的 CFG 已落到目标行」 | 需要先解决一个 CMD/CFG 的时序前提（§3.6）：只读快照必须在 CX 使能之后采样，否则 CFG 恒为 0 | 改动面最大；且 `BRANCH_HALT_DELAY` 的请求仍无人观察，会丢掉「请求是否存在」这一条弱事实 |

三个选项都不改变的事实：无论选哪个，`ready` 仍会被条件 6 卡住（§4.2）。

## 3. 时钟树写入顺序设计（已落码为默认关闭候选）

下列设计描述 stage31 时钟写入应按什么顺序、什么掩码、期望什么回读、在什么条件下停下。
本节仍按设计口径描述，不把实现当成证据。

**实现状态**：写入序列已实现为默认关闭的候选——开关 `yudi-gmu31-clock-write` 默认取 `0`，
只有显式 `=1` 才执行；缺省、`0`、`2`、负数与非数值都不映射、不写
（[yudi_gmu31_clock_write.h:179-184](../scripts/yudi-gpu/yudi_gmu31_clock_write.h)）。它不改任何
证据等级，也不改变 `ready=0`、三个 eligibility 与 `release_ready()`。

### 3.1 依赖图与总顺序

```text
(前置只读门, 零写)
   GPLL0 LOCK + L/ALPHA 解码 + FSM vote        -> 父源是否名义 600 MHz
   CMD UPDATE=0 (GMU/HUB)                      -> 未被他人占用
   0x942c=0 且 0x9430=0                        -> 与 stage12 基线一致（不是 ÷1 的证据）
   CX 已上电 (0x953c bit31=1)                  -> 寄存器可写的前提
   分支基线 CLK_DIS(bit22)=0                    -> 不允许写被强制关闭的通道
        |
        v
S1  GCC 0x62000: 仅补 bit16 (bit15 不动)        [请求]
        |
        v
S2  GMU RCG 0x9318/0x931c: ROOT_EN -> CFG 0x00100602 -> UPDATE -> 轮询
        |
        v
S3  HUB RCG 0x93ec/0x93f0: ROOT_EN -> CFG 0x00100603 -> UPDATE -> 轮询
        |
        v
S4  分支 CBCR: 0x913c -> 0x9144 -> 0x9148 -> 0x911c   (位未变则不写)
        |
        v
S5  清 GMU/HUB 的 ROOT_EN (mask bit1 -> 0)
```

顺序不是任选的：AHB 分支的父级是 `hub_ahb_div_clk_src`（`0x9430`）→ `hub_clk_src`（`0x93ec`）
（[gpu-acceleration-plan.md](gpu-acceleration-plan.md) §4.7.9 的「AHB 语义复核」），
所以 **HUB RCG 必须先于 `0x911c`**；`ROOT_EN` 必须在切换 mux 时保持、在分支使能后才清
（`source()` 的语义，`clk_rcg2` 的 safe-config）。

### 3.2 前置只读门（任一不满足 → 零写退出）

| 门 | 判据 | 证据 | 不满足时 |
| --- | --- | --- | --- |
| G1 父源锁定 | `gcc+0x0` bit31=1 | `Y`/E2（cond1 `0xe0000005`） | 停止，`parent-not-locked` |
| G2 父源名义值 | `L`(`+0x10`)低 16 位与 `ALPHA`(`+0x14`) 解码 = 600 MHz 名义值。**注意：`gcc_gpll0_out_even` 的 `/2` post-div 检查在 `yudi_gmu31_clock_write.c` 中尚未实现（NOT IMPLEMENTED / NOT COVERED）**；历史实测 `600,001,336 Hz`（stage11），所以「600 MHz」是名义值、不是测量值 | `O`+`Y`/E2（A1：L=31、ALPHA=0x4000；stage11 测量 `600,001,336 Hz`） | 停止，`parent_rate_not_nominal`（矩阵 `a1_gate` 第 5 条） |
| G3 FSM 投票 | `USER_CTL`(`+0x18`) bit25=1 且 `0x62018` bit0=1 | `O`+`Y`/E2 | 停止；**不写 OPMODE/RESET_N** |
| G4 RCG 空闲 | `0x9318` 与 `0x93ec` 的 `UPDATE(bit0)=0` | `O`/E1（`clk_rcg2` busy 语义） | 停止，`rcg-busy`，零写 |
| G5 分频器基线 | `0x942c=0` 且 `0x9430=0`，仅作**基线记录**。**不得读成「÷1」**：stage12 已实测同一路径 tap 到 150 MHz 时 `0x9430` 全程仍为 0，说明它不是「路径关闭/未分频」的指示，可能是 bypass 或硬件托管 | `O`/E1（只读分频器）+ `Y`/E2（stage12，plan §4.7.16 的判据纠错） | 停止；**不写只读分频器**，也不以它判定分频比。这里的「非 0 即停止」是未变更原则（A1 基线为 0），不是 ÷1 判据 |
| G6 CX 已上电 | `0x953c` bit31=1 | `Y`/E2（cx-enable 的权威状态位） | 停止，`cx-not-on` |
| G7 分支未被强制关 | 目标 CBCR 的 `CLK_DIS(bit22)=0` | `O`/E1 | 跳过该通道并整体停止 |
| G8 基线已采样 | 所有将写寄存器的进入前值已保存 | 设计约束 | 停止（不允许盲写） |

上表与 A1 前置的差异（按 [yudi_gpu_a1.c](../scripts/yudi-gpu/yudi_gpu_a1.c) 的实际代码）：

| A1 的位置 | 内容 | 与上表的关系 |
| --- | --- | --- |
| `51-58` | `MODE` 锁定、`L`=31、`ALPHA`=0x4000、`USER_CTL` 的 FSM/post-div、`0x62018` vote、GCC `AXI/MEMNOC/SNOC/CFG_AHB`（`0x81154/0x81010/0x81018/0x81004`）请求位，以及 `MEMNOC/CFG_AHB` 的 `branch_ready` | 对应 G1–G3；**`0x81004` 只是「请求位=1」前置，不是分支就绪证明** |
| `70-73` | GMU/HUB `CMD` 的 `UPDATE/ROOT_EN` 与 `CFG==0` | 对应 G4，但 A1 还要求 `CFG==0`（上表不要求 CFG 初值为 0） |
| `74-82` | `CX_GMU`/`CXO`/`HUB_CX`/`HUB_AON`（`0x913c/0x9144/0x9148/0x93e8`）的 bit0=1 且 `branch_ready` | **上表没有这一条**：A532DE72 基线上 `0x9148=0`，A1 这套期望会让它**直接拒绝运行** |
| `83-88` | `0x942c`、`0x9430` 必须为 0 | 对应 G5 |
| `231-241` | **不是前置**：`0x911c` 只在 bit0=0 时才写（`ahb_created=1`），否则直接回读；随后无条件 `ahb_held = (readback & 1)` | 上表也没有「`0x911c` bit0=0」这一前置——A1 从未要求它；这正好是 §3.3 S4 指出的误报来源 |

所以差异主要有两条（另有 CFG 初值一条）：A1 额外要求 GPUCC 四个分支「已经置位」（在 A532DE72 基线上不成立），
以及 A1 的 `ahb_held` 判据不看 `CLK_OFF`。stage31 因此不能把 A1 的门表当成通用前置，
A1 也没有「`0x911c` 必须为 0」这样的前置条件。

### 3.3 各步的偏移、掩码、期望回读与停止判据

所有写入均为 32 位 RMW；仓库已证 8/16 位访问会在 `0x911c` 上硬复位（§3.5），
所以「只用 32 位」是硬约束，不是风格偏好。

#### S1 GCC `0x62000` 分支请求

| 项 | 值 |
| --- | --- |
| 偏移 | GCC `+0x62000`（矩阵 `gpll0_parent.gpu_main_branch.offset=401408`） |
| 掩码 | `0x00010000`（bit16）——**只有这一位**；bit15 不在掩码内 |
| 写入值 | `before \| 0x00010000`，且仅当 `before & 0x00010000 == 0` 时才写 |
| 期望回读 | `before \| 0x00010000`；本板实测写后为 `0x00e1257f`（A1） |
| 等待 | 固定 10 µs（`BRANCH_HALT_DELAY` 无状态位） |
| 停止判据 | 回读 bit16 仍为 0 → 停止（写未被保持）。回读 bit16=1 **只证明请求**，不证明任何频率 |
| 证据 | 偏移/位义 `O`+`Y`；掩码策略 `Y`（A1 实作）；回读保持 `Y`/E2（A1） |
| 假设 | bit15 留 0 是否对后续任何消费者有害——**未证**（见 §2.7 选项 A） |

#### S2 GMU RCG `0x9318` / `0x931c`

| 项 | 值 |
| --- | --- |
| 偏移 | CMD `+0x9318`、CFG `+0x931c`（矩阵 `gpucc_rcg.gmu.cmd=37656`/`cfg=37660`） |
| 字段掩码 | `0x0010371f` = `SRC_DIV[4:0]` + `SRC_SEL[10:8]` + `MODE[13:12]` + `HW_CLK_CTRL(bit20)` |
| CFG 值 | `0x00100602`（`src_sel=6`、`pre_div_raw=2`、`HW_CLK_CTRL=1`） |
| 子步骤 | ① RMW `CMD |= ROOT_EN(bit1)`；② 轮询 `ROOT_OFF(bit31)=0`，≤500 次 ×1 µs；③ RMW CFG；④ RMW `CMD |= UPDATE(bit0)`；⑤ 轮询 `UPDATE=0`，≤500 次 ×1 µs |
| 期望回读 | CFG `& 0x0010371f == 0x00100602`；CMD 的 `UPDATE=0`（`ROOT_EN` 由 S5 清除） |
| 停止判据 | ② 超时 → 停止，并做一次 `ROOT_EN` 清除（**协议内收尾**，见 §3.4）；⑤ 超时 → 停止，**保留 `ROOT_EN`**、不清、不重试；CFG 回读不匹配 → 停止，不重写 CFG |
| 证据 | 偏移与字段 `O`/E1；`0x00100602` 来自 `O` 表行 + `Y` 二进制交叉核对，且 A1 真机回读为 `0x00100602`（E2） |
| 假设 | `ROOT_OFF` 在清 `ROOT_EN` 后是否回到 1 —— **未证**，所以 S5 之后不得再用 `ROOT_OFF` 当成功谓词 |

#### S3 HUB RCG `0x93ec` / `0x93f0`

与 S2 同结构，差异如下：

| 项 | 值 |
| --- | --- |
| CMD / CFG | `+0x93ec` / `+0x93f0`（矩阵 `37868`/`37872`；原厂 `.ko` `hub_cmd_rcgr=0x93ec`） |
| CFG 值 | `0x00100603`（`pre_div_raw=3` → `out_even×2/4 = 150 MHz`） |
| 额外前置 | `0x942c=0`、`0x9430=0`（G5） |
| 期望回读 | CFG `& 0x0010371f == 0x00100603` |
| 证据 | 同 S2；A1 真机回读 `0x00100603`（E2） |
| 假设 | HUB 150 MHz 行的 `MODE[13:12]` 语义（MND 模式）——`mnd_width=0` 时不涉及 M/N/D，但 MODE 位含义仍按 `clk_rcg2` 一般语义**假定**，本板未单独观察 |

#### S4 分支 CBCR

`0x911c` 放在最后，因为它依赖 S3 的 HUB 结果（`0x9430` 的父源）。顺序：`0x913c` → `0x9144`
→ `0x9148` → `0x911c`。

| 偏移 | 名称 | halt 类型 | 掩码/值 | 判定方式 | 证据 |
| --- | --- | --- | --- | --- | --- |
| `+0x913c` | `gpu_cc_cx_gmu_clk` | `clk_branch2_aon_ops` + `BRANCH_HALT`（按 pinned `202c7eaa` 已固定） | bit0 | `CLK_OFF(bit31)=0` 或 `NOC FSM ON(0x2<<28)`，≤500 ×1 µs | 偏移 `O`/E1；halt 类型 `O`（plan §4.7.19、§4.7.21）；带 `CLK_DONT_HOLD_STATE` |
| `+0x9144` | `gpu_cc_cxo_clk` | **未逐项固定**（本仓没有钉死它的 halt 字段），按轮询类处理属半假设 | bit0 | 同上 | 偏移 `O`/E1；halt 类型 `?`；带 `CLK_DONT_HOLD_STATE` |
| `+0x9148` | `gpu_cc_hub_cx_int_clk` | `clk_branch2_aon_ops` + `BRANCH_HALT`（已固定） | bit0 | 同上；**按读值记录是否保持**，不假设保持 | 偏移 `O`/E1；halt 类型 `O`（plan §4.7.19）；带 `CLK_DONT_HOLD_STATE` |
| `+0x911c` | `gpu_cc_ahb_clk` | `BRANCH_HALT_DELAY` | bit0 | 10 µs 后**只采样、不判定**（无 ready 位） | [yudi_gpu_branch_probe.h:19](../scripts/yudi-gpu/yudi_gpu_branch_probe.h) `Y`/E1 |

共同约束：位未变则不写（`before & 1` 已为 1 → 零写）；`CLK_DIS(bit22)` 基线为 1 → 整体停止；
写入值必须保证 bit22 不会被置起。

**这里有一个必须点明的判据缺陷**：`0x911c` 的「已置位」不能当作成功。A1 的实现是
「只在 bit0=0 时写，然后无条件回读并令 `ahb_held = (readback & 1)`」
（[yudi_gpu_a1.c:231-241](../scripts/yudi-gpu/yudi_gpu_a1.c)）。在 A532DE72 这类
`bit0=1 且 CLK_OFF=1` 的基线上，A1 会**不写任何字就报告 `ahb_held=1`、rc=0**——一次
假的成功。所以 S4 的判据必须把 `EN` 与 `CLK_OFF` 分开记录：`EN=1` 只表示「没有需要新增的
请求」，`CLK_OFF=1` 表示「分支仍未开」（前提是 §3.5 的 bit31 保留意见成立），两者同时出现是第三种状态，既不是 success 也不是写入失败。

#### S5 清 `ROOT_EN`

| 项 | 值 |
| --- | --- |
| 动作 | 对 `0x9318`、`0x93ec` 各做一次 RMW：`CMD &= ~ROOT_EN(bit1)` |
| 期望回读 | CMD 的 `ROOT_EN=0`、`UPDATE=0`；`ROOT_OFF` **不作要求** |
| 停止判据 | 写回调报错 → 停止并标记 `keep_cx`（不 collapse），保留现场 |
| 证据 | `O`/E1（`clk_rcg2_enable/disable` 的 clear_force 语义） |

### 3.4 失败即停、不重试的判据

沿用 `cx-enable` 的 poisoned 风格，但把「一次尝试」的粒度定在**整条时钟序列**，而不是每个寄存器：

| 事件 | 处置 | 之后 |
| --- | --- | --- |
| 任一只读门前置失败（G1–G8） | 零写退出，输出具体门名 | 该 boot 不再尝试（一次性） |
| S1 回读 bit16=0 | 停止 | 不清任何位，不重试 |
| S2/S3 `ROOT_OFF` 轮询超时 | 停止；清刚置的 `ROOT_EN`（同一寄存器、单次写） | 不再写该 RCG。**这是 RCG 协议内唯一允许的例外**：`clk_rcg2` 的 clear-force 收尾，不是对 RCG 的回滚——CFG 与父源一字不改 |
| S2/S3 `UPDATE` 轮询超时 | 停止；**保留 `ROOT_EN`**，不写第二次 | 标记 `fatal`、`keep_cx=1` |
| S2/S3 CFG 回读不匹配 | 停止；不重写 CFG（重写就是第二次未验证的写） | `fatal`、`keep_cx=1` |
| S4 某通道 `CLK_OFF` 轮询超时 | 停止后续通道 | 已写通道不回滚（回滚也是写） |
| 任一写回调返回错误 | 立即停止，不再发任何写 | 记录失败步号 |
| 序列完成 | 只记录「请求已发出 + 各回读值」 | 不产生任何 `ready` 提升 |

三条与 A1 相反的取舍需要明确标注为**设计选择而非事实**：① 失败后不回滚 RCG 的 **CFG/父源**
（A1 会回滚到 `0/0`；本条不包含 §3.4 表中那次 `ROOT_EN` 清尾——那是协议收尾，不是回滚）；
② 失败后不 collapse CX（A1 在 `fatal=0` 时照常 collapse）；③ 共享位（GCC bit16）
一旦置位在本 boot 内不清除（与 A1 的 `retained` 一致）。① ② 的理由相同：回滚写本身是第二次
未验证的写，而目标序列的意义就是把时钟留在开的状态；但这**只是设计取向**，评审可以否决。

### 3.5 历史约束：`0x911c` bit0 不保持的记录

| 观察 | 证据 |
| --- | --- |
| **8 位写与 16 位写会在写后立即硬复位 SoC**（session `B19D3C1E`，2026-12-10），该变体已删除且不得重新引入；GPUCC 只用 32 位访问 | [yudi_gpu_ahb_variant.h:19-24](../scripts/yudi-gpu/yudi_gpu_ahb_variant.h) `Y`/E2 |
| 32 位写**存活**（不复位），但 bit0 立即回读为 0：A1 写后 10 µs 回读 0；stage5 七点采样（0/1/10/50/100/500/1000 µs）全 0；stage15 在「对照分支可以写」成立的前提下确认只有 `0x911c` 拒绝 bit0，且当时其 `CLK_OFF=0` | 计划 §4.7.9（session `D742F523`）、§4.7.9 的 stage5 段（session `787BCB13`）、§4.7.20（session `F0368837`）`Y`/E2 |
| `0x9008`、`0x9150` 的 bit0 **能**保持，说明「CBCR 写路径本身可用」 | [yudi_gpu_ahb_variant.h:14-16](../scripts/yudi-gpu/yudi_gpu_ahb_variant.h)、[gpu-acceleration-plan.md](gpu-acceleration-plan.md) §4.7.20 `Y`/E2（stage15，session `F0368837`：`0x9008` `80000000→80000001` 五点保持且 `CLK_OFF` 1→0；`0x9150` `00004220→00004221` 五点保持） |
| **`0x911c` 的 bit31 是否真的实现**（保留意见） | A1、stage13、stage15 三次读到的 `0x911c` bit31 都是 0，因此一直无法排除「bit31 在该分支上硬连 0」——若如此，拿 `CLK_OFF` 当该分支的谓词就是空洞的 | `?`；A1（`porting.toml:278` 的 `0x911c` 回读 0）、stage13（plan §4.7.17 的 `0x911c=0`）、stage15（plan §4.7.20 的 `CLK_OFF 0/0`） |
| 本轮对该保留意见的进展：`0x911c = 0x80002221` 里 **bit31=1** | 这是「bit31 并非硬连 0」的第一个反证；但只有一次、且处于 CX 折叠态，**不**证明 bit31 会随写或随使能变化 | `porting.toml:326`（session A532DE72）`Y`/E2 |
| **新**：CX 折叠期 `0x911c = 0x80002221`，即 bit0=1 且 CLK_OFF=1；`0x913c`/`0x9144` 同为 `0x80000001` | `porting.toml:326`（session A532DE72）`Y`/E2 |
| 该 `EN=1 且 CLK_OFF=1` 的来源未确立 | `?`：本轮无写、无第二个采样点，不能区分上电默认、硬件自动投票或复位残留 |

最后一行与「bit0 不保持」并不冲突，但也不能互相支持：前者是 CX 使能后的写-回读，
后者是 CX 折叠期的原始态。把它们拼成「bit0 有时保持有时不保持」的模型属于**未验证的推断**，
本文件不采用。

### 3.6 与只读快照的时序冲突（本文件最重要的结构性问题）

条件 3/4/5 在 A532DE72 里为 false，很可能主要不是「时钟没配」，而是**采样时机**：

| 事实 | 证据 |
| --- | --- |
| `clk-ready` 在 84.677489 s 采样，`cx-enable` 的 GDSCR 写在同一 boot 的 85.328166 s | `porting.toml:326` `Y`/E2 |
| 该 boot 在两者之间没有任何 GPUCC 写 | 同上（「no GPUCC write is logged in that interval」，是**未记录写**的陈述） |
| 采样点 CX 处于折叠：由 0.65 s 之后那次写前 `gdscr_before=0x0022f001`（bit0 SW_COLLAPSE=1、CLK_DIS_WAIT=0xf、bit31 PWR_ON=0）**推断**而来，不是同刻读数 | 同上；`porting.toml:326` 明确写了这是 inference |
| 接线点固定在 `resolve_status()` 里、`cx-enable` 调用**之前** | [gpu-stage31-clock-ready.md](gpu-stage31-clock-ready.md) §4；[gpu-stage31-cx-enable.md](gpu-stage31-cx-enable.md) §1 的调用点说明 |

推论（标注为推论，不是观测）：在 CX 折叠时读 GPUCC，`ROOT_OFF=1`、`CFG=0`、`CLK_OFF=1`
都是**该状态的正常表现**。也就是说条件 3/4/5 目前测的是「CX 折叠时的 GPUCC」，
而这个值对「时钟树是否可工作」几乎没有信息量。条件 2 不受此影响（GCC 域，与 CX 无关），
条件 1 同理。

这条推论不改变任何既有证据的等级，但它决定了：**在时序不改的前提下，即使条件 2 被放宽或
替换，条件 3/4/5 仍会在每次启动里恒为 false。** 因此「是否把快照移到 CX 使能之后」是一个
与条件 2 独立的必要决策（§4.5）。

### 3.7 `CLK_DIS_WAIT=8` 与 1000 µs 的未证状态

| 项 | 现状 | 证据 |
| --- | --- | --- |
| `CLK_DIS_WAIT[15:12]` 字段可写、可回读、可恢复 | 已证（15→8→恢复 15，session `0805B1C1`） | `Y`/E2，[gpu-stage31-cx-enable.md](gpu-stage31-cx-enable.md) §8 |
| 取值 8 的**语义**（关时钟前的等待周期数？单位？） | **未证**：只有 diting 写 8 与 stock FDT `qcom,clk-dis-wait-val=8` 两条旁证 | `?` |
| 写 8 与 AHB bit0 不保持的因果关系 | **已否定为充分/主要原因**：写 8 后七点采样仍全 0 | `Y`/E2（session `0805B1C1`） |
| 1000 µs 轮询上限 | **未标定**：diting 用 1000 µs；yudi 既有 `yudi_cx_gdsc_enable()` 是两轮各 500×1 µs；真机在窗口内成功 | `?`（参考值，不是本板标定） |
| RCG 的 500×1 µs 轮询 | 来自 `clk_rcg2` 的 `update_config` 轮询预算（矩阵 `update.polls=500`、`delay_us=1`） | `O`/E1；本板 A1 实测两次 UPDATE 都在预算内完成 |

这三项在写入设计里各自的作用：`CLK_DIS_WAIT` 的功能与取值语义都未证，所以它只能作为
**状态字段记录**，不能当任何判据；1000 µs 与 500×1 µs 决定**超时判据的数值**，而不是判据本身。
任何把「真机超时」直接解释成「时钟坏了」的结论都不成立，正确处置是先做只读时间序列。

### 3.8 证据/假设总表

| 元素 | 证据等级 | 备注 |
| --- | --- | --- |
| 偏移 `0x9318/0x931c/0x93ec/0x93f0/0x942c/0x9430/0x911c/0x913c/0x9144/0x9148` | `O`/E1 + `Y` | 矩阵 + 原厂 `.ko` 交叉核对 + A1 真机回读 |
| 字段掩码 `0x0010371f`、`UPDATE(bit0)`、`ROOT_EN(bit1)`、`ROOT_OFF(bit31)` | `O`/E1 | `clk-rcg2.c` + [yudi_gpu_rcg.h:11-22](../scripts/yudi-gpu/yudi_gpu_rcg.h) |
| CFG 值 `0x00100602` / `0x00100603` | `O`/E1 + `Y`/E2 | 表行 + 二进制 + A1 回读 |
| `0x62000` bit15/bit16 = main/div 请求 | `O`/E1 + `Y`/E2 | 矩阵 + 只读读数 |
| `0x62000` 其余位（21/22/23）含义 | **E0** | 只记录，不判定 |
| `0x911c`/`0x913c`/`0x9144`/`0x9148` 的 `CLK_OFF(bit31)` 是活状态（前提是 §3.5 的 bit31 保留意见成立） | `O`/E1 + `Y`/E2 | `clk-branch.c` + stage3b/本次读数 |
| `CLK_EN(bit0)` 是「请求」而非「运行」 | `O`/E1 | `clk_branch2_check_halt()` 看 `CLK_OFF` |
| 分支 halt 分类 | `O`/E1 | `0x911c`=DELAY 由 yudi 固定；`0x913c`/`0x9148`=`clk_branch2_aon_ops`+`BRANCH_HALT`，按 pinned `202c7eaa` 固定在 plan §4.7.19/§4.7.21；**只有 `0x9144` 未固定**，按轮询类处理属半假设 |
| `CLK_DONT_HOLD_STATE` 覆盖 `0x913c/0x9144/0x9148` 三项 | `O`/E1 | plan §4.7.9 的 flag 记录；三者的 bit0 都可能不被硬件保持，故一律按读值记录 |
| 父源名义值 600 MHz | `Y`/E2 | stage11 实测 out_main `600,001,336 Hz`（不是恰好 600,000,000） |
| `0x9430` 分频器的读数含义 | `Y`/E2 + 判据纠错 | stage12：tap 已到 150 MHz 而 `0x9430` 仍为 0，故它不表示「未分频/路径关闭」（plan §4.7.16） |
| `MODE[13:12]` 的语义 | 假设 | `mnd_width=0` 不涉 M/N/D，但 MODE 位义未单独观察 |
| `ROOT_OFF` 在清 `ROOT_EN` 后的行为 | 假设 | 未采样，故不作谓词 |
| `RETAIN_FF_ENABLE(bit11)` 是否必须 | 假设 | 现有实现有意不设置 |
| `0x7000`（diting 使用） | **禁止** | yudi 无任何名称/语义证据 |
| `0x9004`（diting 使用） | **首轮不做** | yudi 有名称/类型记录（`cxo_aon`、`BRANCH_HALT_VOTED`，plan §4.7.19），但不在 GMU bulk 列表内，是否需要未证 |
| GPUCC PLL0/PLL1、`0x9534` | **首轮不做** | 计划 §4.7.9 已否定其为首轮必要前置 |
| XO RCG `0x9010` 重写 | **默认不做** | 矩阵 `next_experiment_boundary` |

## 4. 决策记录（协调方按用户授权记录，S5 可驳回）

本节原为四项「需用户书面裁定」的待决清单，现改为**决策记录**：协调方在用户授权下对
§4.1–§4.4 四项作出书面裁定，原有选项与理由全部保留，每项追加「决策 / 依据 / 影响 /
证据边界」四段，并统一写明「不改变什么」。以下几点适用于本节全部四项：

- 这些段落是**协调记录**，不是硬件证据，也不提升任何判定强度；它们不进入 `porting.toml`，
  不替代真机日志。
- S5 复核若认为某项裁定与源码或既有证据冲突，可**书面驳回该项**；被驳回的项退回「未决」，
  对应行为维持现状（fail-closed，`ready=0`），不因本节文字而生效。
- 本节记录的是裁定文本本身，当时不含代码改动；条件 2 的收窄与 §3 写序列已在后续提交分别落码
  （条件 2 = bit16 单条件，写序列 = 默认关闭候选）。代码与本节裁定仍不一致时，以**代码现状**
  为准并记录。
- 四项裁定**都不改变**：三个 eligibility（`stage31_release_eligible`、
  `scoped_transfer_eligible`、`global_commit_eligible`）与 `release_ready()` 仍恒为 0，
  `porting.toml` 的设备证据档位 R/W/E 与 area 状态/完成度一字不改。
- §4.5、§4.6 是附加项，**不在**本轮四项裁定之内，仍为未决。

### 4.1 条件 2（`gcc-gpll0-div`）→ 只要求 bit16

| 选项 | 影响 | 需要的证据 | 裁定前代码状态 |
| --- | --- | --- | --- |
| A 保留两位同时置位 | CLOCK owner 结构性不可满足；`ready` 恒 0（另有条件 6） | 需要 yudi 证据证明 GPUCC main 分支是链路必需——**当前不存在** | 条件 2 恒 `false` |
| B 放宽为「bit16 为 1」 | 条件在健康配置下可满足；但需把父源判定搬到别处 | 无需新硬件证据；需一份「父源门替代条件」的设计评审 | — |
| C 替换为「父源解码 + RCG CFG 已落位」 | 需先解决 §3.6 的采样时序，否则 CFG 恒 0 | 需先裁定 §4.5 | — |

附带必须一起裁定的一点：若选 B 或 C，是否同时把 `bit15` 改成**显式观测 + 若为 0 记录
`main-branch-not-requested`**，以免将来改用 `src_sel=5` 行时无人发现。

**决策**：采用选项 B（收窄版）。条件 2 的谓词只要求 GCC `+0x62000` 的 **bit16** 置位；
删除「bit15 与 bit16 必须同时为 1」这一强条件。父源检查与既有只读观测**不删**，包括
`gcc+0x81004`、`0x81010`、`0x81018`、`0x81154`：只读条件 2 继续读并打印 `0x81004`/`0x81010`
（只作观测、不判定，其「开/关」位义在本板未证，§1.1），`0x81018`/`0x81154` 仍留在 A1 的
写路径前置里（§3.2 的 A1 差异表 `51-58`），不因本次放宽而取消。上面附带的一点同时裁定：
`bit15` 保留为只读观测项，为 0 时记录 `main-branch-not-requested`；该记录**不参与**条件 2
的判定，也不阻断写序列。

**依据**：本板 stage31 的两个目标频点都只需 bit16——GMU 200 MHz 行与 HUB 150 MHz 行均为
`src_sel=6`（`gpll0_out_main_div`），见 §2.2、矩阵 `gpu_cc_parent_map_1`、
`gpucc_rcg.gmu.chosen_cfg=0x00100602`、`gpucc_rcg.hub.chosen_cfg=0x00100603`、
`stock_binary_crosscheck.gmu_200m_row`。`src_sel=5`（bit15 / `gpll0_out_main`）只出现在
HUB 240/300 MHz 行，本板不用；原厂 ABL/固件在本板留下的也是 bit15=0（`0x00e0257f`），
A1 的门同样规定不动 bit15。按原谓词，即使 GMU/HUB 全部跑到名义频点，条件 2 仍恒为
`false`，与「时钟是否工作」无关（§2.3、§2.4）。

**影响**：条件 2 在健康配置下可满足，不再是结构性 `false`。它**不提升**证据强度：
`BRANCH_HALT_DELAY` 无 ready 位，两位都置也只证明「请求已发出」（§2.1）。父源正确性仍由
G1/G2 与 `parent_rate_not_nominal` 判定，不因删掉 bit15 而取消（§2.4 的反向约束照旧）。
残余风险：若将来改用 `src_sel=5` 行（HUB 240/300），条件 2 会在真正缺 bit15 时判 `true`，
只能靠 `main-branch-not-requested` 日志发现，不自动拦截。**已落码**：判定改为 bit16 单条件
（[yudi_gmu31_clock_ready.c:232-256](../scripts/yudi-gpu/yudi_gmu31_clock_ready.c) 只对
`YUDI_GMU31_CLK_READY_GCC_DIV_BRANCH` 取与，bit15 仍采样、由格式器在条件 2 已判 TRUE/FALSE
且 bit15 为 0 时追加 `note=main-branch-not-requested`（`UNKNOWN`/`read-failed` 不追加）；`bit15`/
`bit16` 的宏定义见 [yudi_gmu31_clock_ready.h:125-126](../scripts/yudi-gpu/yudi_gmu31_clock_ready.h)，
条件 2 的注释块见 [同文件:33-45](../scripts/yudi-gpu/yudi_gmu31_clock_ready.h)）。落码不改变
`ready`：条件 6 仍恒为 `UNKNOWN`，本板 `ready` 仍为 0。

**证据边界**：只到 `O`/E1（矩阵、原厂 `.ko` 交叉核对）+ `Y`/E2（A1 写-回读、A532DE72 只读）。
它不证明任何频率，也不证明「bit15=0 对后续消费者无害」——§2.7 选项 A 标出的那个假设仍未闭合。

**不改变什么**：三个 eligibility、`release_ready()`、`porting.toml` 的设备证据档位 R/W/E 与 area 状态/完成度均不变；
谓词从两位收窄到 bit16 只改判定范围，证据等级仍是 `O`/E1 + `Y`/E2，`ready` 仍为 0。

### 4.2 条件 6（`measured-tap`）

| 选项 | 影响 | 需要的证据 | 现状（代码） |
| --- | --- | --- | --- |
| A 保持 `UNKNOWN(write-required)` | `report` 永不为 1；CLOCK owner 永不登记 | 无 | `ready=0` |
| B 用一次经授权的 debug-mux 测量把它变成可判定 | 需要写 debug mux/计数器；序列、超时、正对照、恢复全部要单独设计 | 一份测量候选的设计 + 单独授权；且测量只证明所选 tap 有跳变，不证明分支语义 | — |
| C 用「父源解码 + 分支 `CLK_OFF` 清零」替代实测 | 不需要写；但证据等级从「实测频点」降为「派生频点 + 状态位」 | 需明确接受该降级，并写明不证明频率 | — |

**决策**：维持选项 A——条件 6 保持 `UNKNOWN(write-required)`，`ready` 保持 0。同时明确一条
禁则：**不允许**用 RCG 解码值替代实测 tap。`0x9318/0x931c`、`0x93ec/0x93f0` 的 CFG 解码结果
（`0x00100602`/`0x00100603`，即 `src_sel=6`、`pre_div_raw=2/3`、`HW_CLK_CTRL`）只能记作
**`decoded-expected`** 字段，不参与 `ready` 判定，也不得让条件 6 变 `true`；选项 C 在本轮
被明确否决。

**依据**：条件 6 的定义就是「实测频点」，而 CFG 是**配置**、不是频率；`BRANCH_HALT_DELAY`
没有 ready 位，任何回读都到不了「跑在 150/200 MHz」这一层（§2.1、§3.7）。选项 C 把证据从
「实测频点」降级为「派生频点 + 状态位」，本裁定不接受该降级；选项 B 需要 debug-mux 写与
单独授权，本轮 NOT_RUN，也不能作为默认。

**影响**：`report` 永不为 1，CLOCK owner 不登记，`prepared` 仍缺其余 owner。`decoded-expected`
只用于排错对照（「配置是否已写到目标行」），不影响判定、上报或任何 eligibility。条件 3/4 的
`CFG` 回读比对仍是「写入是否落位」的停止判据（§3.3 S2/S3），与频率无关，也不因本裁定升级。

**证据边界**：`decoded-expected` 的可靠性等于表行 + 二进制交叉核对 + A1 回读（`O`/E1 +
`Y`/E2），仍不证明时钟在跑；本轮没有新测量，条件 6 的 `unknown` 不含任何新数据，
也不是「测过但失败」。

**不改变什么**：三个 eligibility、`release_ready()`、`porting.toml` 的设备证据档位 R/W/E 与 area 状态/完成度均不变；
条件 6 的状态与 `ready=0` 都不变。

### 4.3 already-on 判据

现在的代码与 A1 各有隐含判据，且两者都会在 A532DE72 这类基线上给出错误结论（§3.3 S4）。
需要裁定的是**以什么为「无需写」和「已成功」**：

| 选项 | 判据 | 风险 | 证据基础 |
| --- | --- | --- | --- |
| A 位未变则不写（diting 式） | `EN` 已为 1 → 零写 | 在 `EN=1 且 CLK_OFF=1` 时零写但未开，若同时把 `EN=1` 当成功就是假成功 | `R`（diting `update()`） |
| B 位未变则不写 + `CLK_OFF` 作为状态 | 零写，但结论由 `CLK_OFF` 决定；`EN=1 且 CLK_OFF=1` 单独成一态 | 需要接受「无需写」与「未就绪」可以同时成立 | `O`/E1 + `Y`/E2 |
| C A1 式（`ahb_held = 回读 bit0`） | 回读 bit0=1 即成功 | **在 A532DE72 基线上零写也能报成功**（已证伪路径） | `Y`/E1 代码事实 |
| D 整字相等即跳过 | 整字相同才跳过 | `0x911c` 的 `0x80002221` 与目标字不同 → 会重写一次无意义的写 | — |

若选 B，还需一并裁定：`EN=1 且 CLK_OFF=1` 这一态在 stage31 里算 `false`、`unknown` 还是新枚举。

**决策**：采用保守合取，即选项 B 的零写语义 + 双域 on 前置，并否决 C、D：

- 只有 GMU 窗口 `+0x0003105c`（= GPUCC `0x905c`，GX GDSCR）的 bit31 与 GPUCC `0x953c`
  （CX HW_CTRL）的 bit31 **都为 on** 时，才允许跳过写序列；
- 任一位不是 on（含读不到、读失败）就**不跳过**，不把「缺失」读成「on」；是否真的执行写
  序列仍由 §3.2 G6 决定（`0x953c` bit31=0 → 停止、零写）；
- 不采用 C（A1 的 `ahb_held = 回读 bit0`，§3.3 S4 已证伪为可零写报成功），不采用 D
  （整字相等即跳过，会把 `0x80002221` 这种字重写一次无意义的写）；
- `EN=1 且 CLK_OFF=1` 仍单独成一态，按 `CLK_OFF` 判，不按 `EN` 判（沿用选项 B 的语义）；
- 兜底规则：**被认定不可靠的那一位退出判定，改用剩下那一位单独判定**；若剩下的那一位也缺
  可靠定义，则**不执行 already-on 跳过**、一律走完整序列（fail-closed）。当前两位都有定义，
  故合取完整生效：`0x953c` bit31 = `YUDI_CX_PWR_ON`
  （[yudi_cx_power.h:15](../scripts/yudi-gpu/yudi_cx_power.h)，`Y`/E2），`+0x3105c`/`0x905c`
  bit31 = GX GDSCR `PWR_ON`（plan §4.7 的 `gdsc-regulator` 序列：清 SW_COLLAPSE 后轮询
  bit31，`O`/E1）。若 S5 复核认定其中一位——最可能是只有 E1 的 GX GDSCR bit31——不足以构成
  可靠定义，则该位退出判定，由 `0x953c` bit31 单独判定（不会反过来只剩 GX GDSCR 一位）；
  若 `0x953c` 也被认定不可靠，则不跳过；是否执行仍由 §3.2 G6 决定（`0x953c` bit31=0 →
  停止、零写）。

**依据**：两位都是只读可采、都是 PWR_ON 语义，合取比任一单独判据都更少跳过，因此只会收紧
「无需写」而不会放宽写入前置；这正好避开 A532DE72 这类 `EN=1 且 CLK_OFF=1` 基线上的假成功
（§3.3 S4）。现状也不支持跳过：在**已记录的只读基线**上（plan §4.7.2，session
`C98C1744`，2026-12-08）读到 `0x905c = 0x0022f001`（bit31=0，GX 域折叠）与
`0x953c = 0x00005ff4`（bit31=0），故跳过条件不成立。注意 A532DE72（2026-12-20）的
clk-ready 只读快照没有读 `0x905c`/`0x953c`（同一 boot 的 cx-enable 会读 `+0x3153c`，
但那是使能序列的观测与轮询，不是本判据的输入：该次 A532DE72 写入前的 `+0x3153c` 读数
未打印，只有写后轮询的 `hw_ctrl_final`），因此那一次不给本判据任何输入。

**影响**：跳过路径要求两个域同时给出 on 读数，缺一个读数按「不跳过」处理；GX 域的 on 属
GX owner，本轮不做，故跳过在本板短期不可达——这正是保守合取的本意。它与 §3.2 G6 不冲突：
G6 仍是「执行」的必要条件（`0x953c` bit31=1，否则停止），本裁定只决定「能否省掉写序列」，
两者方向相反、读数来源不同。**落码另开任务（写入序列现已落码，默认关闭）**：§3 的写序列已实现为
候选，开关 `yudi-gmu31-clock-write` 默认 `0`、只有 `=1` 才执行（§3 开头）；本裁定不改变该默认、
不引入 already-on 跳过的实现，也不要求改 A1 既有的位判据。

**证据边界**：`0x953c` bit31 有 `Y`/E2 的权威状态位依据；GX GDSCR bit31 是 `O`/E1
（stock FDT + `gdsc-regulator` 序列）加一次本板只读数值，**没有**本板 GX 使能的 0→1 实测。
两侧都缺「bit31=1 ⇒ 分支可写 / 时钟在跑」的因果证据，所以跳过只是零写优化，不是成功判据，
也不产生 `ready`。

**不改变什么**：三个 eligibility、`release_ready()`、`porting.toml` 的设备证据档位 R/W/E 与 area 状态/完成度均不变；
条件 3/4/5 的判定集与既有实现不变，跳过判定不提升任何判定结果。

### 4.4 `0x911c` 是否继续追

| 选项 | 影响 | 需要的证据 |
| --- | --- | --- |
| A 停止追 | 接受「AHB 分支按 vendor 语义无需回读」；`0x911c` 只作为观测项 | 计划 §4.7.9 已给出该立场：`BRANCH_HALT_DELAY` 不看 bit0/`CLK_OFF`，A1 的 `ahb_held` 门是**本项目自设**的额外门；stage15（plan §4.7.20）又在「对照分支可写」成立的前提下把它判为该分支**唯一不可写的控制位**、且当时 `CLK_OFF=0`（时钟在跑；前提是 §3.5 的 bit31 保留意见成立），给「停止追」提供了真机依据 |
| B 继续追 | 需要新的单变量实验；已有五条被排除的假设（PLL/`0x9534`、RCG 时序、CLK_DIS_WAIT、FAST_HUB_BCR、10 µs 窗口）不得重复 | 一份**先只读**的时间序列（CX 使能后采样 `0x911c`/`0x9120`/`0x912c` 多次），不做写 |
| C 只保留观测、不设门 | 把 `0x911c` 从条件 5 的判定集中移出，仅打印 | 需要先裁定条件 5 是否接受「四个里只判三个」 |

**决策**：采用选项 A 的立场并收窄为「不设门、不阻塞、保留 §3.5 保留意见」：

- `0x911c` bit0 的**源头问题**不设为门：S4 不以 bit0 的来源或取值为停止条件；
- 它**不阻塞写序列**：`0x911c` 按 §3.3 S4 只采样、不判定（10 µs 后记录回读，不轮询）；
- §3.5 的最后一条保留意见（bit31 是否真的实现）**原样保留**，不因本轮裁定结案；
- 后续如需追查源头，**单开只读探针**（CX 使能后对 `0x911c`/`0x9120`/`0x912c` 做多次时间
  序列采样，不写），不在本轮写路径里解决；
- 选项 C 的「把 `0x911c` 移出条件 5 判定集」**本轮不作为裁定**：条件 5 的判定集仍是四个
  CBCR 的 `CLK_OFF`（既有已合并实现，
  [yudi_gmu31_clock_ready.c:353-372](../scripts/yudi-gpu/yudi_gmu31_clock_ready.c)）。要改它
  必须另开任务，同时改 `yudi_gmu31_clock_ready.*` 与
  [gpu-stage31-clock-ready.md](gpu-stage31-clock-ready.md)（另一任务的归属），本轮不动。

**依据**：A1 的 `ahb_held` 是**本项目自设**门，不是 vendor 语义（plan §4.7.9）；stage15
在「对照分支可写」成立的前提下已把 bit0 判为该分支唯一不可写的控制位、且当时 `CLK_OFF=0`
（plan §4.7.20；该读法以 §3.5 的 bit31 保留意见成立为前提）；本轮 A532DE72 的
`EN=1 且 CLK_OFF=1` 来源未确立（§3.5 末两行），只有一次快照，不足以支撑一个新的门。

**影响**：写序列的停止条件只来自 §3.4 表（S1 回读、S2/S3 超时与 CFG 不匹配、S4 的 `CLK_OFF`
超时），没有一条来自 `0x911c` bit0；`0x911c` 的读数只进日志。这样既不会在 A532DE72 这类
基线上出现「零写报成功」，也不会因一个来源未明的位阻塞序列。条件 5 的只读判定行为不变，
所以在 CX 折叠期采样时条件 5 仍会因 `CLK_OFF=1` 判 `false`（§3.6）。

**证据边界**：`0x911c` 的 halt 分类为 `Y`/E1
（[yudi_gpu_branch_probe.h:19](../scripts/yudi-gpu/yudi_gpu_branch_probe.h)）；「bit0 不保持」
有 `Y`/E2（A1、stage5、stage15、session `B19D3C1E`）；「bit0=1 且 `CLK_OFF=1`」只有一次
`Y`/E2 快照且处于 CX 折叠期，bit31 是否实现仍是 `?`。本裁定据此只做「不设门」，不给任何
机制解释。

**不改变什么**：三个 eligibility、`release_ready()`、`porting.toml` 的设备证据档位 R/W/E 与 area 状态/完成度均不变；
条件 5 判定集、`0x911c` 的历史结论、§3.5 与 §7 的未闭合项都不变。

### 4.5（附加，未裁定）只读快照的采样时序

不解决这一项，条件 3/4/5 在任何配置下都恒为 false（§3.6）。选项：保持现状（在 CX 使能前采样）、
移到 CX 使能后采样、或分成「CX 前/CX 后」两次快照并各自标注。所需证据：一次真机日志显示
CX 使能后的同一批读数（`0x9318/0x931c`、`0x93ec/0x93f0`、四个 CBCR），本轮 **NOT_RUN**。

### 4.6（附加，未裁定）失败后的回滚与 CX 处置

§3.4 的 ①②③ 是设计取向而非事实：失败后不回滚 RCG、不 collapse CX、共享位不清。
备选是沿用 A1 的「回滚到 `0/0` 并 collapse」。需要裁定，因为它决定 recovery 现场是否保留。

## 5. 本次验证与未跑项

| 项 | 命令 | 结果 |
| --- | --- | --- |
| 证据一致性（含 `porting.toml` 的 artifact/image 语义、三个 eligibility 与 `release_ready()` 恒 0） | `python3 scripts/yudi-gpu/check-evidence-consistency.py` | **rc=0**（11 device 条目、0 committed artifact、11 pending image、11 唯一 reference） |
| boot-arg 预算 | `python3 scripts/check-yudi.py` | `kernel args: 957/1000 B (43 B free)`，**54 个 switch**（撰写时为 932/68/53；2026-12-20 起 board 默认含 `yudi-gmu31-clock-write=0`，余量门槛为常设 ≥40 B、当日由 50 B 调整）；该脚本因沙箱缺 `.cache/firmware/yudi-stock/`、Data seed、DTB 与 trust bundle 而在 preflight 处 rc=1——**缺的是本地输入，不是本次改动引入** |
| 真实内核构建 / 刷写 / 上机 | — | **NOT_RUN**：本文件是纯分析，未构建、未接触设备 |
| CX 使能后的同批时钟读数 | — | **NOT_RUN**（§4.5 所需） |

本文件不改变任何 `porting.toml` 字段：不改状态、完成度、证据等级，也不碰三个 eligibility
与 `release_ready()`。

## 6. 引用

- 时钟矩阵：[scripts/data/yudi-gpu-clock-reset-matrix.json](../scripts/data/yudi-gpu-clock-reset-matrix.json)（`gpll0_parent`、`gpucc_rcg`、`rcg_safe_config`、`next_experiment_boundary`）
- 只读快照与条件表：[docs/gpu-stage31-clock-ready.md](gpu-stage31-clock-ready.md)、[scripts/yudi-gpu/yudi_gmu31_clock_ready.h](../scripts/yudi-gpu/yudi_gmu31_clock_ready.h)
- CX 使能与 `CLK_DIS_WAIT`：[docs/gpu-stage31-cx-enable.md](gpu-stage31-cx-enable.md)
- A1 写入与保留策略：[scripts/yudi-gpu/yudi_gpu_a1.c](../scripts/yudi-gpu/yudi_gpu_a1.c)、[docs/gpu-acceleration-plan.md](gpu-acceleration-plan.md) §4.7.7–§4.7.9
- RCG 原语：[scripts/yudi-gpu/yudi_gpu_rcg.h](../scripts/yudi-gpu/yudi_gpu_rcg.h)、[scripts/yudi-gpu/yudi_gpu_rcg.c](../scripts/yudi-gpu/yudi_gpu_rcg.c)
- 分支写历史：[scripts/yudi-gpu/yudi_gpu_ahb_variant.h](../scripts/yudi-gpu/yudi_gpu_ahb_variant.h)、[scripts/yudi-gpu/yudi_gpu_branch_probe.h](../scripts/yudi-gpu/yudi_gpu_branch_probe.h)
- 证据索引：[docs/evidence-index.md](evidence-index.md)
- 参考实现（只读行为参考，未复制代码）：`nagatoquin33/UniXNU-diting` @ `8451e9de61c5eb6144bcb888609bff5a5efc34d6`，`drivers/DitingAdreno/DitingAdrenoClocks.c`（`BSD-2-Clause-Patent`）

## 7. 未闭合

1. §1.2 的勘误需要维护者在原始日志上再核一次（本仓只有 `porting.toml` 文本，没有 A532DE72
   的原始 `kmsg`，因为 `logs/` 是 gitignored）。
2. 分支 halt 类型的固定程度不一致：`0x913c` 与 `0x9148` 已按 pinned `202c7eaa` 固定为
   `clk_branch2_aon_ops` + `BRANCH_HALT`（plan §4.7.19、§4.7.21），`0x911c` 已由
   [yudi_gpu_branch_probe.h:19](../scripts/yudi-gpu/yudi_gpu_branch_probe.h) 固定为
   `BRANCH_HALT_DELAY`；**只有 `0x9144` 未逐项固定**。§3.3 对它采用轮询类判定，属半假设。
3. `0x911c` 的 bit31 是否真的实现仍无直接证明（§3.5）：A1/stage13/stage15 三次读到的都是 0，
   本轮 A532DE72 的 `0x80002221`（bit31=1）是「并非硬连 0」的第一个反证，但只有一次、
   且处于 CX 折叠态，不证明它会随写或随使能变化。
4. `0x911c = 0x80002221`（`EN=1` 且 `CLK_OFF=1`）的来源与可重复性未知；只有一次快照。
5. [yudi_gmu31_clock_ready.h:25](../scripts/yudi-gpu/yudi_gmu31_clock_ready.h) 引用的
   `docs/gpu-stage31-clk-branch-gap.md` 不存在（`docs/` 中没有该文件）。这是文件头注释的
   陈旧引用，本文件不修它，只记录。
